// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA3_RECOMP_D3D_PRESENTER_BACKEND_H
#define DOA3_RECOMP_D3D_PRESENTER_BACKEND_H

#include "d3d_presenter.h"

/* The Windows D3D11 presenter worker (d3d_presenter_thread.cpp) or the
   SDL_GPU inline presenter (d3d_presenter_inline.cpp) calls these. The
   backend is d3d_presenter_d3d11.cpp or d3d_presenter_sdl_gpu.cpp. */

RecompD3dPresenterError d3d_backend_create(
    const RecompD3dPresenterConfig *config, RecompD3dPresenter **presenter);
RecompD3dPresenterError d3d_backend_submit(
    RecompD3dPresenter *presenter, const RecompD3dPresenterCommand *command);
RecompD3dPresenterError d3d_backend_release_memory(
    RecompD3dPresenter *presenter, uint32_t base, uint32_t size);
RecompD3dPresenterError d3d_backend_destroy(RecompD3dPresenter **presenter);

void d3d_backend_set_immediate_present(bool enabled);
/* When enabled, the caller owns the Win32 message loop and submitPresent will
   not drain messages with PeekMessageW (avoiding re-entrancy/input theft during
   Windows modal drag/resize/menu loops). */
void d3d_backend_set_external_pump(RecompD3dPresenter *presenter, bool enabled);
/* Sub-frame cap when presenting with blocking VSYNC on a known display refresh
   rate (e.g. 1 at 60 Hz, 2 at 120/144 Hz), or 0 when uncapped (VRR, MAILBOX,
   immediate present, or unknown refresh). */
uint32_t d3d_backend_max_subframes(RecompD3dPresenter *presenter);
/* D3dInterpReplayHost::replay_draw: names the next DRAW submit as record index
   of the packet replayed as serial, so later passes of that packet reuse what
   its first resolved and the geometry it uploaded. */
void d3d_backend_replay_draw(
    RecompD3dPresenter *presenter, uint64_t serial, uint32_t index, bool packet_geometry);
/* recomp_d3d_presenter_set_display_mode, from any thread. */
void d3d_backend_set_display_mode(unsigned mode);
void d3d_backend_report_draw_textures();
/* Pumps pending host window events on the presenter thread. */
RecompD3dPresenterError d3d_backend_pump(RecompD3dPresenter *presenter);

#endif
