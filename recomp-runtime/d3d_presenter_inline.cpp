// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_presenter_backend.h"
#include "d3d_presenter_capture.h"
#include "d3d_presenter_replay.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <exception>
#include <memory>
#include <new>
#include <thread>

/* The presenter API run on the calling thread, for SDL_GPU on Windows Vulkan,
   macOS, and Linux. SDL creates its window, pumps events, and shares its
   process-wide subsystem state with input_host_win32.c's gamepad polling on
   this thread. At 60 FPS commands forward directly to the backend with zero
   deferred texture reads; above 60 FPS they buffer into one captured packet
   until PRESENT replays them through D3dInterpRunner (d3d_interp.h). */

namespace {

struct InlinePresenter {
    RecompD3dPresenter *backend = nullptr;
    std::thread::id owner = std::this_thread::get_id();
    D3dCapturePacket packet;
    D3dInterpRunner interp;
    bool capturing_frame = false;
    bool in_frame = false;
    uint64_t last_vblank_seq = 0u;
    int64_t last_drain_end_us = 0;
    static constexpr unsigned kGuestSampleWindow = 60u;
    int64_t guest_samples[kGuestSampleWindow]{};
    unsigned guest_sample_count = 0u;
    unsigned guest_sample_next = 0u;
    int64_t post_guest_us = 0;
    int64_t current_tick_deadline_us = 0;
};

InlinePresenter *active;

RecompD3dPresenterError validate(RecompD3dPresenter *presenter)
{
    if (presenter == nullptr || presenter != reinterpret_cast<RecompD3dPresenter *>(active)) {
        return RECOMP_D3D_PRESENTER_NOT_INITIALIZED;
    }
    return std::this_thread::get_id() == active->owner
        ? RECOMP_D3D_PRESENTER_OK : RECOMP_D3D_PRESENTER_WRONG_THREAD;
}

template <typename Fn>
RecompD3dPresenterError guardError(Fn &&fn)
{
    try {
        return fn();
    } catch (const std::bad_alloc &) {
        return RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "recomp d3d presenter: host exception: %s\n", exception.what());
        return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    } catch (...) {
        std::fprintf(stderr, "recomp d3d presenter: host exception of unknown type\n");
        return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
}

void updateGuestReserve(InlinePresenter &state)
{
    /* On a single-threaded inline presenter, guest CPU work and sub-frame
       presentation share one 16.67 ms vblank interval. Measure the guest CPU
       time between the end of the previous present and entry into the next
       vblank wait so the final sub-frame finishes early enough for the guest
       to reach the upcoming 60 Hz vblank without skipping a refresh. */
    const RecompD3dVblankTiming vb = recomp_d3d_vblank_timing();
    if (state.last_drain_end_us > 0 && vb.seq == state.last_vblank_seq + 1u) {
        const int64_t entry_us = vb.entry_ns / 1000;
        const int64_t raw_sample_us = entry_us > state.last_drain_end_us
            ? entry_us - state.last_drain_end_us : 0;
        // Ignore multi-frame loading pauses (>= 25 ms), but preserve heavy 12-15.5 ms scenes.
        if (raw_sample_us < 25000) {
            const int64_t sample_us = (std::min)(raw_sample_us, int64_t{15500});
            state.guest_samples[state.guest_sample_next] = sample_us;
            state.guest_sample_next = (state.guest_sample_next + 1u) % InlinePresenter::kGuestSampleWindow;
            if (state.guest_sample_count < InlinePresenter::kGuestSampleWindow) ++state.guest_sample_count;
            if (state.guest_sample_count == 1u) {
                // Cap the initial seed so a cold-boot hitch never poisons the reserve.
                state.post_guest_us = (std::min)(sample_us, int64_t{4000});
            } else {
                // Raise to the second-highest of the last 60 samples (~1 s): ignores a lone
                // shader-compile or disk hitch while tracking periodic and uneven loads.
                int64_t hi1 = 0, hi2 = 0;
                for (unsigned i = 0u; i < state.guest_sample_count; ++i) {
                    const int64_t s = state.guest_samples[i];
                    if (s >= hi1) { hi2 = hi1; hi1 = s; }
                    else if (s > hi2) { hi2 = s; }
                }
                if (hi2 > state.post_guest_us) {
                    state.post_guest_us = hi2;
                } else if (sample_us < state.post_guest_us) {
                    state.post_guest_us = (state.post_guest_us * 31 + sample_us) / 32;
                }
            }
        }
    }
    state.last_vblank_seq = vb.seq;
    const int64_t reserve_us = (std::min)(int64_t{15500}, int64_t{1200} + state.post_guest_us);
    const int64_t next_vblank_us = vb.next_vblank_ns / 1000;
    state.current_tick_deadline_us = next_vblank_us > reserve_us ? next_vblank_us - reserve_us : 0;
}

RecompD3dPresenterError drainInlinePacket(InlinePresenter &state)
{
    state.interp.syncMode();
    if (state.packet.count() == 0u) {
        state.capturing_frame = state.interp.active();
        return RECOMP_D3D_PRESENTER_OK;
    }
    state.packet.seal();
    updateGuestReserve(state);

    BackendReplayContext context{state.backend, &state};
    D3dInterpReplayHost host = backendReplayHost(context);
    host.tick_deadline_us = [](void *ctx) -> int64_t {
        const auto *replay = static_cast<BackendReplayContext *>(ctx);
        return static_cast<InlinePresenter *>(replay->owner)->current_tick_deadline_us;
    };
    struct ClearPacket {
        InlinePresenter &state;
        ~ClearPacket()
        {
            state.packet.clear();
            state.in_frame = false;
            state.last_drain_end_us = recomp_d3d_steady_ns() / 1000;
            state.interp.syncMode();
            state.capturing_frame = state.interp.active();
        }
    } clear_guard{state};
#ifdef _WIN32
    const auto pumped = d3d_backend_pump(state.backend);
    if (pumped != RECOMP_D3D_PRESENTER_OK) return pumped;
#endif
    return state.interp.executePacket(state.packet,
        recomp_d3d_replay_immediate_present.load(std::memory_order_relaxed), host);
}

} // namespace

