/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_check.h"
#include "costume_inject.h"
#include "fiber_adapter.h"
#include "kernel_abi.h"
#include "program_manual.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

int recomp_doa3_lighting_cache_test(void);

/* Minimal host stubs for runner-only symbols referenced by d3d_draw_adapter.c
   and d3d_frame_adapter.c when compiled in DOA3 mode. */
bool recomp_costume_check_enabled(void) { return false; }
void recomp_costume_check_draw(uint32_t swap, uint32_t count, uint32_t index_data,
    uint32_t vertex_data, uint32_t stride, const uint16_t *indices, const float world[16])
{
    (void)swap; (void)count; (void)index_data; (void)vertex_data;
    (void)stride; (void)indices; (void)world;
}
bool recomp_costume_inject_enabled(void) { return false; }
bool recomp_costume_inject_draw(uint32_t present, uint32_t vertex_data, const float world[16],
    const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw,
    const float *template_material, const RecompD3dSceneLights *scene_lights)
{
    (void)present; (void)vertex_data; (void)world; (void)view; (void)projection;
    (void)template_draw; (void)template_material; (void)scene_lights;
    return false;
}
bool recomp_scene_freeze_overlay_hidden(void) { return false; }
bool recomp_save_pending(void) { return false; }
const RecompFiberModel *recomp_fiber_adapter_model(void) { return NULL; }
void recomp_kernel_wait_for_vblank(uint64_t deadline_ns) { (void)deadline_ns; }
RecompFunction recomp_lookup_manual(uint32_t guest_address) { (void)guest_address; return NULL; }
void sub_001E7750(void) {}
void sub_001E78B0(void) {}
void sub_001E8090(void) {}
void recomp_xapi_clock_frame_advance(void) {}

int main(void)
{
    if (!recomp_doa3_lighting_cache_test()) {
        fprintf(stderr, "recomp_doa3_lighting_cache_test failed\n");
        return 1;
    }
    return 0;
}
