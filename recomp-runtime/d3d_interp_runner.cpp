// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_interp_runner.h"
#include "d3d_env.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <new>

namespace {

// Marks a single-pass packet serial in PassPlan::replay_serial so backends
// skip multi-pass replay table storage on single-pass packets.
constexpr uint64_t kSinglePassSerialFlag = uint64_t{1} << 63;
constexpr uint64_t kSerialMask = kSinglePassSerialFlag - 1u;

uint64_t nextSerial(uint64_t &serial)
{
    serial = (serial + 1u) & kSerialMask;
    if (serial == 0u) serial = 1u;
    return serial;
}

int64_t nowUs(const D3dInterpReplayHost &host)
{
    if (host.now_us != nullptr) return host.now_us(host.context);
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool stopped(const D3dInterpReplayHost &host)
{
    return host.should_stop != nullptr && host.should_stop(host.context);
}

bool consumeGuestLag(const D3dInterpReplayHost &host)
{
    return host.consume_guest_lag != nullptr && host.consume_guest_lag(host.context);
}

int64_t takeSleepUs(const D3dInterpReplayHost &host)
{
    return host.take_pace_sleep_us != nullptr ? host.take_pace_sleep_us(host.context) : 0;
}

} // namespace

D3dInterpRunner::~D3dInterpRunner()
{
    reset();
}

void D3dInterpRunner::init()
{
    settings_ = recomp_interp_current();
    unpaced_ = recompD3dUnpacedRun();
    pacer_.setPerfLog(recompD3dEnvFlag("RECOMP_PERF_COUNTER", false));
    replay_cache_ = recompD3dEnvFlag("RECOMP_D3D_REPLAY_CACHE", true);
    reset();
    if (settings_.subframes > 1u) {
        std::fprintf(stderr, "recomp d3d presenter: native interpolation %u fps (%ux)\n",
            settings_.target_fps, settings_.subframes);
    }
}

void D3dInterpRunner::syncMode()
{
    const RecompInterpSettings desired = recomp_interp_current();
    if (desired.subframes == settings_.subframes) return;
    settings_ = desired;
    reset();
    if (desired.subframes > 1u) {
        std::fprintf(stderr, "recomp d3d presenter: native interpolation %u fps (%ux)\n",
            desired.target_fps, desired.subframes);
    } else {
        std::fprintf(stderr, "recomp d3d presenter: native interpolation off (60 fps)\n");
    }
}

void D3dInterpRunner::reset()
{
    interpolator_.reset();
    pacer_max_ = settings_.subframes;
    pacer_.reset(pacer_max_);
    present_window_start_ = {};
    present_count_ = 0u;
    split_frame_ = false;
    recomp_interp_publish_output_fps(0u);
}

void D3dInterpRunner::notePresent(bool interpolating)
{
    if (!interpolating) {
        present_window_start_ = {};
        present_count_ = 0u;
        recomp_interp_publish_output_fps(0u);
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (present_window_start_.time_since_epoch().count() == 0) {
        present_window_start_ = now;
        present_count_ = 0u;
        return;
    }
    ++present_count_;
    const double ms = std::chrono::duration<double, std::milli>(now - present_window_start_).count();
    if (ms >= 1000.0) {
        recomp_interp_publish_output_fps(static_cast<uint32_t>(std::lround(present_count_ * 1000.0 / ms)));
        present_window_start_ = now;
        present_count_ = 0u;
    }
}

bool D3dInterpRunner::PassPlan::runsOnPass(const D3dCapturePacket::Record &record,
    const RecompD3dPresenterCommand *command, size_t index) const
{
    const bool pre_draw = first_draw != SIZE_MAX && index < first_draw;
    switch (record.kind) {
    case D3dCapturePacket::COMMAND:
        if (command->type == RECOMP_D3D_PRESENTER_COMMAND_GAMMA ||
            command->type == RECOMP_D3D_PRESENTER_COMMAND_SHAPE) {
            return sub == 0u;
        }
        return true;
    case D3dCapturePacket::RELEASE:
        return pre_draw ? sub == 0u : final_sub;
    case D3dCapturePacket::REPORT:
        return final_sub;
    }
    return true;
}

RecompD3dPresenterError D3dInterpRunner::executeRecord(const D3dCapturePacket &packet, size_t index,
    const PassPlan &plan, const D3dInterpReplayHost &host, RecompD3dPresenterCommand &scratch)
{
    const auto &record = packet.record(index);
    switch (record.kind) {
    case D3dCapturePacket::RELEASE:
        return host.release_memory(host.context, record.base, record.size);
    case D3dCapturePacket::REPORT:
        if (host.report_textures != nullptr) host.report_textures(host.context);
        return RECOMP_D3D_PRESENTER_OK;
    case D3dCapturePacket::COMMAND:
        break;
    }
    const auto &command = packet.command(index);
    switch (command.type) {
    case RECOMP_D3D_PRESENTER_COMMAND_DRAW: {
        const bool interpolated = !plan.final_sub &&
            interpolator_.tryInterpolateDraw(index, command.data.draw, plan.alpha, scratch.data.draw);
        if (plan.replay_serial != 0u) {
            const bool single_pass = (plan.replay_serial & kSinglePassSerialFlag) != 0u;
            const uint64_t serial = plan.replay_serial & kSerialMask;
            const uint32_t replay_index = single_pass ? UINT32_MAX : static_cast<uint32_t>(index);
            const bool packet_geometry = !single_pass &&
                (!interpolated || scratch.data.draw.vertex_bytes == command.data.draw.vertex_bytes);
            host.replay_draw(host.context, serial, replay_index, packet_geometry);
        }
        if (!interpolated) return host.submit(host.context, &command);
        scratch.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        return host.submit(host.context, &scratch);
    }
    case RECOMP_D3D_PRESENTER_COMMAND_PRESENT: {
        scratch = command;
        scratch.data.present.pacing.intermediate = !plan.final_sub;
        scratch.data.present.pacing.pace_fps = plan.pace_fps;
        scratch.data.present.pacing.pace_deadline_ns = plan.pace_deadline_ns;
        const auto error = host.submit(host.context, &scratch);
        if (error == RECOMP_D3D_PRESENTER_OK) notePresent(pacer_max_ > 1u && !command.data.present.pacing.unpaced);
        return error;
    }
    default:
        return host.submit(host.context, &command);
    }
}

RecompD3dPresenterError D3dInterpRunner::executePass(const D3dCapturePacket &packet,
    const PassPlan &plan, const D3dInterpReplayHost &host)
{
    RecompD3dPresenterCommand scratch{};
    for (size_t i = 0u; i < packet.count(); ++i) {
        if (stopped(host)) break;
        const auto &record = packet.record(i);
        const RecompD3dPresenterCommand *command =
            record.kind == D3dCapturePacket::COMMAND ? &packet.command(i) : nullptr;
        if (!plan.runsOnPass(record, command, i)) continue;
        const bool is_draw = command != nullptr && command->type == RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        RecompD3dPresenterError error = RECOMP_D3D_PRESENTER_OK;
        try {
            error = executeRecord(packet, i, plan, host, scratch);
        } catch (const std::bad_alloc &) {
            error = RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
        } catch (const std::exception &exception) {
            if (host.on_exception != nullptr) host.on_exception(host.context, is_draw, exception.what());
            error = RECOMP_D3D_PRESENTER_HOST_FAILURE;
        } catch (...) {
            if (host.on_exception != nullptr) host.on_exception(host.context, is_draw, nullptr);
            error = RECOMP_D3D_PRESENTER_HOST_FAILURE;
        }
        if (error == RECOMP_D3D_PRESENTER_OK) continue;
        if (host.on_error != nullptr) host.on_error(host.context, record, command, error);
        // A declined draw skips only itself; anything else (or a closed window) ends the packet.
        if (!is_draw || error == RECOMP_D3D_PRESENTER_CLOSED) return error;
    }
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError D3dInterpRunner::executeDirect(const D3dCapturePacket &packet,
    const D3dInterpReplayHost &host)
{
    (void)consumeGuestLag(host);
    PassPlan plan;
    if (replay_cache_ && host.replay_draw != nullptr) {
        plan.replay_serial = nextSerial(replay_serial_) | kSinglePassSerialFlag;
    }
    return executePass(packet, plan, host);
}

RecompD3dPresenterError D3dInterpRunner::executeInterpolated(const D3dCapturePacket &packet,
    size_t first_draw, bool immediate_present, bool blocking_vsync, const D3dInterpReplayHost &host)
{
    const int64_t prep_start_us = nowUs(host);
    interpolator_.prepare(packet);
    const int64_t prep_end_us = nowUs(host);
    const bool guest_lag = consumeGuestLag(host);
    const int64_t deadline_us = host.tick_deadline_us != nullptr ? host.tick_deadline_us(host.context) : 0;
    pacer_.beginTick(immediate_present || unpaced_ ? D3dVrrPacer::Mode::DISABLED : D3dVrrPacer::Mode::ADAPTIVE,
        prep_start_us, prep_end_us, guest_lag, deadline_us, blocking_vsync);
    uint64_t replay_serial = 0u;
    if (replay_cache_ && host.replay_draw != nullptr) {
        replay_serial = nextSerial(replay_serial_);
        if (pacer_.subframes() <= 1u) replay_serial |= kSinglePassSerialFlag;
    }
    RecompD3dPresenterError error = RECOMP_D3D_PRESENTER_OK;
    for (uint32_t sub = 0u; sub < pacer_.subframes(); ++sub) {
        if (stopped(host)) break;
        (void)takeSleepUs(host); // a sleep before this pass belongs to the previous one
        PassPlan plan;
        plan.sub = sub;
        plan.final_sub = sub + 1u == pacer_.subframes();
        plan.alpha = plan.final_sub ? 1.0f : static_cast<float>(sub + 1u) / static_cast<float>(pacer_.subframes());
        plan.pace_fps = pacer_.paceFps();
        plan.first_draw = first_draw;
        plan.replay_serial = replay_serial;
        if (plan.final_sub) {
            /* The final pass submits the packet's own commands and never reads the
               interpolator, so commit() runs in its slot, not ahead of the next sub-0. */
            const int64_t commit_start_us = nowUs(host);
            interpolator_.commit(packet);
            pacer_.noteCommit(nowUs(host) - commit_start_us);
        }
        plan.pace_deadline_ns = pacer_.paceDeadlineNs(sub);
        const int64_t pass_start_us = nowUs(host);
        error = executePass(packet, plan, host);
        if (error != RECOMP_D3D_PRESENTER_OK) break;
        const int64_t pass_end_us = nowUs(host);
        pacer_.endPass(sub, pass_start_us, pass_end_us, takeSleepUs(host));
    }
    if (error == RECOMP_D3D_PRESENTER_OK && !stopped(host)) pacer_.endTick(nowUs(host));
    return error;
}

RecompD3dPresenterError D3dInterpRunner::executePacket(const D3dCapturePacket &packet,
    bool immediate_present, const D3dInterpReplayHost &host)
{
    if (!active()) return executeDirect(packet, host);

    unsigned presents = 0u;
    bool has_shape = false;
    bool has_render = false;
    bool unpaced_present = false;
    size_t first_draw = SIZE_MAX;
    for (size_t i = 0u; i < packet.count(); ++i) {
        if (packet.record(i).kind != D3dCapturePacket::COMMAND) continue;
        const auto &command = packet.command(i);
        const auto type = command.type;
        if (type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT) {
            ++presents;
            unpaced_present |= command.data.present.pacing.unpaced;
        } else if (type == RECOMP_D3D_PRESENTER_COMMAND_SHAPE) {
            has_shape = true;
        } else if (type == RECOMP_D3D_PRESENTER_COMMAND_DRAW) {
            has_render = true;
            if (first_draw == SIZE_MAX) first_draw = i;
        } else if (type == RECOMP_D3D_PRESENTER_COMMAND_CLEAR) {
            has_render = true;
        }
    }
    if (has_shape || unpaced_present) interpolator_.reset();
    // Guest fast-forward (e.g. boot legal-notice skip) submits once without interpolation.
    if (unpaced_present) {
        split_frame_ = false;
        return executeDirect(packet, host);
    }
    // Cap sub-frames when presenting with blocking VSYNC on a known refresh rate so the
    // pacer never wastes ticks probing a rate the display cannot retire.
    const uint32_t backend_cap = host.max_subframes != nullptr ? host.max_subframes(host.context) : 0u;
    const uint32_t effective_max = backend_cap != 0u
        ? (std::min)(settings_.subframes, backend_cap) : settings_.subframes;
    if (effective_max != pacer_max_) {
        pacer_max_ = effective_max;
        pacer_.reset(pacer_max_);
    }
    // Interpolate only whole frames: a partial packet (drain) replays once
    // without discarding the previous frame or the adaptive pacer's tier/backoff.
    // A 0-present packet that rendered marks the current frame split so its tail replays directly.
    if (presents != 1u) {
        if (presents == 0u && has_render) split_frame_ = true;
        else if (presents != 0u) split_frame_ = false;
        return executeDirect(packet, host);
    }

    const bool split = split_frame_;
    split_frame_ = false;
    // An interpolated packet commits inside its final sub-frame; a tick aborted before it keeps the previous frame.
    if (!split && pacer_max_ > 1u && interpolator_.hasPrevious()) {
        return executeInterpolated(packet, first_draw, immediate_present, backend_cap != 0u, host);
    }
    const auto error = executeDirect(packet, host);
    if (error == RECOMP_D3D_PRESENTER_OK && !stopped(host)) interpolator_.commit(packet);
    return error;
}
