// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_draw_model.h"
#include "d3d_interp_pacing.h"
#include "d3d_interp_runner.h"
#include "d3d_presenter_capture.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int failures = 0;

void check(const char *label, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL d3d_interp_pacing: %s\n", label);
        ++failures;
    }
}

using Mode = D3dVrrPacer::Mode;

struct PacerSim {
    D3dVrrPacer pacer;
    int64_t clock_us = 1000000;
    std::vector<uint32_t> rates;

    explicit PacerSim(uint32_t max_subframes) { pacer.reset(max_subframes); }

    uint32_t tick(int64_t work_us, int64_t sleep_us, bool lag = false, Mode mode = Mode::ADAPTIVE)
    {
        rates.clear();
        pacer.beginTick(mode, clock_us, clock_us, lag);
        for (uint32_t sub = 0u; sub < pacer.subframes(); ++sub) {
            rates.push_back(pacer.paceFps());
            const int64_t start = clock_us;
            clock_us += work_us + sleep_us;
            pacer.endPass(sub, start, clock_us, sleep_us);
        }
        pacer.endTick(clock_us);
        return static_cast<uint32_t>(rates.size());
    }
};

void testPacerPolicy()
{
    PacerSim sim(4u);
    check("starts at top tier 4", sim.pacer.tier() == 4u);
    check("fast 240 fps fits 4 subframes at 240 rate", sim.tick(2500, 1500) == 4u &&
        std::all_of(sim.rates.begin(), sim.rates.end(), [](uint32_t r) { return r == 240u; }));

    // 5 ms per subframe fits 3 subframes (180 fps), not 4 (240 fps).
    PacerSim shed(4u);
    check("5 ms sheds to 3 on first tick", shed.tick(5000, 0) == 3u && shed.pacer.tier() == 4u);
    shed.tick(5000, 0);
    shed.tick(5000, 0);
    check("sustained shedding drops tier to 3", shed.pacer.tier() == 3u);

    // Disabled mode always runs full subframes and leaves tier untouched.
    check("disabled mode runs all 4", shed.tick(20000, 0, true, Mode::DISABLED) == 4u && shed.pacer.tier() == 3u);

    // Guest lag sheds a subframe immediately.
    PacerSim lag(4u);
    check("guest lag sheds from 4 to 3", lag.tick(2000, 1000, true) == 3u);

    // Headroom recovers tier after sustained fast ticks.
    for (int i = 0; i < 600; ++i) shed.tick(1500, 2500);
    check("sustained headroom recovers tier to 4", shed.pacer.tier() == 4u);

    // Inline tick_deadline_us keeps subframes before the guest's next vblank at
    // uniform 8.33 ms intervals when guest CPU + submit reserve leaves room.
    D3dVrrPacer inline_pacer;
    inline_pacer.reset(2u);
    const int64_t t0 = 10000000;
    const int64_t reserve_us = 3700; // 2.5 ms guest CPU + 1.2 ms submit headroom
    const int64_t deadline0 = t0 + 16667 - reserve_us;
    inline_pacer.beginTick(Mode::ADAPTIVE, t0, t0 + 100, false, deadline0);
    const int64_t d0_sub0 = inline_pacer.paceDeadlineNs(0u) / 1000;
    inline_pacer.endPass(0u, t0 + 100, d0_sub0, d0_sub0 - (t0 + 1000));
    const int64_t d0_sub1 = inline_pacer.paceDeadlineNs(1u) / 1000;
    inline_pacer.endPass(1u, d0_sub0, d0_sub1, d0_sub1 - (d0_sub0 + 900));
    inline_pacer.endTick(d0_sub1 + 300);

    const int64_t t1 = t0 + 16667;
    const int64_t deadline1 = t1 + 16667 - reserve_us;
    inline_pacer.beginTick(Mode::ADAPTIVE, t1, t1 + 100, false, deadline1);
    const int64_t d1_sub0 = inline_pacer.paceDeadlineNs(0u) / 1000;
    check("inline 120 fps subframes land before tick_deadline", d0_sub0 < d0_sub1 && d0_sub1 == deadline0);
    check("inline 120 fps uniform 8.33 ms spacing across ticks",
        d0_sub1 - d0_sub0 == 8333 && d1_sub0 - d0_sub1 == 8334);

    // Inline tick_deadline_us sheds mid-tick when 4 subframes would cross the deadline.
    D3dVrrPacer inline_shed;
    inline_shed.reset(4u);
    inline_shed.beginTick(Mode::ADAPTIVE, t0, t0 + 200, false, t0 + 11500);
    inline_shed.endPass(0u, t0 + 200, t0 + 4000, 0);
    check("inline 240 fps sheds when work exceeds tick_deadline", inline_shed.subframes() < 4u);

    // An imminent or expired inline deadline sheds straight to 1 subframe with immediate present.
    D3dVrrPacer inline_imminent;
    inline_imminent.reset(4u);
    inline_imminent.beginTick(Mode::ADAPTIVE, t0, t0 + 100, false, t0 + 1000);
    check("imminent inline deadline sheds to 1 immediate subframe",
        inline_imminent.subframes() == 1u && inline_imminent.paceDeadlineNs(0u) == t0 * 1000);

    // Preparation that uses up the deadline sheds the same way.
    D3dVrrPacer inline_late_prep;
    inline_late_prep.reset(4u);
    inline_late_prep.beginTick(Mode::ADAPTIVE, t0, t0 + 10000, false, t0 + 8000);
    check("late preparation sheds to 1 subframe", inline_late_prep.subframes() == 1u);

    // A final pass that ends a little past the inline deadline spends reserve, not the tier.
    D3dVrrPacer inline_reserve;
    inline_reserve.reset(2u);
    for (int tick = 0; tick < 3; ++tick) {
        const int64_t start = t0 + tick * 16667;
        inline_reserve.beginTick(Mode::ADAPTIVE, start, start, false, start + 12967);
        const int64_t slot = inline_reserve.paceDeadlineNs(0u) / 1000;
        inline_reserve.endPass(0u, start, slot, 3000);
        inline_reserve.endPass(1u, slot, slot + 10000, 0);
        inline_reserve.endTick(slot + 10000);
    }
    check("late inline passes inside the reserve keep the tier", inline_reserve.tier() == 2u);

    // Blocking 240 Hz VSYNC counts refresh wait in pass duration; on-time 4.167 ms
    // passes must stay at 4 subframes, while 2-refresh (8.333 ms) misses must shed.
    D3dVrrPacer vsync240;
    vsync240.reset(4u);
    int64_t vt = t0;
    vsync240.beginTick(Mode::ADAPTIVE, vt, vt + 50, false, 0, true);
    for (uint32_t sub = 0u; sub < vsync240.subframes(); ++sub) {
        const int64_t start = vt;
        vt += 4167;
        vsync240.endPass(sub, start, vt, 0);
    }
    vsync240.endTick(vt);
    check("blocking 240 Hz on-time stays at 4 subframes", vsync240.subframes() == 4u && vsync240.tier() == 4u);

    vsync240.beginTick(Mode::ADAPTIVE, vt, vt + 50, false, 0, true);
    vsync240.endPass(0u, vt, vt + 8333, 0);
    check("blocking 240 Hz 2-refresh miss sheds", vsync240.subframes() < 4u);
}