RecompD3dPresenterError recomp_d3d_presenter_create(
    const RecompD3dPresenterConfig *config, RecompD3dPresenter **presenter)
{
    return guardError([&]() -> RecompD3dPresenterError {
        if (config == nullptr || presenter == nullptr || config->width == 0 ||
            config->height == 0 ||
            config->color_format != RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM ||
            config->depth_format != RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8) {
            return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
        }
        if (*presenter != nullptr || active != nullptr) {
            return RECOMP_D3D_PRESENTER_ALREADY_INITIALIZED;
        }
        (void)recomp_interp_current();
        auto created = std::make_unique<InlinePresenter>();
        const auto error = d3d_backend_create(config, &created->backend);
        if (error != RECOMP_D3D_PRESENTER_OK) return error;
        created->interp.init();
        created->packet.ownTextures();
        created->capturing_frame = created->interp.active();
        active = created.release();
        *presenter = reinterpret_cast<RecompD3dPresenter *>(active);
        return RECOMP_D3D_PRESENTER_OK;
    });
}

RecompD3dPresenterError recomp_d3d_presenter_submit(
    RecompD3dPresenter *presenter, const RecompD3dPresenterCommand *command)
{
    return guardError([&]() -> RecompD3dPresenterError {
        auto error = validate(presenter);
        if (error != RECOMP_D3D_PRESENTER_OK) return error;
        // The backend reports a closed window before it checks the command.
        if (command == nullptr) return d3d_backend_submit(active->backend, command);
        if (!active->in_frame && active->packet.count() == 0u) {
            active->interp.syncMode();
            active->capturing_frame = active->interp.active();
        }
        if (!active->capturing_frame) {
            if (command->type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT) {
                updateGuestReserve(*active);
#ifdef _WIN32
                const auto pumped = d3d_backend_pump(active->backend);
                if (pumped != RECOMP_D3D_PRESENTER_OK) return pumped;
#endif
                error = d3d_backend_submit(active->backend, command);
                active->in_frame = false;
                active->last_drain_end_us = recomp_d3d_steady_ns() / 1000;
                active->interp.syncMode();
                active->capturing_frame = active->interp.active();
                return error;
            }
            active->in_frame = true;
            return d3d_backend_submit(active->backend, command);
        }
        active->in_frame = true;
        error = active->packet.add(*command);
        if (error != RECOMP_D3D_PRESENTER_OK) return error;
        return command->type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT
            ? drainInlinePacket(*active) : RECOMP_D3D_PRESENTER_OK;
    });
}

RecompD3dPresenterError recomp_d3d_presenter_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t size)
{
    return guardError([&]() -> RecompD3dPresenterError {
        const auto error = validate(presenter);
        if (error != RECOMP_D3D_PRESENTER_OK) return error;
        active->packet.dropTextures(base, size);
        if (!active->capturing_frame) {
            if (active->packet.count() == 0u) active->packet.clear(); // no draw names the dropped copies
            return d3d_backend_release_memory(active->backend, base, size);
        }
        active->in_frame = true;
        return active->packet.addRelease(base, size);
    });
}

RecompD3dPresenterError recomp_d3d_presenter_destroy(RecompD3dPresenter **presenter)
{
    if (presenter == nullptr) return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    const auto error = validate(*presenter);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    std::unique_ptr<InlinePresenter> owned(active);
    active = nullptr;
    *presenter = nullptr;
    return guardError([&] {
        (void)guardError([&] { return drainInlinePacket(*owned); });
        return d3d_backend_destroy(&owned->backend);
    });
}

void recomp_d3d_presenter_set_immediate_present(bool enabled)
{
    recomp_d3d_replay_immediate_present.store(enabled, std::memory_order_relaxed);
    d3d_backend_set_immediate_present(enabled);
}

void recomp_d3d_presenter_set_display_mode(unsigned mode)
{
    d3d_backend_set_display_mode(mode);
}

void recomp_d3d_presenter_report_draw_textures()
{
    if (active == nullptr || std::this_thread::get_id() != active->owner) return;
    d3d_backend_report_draw_textures();
}
