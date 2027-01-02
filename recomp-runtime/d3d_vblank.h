#ifndef DOAXBV_RECOMP_D3D_VBLANK_H
#define DOAXBV_RECOMP_D3D_VBLANK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void recomp_d3d_vblank_reset(void);
// The presenter's three vblank marks are guest time, so a state rewind restores them.
void recomp_d3d_vblank_state_save(uint64_t *state);
void recomp_d3d_vblank_state_restore(const uint64_t *state);
void recomp_d3d_wait_vblank(void);
void recomp_d3d_wait_present(void);
// Monotonic clock in nanoseconds since steady_clock's epoch.
int64_t recomp_d3d_steady_ns(void);
// Host-only steady_clock snapshot of the last vblank wait (never part of guest state).
typedef struct RecompD3dVblankTiming {
    uint64_t seq;
    int64_t entry_ns;       // host steady_clock right before waiting
    int64_t next_vblank_ns; // host steady_clock of the upcoming 60 Hz vblank, or 0 if unpaced
} RecompD3dVblankTiming;
RecompD3dVblankTiming recomp_d3d_vblank_timing(void);
// Sleeps the calling thread until a steady_clock time, in nanoseconds since its epoch.
void recomp_d3d_sleep_until(long long steady_ns);
// Returns and resets microseconds this thread has slept in recomp_d3d_sleep_until.
int64_t recomp_d3d_take_thread_sleep_us(void);

// At the refresh ceiling an immediate flip can tear even on a VRR display.
// Preserve the requested mode when the platform reports no usable refresh.
static inline bool recomp_d3d_vrr_in_range(uint32_t fps, float refresh_hz)
{
    return !(refresh_hz > 1.0f) || (float)fps < refresh_hz;
}

// Recheck a monitor's refresh rate after the 1 s interval or when the window
// moves to another monitor.
typedef struct RecompD3dRefreshCache {
    uintptr_t display;
    int64_t next_check_ns;
    float refresh_hz;
} RecompD3dRefreshCache;

static inline bool recomp_d3d_refresh_cache_start(
    RecompD3dRefreshCache *cache, int64_t now_ns, uintptr_t display)
{
    if (now_ns < cache->next_check_ns && display == cache->display) return false;
    cache->next_check_ns = now_ns + 1000000000LL;
    cache->display = display;
    return true;
}

#ifdef __cplusplus
#define RECOMP_D3D_DEFAULT_FPS = 60u
#else
#define RECOMP_D3D_DEFAULT_FPS
#endif

// RECOMP_D3D_VRR: the present slot after previous_ns on the exact 1/fps s
// grid (60, 120, 180, 240); a late frame presents now and moves the grid.
long long recomp_d3d_vrr_slot(long long previous_ns, long long now_ns, uint32_t fps RECOMP_D3D_DEFAULT_FPS);

#ifdef __cplusplus
}
#endif

#endif