void testRunnerExecution()
{
    struct MockHost {
        int64_t clock_us = 1000000;
        unsigned draws = 0u;
        unsigned presents = 0u;
        unsigned intermediate_presents = 0u;
        unsigned gammas = 0u;
        unsigned pre_releases = 0u;
        unsigned post_releases = 0u;
        unsigned reports = 0u;
        unsigned replay_calls = 0u;
        unsigned replay_packet_geom_calls = 0u;
    } state;

    D3dInterpReplayHost host{};
    host.context = &state;
    host.now_us = [](void *ctx) {
        auto &s = *static_cast<MockHost *>(ctx);
        s.clock_us += 500;
        return s.clock_us;
    };
    host.submit = [](void *ctx, const RecompD3dPresenterCommand *cmd) {
        auto &s = *static_cast<MockHost *>(ctx);
        if (cmd->type == RECOMP_D3D_PRESENTER_COMMAND_DRAW) ++s.draws;
        else if (cmd->type == RECOMP_D3D_PRESENTER_COMMAND_GAMMA) ++s.gammas;
        else if (cmd->type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT) {
            ++s.presents;
            if (cmd->data.present.pacing.intermediate) ++s.intermediate_presents;
        }
        return RECOMP_D3D_PRESENTER_OK;
    };
    host.release_memory = [](void *ctx, uint32_t base, uint32_t) {
        auto &s = *static_cast<MockHost *>(ctx);
        if (base == 0x00100000u) ++s.pre_releases;
        else ++s.post_releases;
        return RECOMP_D3D_PRESENTER_OK;
    };
    host.report_textures = [](void *ctx) { ++static_cast<MockHost *>(ctx)->reports; };
    host.replay_draw = [](void *ctx, uint64_t serial, uint32_t index, bool packet_geom) {
        auto &s = *static_cast<MockHost *>(ctx);
        if (serial != 0u && index != UINT32_MAX) {
            ++s.replay_calls;
            if (packet_geom) ++s.replay_packet_geom_calls;
        }
    };

    struct V3 { float x, y, z, nx, ny, nz, u, v; };
    const V3 verts[3] = {
        {0, 0, 0, 0, 0, 1, 0, 0},
        {1, 0, 0, 0, 0, 1, 1, 0},
        {0, 1, 0, 0, 0, 1, 0, 1},
    };
    const uint16_t indices[3] = {0, 1, 2};

    const auto makePacket = [&](float tx) {
        D3dCapturePacket pkt;
        pkt.addRelease(0x00100000u, 4096u); // pre-draw release: runs on sub 0 only
        RecompD3dPresenterCommand gamma{};
        gamma.type = RECOMP_D3D_PRESENTER_COMMAND_GAMMA;
        pkt.add(gamma);

        RecompD3dPresenterCommand draw{};
        draw.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        auto &d = draw.data.draw;
        d.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
        d.index_count = 3u;
        d.triangle_count = 1u;
        d.vertex_count = 3u;
        d.vertex_stride = sizeof(V3);
        d.fvf = 0x112u;
        d.vertex_bytes = verts;
        d.index_bytes = indices;
        d.has_transform = true;
        d.has_interp_transforms = true;
        d.interp_source = {0x00500000u, 0x00600000u, 0u};
        d.projection[0] = d.projection[5] = d.projection[10] = d.projection[15] = 1.0f;
        d.interp_view[0] = d.interp_view[5] = d.interp_view[10] = d.interp_view[15] = 1.0f;
        d.interp_world[0][0] = d.interp_world[0][5] = d.interp_world[0][10] = d.interp_world[0][15] = 1.0f;
        d.interp_world[0][12] = tx;
        std::memcpy(d.transform, d.interp_world[0], sizeof d.transform);
        pkt.add(draw);

        pkt.addRelease(0x00200000u, 4096u); // post-draw release: runs on final sub only
        pkt.addReport();                    // report: runs on final sub only

        RecompD3dPresenterCommand present{};
        present.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
        present.data.present = {5u, 1u};
        pkt.add(present);
        pkt.seal();
        return pkt;
    };

    recomp_d3d_presenter_set_fps(120u);
    D3dInterpRunner runner;
    runner.init();
    check("runner active at 120", runner.active());

    // Frame 0: no previous frame yet, executes directly (1 present).
    D3dCapturePacket f0 = makePacket(0.0f);
    check("frame 0 ok", runner.executePacket(f0, true, host) == RECOMP_D3D_PRESENTER_OK);
    check("frame 0 direct 1 present", state.presents == 1u && state.intermediate_presents == 0u);

    // Frame 1: interpolated 2x (1 intermediate + 1 final present).
    state = {};
    D3dCapturePacket f1 = makePacket(2.0f);
    check("frame 1 ok", runner.executePacket(f1, true, host) == RECOMP_D3D_PRESENTER_OK);
    check("frame 1 presents 2x", state.presents == 2u && state.intermediate_presents == 1u);
    check("frame 1 draws 2x", state.draws == 2u);
    check("frame 1 gamma once", state.gammas == 1u);
    check("frame 1 releases once each", state.pre_releases == 1u && state.post_releases == 1u);
    check("frame 1 report once", state.reports == 1u);
    check("frame 1 replay_draw named both passes", state.replay_calls == 2u && state.replay_packet_geom_calls == 2u);

    // Fast-forward present skips interpolation even while 120 fps is active.
    state = {};
    D3dCapturePacket ff;
    {
        RecompD3dPresenterCommand present{};
        present.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
        present.data.present = {5u, 2u, {false, true, 0u, 0}};
        ff.add(present);
        ff.seal();
    }
    check("fast-forward ok", runner.executePacket(ff, false, host) == RECOMP_D3D_PRESENTER_OK);
    check("fast-forward presents once", state.presents == 1u && state.intermediate_presents == 0u);

    // Blocking VSYNC 60 Hz display caps subframes to 1 (no probes / no intermediate passes).
    host.max_subframes = [](void *) -> uint32_t { return 1u; };
    check("prime after ff ok", runner.executePacket(f0, false, host) == RECOMP_D3D_PRESENTER_OK);
    state = {};
    check("vsync-capped 120 ok", runner.executePacket(f1, false, host) == RECOMP_D3D_PRESENTER_OK);
    check("vsync cap holds at 1 present", state.presents == 1u && state.intermediate_presents == 0u);
    host.max_subframes = nullptr;

    // Live switch back to 60 fps
    recomp_d3d_presenter_set_fps(60u);
    runner.syncMode();
    check("runner inactive after live switch to 60", !runner.active());
    state = {};
    check("frame 2 at 60 ok", runner.executePacket(f1, true, host) == RECOMP_D3D_PRESENTER_OK);
    check("frame 2 presents 1x", state.presents == 1u && state.intermediate_presents == 0u);

    recomp_d3d_presenter_set_fps(0u);
}

} // namespace

int main()
{
    testPacerPolicy();
    testRunnerExecution();
    if (failures == 0) std::puts("PASS d3d_interp_pacing");
    return failures == 0 ? 0 : 1;
}
