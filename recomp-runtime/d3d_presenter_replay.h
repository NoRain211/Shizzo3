// SPDX-License-Identifier: GPL-3.0-or-later
/* Glue shared by the threaded (d3d_presenter_thread.cpp) and inline
   (d3d_presenter_inline.cpp) presenters: the backend callbacks both hand
   D3dInterpRunner, and the immediate-present setting it reads. */
#ifndef DOA3_RECOMP_D3D_PRESENTER_REPLAY_H
#define DOA3_RECOMP_D3D_PRESENTER_REPLAY_H

#include "d3d_interp_runner.h"
#include "d3d_presenter_backend.h"
#include "d3d_vblank.h"

#include <atomic>

// recomp_d3d_presenter_set_immediate_present; adaptive interpolation pacing is off while it is set.
inline std::atomic<bool> recomp_d3d_replay_immediate_present{false};

// host.context of backendReplayHost(); owner is the presenter's own state for its extra callbacks.
struct BackendReplayContext {
    RecompD3dPresenter *backend = nullptr;
    void *owner = nullptr;
};

inline RecompD3dPresenter *replayBackend(void *context)
{
    return static_cast<BackendReplayContext *>(context)->backend;
}

/* Submits, releases, reports textures and names replayed draws on the backend.
   The threaded presenter adds guest lag, stop and error callbacks. */
inline D3dInterpReplayHost backendReplayHost(BackendReplayContext &context)
{
    D3dInterpReplayHost host{};
    host.context = &context;
    host.submit = [](void *p, const RecompD3dPresenterCommand *cmd) {
        return d3d_backend_submit(replayBackend(p), cmd);
    };
    host.release_memory = [](void *p, uint32_t base, uint32_t size) {
        return d3d_backend_release_memory(replayBackend(p), base, size);
    };
    host.take_pace_sleep_us = [](void *) { return recomp_d3d_take_thread_sleep_us(); };
    host.max_subframes = [](void *p) { return d3d_backend_max_subframes(replayBackend(p)); };
    host.report_textures = [](void *) { d3d_backend_report_draw_textures(); };
    host.replay_draw = [](void *p, uint64_t serial, uint32_t index, bool packet_geometry) {
        d3d_backend_replay_draw(replayBackend(p), serial, index, packet_geometry);
    };
    return host;
}

#endif
