// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_env.h"
#include "d3d_presenter_backend.h"
#include "d3d_presenter_capture.h"
#include "d3d_presenter_replay.h"
#include "d3d_vblank.h"
#include "d3d_window_events.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <thread>


namespace {

constexpr unsigned kPacketCount = 3u;
constexpr unsigned kMaxInFlight = kPacketCount - 1u;
constexpr auto kShutdownTimeout = std::chrono::seconds(5);
// Ignore sub-1.5 ms phase overlap at the 60 Hz boundary.
constexpr int64_t kGuestLagThresholdNs = 1500000;

struct PresenterThread {
    DWORD owner_thread = GetCurrentThreadId();
    std::thread worker;
    std::mutex mutex;
    std::atomic<RecompD3dPresenterError> status{RECOMP_D3D_PRESENTER_OK};
    std::condition_variable changed;
    HANDLE wake = nullptr;
    D3dCapturePacket packets[kPacketCount];
    unsigned open = 0u;
    unsigned front = 0u;
    unsigned pending = 0u; // Includes the packet executing outside the mutex.
    bool started = false;
    bool shutdown = false;
    bool finished = false; // run() has released the backend
    RecompD3dPresenterError created = RECOMP_D3D_PRESENTER_OK;
    RecompD3dPresenterError destroyed = RECOMP_D3D_PRESENTER_OK;
    std::atomic<bool> guest_lag{false}; // guest waited >= 1.5 ms for a slot; consumed by next tick
    std::atomic<bool> interp_active{false};
    unsigned draw_declines = 0u;
    D3dInterpRunner interp;
    // RECOMP_PERF_COUNTER pacing on the game side, reported once per second.
    bool pacing = false;
    double last_frame_ms = 0.0;
    double frame_max_ms = 0.0;
    double queue_wait_ms = 0.0;
    unsigned frames = 0u;
    unsigned draws = 0u;
    unsigned frame_draws_max = 0u;
    ULONGLONG pacing_start = 0u;

    ~PresenterThread() { if (wake != nullptr) CloseHandle(wake); }
};

PresenterThread *active_thread;

RecompD3dPresenterError validate(RecompD3dPresenter *presenter)
{
    if (presenter == nullptr ||
        presenter != reinterpret_cast<RecompD3dPresenter *>(active_thread)) {
        return RECOMP_D3D_PRESENTER_NOT_INITIALIZED;
    }
    return GetCurrentThreadId() == active_thread->owner_thread
        ? RECOMP_D3D_PRESENTER_OK : RECOMP_D3D_PRESENTER_WRONG_THREAD;
}

RecompD3dPresenterError status(const PresenterThread &thread)
{
    return thread.status.load(std::memory_order_acquire);
}

void fail(PresenterThread &thread, RecompD3dPresenterError error)
{
    if (error == RECOMP_D3D_PRESENTER_OK) return;
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        RecompD3dPresenterError expected = RECOMP_D3D_PRESENTER_OK;
        thread.status.compare_exchange_strong(expected, error,
            std::memory_order_release, std::memory_order_relaxed);
    }
    thread.changed.notify_all();
}

PresenterThread &replayThread(void *context)
{
    return *static_cast<PresenterThread *>(static_cast<BackendReplayContext *>(context)->owner);
}

