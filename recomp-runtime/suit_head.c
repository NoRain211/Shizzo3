#include "suit_head.h"

#include <math.h>
#include <string.h>

const uint8_t *recomp_suit_draw_vertex(const RecompD3dPresenterDrawCommand *draw, uint32_t i)
{
    const uint32_t vertex = (uint32_t)((const uint16_t *)draw->index_bytes)[i] - draw->first_vertex;
    return vertex < draw->vertex_count ? (const uint8_t *)draw->vertex_bytes + (size_t)vertex * draw->vertex_stride : NULL;
}

bool recomp_suit_neckwear(const RecompD3dPresenterDrawCommand *draw)
{
    if (!draw->vertex_bytes || !draw->index_bytes || draw->vertex_stride < 12 || !draw->index_count || draw->index_count > 3000) return false;
    for (uint32_t i = 0; i < draw->index_count; ++i) {
        const uint8_t *vertex = recomp_suit_draw_vertex(draw, i);
        if (!vertex) return false;
        float p[3];
        memcpy(p, vertex, sizeof p);
        if (p[1] > 0.05f || p[1] < -0.04f || p[0]*p[0] + p[2]*p[2] > 0.09f*0.09f) return false;
    }
    return true;
}

bool recomp_suit_hides_head_piece(const RecompD3dPresenterDrawCommand *draw, const float *material, const float *face)
{
    if (!material || !draw->has_texture || draw->blend.blend_enable) return false;
    if (!draw->vertex_bytes || !draw->index_bytes || draw->vertex_stride < 12) return false;
    bool same = true;
    for (unsigned c = 0; c < 8 && same; ++c) same = fabsf(material[c] - face[c]) < 1e-3f;
    float low[3] = {INFINITY, INFINITY, INFINITY}, high[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (uint32_t i = 0; i < draw->index_count; ++i) {
        const uint8_t *vertex = recomp_suit_draw_vertex(draw, i);
        if (!vertex) return false;
        float p[3];
        memcpy(p, vertex, sizeof p);
        for (unsigned c = 0; c < 3; ++c) { low[c] = fminf(low[c], p[c]); high[c] = fmaxf(high[c], p[c]); }
    }
    const float x = (low[0] + high[0]) / 2, z = (low[2] + high[2]) / 2;
    return high[1] < 0.06f && x*x + z*z < 0.06f*0.06f && (same || low[1] < -0.02f);
}
