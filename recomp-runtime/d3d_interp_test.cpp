// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_draw_model.h"
#include "d3d_interp.h"
#include "d3d_interp_math.h"
#include "d3d_presenter_capture.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

int failures = 0;

void check(const char *label, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL d3d_interp: %s\n", label);
        ++failures;
    }
}

bool near(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

void makeIdentity(float m[16])
{
    std::memset(m, 0, 16u * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

void makeTranslation(float m[16], float x, float y, float z)
{
    makeIdentity(m);
    m[12] = x;
    m[13] = y;
    m[14] = z;
}

void makeRotY(float m[16], float rad)
{
    makeIdentity(m);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    m[0] = c;
    m[2] = -s;
    m[8] = s;
    m[10] = c;
}

void makePerspective(float m[16])
{
    std::memset(m, 0, 16u * sizeof(float));
    m[0] = 1.0f;
    m[5] = 1.0f;
    m[10] = 1.01f;
    m[11] = 1.0f;
    m[14] = -1.01f;
}

void testFpsSettings()
{
    check("parse null -> 60", recomp_interp_parse_fps(nullptr).subframes == 1u);
    check("parse 60 -> 1x", recomp_interp_parse_fps("60").subframes == 1u);
    check("parse 120 -> 2x", recomp_interp_parse_fps("120").subframes == 2u);
    check("parse 180 -> 3x", recomp_interp_parse_fps("180").subframes == 3u);
    check("parse 240 -> 4x", recomp_interp_parse_fps("240").subframes == 4u);
    check("parse 144 -> 2x", recomp_interp_parse_fps("144").subframes == 2u);
    check("parse invalid -> 1x", recomp_interp_parse_fps("abc").subframes == 1u);

    recomp_d3d_presenter_set_fps(180u);
    check("live override 180", recomp_interp_current().target_fps == 180u &&
        recomp_interp_current().subframes == 3u);
    recomp_d3d_presenter_set_fps(60u);
    check("live override 60", recomp_interp_current().target_fps == 60u &&
        recomp_interp_current().subframes == 1u);
    recomp_d3d_presenter_set_fps(0u);
}

void testMathTrsAndCamera()
{
    float a[16], b[16], mid[16];
    makeRotY(a, 0.0f);
    makeRotY(b, 0.8f);
    b[12] = 1.0f;
    b[13] = -0.4f;
    b[14] = 0.2f;
    check("world TRS interp ok", recomp_interp_world_matrix(a, b, 0.5f, kRecompInterpWorldPosCut, mid));
    const float c_half = std::cos(0.4f);
    check("trs rotation slerp half angle", near(mid[0], c_half) && near(mid[10], c_half));
    check("trs translation lerp", near(mid[12], 0.5f) && near(mid[13], -0.2f) && near(mid[14], 0.1f));

    // Teleport past pos_cut snaps to curr and returns false.
    float far_b[16];
    makeTranslation(far_b, 10.0f, 0.0f, 0.0f);
    check("world teleport snaps", !recomp_interp_world_matrix(a, far_b, 0.5f, kRecompInterpWorldPosCut, mid) &&
        near(mid[12], 10.0f));

    // Invertibility round trip
    float inv[16], prod[16];
    check("invert4 succeeds", recomp_interp_invert4(b, inv));
    recomp_interp_mul4(b, inv, prod);
    check("b * inv(b) == I", near(prod[0], 1.0f) && near(prod[5], 1.0f) &&
        near(prod[10], 1.0f) && near(prod[15], 1.0f) && near(prod[12], 0.0f));

    // Camera view interpolation in world eye space
    float proj[16], view0[16], view1[16], view_mid[16], proj_mid[16];
    makePerspective(proj);
    makeTranslation(view0, 0.0f, -1.0f, 10.0f);
    makeTranslation(view1, 0.0f, -1.0f, 12.0f);
    check("camera view interp", recomp_interp_camera(view0, proj, view1, proj, 0.5f, view_mid, proj_mid));
    check("camera view midpoint z", near(view_mid[14], 11.0f));

    // Camera cut snaps
    float view_cut[16];
    makeTranslation(view_cut, 0.0f, -1.0f, 30.0f);
    check("camera cut snaps", !recomp_interp_camera(view0, proj, view_cut, proj, 0.5f, view_mid, proj_mid));
}

void testVertices3dAnd2d()
{
    // 5 vertices cover both the 4-wide SSE2 loop and the scalar tail on x86-64.
    struct V3 { float x, y, z, nx, ny, nz, u, v; };
    V3 a[5] = {
        {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f},
        {0.2f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.2f, 0.0f},
        {0.0f, 0.2f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.2f},
        {0.2f, 0.2f, 0.0f, 1.0f, 0.0f, 0.0f, 0.2f, 0.2f},
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.25f, 0.0f, 0.0f}, // short normal (snow footprint style)
    };
    V3 b[5] = {
        {0.4f, 0.6f, 0.2f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
        {0.6f, 0.2f, 0.4f, 0.0f, 1.0f, 0.0f, 0.6f, 0.2f},
        {0.2f, 0.6f, 0.2f, 0.0f, 0.0f, 1.0f, 0.2f, 0.6f},
        {0.6f, 0.4f, 0.2f, 0.0f, 0.0f, 1.0f, 0.6f, 0.4f},
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.75f, 0.0f, 0.0f},
    };
    V3 out[5]{};
    check("3d vertex interp ok", recomp_interp_vertices(a, b, 0x112u, 5u, sizeof(V3), 0.5f,
        kRecompInterpMaxVertexJump, out));
    check("3d vertex pos midpoint", near(out[0].x, 0.2f) && near(out[0].y, 0.3f) && near(out[0].z, 0.1f) &&
        near(out[3].x, 0.4f) && near(out[3].y, 0.3f) && near(out[3].z, 0.1f));
    const float nlen = std::sqrt(out[0].nx * out[0].nx + out[0].ny * out[0].ny + out[0].nz * out[0].nz);
    check("3d unit normal stays unit", near(nlen, 1.0f) && near(out[0].nx, out[0].ny));
    check("3d short normal preserves interpolated length", near(out[4].nz, 0.5f));

    struct V2 { float x, y, z, rhw; uint32_t diffuse; float u, v; };
    V2 u0[1] = {{10.0f, 20.0f, 0.5f, 1.0f, 0x00000000u, 0.0f, 0.0f}};
    V2 u1[1] = {{30.0f, 60.0f, 0.5f, 1.0f, 0xffff0000u, 1.0f, 1.0f}};
    V2 uout[1]{};
    check("2d ui vertex interp ok", recomp_interp_ui_vertices(u0, u1, 0x144u, 1u, sizeof(V2), 0.5f,
        kRecompInterpMaxUiJumpPx, uout));
    check("2d ui pos midpoint", near(uout[0].x, 20.0f) && near(uout[0].y, 40.0f));
    check("2d ui preserves curr diffuse", uout[0].diffuse == u1[0].diffuse);
}

void testDoa3BootProgramClassification()
{
    // Build a synthetic NV2A program matching DOA3's WVP_96 + rot3x3_100 shader structure:
    // 4x MAC DP4 (op=7) reading input v0 (mux=2) and c[96..99] (mux=3),
    // plus 3x MAC DP3 (op=5) reading temp reg (mux=1) and c[100..102] (mux=3).
    RecompD3dPresenterDrawCommand draw{};
    draw.program_count = 7u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        draw.program[i][1] = (7u << 21u) | ((96u + i) << 13u) | (0u << 9u);
        draw.program[i][2] = (2u << 26u) | (3u << 11u);
    }
    for (uint32_t i = 0u; i < 3u; ++i) {
        draw.program[4u + i][1] = (5u << 21u) | ((100u + i) << 13u);
        draw.program[4u + i][2] = (1u << 26u) | (3u << 11u);
    }
    const RecompInterpProgramLayout layout = recomp_interp_classify_program(draw);
    check("doa3 program classified WVP_96", layout.kind == RecompInterpProgramKind::WVP_96);
    check("doa3 program has rot3x3_100", layout.has_rot3x3_100);
}

void testInterpolatorEndToEnd()
{
    struct V3 { float x, y, z, nx, ny, nz, u, v; };
    const V3 verts0[3] = {
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
    };
    const uint16_t indices[3] = {0, 1, 2};
    float proj[16], view0[16], view1[16], world0[16], world1[16], wv[16];
    makePerspective(proj);
    makeTranslation(view0, 0.0f, 0.0f, 10.0f);
    makeTranslation(view1, 0.0f, 0.0f, 12.0f);
    makeTranslation(world0, 0.0f, 0.0f, 0.0f);
    makeTranslation(world1, 1.0f, 0.0f, 0.0f);

    const auto buildFrame = [&](D3dCapturePacket &pkt, const float world[16], const float view[16],
        float water_time) {
        pkt.clear();
        RecompD3dPresenterCommand cmd{};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        auto &d = cmd.data.draw;
        d.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
        d.index_count = 3u;
        d.triangle_count = 1u;
        d.vertex_count = 3u;
        d.first_vertex = 4u;
        d.vertex_stride = sizeof(V3);
        d.fvf = 0x112u;
        d.vertex_bytes = verts0;
        d.index_bytes = indices;
        d.has_transform = true;
        d.has_interp_transforms = true;
        d.interp_source = {0x00500000u, 0x00600000u, 4u};
        std::memcpy(d.projection, proj, sizeof proj);
        std::memcpy(d.interp_view, view, sizeof(float) * 16u);
        std::memcpy(d.interp_world[0], world, sizeof(float) * 16u);
        recomp_interp_mul4(world, view, wv);
        recomp_interp_mul4(wv, proj, d.transform);
        // Also enable modern water to test DOA3 water world/eye/time interpolation.
        d.water.enabled = true;
        d.water.kind = RECOMP_D3D_WATER_SHORE;
        std::memcpy(d.water.world, world, sizeof(float) * 16u);
        d.water.eye[0] = 0.0f;
        d.water.eye[1] = 1.0f;
        d.water.eye[2] = -view[14];
        d.water.time = water_time;
        pkt.add(cmd);

        RecompD3dPresenterCommand present{};
        present.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
        present.data.present = {5u, 1u};
        pkt.add(present);
        pkt.seal();
    };

    D3dFrameInterpolator interp;
    D3dCapturePacket f0, f1;
    const float dt = 1.0f / 60.0f;
    buildFrame(f0, world0, view0, 1.0f);
    buildFrame(f1, world1, view1, 1.0f + dt);

    interp.commit(f0);
    check("hasPrevious after commit", interp.hasPrevious());
    interp.prepare(f1);

    RecompD3dPresenterDrawCommand out{};
    check("tryInterpolateDraw succeeds", interp.tryInterpolateDraw(0u, f1.command(0u).data.draw, 0.5f, out));
    // Expected world x = 0.5, view z = 11.0
    float exp_world[16], exp_view[16], exp_wv[16], exp_wvp[16];
    makeTranslation(exp_world, 0.5f, 0.0f, 0.0f);
    makeTranslation(exp_view, 0.0f, 0.0f, 11.0f);
    recomp_interp_mul4(exp_world, exp_view, exp_wv);
    recomp_interp_mul4(exp_wv, proj, exp_wvp);
    check("interpolated WVP matches midpoint",
        near(out.transform[12], exp_wvp[12]) && near(out.transform[14], exp_wvp[14]));
    check("interpolated water world x", near(out.water.world[12], 0.5f));
    check("interpolated water eye z", near(out.water.eye[2], -11.0f));
    check("interpolated water time", near(out.water.time, 1.0f + 0.5f * dt));
    check("vertex pointer reused when vertices unchanged",
        out.vertex_bytes == f1.command(0u).data.draw.vertex_bytes);

    // Polished floor (water.time == 0) must stay 0.0f
    buildFrame(f0, world0, view0, 0.0f);
    buildFrame(f1, world1, view1, 0.0f);
    interp.reset();
    interp.commit(f0);
    interp.prepare(f1);
    check("floor water interp succeeds", interp.tryInterpolateDraw(0u, f1.command(0u).data.draw, 0.5f, out));
    check("floor water.time stays 0", out.water.time == 0.0f);
}

} // namespace

int main()
{
    testFpsSettings();
    testMathTrsAndCamera();
    testVertices3dAnd2d();
    testDoa3BootProgramClassification();
    testInterpolatorEndToEnd();
    if (failures == 0) std::puts("PASS d3d_interp");
    return failures == 0 ? 0 : 1;
}