void execute(PresenterThread &thread, RecompD3dPresenter *backend,
    const D3dCapturePacket &packet)
{
    if (status(thread) != RECOMP_D3D_PRESENTER_OK) return;
    thread.interp.syncMode();
    thread.interp_active.store(thread.interp.active(), std::memory_order_relaxed);
    BackendReplayContext ctx{backend, &thread};
    D3dInterpReplayHost host = backendReplayHost(ctx);
    host.consume_guest_lag = [](void *p) {
        return replayThread(p).guest_lag.exchange(false, std::memory_order_relaxed);
    };
    host.should_stop = [](void *p) {
        return status(replayThread(p)) != RECOMP_D3D_PRESENTER_OK;
    };
    host.on_exception = [](void *p, bool is_draw, const char *what) {
        const unsigned next_decline = replayThread(p).draw_declines + 1u;
        if (!is_draw || (next_decline & (next_decline - 1u)) == 0u) {
            if (what != nullptr) {
                std::fprintf(stderr, "recomp d3d presenter: host exception: %s\n", what);
            } else {
                std::fprintf(stderr, "recomp d3d presenter: host exception of unknown type\n");
            }
        }
    };
    host.on_error = [](void *p, const D3dCapturePacket::Record &record,
                       const RecompD3dPresenterCommand *cmd, RecompD3dPresenterError error) {
        auto &t = replayThread(p);
        const bool is_draw = cmd != nullptr && cmd->type == RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        if (is_draw && error != RECOMP_D3D_PRESENTER_CLOSED) {
            ++t.draw_declines;
            return;
        }
        if (status(t) == RECOMP_D3D_PRESENTER_OK) {
            std::fprintf(stderr,
                "recomp d3d presenter: thread failed error=%d kind=%d command=%d\n",
                static_cast<int>(error), static_cast<int>(record.kind),
                cmd != nullptr ? static_cast<int>(cmd->type) : -1);
        }
        fail(t, error);
    };
    try {
        (void)thread.interp.executePacket(packet,
            recomp_d3d_replay_immediate_present.load(std::memory_order_relaxed), host);
    } catch (const std::bad_alloc &) {
        fail(thread, RECOMP_D3D_PRESENTER_OUT_OF_MEMORY);
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "recomp d3d presenter: host exception: %s\n", exception.what());
        fail(thread, RECOMP_D3D_PRESENTER_HOST_FAILURE);
    } catch (...) {
        std::fprintf(stderr, "recomp d3d presenter: host exception of unknown type\n");
        fail(thread, RECOMP_D3D_PRESENTER_HOST_FAILURE);
    }
}

void pump(PresenterThread &thread, RecompD3dPresenter *backend)
{
    RecompD3dPresenterError error = RECOMP_D3D_PRESENTER_OK;
    try {
        error = d3d_backend_pump(backend);
    } catch (const std::bad_alloc &) {
        error = RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "recomp d3d presenter: host exception at pump: %s\n",
            exception.what());
        error = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    } catch (...) {
        std::fprintf(stderr,
            "recomp d3d presenter: host exception of unknown type at pump\n");
        error = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
    fail(thread, error);
}

thread_local PresenterThread *timer_thread;
thread_local RecompD3dPresenter *timer_backend;
thread_local D3dCapturePacket::Size *timer_peak;
thread_local HWND timer_window;
thread_local HHOOK modal_hook;
thread_local bool in_execute;

bool isPresenterWindow(HWND window)
{
    if (window == nullptr) return false;
    wchar_t name[64]{};
    return GetClassNameW(window, name, 64) > 0 &&
        std::wcscmp(name, L"DOAXBVRecompPresenterWindow") == 0;
}

bool runPacket(PresenterThread &thread, RecompD3dPresenter *backend,
    D3dCapturePacket::Size &peak)
{
    D3dCapturePacket *packet = nullptr;
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        if (thread.pending != 0u) packet = &thread.packets[thread.front];
    }
    if (packet == nullptr) return false;
    {
        struct Guard {
            Guard() { in_execute = true; }
            ~Guard() { in_execute = false; }
        } guard;
        execute(thread, backend, *packet);
    }
    const auto used = packet->size();
    peak = {(std::max)(peak.entries, used.entries), (std::max)(peak.commands, used.commands),
        (std::max)(peak.payload_words, used.payload_words), (std::max)(peak.spans, used.spans)};
    packet->clear();
    // Each of the three packets would otherwise regrow on the game thread at every new peak
    // (a dropped frame each); an empty reserve here only allocates, off the game thread.
    try {
        packet->reserve({peak.entries * 3 / 2, peak.commands * 3 / 2,
            peak.payload_words * 3 / 2, peak.spans * 3 / 2});
    } catch (const std::bad_alloc &) {
    } catch (const std::length_error &) {
    }
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        thread.front = (thread.front + 1u) % kPacketCount;
        --thread.pending;
    }
    thread.changed.notify_all();
    return true;
}

