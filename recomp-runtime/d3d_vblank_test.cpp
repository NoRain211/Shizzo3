#include "d3d_vblank.h"
#include "xapi_time_adapter.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>

static unsigned waits;
static bool fast_forward;
static bool fast_forward_hook() { return fast_forward; }
extern "C" void recomp_kernel_wait_for_vblank(uint64_t deadline)
{
    ++waits;
    recomp_xapi_skip_wait(deadline);
}

int main()
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    recomp_d3d_vblank_reset();
    const char *unpaced = std::getenv("RECOMP_UNPACED");
    if (unpaced != nullptr && std::strcmp(unpaced, "1") == 0) {
        const auto host_start = Clock::now();
        const uint64_t guest_start = recomp_xapi_performance_counter();
        const uint64_t ticks_start = xbox_ReadTimeStampCounter();
        for (unsigned i = 0; i < 60; ++i) {
            recomp_d3d_wait_vblank();
            recomp_d3d_wait_present();
        }
        const uint64_t elapsed = recomp_xapi_performance_counter() - guest_start;
        if (waits != 60 || elapsed < 999000000u ||
            xbox_ReadTimeStampCounter() - ticks_start < 732000000u ||
            Clock::now() - host_start >= 500ms) {
            std::fprintf(stderr, "unpaced: 60 refreshes must advance guest time without host pacing\n");
            return 1;
        }
        const uint64_t before = recomp_xapi_performance_counter();
        recomp_xapi_skip_wait(guest_start); // An older peer deadline cannot rewind time.
        if (recomp_xapi_performance_counter() < before) return 1;
        recomp_d3d_wait_present();
        if (waits != 61) return 1;
        if (recomp_d3d_vblank_timing().next_vblank_ns != 0) {
            std::fprintf(stderr, "unpaced: next_vblank_ns must be 0 when waits are skipped\n");
            return 1;
        }
        return 0;
    }
    auto fastest = 1s + Clock::duration::zero();
    for (unsigned i = 0; i < 5; ++i) {
        recomp_d3d_wait_vblank();
        const auto start = Clock::now();
        recomp_d3d_wait_present();
        const auto elapsed = Clock::now() - start;
        if (elapsed < fastest) fastest = elapsed;
    }
    // Use the fastest sample so a host scheduling interruption cannot make
    // an otherwise immediate submit fail. A second refresh takes ~16.7 ms.
    if (fastest >= 8ms) {
        std::fprintf(stderr, "vblank: Present waits again after an explicit wait\n");
        return 1;
    }
    // A wake that lands late leaves the next refresh under one interval away,
    // so keep the slowest of three; a reused refresh makes all of them immediate.
    auto slowest = Clock::duration::zero();
    for (unsigned i = 0; i < 3; ++i) {
        const auto present_start = Clock::now();
        recomp_d3d_wait_present();
        const auto elapsed = Clock::now() - present_start;
        if (elapsed > slowest) slowest = elapsed;
    }
    if (slowest < 8ms) {
        std::fprintf(stderr, "vblank: consecutive presents reused a refresh\n");
        return 1;
    }
    // A fast-forwarded stretch moves guest time ahead of host time; paced
    // refreshes after it must still take one interval, not the skipped span.
    recomp_xapi_fast_forward = fast_forward_hook;
    fast_forward = true;
    for (unsigned i = 0; i < 120; ++i) recomp_d3d_wait_present();
    fast_forward = false;
    const auto start = Clock::now();
    recomp_d3d_wait_present();
    recomp_d3d_wait_present();
    if (Clock::now() - start >= 500ms) {
        std::fprintf(stderr, "vblank: paced wait after fast-forward used host time\n");
        return 1;
    }
    // A wake over one interval late is already past the next refresh, so one of three must be on time.
    bool timing_ok = false;
    for (unsigned i = 0; i < 3 && !timing_ok; ++i) {
        if (i != 0) recomp_d3d_wait_present();
        const RecompD3dVblankTiming timing = recomp_d3d_vblank_timing();
        const int64_t now_ns = recomp_d3d_steady_ns();
        timing_ok = timing.seq != 0u && timing.entry_ns > 0 &&
            timing.next_vblank_ns > now_ns && timing.next_vblank_ns <= now_ns + 50000000LL;
    }
    if (!timing_ok) {
        std::fprintf(stderr, "vblank: host vblank timing out of range\n");
        return 1;
    }

    // VRR ceiling, refresh cache, slot grid, and thread sleep accounting.
    if (!recomp_d3d_vrr_in_range(60u, 144.0f) || !recomp_d3d_vrr_in_range(120u, 144.0f) ||
        recomp_d3d_vrr_in_range(120u, 120.0f) || recomp_d3d_vrr_in_range(180u, 144.0f) ||
        !recomp_d3d_vrr_in_range(240u, 0.0f)) {
        std::fprintf(stderr, "vblank: recomp_d3d_vrr_in_range mismatch\n");
        return 1;
    }
    RecompD3dRefreshCache cache{};
    if (!recomp_d3d_refresh_cache_start(&cache, 1000000000LL, 1u) ||
        recomp_d3d_refresh_cache_start(&cache, 1500000000LL, 1u) ||
        !recomp_d3d_refresh_cache_start(&cache, 1500000000LL, 2u) ||
        !recomp_d3d_refresh_cache_start(&cache, 2600000000LL, 2u)) {
        std::fprintf(stderr, "vblank: recomp_d3d_refresh_cache_start mismatch\n");
        return 1;
    }
    if (recomp_d3d_vrr_slot(1000000000LL, 1001000000LL, 120u) != 1000000000LL + 1000000000LL / 120 ||
        recomp_d3d_vrr_slot(1000000000LL, 1050000000LL, 120u) != 1050000000LL) {
        std::fprintf(stderr, "vblank: recomp_d3d_vrr_slot mismatch\n");
        return 1;
    }
    (void)recomp_d3d_take_thread_sleep_us();
    recomp_d3d_sleep_until(recomp_d3d_steady_ns() + 2000000LL);
    const int64_t slept_us = recomp_d3d_take_thread_sleep_us();
    if (slept_us <= 0 || recomp_d3d_take_thread_sleep_us() != 0) {
        std::fprintf(stderr, "vblank: thread sleep accounting failed (%lld us)\n",
            static_cast<long long>(slept_us));
        return 1;
    }
    return 0;
}
