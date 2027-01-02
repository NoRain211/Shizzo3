// SPDX-License-Identifier: GPL-3.0-or-later
/* Stateless math, vertex and programmable-shader primitives for native
   120/180/240 fps presenter-side frame interpolation (d3d_interp.h). */
#ifndef DOA3_RECOMP_D3D_INTERP_MATH_H
#define DOA3_RECOMP_D3D_INTERP_MATH_H

#include "d3d_presenter.h"

#include <cstdint>

// Cut / jump thresholds shared by matrix, shader and vertex interpolation.
constexpr float kRecompInterpWorldPosCut = 2.0f;       // >2 units in 1/60s = teleport
constexpr float kRecompInterpCameraPosCut = 3.5f;      // >3.5 world units in 1/60s = camera cut
constexpr float kRecompInterpMaxVertexJump = 1.0f;     // >1.0 local unit in 1/60s = particle wrap
constexpr float kRecompInterpMaxUiJumpPx = 160.0f;     // >160 logical px in 1/60s = menu switch

// Row-major 4x4 multiply: out = left * right (safe if out aliases left or right).
void recomp_interp_mul4(const float left[16], const float right[16], float out[16]);

// Double-precision 4x4 inverse by cofactors; false when singular or non-finite.
bool recomp_interp_invert4(const float m[16], float out[16]);

struct RecompInterpTrs {
    float pos[3];
    float quat[4];   // (x, y, z, w), unit length
    float scale[3];  // scale[0] carries negative sign for reflections
};

// Two decomposed matrices and their slerp angle: what blending them at any alpha needs.
struct RecompInterpTrsPair {
    RecompInterpTrs prev, curr;  // curr.quat is on prev.quat's hemisphere
    float theta, sin_theta;      // sin_theta 0 blends the nearly equal quaternions linearly
};

// Decomposes prev and curr once for every sub-frame's recomp_interp_trs_blend(). False on a
// matrix that is not TRS, a mirror flip, a move past pos_cut or a turn below min_quat_dot.
bool recomp_interp_trs_pair(const float prev[16], const float curr[16],
    float pos_cut, float min_quat_dot, RecompInterpTrsPair &out);
void recomp_interp_trs_blend(const RecompInterpTrsPair &pair, float alpha, float out[16]);

// TRS-interpolates a rigid/bone world matrix; returns false (snapped to curr) on cut/teleport.
bool recomp_interp_world_matrix(const float prev[16], const float curr[16],
    float alpha, float pos_cut, float out[16]);

// Interpolates a world-to-camera view matrix (in world eye/orientation space) and projection.
// Returns false (snapped to curr) when a camera cut (position, rotation, reflection or FOV jump) occurs.
bool recomp_interp_camera(const float prev_view[16], const float prev_proj[16],
    const float curr_view[16], const float curr_proj[16], float alpha,
    float out_view[16], float out_proj[16]);

// Interpolates CPU-deformed fixed-topology 3D vertex positions (and normals when present).
// Returns false if >25% of vertices jumped past max_jump (e.g., particle ring wrap) or layout invalid.
bool recomp_interp_vertices(const void *prev_bytes, const void *curr_bytes,
    uint32_t fvf, uint32_t vertex_count, uint32_t vertex_stride,
    float alpha, float max_jump, void *out_bytes);

// Interpolates screen-space (x, y) positions of a matched pretransformed 2D UI quad/sprite.
// Leaves z, rhw, colors and UVs at curr. Returns false if any vertex jumps past max_jump_px.
bool recomp_interp_ui_vertices(const void *prev_bytes, const void *curr_bytes,
    uint32_t fvf, uint32_t vertex_count, uint32_t vertex_stride,
    float alpha, float max_jump_px, void *out_bytes);

// Structural classification of NV2A programmable vertex shaders (covers DOA3's
// boot reflection/water program as WVP_96 + has_rot3x3_100, and DOA2U layouts).
enum class RecompInterpProgramKind : uint8_t {
    NONE = 0,
    WVP_96,             // vc[96..99]=WVP^T
    WORLD_100_VP_96,    // vc[100..103]=World^T, vc[96..99]=VP^T, vc[113].xyz=eye
    WORLD3X4_96_VP_100, // vc[96..98]=World3x4^T, vc[100..103]=VP^T, vc[104..107]=TexProj^T
};

struct RecompInterpProgramLayout {
    RecompInterpProgramKind kind = RecompInterpProgramKind::NONE;
    bool has_texproj_100 = false;
    bool has_texproj_104 = false;
    bool has_texproj_116 = false;
    bool has_rot3x3_100 = false;
    bool has_eye_113 = false;
};

RecompInterpProgramLayout recomp_interp_classify_program(const RecompD3dPresenterDrawCommand &draw);

struct RecompInterpProgramResult {
    bool ok = false;        // constants were interpolated (out_constants and out_proj written)
    bool world_ok = true;   // false when the object world snapped to curr
};

// Interpolates constant registers (vc[96..119]) of a classified programmable vertex shader draw.
// prev_c96_119 may be null for unmatched draws (camera-only interpolation).
// Writes modified constants into out_constants (pre-copied from curr.program_constants) and the
// interpolated projection into out_proj; neither is touched unless the result is ok.
RecompInterpProgramResult recomp_interp_program_constants(const RecompInterpProgramLayout &layout,
    const float (*prev_c96_119)[4], const float *prev_view, const float *prev_proj,
    const RecompD3dPresenterDrawCommand &curr, float alpha,
    float out_constants[192][4], float out_proj[16]);

#endif