/* Dragging or resizing the window, or opening its title-bar menu, runs Windows'
   own message loop inside pump() until the player lets go. Arming the timer
   only for that loop (recompModalLoop) keeps normal gameplay free of 10 ms idle
   timer wakeups while still drawing live during it. in_execute guards against
   re-entrant message pumping while a packet is already executing. */
VOID CALLBACK drawDuringModalLoop(HWND, UINT, UINT_PTR, DWORD)
{
    if (in_execute || timer_thread == nullptr || timer_backend == nullptr || timer_peak == nullptr) return;
    // At most one queue's worth, so the modal loop still gets the player's input.
    for (unsigned packets = 0u;
        packets < kPacketCount && runPacket(*timer_thread, timer_backend, *timer_peak);
        ++packets) {
    }
}

LRESULT CALLBACK modalLoopHook(int code, WPARAM wparam, LPARAM lparam)
{
    if (code >= 0 && lparam != 0) {
        const auto *msg = reinterpret_cast<const CWPSTRUCT *>(lparam);
        const RecompModalLoop loop = recompModalLoop(msg->message);
        if (loop == RecompModalLoop::Enter && isPresenterWindow(msg->hwnd)) {
            timer_window = msg->hwnd;
            SetTimer(timer_window, 1, USER_TIMER_MINIMUM, drawDuringModalLoop);
        } else if (loop == RecompModalLoop::Exit && msg->hwnd == timer_window) {
            KillTimer(timer_window, 1);
            timer_window = nullptr;
        }
    }
    return CallNextHookEx(modal_hook, code, wparam, lparam);
}

void run(PresenterThread &thread, RecompD3dPresenterConfig config)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    RecompD3dPresenter *backend = nullptr;
    RecompD3dPresenterError created;
    try {
        created = d3d_backend_create(&config, &backend);
    } catch (const std::bad_alloc &) {
        created = RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "recomp d3d presenter: host exception at create: %s\n",
            exception.what());
        created = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    } catch (...) {
        std::fprintf(stderr,
            "recomp d3d presenter: host exception of unknown type at create\n");
        created = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        thread.created = created;
        thread.status.store(created, std::memory_order_release);
        thread.started = true;
    }
    thread.changed.notify_all();
    if (created != RECOMP_D3D_PRESENTER_OK) return;
    d3d_backend_set_external_pump(backend, true);

    D3dCapturePacket::Size peak{};
    timer_thread = &thread;
    timer_backend = backend;
    timer_peak = &peak;
    timer_window = nullptr;
    modal_hook = SetWindowsHookExW(WH_CALLWNDPROC, modalLoopHook, nullptr, GetCurrentThreadId());
    for (;;) {
        pump(thread, backend);
        bool stop = false;
        {
            std::lock_guard<std::mutex> lock(thread.mutex);
            stop = thread.pending == 0u && thread.shutdown;
        }
        if (stop) break;
        if (!runPacket(thread, backend, peak)) {
            if (MsgWaitForMultipleObjects(1, &thread.wake, FALSE,
                    INFINITE, QS_ALLINPUT) == WAIT_FAILED) {
                fail(thread, RECOMP_D3D_PRESENTER_HOST_FAILURE);
            }
        }
    }
    if (timer_window != nullptr) {
        KillTimer(timer_window, 1);
        timer_window = nullptr;
    }
    if (modal_hook != nullptr) {
        UnhookWindowsHookEx(modal_hook);
        modal_hook = nullptr;
    }
    timer_peak = nullptr;
    timer_backend = nullptr;
    timer_thread = nullptr;
    try {
        thread.destroyed = d3d_backend_destroy(&backend);
    } catch (const std::bad_alloc &) {
        thread.destroyed = RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
    } catch (const std::exception &exception) {
        std::fprintf(stderr, "recomp d3d presenter: host exception at destroy: %s\n",
            exception.what());
        thread.destroyed = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    } catch (...) {
        std::fprintf(stderr,
            "recomp d3d presenter: host exception of unknown type at destroy\n");
        thread.destroyed = RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
    std::fprintf(stderr, "recomp d3d presenter thread: draw declines=%u\n",
        thread.draw_declines);
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        thread.finished = true;
    }
    thread.changed.notify_all();
}

