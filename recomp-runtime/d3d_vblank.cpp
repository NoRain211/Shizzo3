#include "d3d_vblank.h"
#include "d3d_env.h"
#include "xapi_time_adapter.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

extern "C" void recomp_kernel_wait_for_vblank(uint64_t deadline_ns);

namespace {
using Clock = std::chrono::steady_clock;
Clock::time_point last_vblank;
Clock::time_point completed_vblank;
Clock::time_point presented_vblank;
/* Time this thread actually slept in recomp_d3d_sleep_until since the last
   recomp_d3d_take_thread_sleep_us. Per thread, so the presenter worker's VRR
   slot sleeps never mix with the guest's: the interpolation runner reads it to
   tell slot headroom from GPU-bound work. */
thread_local int64_t thread_sleep_ns = 0;
// Host-only steady_clock snapshot of the last vblank wait (never part of guest state).
RecompD3dVblankTiming host_vblank_timing = {0u, 0, 0};
uint64_t host_vblank_deadline_ns = 0u;
#ifdef _WIN32
// The guest and presenter threads both sleep, so each gets its own timer.
thread_local std::unique_ptr<void, decltype(&CloseHandle)>
    high_resolution_timer(nullptr, &CloseHandle);
#endif
// ponytail: the supported progressive NTSC mode; other video modes need their rate.
constexpr auto interval = std::chrono::nanoseconds(1000000000 / 60);
constexpr auto spin_window = std::chrono::microseconds(500);

Clock::time_point guest_now()
{
    return Clock::time_point(std::chrono::nanoseconds(recomp_xapi_performance_counter()));
}

// Sleeps until deadline on the clock that now() reads. Guest time runs ahead
// of steady_clock after a skip, so every wait is measured against now().
template <typename Now>
void sleepUntil(Clock::time_point deadline, Now now)
{
#ifdef _WIN32
    if (high_resolution_timer == nullptr) {
        high_resolution_timer.reset(CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_MODIFY_STATE | SYNCHRONIZE));
    }
    if (high_resolution_timer == nullptr) {
        const auto sleep_wait = deadline - spin_window - now();
        if (sleep_wait > Clock::duration::zero()) {
            std::this_thread::sleep_for(sleep_wait);
        }
        while (now() < deadline) YieldProcessor();
        return;
    }
    const auto timer_wait = deadline - spin_window - now();
    if (timer_wait > Clock::duration::zero()) {
        LARGE_INTEGER due{};
        due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(
            timer_wait).count() / 100;
        if (due.QuadPart < 0) {
            if (SetWaitableTimer(high_resolution_timer.get(), &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(high_resolution_timer.get(), INFINITE);
            } else {
                std::this_thread::sleep_for(deadline - now());
                return;
            }
        }
    }
    while (now() < deadline) YieldProcessor();
#else
    const auto sleep_wait = deadline - spin_window - now();
    if (sleep_wait > Clock::duration::zero()) {
        std::this_thread::sleep_for(sleep_wait);
    }
    while (now() < deadline) {
#if defined(__aarch64__)
        __asm__ __volatile__("yield");
#else
        std::this_thread::yield();
#endif
    }
#endif
}
}

void recomp_d3d_vblank_reset(void)
{
    last_vblank = guest_now();
    completed_vblank = last_vblank;
    presented_vblank = last_vblank;
    host_vblank_timing = {0u, 0, 0};
    host_vblank_deadline_ns = 0u;
}

void recomp_d3d_vblank_state_save(uint64_t *state)
{
    const Clock::time_point marks[3] = {last_vblank, completed_vblank, presented_vblank};
    for (int i = 0; i < 3; ++i)
        state[i] = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            marks[i].time_since_epoch()).count());
}

void recomp_d3d_vblank_state_restore(const uint64_t *state)
{
    last_vblank = Clock::time_point(std::chrono::nanoseconds(state[0]));
    completed_vblank = Clock::time_point(std::chrono::nanoseconds(state[1]));
    presented_vblank = Clock::time_point(std::chrono::nanoseconds(state[2]));
}

void recomp_d3d_wait_vblank(void)
{
    // Every waiter in this refresh interval observes the same vblank.
    // Keep the deadline local across guest switches and nested waits.
    const int64_t entry_ns = recomp_d3d_steady_ns();
    const auto now = guest_now();
    if (last_vblank <= now) {
        last_vblank += interval * ((now - last_vblank) / interval + 1);
    }
    const auto deadline = last_vblank;
    const auto deadline_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            deadline.time_since_epoch()).count());
    if (deadline_ns != host_vblank_deadline_ns) {
        host_vblank_deadline_ns = deadline_ns;
        host_vblank_timing.entry_ns = entry_ns;
        ++host_vblank_timing.seq;
    }
    recomp_kernel_wait_for_vblank(deadline_ns);
    if (!recomp_xapi_skip_wait(deadline_ns)) {
        // Deadlines are guest time, which runs ahead of host time after a skip.
        sleepUntil(deadline, guest_now);
        const int64_t now_host = recomp_d3d_steady_ns();
        const int64_t guest_offset = static_cast<int64_t>(recomp_xapi_performance_counter()) - now_host;
        host_vblank_timing.next_vblank_ns = static_cast<int64_t>(deadline_ns) + 1000000000LL / 60 - guest_offset;
    } else if (recomp_xapi_deterministic && !recompD3dUnpacedRun() &&
               !(recomp_xapi_fast_forward != nullptr && recomp_xapi_fast_forward())) {
        // Deterministic netplay and replay still pace host time inside recomp_xapi_skip_wait.
        host_vblank_timing.next_vblank_ns = recomp_d3d_steady_ns() + 1000000000LL / 60;
    } else {
        host_vblank_timing.next_vblank_ns = 0;
    }
    if (completed_vblank < deadline) completed_vblank = deadline;
}

void recomp_d3d_wait_present(void)
{
    // A guest that already waited this refresh may submit immediately.
    // Present-only loops still consume one new refresh per submission.
    if (completed_vblank <= presented_vblank) {
        const int64_t present_entry_ns = recomp_d3d_steady_ns();
        recomp_d3d_wait_vblank();
        host_vblank_timing.entry_ns = present_entry_ns;
    }
    presented_vblank = completed_vblank;
}

int64_t recomp_d3d_steady_ns(void)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}

RecompD3dVblankTiming recomp_d3d_vblank_timing(void)
{
    return host_vblank_timing;
}

void recomp_d3d_sleep_until(long long steady_ns)
{
    const auto start = Clock::now();
    const auto target = Clock::time_point(std::chrono::nanoseconds(steady_ns));
    if (target <= start) return;
    sleepUntil(target, Clock::now);
    const auto end = Clock::now();
    if (end > start) {
        thread_sleep_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    }
}

int64_t recomp_d3d_take_thread_sleep_us(void)
{
    const int64_t us = thread_sleep_ns / 1000;
    thread_sleep_ns = 0;
    return us;
}

long long recomp_d3d_vrr_slot(long long previous_ns, long long now_ns, uint32_t fps)
{
    const long long step_ns = 1000000000LL / (fps != 0u ? fps : 60u);
    return (std::max)(previous_ns + step_ns, now_ns);
}