/* Separates a slow game frame (tick_max_ms high) from a render thread that
   cannot keep up (queue_wait_ms high). */
void notePacing(PresenterThread &thread, double wait_start_ms, double wait_end_ms,
    unsigned frame_draws)
{
    if (thread.last_frame_ms != 0.0) {
        thread.frame_max_ms = (std::max)(thread.frame_max_ms, wait_start_ms - thread.last_frame_ms);
    }
    thread.last_frame_ms = wait_end_ms;
    thread.queue_wait_ms += wait_end_ms - wait_start_ms;
    ++thread.frames;
    thread.draws += frame_draws;
    thread.frame_draws_max = (std::max)(thread.frame_draws_max, frame_draws);
    const ULONGLONG now = GetTickCount64();
    if (thread.pacing_start == 0u) thread.pacing_start = now;
    if (now - thread.pacing_start < 1000u) return;
    std::fprintf(stderr, "recomp pacing: tick_ms=%llu tick_max_ms=%.1f queue_wait_ms=%.1f"
        " frames=%u draws=%u frame_draws_max=%u\n",
        static_cast<unsigned long long>(now), thread.frame_max_ms, thread.queue_wait_ms,
        thread.frames, thread.draws, thread.frame_draws_max);
    thread.pacing_start = now;
    thread.frame_max_ms = 0.0;
    thread.queue_wait_ms = 0.0;
    thread.frames = 0u;
    thread.draws = 0u;
    thread.frame_draws_max = 0u;
}

RecompD3dPresenterError publish(PresenterThread &thread, bool destroying)
{
    const int64_t wait_start_ns = recomp_d3d_steady_ns();
    std::unique_lock<std::mutex> lock(thread.mutex);
    const auto ready = [&] {
        return thread.pending < kMaxInFlight ||
            (!destroying && status(thread) != RECOMP_D3D_PRESENTER_OK);
    };
    if (destroying) {
        if (!thread.changed.wait_for(lock, kShutdownTimeout, ready)) {
            return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        }
    } else {
        thread.changed.wait(lock, ready);
    }
    const int64_t wait_end_ns = recomp_d3d_steady_ns();
    if (!destroying && thread.interp_active.load(std::memory_order_relaxed) &&
        wait_end_ns - wait_start_ns >= kGuestLagThresholdNs) {
        thread.guest_lag.store(true, std::memory_order_relaxed);
    }
    const auto current_status = status(thread);
    if (!destroying && current_status != RECOMP_D3D_PRESENTER_OK) return current_status;
    D3dCapturePacket &packet = thread.packets[thread.open];
    packet.seal();
    if (thread.pacing) {
        unsigned frame_draws = 0u;
        for (size_t i = 0u; i < packet.count(); ++i) {
            frame_draws += packet.record(i).kind == D3dCapturePacket::COMMAND &&
                packet.command(i).type == RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        }
        notePacing(thread, static_cast<double>(wait_start_ns) / 1e6,
            static_cast<double>(wait_end_ns) / 1e6, frame_draws);
    }
    thread.open = (thread.open + 1u) % kPacketCount;
    ++thread.pending;
    lock.unlock();
    SetEvent(thread.wake);
    return RECOMP_D3D_PRESENTER_OK;
}

} // namespace

RecompD3dPresenterError recomp_d3d_presenter_create(
    const RecompD3dPresenterConfig *config, RecompD3dPresenter **presenter)
{
    if (config == nullptr || presenter == nullptr || config->width == 0 ||
        config->height == 0 ||
        config->color_format != RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM ||
        config->depth_format != RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8) {
        return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    }
    if (*presenter != nullptr || active_thread != nullptr) {
        return RECOMP_D3D_PRESENTER_ALREADY_INITIALIZED;
    }
    std::unique_ptr<PresenterThread> thread;
    try {
        thread = std::make_unique<PresenterThread>();
        thread->pacing = recompD3dEnvFlag("RECOMP_PERF_COUNTER", false);
        thread->interp.init();
        thread->interp_active.store(thread->interp.active(), std::memory_order_relaxed);
        thread->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (thread->wake == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        thread->worker = std::thread(run, std::ref(*thread), *config);
    } catch (const std::bad_alloc &) {
        return RECOMP_D3D_PRESENTER_OUT_OF_MEMORY;
    } catch (const std::system_error &) {
        return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
    std::unique_lock<std::mutex> lock(thread->mutex);
    thread->changed.wait(lock, [&] { return thread->started; });
    const auto error = thread->created;
    lock.unlock();
    if (error != RECOMP_D3D_PRESENTER_OK) {
        thread->worker.join();
        return error;
    }
    active_thread = thread.release();
    *presenter = reinterpret_cast<RecompD3dPresenter *>(active_thread);
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError recomp_d3d_presenter_submit(
    RecompD3dPresenter *presenter, const RecompD3dPresenterCommand *command)
{
    auto error = validate(presenter);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    auto &thread = *active_thread;
    error = status(thread);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    if (command == nullptr) return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    error = thread.packets[thread.open].add(*command);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    return command->type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT
        ? publish(thread, false) : RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError recomp_d3d_presenter_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t size)
{
    auto error = validate(presenter);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    auto &thread = *active_thread;
    error = status(thread);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    return thread.packets[thread.open].addRelease(base, size);
}

RecompD3dPresenterError recomp_d3d_presenter_destroy(RecompD3dPresenter **presenter)
{
    if (presenter == nullptr) return RECOMP_D3D_PRESENTER_INVALID_ARGUMENT;
    const auto error = validate(*presenter);
    if (error != RECOMP_D3D_PRESENTER_OK) return error;
    auto &thread = *active_thread;
    bool publish_timed_out = false;
    if (thread.packets[thread.open].count() != 0u) {
        publish_timed_out = publish(thread, true) != RECOMP_D3D_PRESENTER_OK;
    }
    {
        std::lock_guard<std::mutex> lock(thread.mutex);
        thread.shutdown = true;
    }
    SetEvent(thread.wake);
    {
        /* Destroy runs as the process exits. A driver that never returns from the
           backend release must not keep the process alive: give the worker a few
           seconds, then leave it (and its state) to the process exit. */
        std::unique_lock<std::mutex> lock(thread.mutex);
        if ((publish_timed_out && !thread.finished) ||
            !thread.changed.wait_for(lock, kShutdownTimeout, [&] { return thread.finished; })) {
            lock.unlock();
            std::fprintf(stderr, "recomp d3d presenter: render thread did not finish its release"
                " in 5 s; leaving it to the process exit\n");
            thread.worker.detach();
            active_thread = nullptr;
            *presenter = nullptr;
            return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        }
    }
    thread.worker.join();
    // A close already reached the owner through PRESENT; report other pending work errors.
    const auto final_status = status(thread);
    const auto pending = final_status == RECOMP_D3D_PRESENTER_CLOSED
        ? RECOMP_D3D_PRESENTER_OK : final_status;
    const auto destroyed = thread.destroyed != RECOMP_D3D_PRESENTER_OK
        ? thread.destroyed : pending;
    delete active_thread;
    active_thread = nullptr;
    *presenter = nullptr;
    return destroyed;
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
    if (active_thread == nullptr || GetCurrentThreadId() != active_thread->owner_thread) return;
    auto &thread = *active_thread;
    if (status(thread) == RECOMP_D3D_PRESENTER_OK) {
        fail(thread, thread.packets[thread.open].addReport());
    }
}
