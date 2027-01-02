#include "d3d_frame_adapter.h"
#include "d3d_draw_adapter.h"
#include "d3d_presenter_memory_test.h"
#include "d3d_render_state_adapter.h"
#include "d3d_texture_adapter.h"
#include "d3d_vblank.h"
#include "xapi_time_adapter.h"
#include "program_manual.h"
#include "runtime.h"
#include "xbox_memory_layout.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    TEST_DEVICE_BASE = 0x001f0000u,
    TEST_DEVICE_SIZE = 0x00007000u,
    TEST_CALL_BASE = 0x28000000u,
    TEST_CALL_SIZE = 0x00001000u,
    TEST_ENTRY_ESP = TEST_CALL_BASE + 0x100u,
    TEST_DEVICE = 0x001f3120u,
    TEST_KERNEL_DATA_BASE = XBOX_KERNEL_DATA_BASE,
    TEST_KERNEL_DATA_SIZE = 0x00001000u,
    TEST_KE_TICK_COUNT = TEST_KERNEL_DATA_BASE + 0x40u,
    TEST_CLEAR = 0x001b3390u,
    TEST_PRESENT = 0x001b5850u,
    TEST_GAMMA = 0x001b0e00u,
    TEST_RENDER_TARGET = TEST_DEVICE + 0x040cu,
    TEST_DEPTH_STENCIL = TEST_DEVICE + 0x0410u,
    TEST_BACK_BUFFER = TEST_DEVICE + 0x2150u,
    TEST_AUTO_DEPTH = TEST_DEVICE + 0x219cu,
    TEST_FRAME_COUNTER = TEST_DEVICE + 0x2b60u,
};

static int expect_u32(
    const char *field,
    uint32_t actual,
    uint32_t expected)
{
    if (actual == expected) {
        return 1;
    }
    fprintf(
        stderr,
        "D3D frame adapter: %s was 0x%08x, expected 0x%08x\n",
        field,
        actual,
        expected);
    return 0;
}

static void prepare_stack(uint8_t *call_memory, const uint32_t *args, size_t count)
{
    uint32_t *stack = (uint32_t *)(void *)(
        call_memory + TEST_ENTRY_ESP - TEST_CALL_BASE);

    memset(call_memory, 0, TEST_CALL_SIZE);
    stack[0] = 0xdeadbeefu;
    for (size_t i = 0u; i < count; ++i) {
        stack[i + 1u] = args[i];
    }
    recomp_runtime.registers.esp = TEST_ENTRY_ESP;
}

static void draw_test_shape(const RecompD3dPresenterTarget *target)
{
    RecompD3dPresenterCommand command = {.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW};

    command.data.draw.target = *target;
    (void)recomp_d3d_frame_adapter_submit(&command);
}

int recomp_d3d_frame_adapter_test(void)
{
    static uint8_t device_memory[TEST_DEVICE_SIZE];
    static uint8_t call_memory[TEST_CALL_SIZE];
    static uint8_t kernel_data_memory[TEST_KERNEL_DATA_SIZE];
    const RecompMemoryRegion regions[] = {
        {
            .address = TEST_DEVICE_BASE,
            .size = sizeof device_memory,
            .data = device_memory,
        },
        {
            .address = TEST_CALL_BASE,
            .size = sizeof call_memory,
            .data = call_memory,
        },
        {
            .address = TEST_KERNEL_DATA_BASE,
            .size = sizeof kernel_data_memory,
            .data = kernel_data_memory,
        },
    };
    const uint32_t clear_args[] = {
        0u,
        0u,
        0xf3u,
        0x10203040u,
        0x3f800000u,
        0x2au,
    };
    const uint32_t present_args[] = {0u, 0u, 0u, 0u};
    const RecompD3dPresenterConfig config = {
        .width = 720u,
        .height = 480u,
        .color_format = RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
        .depth_format = RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8,
    };
    RecompD3dPresenterMemorySnapshot snapshot;
    RecompFunction clear;
    RecompFunction present;
    uint32_t clear_z_bits;
    int passed = 1;

    memset(device_memory, 0, sizeof device_memory);
    memset(kernel_data_memory, 0, sizeof kernel_data_memory);
    recomp_runtime_init(regions, 3u, NULL, 0u, NULL, 0u);
    recomp_d3d_frame_adapter_close_window();
    recomp_d3d_frame_adapter_initialize(&config, TEST_DEVICE);
    *recomp_memory_u32(TEST_RENDER_TARGET) = TEST_BACK_BUFFER;
    *recomp_memory_u32(TEST_DEPTH_STENCIL) = TEST_AUTO_DEPTH;

    clear = recomp_d3d_frame_lookup_manual(TEST_CLEAR);
    present = recomp_d3d_frame_lookup_manual(TEST_PRESENT);
    if (clear == NULL || present == NULL) {
        fprintf(stderr, "D3D frame adapter: exact lookup failed\n");
        return 0;
    }
    if (recomp_d3d_frame_lookup_manual(TEST_CLEAR - 1u) != NULL ||
        recomp_d3d_frame_lookup_manual(TEST_CLEAR + 1u) != NULL ||
        recomp_d3d_frame_lookup_manual(TEST_PRESENT - 1u) != NULL ||
        recomp_d3d_frame_lookup_manual(TEST_PRESENT + 1u) != NULL) {
        fprintf(stderr, "D3D frame adapter: adjacent lookup resolved\n");
        passed = 0;
    }
    if (recomp_lookup_manual(TEST_CLEAR) != clear ||
        recomp_lookup_manual(TEST_PRESENT) != present) {
        fprintf(stderr, "D3D frame adapter: manual lookup chain failed\n");
        passed = 0;
    }


    prepare_stack(call_memory, clear_args, 6u);
    recomp_runtime.registers.eax = 0xa5a5a5a5u;
    clear();
    passed &= expect_u32(
        "Clear ESP", recomp_runtime.registers.esp, TEST_ENTRY_ESP + 28u);
    passed &= expect_u32(
        "Clear EAX", recomp_runtime.registers.eax, 0xa5a5a5a5u);
    if (!recomp_d3d_presenter_memory_snapshot(&snapshot)) {
        fprintf(stderr, "D3D frame adapter: Clear snapshot unavailable\n");
        passed = 0;
    } else {
        passed &= expect_u32("Clear command count", snapshot.command_count, 1u);
        passed &= expect_u32(
            "Clear command type",
            snapshot.commands[0].type,
            RECOMP_D3D_PRESENTER_COMMAND_CLEAR);
        passed &= expect_u32(
            "Clear color",
            snapshot.commands[0].data.clear.color,
            0x10203040u);
        memcpy(
            &clear_z_bits,
            &snapshot.commands[0].data.clear.z,
            sizeof clear_z_bits);
        passed &= expect_u32("Clear z bits", clear_z_bits, 0x3f800000u);
        passed &= expect_u32(
            "Clear stencil", snapshot.commands[0].data.clear.stencil, 0x2au);
        passed &= expect_u32(
            "Clear back buffer", snapshot.commands[0].data.clear.target.offscreen, 0u);
        passed &= expect_u32(
            "Clear depth attached", snapshot.commands[0].data.clear.target.no_depth, 0u);
        passed &= expect_u32(
            "Clear default depth", snapshot.commands[0].data.clear.target.custom_depth, 0u);
    }

    prepare_stack(call_memory, present_args, 4u);
    recomp_runtime.registers.eax = 0xccccccccu;
    present();
    passed &= expect_u32(
        "Present ESP", recomp_runtime.registers.esp, TEST_ENTRY_ESP + 20u);
    passed &= expect_u32("Present EAX", recomp_runtime.registers.eax, 0u);
    passed &= expect_u32(
        "guest frame counter",
        *recomp_memory_u32(TEST_FRAME_COUNTER),
        1u);
    passed &= expect_u32(
        "presenter swap counter",
        recomp_d3d_frame_adapter_swap_counter(),
        1u);
    passed &= expect_u32(
        "KeTickCount",
        *recomp_memory_u32(TEST_KE_TICK_COUNT),
        16u);
    if (!recomp_d3d_presenter_memory_snapshot(&snapshot)) {
        fprintf(stderr, "D3D frame adapter: Present snapshot unavailable\n");
        passed = 0;
    } else {
        passed &= expect_u32("Present command count", snapshot.command_count, 2u);
        passed &= expect_u32(
            "Present command type",
            snapshot.commands[1].type,
            RECOMP_D3D_PRESENTER_COMMAND_PRESENT);
        passed &= expect_u32(
            "Present effective flags",
            snapshot.commands[1].data.present.effective_flags,
            5u);
        passed &= expect_u32(
            "Present command counter",
            snapshot.commands[1].data.present.swap_counter,
            1u);
    }

    {
        const uint32_t surface = TEST_DEVICE_BASE + 0x6200u;
        const uint32_t depth_surface = TEST_DEVICE_BASE + 0x6240u;
        const uint32_t default_depth = TEST_AUTO_DEPTH;
        RecompD3dPresenterTarget target;

        *recomp_memory_u32(TEST_RENDER_TARGET) = surface;
        *recomp_memory_u32(TEST_DEPTH_STENCIL) = 0u;
        *recomp_memory_u32(surface) = 0x01050001u;
        *recomp_memory_u32(surface + 4u) = 0x80010000u;
        *recomp_memory_u32(surface + 0xcu) = 0x07800600u;
        *recomp_memory_u32(surface + 0x10u) = 0u;
        device_memory[0x16b8u + 6u] = 0xa1u;
        prepare_stack(call_memory, clear_args, 6u);
        clear();
        if (!recomp_d3d_presenter_memory_snapshot(&snapshot)) {
            passed = 0;
        } else {
            target = snapshot.commands[2].data.clear.target;
            passed &= expect_u32("offscreen clear", target.offscreen, 1u);
            passed &= expect_u32("offscreen no depth", target.no_depth, 1u);
            passed &= expect_u32("offscreen null depth is not custom", target.custom_depth, 0u);
            passed &= expect_u32("offscreen data", target.color.data, 0x10000u);
            passed &= expect_u32("offscreen width", target.color.width, 256u);
            passed &= expect_u32("offscreen height", target.color.height, 128u);
        }
        *recomp_memory_u32(depth_surface + 4u) = 0x80020000u;
        *recomp_memory_u32(depth_surface + 0xcu) = 0x07802a00u;
        *recomp_memory_u32(depth_surface + 0x10u) = 0u;
        device_memory[0x16b8u + 0x2au] = 0xe1u;
        *recomp_memory_u32(TEST_DEPTH_STENCIL) = depth_surface;
        passed &= expect_u32(
            "custom depth accepted", recomp_d3d_frame_adapter_target(&target), 1u);
        passed &= expect_u32("custom depth attached", target.no_depth, 0u);
        passed &= expect_u32("custom depth selected", target.custom_depth, 1u);
        passed &= expect_u32("custom depth data", target.depth.data, 0x20000u);
        passed &= expect_u32("custom depth format", target.depth.format_byte, 0x2au);
        passed &= expect_u32("custom depth width", target.depth.width, 256u);
        passed &= expect_u32("custom depth height", target.depth.height, 128u);
        memcpy(recomp_memory_u32(default_depth), recomp_memory_u32(depth_surface), 0x14u);
        passed &= expect_u32(
            "aliased default depth accepted", recomp_d3d_frame_adapter_target(&target), 1u);
        passed &= expect_u32("aliased default depth reused", target.custom_depth, 0u);
        *recomp_memory_u32(depth_surface + 0xcu) = 0x08802a00u;
        passed &= expect_u32(
            "different depth shape accepted", recomp_d3d_frame_adapter_target(&target), 1u);
        passed &= expect_u32("different depth shape stays custom", target.custom_depth, 1u);
        *recomp_memory_u32(depth_surface + 0xcu) = 0x07800600u;
        passed &= expect_u32(
            "color as depth rejected", recomp_d3d_frame_adapter_target(&target), 0u);
        *recomp_memory_u32(depth_surface + 0xcu) = 0x07802a00u;
        *recomp_memory_u32(depth_surface + 4u) = 0u;
        passed &= expect_u32(
            "missing depth data rejected", recomp_d3d_frame_adapter_target(&target), 0u);
        *recomp_memory_u32(TEST_RENDER_TARGET) = 0u;
        passed &= expect_u32(
            "missing target rejected", recomp_d3d_frame_adapter_target(&target), 0u);
    }

    {
        const uint64_t before = recomp_xapi_performance_counter();
        recomp_d3d_vblank_reset();
        for (unsigned i = 0; i < 3; ++i) {
            prepare_stack(call_memory, present_args, 4u);
            present();
        }
        const uint64_t elapsed = recomp_xapi_performance_counter() - before;
        passed &= expect_u32("Present paces without host presentation blocking",
            elapsed >= recomp_xapi_performance_frequency() / 20u - 3u, 1u);
    }

    {
        const uint32_t args[] = {1u, TEST_CALL_BASE + 0x800u};
        RecompFunction gamma = recomp_d3d_frame_lookup_manual(TEST_GAMMA);
        uint8_t expected[768];
        for (size_t i = 0u; i < sizeof expected; ++i) expected[i] = (uint8_t)(i * 7u);
        prepare_stack(call_memory, args, 2u);
        memcpy(call_memory + 0x800u, expected, sizeof expected);
        if (gamma == NULL || recomp_lookup_manual(TEST_GAMMA) != gamma) return 0;
        /* Gamma applies even to a frame that shows nothing. */
        recomp_d3d_frame_adapter_set_suppressed(true, true);
        passed &= expect_u32("gpu work suppression set",
            recomp_d3d_frame_adapter_gpu_work_suppressed(), 1u);
        recomp_d3d_frame_adapter_set_suppressed(true, false);
        passed &= expect_u32("gpu work suppression cleared",
            recomp_d3d_frame_adapter_gpu_work_suppressed(), 0u);
        recomp_d3d_frame_adapter_set_suppressed(true, true);
        gamma();
        memset(call_memory + 0x800u, 0, sizeof expected);
        passed &= expect_u32("Gamma ESP", recomp_runtime.registers.esp, TEST_ENTRY_ESP + 12u);
        if (!recomp_d3d_presenter_memory_snapshot(&snapshot) || snapshot.command_count == 0u) return 0;
        const RecompD3dPresenterCommand *command = &snapshot.commands[snapshot.command_count-1u];
        passed &= expect_u32("Gamma command", command->type, RECOMP_D3D_PRESENTER_COMMAND_GAMMA);
        passed &= memcmp(command->data.gamma, expected, sizeof expected) == 0;
    }

    {
        const RecompD3dPresenterCommand draw = {.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        uint32_t count;

        /* A panel over the last frame draws even after a hidden frame. */
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
        count = snapshot.command_count;
        recomp_d3d_frame_adapter_present_again(draw_test_shape);
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
        passed &= expect_u32("present again commands", snapshot.command_count, count + 2u);
        passed &= expect_u32("present again draw", snapshot.commands[count].type,
            RECOMP_D3D_PRESENTER_COMMAND_DRAW);
        passed &= expect_u32("present again present", snapshot.commands[count + 1u].type,
            RECOMP_D3D_PRESENTER_COMMAND_PRESENT);

        recomp_d3d_frame_adapter_reset();
        if (!recomp_d3d_presenter_memory_snapshot(&snapshot)) {
            fprintf(stderr, "D3D frame adapter: reset closed the window\n");
            return 0;
        }
        count = snapshot.command_count;
        recomp_d3d_frame_adapter_present_again(draw_test_shape);
        (void)recomp_d3d_frame_adapter_submit(&draw);
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
        passed &= expect_u32("reset forgets the last frame and lifts suppression",
            snapshot.command_count, count + 1u);
        passed &= expect_u32("draw after reset", snapshot.commands[count].type,
            RECOMP_D3D_PRESENTER_COMMAND_DRAW);
    }

    {
        /* A wet floor (1) is drawn at once and its reflections wait, with a
           shadow (3), for the draws after it: a marking that writes depth (2)
           and a lamp beam that ignores it (4). */
        static const float vertices[3][3];
        static const uint16_t indices[3] = {0u, 1u, 2u};
        static const uint32_t order[] = {1u, 2u, 4u, 1u, 3u};
        RecompD3dPresenterCommand draw = {.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        const RecompD3dPresenterCommand present = {.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        uint32_t count;

        draw.data.draw.vertex_bytes = vertices;
        draw.data.draw.index_bytes = indices;
        draw.data.draw.vertex_count = draw.data.draw.index_count = 3u;
        draw.data.draw.vertex_stride = sizeof vertices[0];
        draw.data.draw.has_transform = true;
        draw.data.draw.water.kind = RECOMP_D3D_WATER_STREET;
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
        count = snapshot.command_count;
        for (uint32_t i = 1u; i <= 4u; ++i) {
            draw.data.draw.triangle_count = i;
            draw.data.draw.water.enabled = i == 1u;
            draw.data.draw.blend.blend_enable = true;
            draw.data.draw.depth.depth_write_enable = i <= 2u;
            draw.data.draw.depth.depth_func = i == 4u ? RECOMP_D3D_COMPARE_ALWAYS : RECOMP_D3D_COMPARE_LESS_EQUAL;
            (void)recomp_d3d_frame_adapter_submit(&draw);
        }
        (void)recomp_d3d_frame_adapter_submit(&present);
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
        passed &= expect_u32("deferred commands", snapshot.command_count, count + 6u);
        for (uint32_t i = 0u; i < 5u; ++i) {
            const RecompD3dPresenterDrawCommand *drawn = &snapshot.commands[count + i].data.draw;
            passed &= expect_u32("deferred order", drawn->triangle_count, order[i]);
            passed &= expect_u32("reflections drawn once", drawn->water.enabled, i == 3u);
            passed &= expect_u32("reflections leave depth", drawn->depth.depth_write_enable, i < 2u);
        }
    }

    {
        /* Stage-0 backbuffer textures are sampled from the host's own copy, so
           the draw adapter omits texture_bytes / texture_byte_count. Ordinary
           textures keep their RAM-backed span. */
        static uint8_t tex_ram[0x1000u];
        const RecompMemoryRegion tex_regions[] = {
            {TEST_DEVICE_BASE, sizeof device_memory, device_memory},
            {TEST_CALL_BASE, sizeof call_memory, call_memory},
            {0x00010000u, sizeof tex_ram, tex_ram},
        };
        const uint32_t vertices = TEST_CALL_BASE + 0x800u;
        const uint32_t indices = TEST_CALL_BASE + 0x900u;
        const uint32_t vbuf = TEST_DEVICE_BASE + 0x6100u;
        const uint32_t backbuf = TEST_DEVICE_BASE + 0x6300u;
        const uint32_t stage0_tex = TEST_DEVICE_BASE + 0x6340u;
        const float tri[3][5] = {{0, 0, 0, 0, 0}, {1, 0, 0, 1, 0}, {0, 1, 0, 0, 1}};
        const uint16_t order[3] = {0, 1, 2};
        const uint32_t draw_args[3] = {RECOMP_D3D_PT_TRIANGLELIST, 3u, indices};
        const uint32_t set_tex_args[2] = {0u, stage0_tex};
        RecompFunction set_texture = recomp_d3d_texture_lookup_manual(0x001e43f0u);
        RecompFunction draw_indexed = recomp_d3d_draw_lookup_manual(0x001e78b0u);

        memset(device_memory, 0, sizeof device_memory);
        memset(tex_ram, 0x5au, sizeof tex_ram);
        recomp_runtime_init(tex_regions, 3u, NULL, 0u, NULL, 0u);
        recomp_d3d_texture_adapter_reset();
        recomp_d3d_draw_adapter_reset();
        recomp_d3d_render_state_adapter_reset();
        recomp_d3d_frame_adapter_close_window();
        recomp_d3d_frame_adapter_initialize(&config, TEST_DEVICE);
        *recomp_memory_u32(0x001f2978u) = TEST_DEVICE;
        *recomp_memory_u32(TEST_RENDER_TARGET) = backbuf;
        *recomp_memory_u32(TEST_DEPTH_STENCIL) = 0u;
        *recomp_memory_u32(TEST_DEVICE + 0x21c0u) = backbuf;
        *recomp_memory_u32(TEST_DEVICE + 0x384u) = 0x102u;
        *recomp_memory_u32(0x001f2e20u) = sizeof tri[0];
        *recomp_memory_u32(0x001f2e28u) = vbuf;
        *recomp_memory_u32(vbuf + 4u) = vertices;
        for (unsigned t = 0u; t <= 6u; ++t) {
            float id[16] = {0};
            id[0] = id[5] = id[10] = id[15] = 1.0f;
            memcpy(recomp_memory_u32(TEST_DEVICE + 0x810u + t * 0x40u), id, sizeof id);
        }
        /* Format 0x12 (linear A8R8G8B8, 32 bpp), 4x4 with 64-byte pitch. */
        device_memory[0x16b8u + 0x12u] = 0xa0u;
        *recomp_memory_u32(backbuf + 4u) = 0x00010000u;
        *recomp_memory_u32(backbuf + 0xcu) = 0x00011200u;
        *recomp_memory_u32(backbuf + 0x10u) = 3u | (3u << 12u);
        memcpy(recomp_memory_u32(stage0_tex), recomp_memory_u32(backbuf), 0x14u);
        memcpy(recomp_memory_u32(vertices), tri, sizeof tri);
        memcpy(recomp_memory_u32(indices), order, sizeof order);

        passed &= expect_u32("SetTexture lookup", set_texture != NULL, 1u);
        passed &= expect_u32("DrawIndexed lookup", draw_indexed != NULL, 1u);
        if (set_texture != NULL && draw_indexed != NULL) {
            uint32_t before;
            prepare_stack(call_memory, set_tex_args, 2u);
            set_texture();
            (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
            before = snapshot.command_count;
            prepare_stack(call_memory, draw_args, 3u);
            draw_indexed();
            (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
            passed &= expect_u32("backbuffer draw emitted", snapshot.command_count, before + 1u);
            if (snapshot.command_count == before + 1u) {
                const RecompD3dPresenterDrawCommand *d = &snapshot.commands[before].data.draw;
                passed &= expect_u32("backbuffer has_texture", d->has_texture, 1u);
                passed &= expect_u32("backbuffer flagged", d->texture_is_backbuffer, 1u);
                passed &= expect_u32("backbuffer bytes null", d->texture_bytes == NULL, 1u);
                passed &= expect_u32("backbuffer byte count zero", d->texture_byte_count, 0u);
            }

            /* Moving stage 0 off the backbuffer must restore its byte span. */
            *recomp_memory_u32(stage0_tex + 4u) = 0x00010400u;
            *recomp_memory_u32(TEST_DEVICE + 0xb38u) = 0u;
            prepare_stack(call_memory, set_tex_args, 2u);
            set_texture();
            prepare_stack(call_memory, draw_args, 3u);
            draw_indexed();
            (void)recomp_d3d_presenter_memory_snapshot(&snapshot);
            passed &= expect_u32("ordinary draw emitted", snapshot.command_count, before + 2u);
            if (snapshot.command_count == before + 2u) {
                const RecompD3dPresenterDrawCommand *d = &snapshot.commands[before + 1u].data.draw;
                passed &= expect_u32("ordinary not backbuffer", d->texture_is_backbuffer, 0u);
                passed &= expect_u32("ordinary bytes kept", d->texture_bytes == tex_ram + 0x400u, 1u);
                passed &= expect_u32("ordinary byte count kept", d->texture_byte_count, 208u);
            }
        }
    }

    recomp_d3d_frame_adapter_close_window();
    if (recomp_d3d_presenter_memory_snapshot(&snapshot)) {
        fprintf(stderr, "D3D frame adapter: close left a presenter\n");
        passed = 0;
    }
    return passed;
}

/* Each close case runs in its own process and must exit inside the draw seam. */
int recomp_d3d_draw_presenter_close_test(int indexed)
{
    static uint8_t device_memory[TEST_DEVICE_SIZE];
    static uint8_t call_memory[TEST_CALL_SIZE];
    const RecompMemoryRegion regions[] = {
        {TEST_DEVICE_BASE, sizeof device_memory, device_memory},
        {TEST_CALL_BASE, sizeof call_memory, call_memory},
    };
    const RecompD3dPresenterConfig config = {
        4u, 4u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
        RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8,
    };
    const uint32_t vertices = TEST_CALL_BASE + 0x800u;
    const uint32_t indices = TEST_CALL_BASE + 0x900u;
    const uint32_t buffer = TEST_DEVICE_BASE + 0x6100u;
    const float quad[4][6] = {{0,0,0,1,0,0}, {4,0,0,1,1,0},
        {0,4,0,1,0,1}, {4,4,0,1,1,1}};
    const uint16_t order[] = {0,1,2,3};
    const uint32_t args[] = {RECOMP_D3D_PT_TRIANGLESTRIP, 4u,
        indexed ? indices : vertices, sizeof quad[0]};
    recomp_runtime_init(regions, 2u, NULL, 0u, NULL, 0u);
    recomp_d3d_frame_adapter_initialize(&config, TEST_DEVICE);
    *recomp_memory_u32(0x001f2978u) = TEST_DEVICE;
    /* DOA3 CDevice: render target at +0x40c, back buffer embedded at
       +0x2150. */
    *recomp_memory_u32(TEST_DEVICE + 0x040cu) = TEST_DEVICE + 0x2150u;
    *recomp_memory_u32(TEST_DEVICE + 0x384u) = indexed ? 0x002u : 0x104u;
    *recomp_memory_u32(0x001f2e20u) = sizeof quad[0];
    *recomp_memory_u32(0x001f2e28u) = buffer;
    *recomp_memory_u32(buffer + 4u) = vertices;
    for (unsigned transform = 0u; transform <= 6u; ++transform) {
        float identity[16] = {0};
        identity[0] = identity[5] = identity[10] = identity[15] = 1;
        memcpy(recomp_memory_u32(TEST_DEVICE + 0x810u + transform * 0x40u),
            identity, sizeof identity);
    }
    prepare_stack(call_memory, args, indexed ? 3u : 4u);
    memcpy(recomp_memory_u32(vertices), quad, sizeof quad);
    memcpy(recomp_memory_u32(indices), order, sizeof order);
    recomp_d3d_presenter_memory_set_error(RECOMP_D3D_PRESENTER_CLOSED);
    RecompFunction draw = recomp_d3d_draw_lookup_manual(indexed ? 0x001e78b0u : 0x001e7750u);
    if (draw == NULL) {
        fprintf(stderr, "FAIL draw lookup failed for %s\n", indexed ? "indexed" : "UP");
        return 1;
    }
    draw();
    fprintf(stderr, "FAIL closed presenter returned from %s draw\n", indexed ? "indexed" : "UP");
    return 1;
}

#ifndef RECOMP_DOAXBV_BINDINGS
/* Exercises DOA3's cached material and light block directly, including
   directional, point and spot lights, per-byte invalidation and restoration,
   per-draw transform/view/stage updates, error isolation and reset. */
int recomp_doa3_lighting_cache_test(void)
{
    enum {
        RAM_BASE = 0x001b0000u,
        RAM_SIZE = 0x00020000u,
        DEVICE = 0x001c4000u,
        DEVICE_GLOBAL = 0x001c3390u,
        STREAM_STRIDE = 0x001c05c8u,
        STREAM_BUFFER = 0x001c05d0u,
        STAGE0 = 0x001c0180u,
        LIGHTING = 0x001c04f0u,
        AMBIENT = 0x001c0524u,
        TWO_SIDED = 0x001c0564u,
        DEV_RT = DEVICE + 0x040cu,
        DEV_BB = DEVICE + 0x2150u,
        DEV_SHADER = DEVICE + 0x0474u,
        DEV_LIGHTS = DEVICE + 0x0488u,
        DEV_XF = DEVICE + 0x0880u,
        DEV_VP = DEVICE + 0x0b00u,
        DEV_MAT = DEVICE + 0x0b18u,
        VBUF = DEVICE + 0x3000u,
        VERTS = DEVICE + 0x3100u,
        INDS = DEVICE + 0x3400u,
        L_DIR = DEVICE + 0x4000u,
        L_PT = DEVICE + 0x4100u,
        L_SPOT = DEVICE + 0x4200u,
        STACK_BASE = 0x28000000u,
        STACK_SIZE = 0x00001000u,
        STACK_ESP = STACK_BASE + 0x100u,
    };
    static uint8_t ram[RAM_SIZE];
    static uint8_t stack_mem[STACK_SIZE];
    const RecompMemoryRegion regions[] = {
        {RAM_BASE, sizeof ram, ram},
        {STACK_BASE, sizeof stack_mem, stack_mem},
    };
    const RecompD3dPresenterConfig config = {
        64u, 64u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
        RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8,
    };
    const float verts[3][6] = {
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
    };
    const uint16_t inds[3] = {0u, 1u, 2u};
    const uint32_t draw_args[3] = {RECOMP_D3D_PT_TRIANGLELIST, 3u, INDS};
    const float material[17] = {
        0.8f, 0.6f, 0.4f, 0.9f, /* diffuse */
        0.2f, 0.3f, 0.4f, 1.0f, /* ambient */
        0.5f, 0.6f, 0.7f, 1.0f, /* specular */
        0.1f, 0.15f, 0.2f, 1.0f, /* emissive */
        16.0f, /* power */
    };
    float dir_light[36] = {0};
    float pt_light[36] = {0};
    float spot_light[36] = {0};
    uint32_t word;
    RecompD3dPresenterMemorySnapshot snapshot;
    RecompFunction draw_fn;
    RecompD3dDirectionalLighting base;
    int passed = 1;

    memset(ram, 0, sizeof ram);
    memset(stack_mem, 0, sizeof stack_mem);
    recomp_runtime_init(regions, 2u, NULL, 0u, NULL, 0u);
    recomp_d3d_draw_adapter_reset();
    recomp_d3d_texture_adapter_reset();
    recomp_d3d_render_state_adapter_reset();
    recomp_d3d_frame_adapter_close_window();
    recomp_d3d_frame_adapter_initialize(&config, DEVICE);

    *recomp_memory_u32(DEVICE_GLOBAL) = DEVICE;
    *recomp_memory_u32(DEV_RT) = DEV_BB;
    *recomp_memory_u32(DEV_SHADER) = 0x012u; /* XYZ | NORMAL */
    *recomp_memory_u32(STREAM_STRIDE) = sizeof verts[0];
    *recomp_memory_u32(STREAM_BUFFER) = VBUF;
    *recomp_memory_u32(VBUF + 4u) = VERTS;
    memcpy(recomp_memory_u32(VERTS), verts, sizeof verts);
    memcpy(recomp_memory_u32(INDS), inds, sizeof inds);

    for (unsigned t = 0u; t <= 6u; ++t) {
        float id[16] = {0};
        id[0] = id[5] = id[10] = id[15] = 1.0f;
        if (t == 6u) {
            id[0] = 2.0f;
            id[10] = 4.0f;
            id[12] = 5.0f;
        }
        memcpy(recomp_memory_u32(DEV_XF + t * 0x40u), id, sizeof id);
    }
    *recomp_memory_u32(DEV_VP + 8u) = 64u;
    *recomp_memory_u32(DEV_VP + 12u) = 64u;
    {
        float max_z = 1.0f;
        memcpy(recomp_memory_u32(DEV_VP + 0x14u), &max_z, sizeof max_z);
    }
    /* Stage 0 MODULATE(TEXTURE, DIFFUSE) for color & alpha, stage 1 DISABLE. */
    *recomp_memory_u32(STAGE0 + 0u) = 4u;
    *recomp_memory_u32(STAGE0 + 8u) = 2u;
    *recomp_memory_u32(STAGE0 + 12u) = 0u;
    *recomp_memory_u32(STAGE0 + 16u) = 4u;
    *recomp_memory_u32(STAGE0 + 24u) = 2u;
    *recomp_memory_u32(STAGE0 + 28u) = 0u;
    *recomp_memory_u32(STAGE0 + 128u) = 1u;

    *recomp_memory_u32(LIGHTING + 0u) = 1u; /* LIGHTING */
    *recomp_memory_u32(LIGHTING + 4u) = 1u; /* SPECULARENABLE */
    *recomp_memory_u32(LIGHTING + 8u) = 0u; /* LOCALVIEWER */
    *recomp_memory_u32(AMBIENT) = 0x004080c0u;
    *recomp_memory_u32(TWO_SIDED) = 0u;
    memcpy(recomp_memory_u32(DEV_MAT), material, sizeof material);

    /* Directional (3) -> Point (1) -> Spot (2). */
    word = 3u; memcpy(&dir_light[0], &word, 4u);
    dir_light[1] = 1.0f; dir_light[2] = 0.5f; dir_light[3] = 0.25f;
    dir_light[5] = 0.9f; dir_light[6] = 0.8f; dir_light[7] = 0.7f;
    dir_light[9] = 0.1f; dir_light[10] = 0.2f; dir_light[11] = 0.3f;
    dir_light[16] = 0.0f; dir_light[17] = -3.0f; dir_light[18] = -4.0f;
    word = L_PT; memcpy(&dir_light[0x23], &word, 4u);

    word = 1u; memcpy(&pt_light[0], &word, 4u);
    pt_light[1] = 0.4f; pt_light[2] = 0.6f; pt_light[3] = 0.8f;
    pt_light[5] = 0.3f; pt_light[6] = 0.2f; pt_light[7] = 0.1f;
    pt_light[9] = 0.05f; pt_light[10] = 0.1f; pt_light[11] = 0.15f;
    pt_light[13] = 2.0f; pt_light[14] = 3.0f; pt_light[15] = 4.0f;
    pt_light[19] = 25.0f;
    pt_light[21] = 1.0f; pt_light[22] = 0.1f; pt_light[23] = 0.01f;
    word = L_SPOT; memcpy(&pt_light[0x23], &word, 4u);

    word = 2u; memcpy(&spot_light[0], &word, 4u);
    spot_light[1] = 0.9f; spot_light[2] = 0.3f; spot_light[3] = 0.1f;
    spot_light[5] = 0.6f; spot_light[6] = 0.5f; spot_light[7] = 0.4f;
    spot_light[9] = 0.02f; spot_light[10] = 0.04f; spot_light[11] = 0.06f;
    spot_light[13] = -1.0f; spot_light[14] = 5.0f; spot_light[15] = 2.0f;
    spot_light[16] = 0.0f; spot_light[17] = -1.0f; spot_light[18] = 0.0f;
    spot_light[19] = 40.0f;
    spot_light[20] = 1.5f; /* falloff */
    spot_light[21] = 1.0f; spot_light[22] = 0.2f; spot_light[23] = 0.02f;
    spot_light[24] = 0.5f; /* theta */
    spot_light[25] = 1.1f; /* phi */
    word = 0u; memcpy(&spot_light[0x23], &word, 4u);

    memcpy(recomp_memory_u32(L_DIR), dir_light, sizeof dir_light);
    memcpy(recomp_memory_u32(L_PT), pt_light, sizeof pt_light);
    memcpy(recomp_memory_u32(L_SPOT), spot_light, sizeof spot_light);
    *recomp_memory_u32(DEV_LIGHTS) = L_DIR;

    draw_fn = recomp_d3d_draw_lookup_manual(0x001b3940u);
    if (draw_fn == NULL) return 0;

    /* Helper macro to submit one draw and read its directional block without
       resetting the draw cache (the memory presenter holds 16 commands). */
    #define DOA3_LIGHT_DRAW(out_ptr) do { \
        recomp_d3d_frame_adapter_close_window(); \
        recomp_d3d_frame_adapter_initialize(&config, DEVICE); \
        prepare_stack(stack_mem, draw_args, 3u); \
        draw_fn(); \
        (void)recomp_d3d_presenter_memory_snapshot(&snapshot); \
        passed &= expect_u32("doa3 lit draw emitted", snapshot.command_count, 1u); \
        *(out_ptr) = snapshot.commands[0].data.draw.directional; \
    } while (0)

    DOA3_LIGHT_DRAW(&base);
    passed &= expect_u32("doa3 lit enabled", base.enabled, 1u);
    passed &= expect_u32("doa3 lit count", base.count, 3u);
    passed &= expect_u32("doa3 dir type", base.positions[0][3] == 0.0f, 1u);
    passed &= expect_u32("doa3 pt type", base.positions[1][3] == 1.0f, 1u);
    passed &= expect_u32("doa3 spot type", base.positions[2][3] == 2.0f, 1u);
    passed &= expect_u32("doa3 spot falloff", base.ambient[2][3] == 1.5f, 1u);
    passed &= expect_u32("doa3 spot theta", fabsf(base.directions[2][3] - cosf(0.25f)) < 1e-6f, 1u);
    passed &= expect_u32("doa3 spot phi", fabsf(base.colors[2][3] - cosf(0.55f)) < 1e-6f, 1u);
    passed &= expect_u32("doa3 normal xf", base.normal_transforms[0][0] == 0.5f && base.normal_transforms[0][10] == 0.25f, 1u);
    passed &= expect_u32("doa3 world xf", base.world_transforms[0][12] == 5.0f, 1u);
    passed &= expect_u32("doa3 view power", base.view[2] == -1.0f && base.view[3] == 16.0f, 1u);

    /* Mutating every source dword must update the next draw; restoring it
       must match the original output bit-for-bit. */
    {
        const uint32_t sources[] = {
            DEV_MAT + 0x00u, /* diffuse.r */
            DEV_MAT + 0x0cu, /* diffuse.a */
            DEV_MAT + 0x10u, /* ambient.r */
            DEV_MAT + 0x20u, /* specular.r */
            DEV_MAT + 0x30u, /* emissive.r */
            DEV_MAT + 0x40u, /* power */
            AMBIENT,         /* scene ambient */
            L_DIR + 4u,      /* dir diffuse.r */
            L_DIR + 20u,     /* dir specular.r */
            L_DIR + 36u,     /* dir ambient.r */
            L_DIR + 64u,     /* dir direction.x */
            L_PT + 52u,      /* pt position.x */
            L_PT + 76u,      /* pt range */
            L_PT + 88u,      /* pt atten1 */
            L_SPOT + 4u,     /* spot diffuse.r */
            L_SPOT + 20u,    /* spot specular.r */
            L_SPOT + 36u,    /* spot ambient.r */
            L_SPOT + 52u,    /* spot position.x */
            L_SPOT + 64u,    /* spot direction.x */
            L_SPOT + 76u,    /* spot range */
            L_SPOT + 80u,    /* spot falloff */
            L_SPOT + 84u,    /* spot atten0 */
            L_SPOT + 96u,    /* spot theta */
            L_SPOT + 100u,   /* spot phi */
        };
        for (size_t i = 0u; i < sizeof sources / sizeof sources[0]; ++i) {
            const uint32_t saved = *recomp_memory_u32(sources[i]);
            float alt = 0.25f;
            uint32_t alt_bits;
            RecompD3dDirectionalLighting cur;
            if (sources[i] == AMBIENT) {
                alt_bits = 0x00102030u;
            } else if (sources[i] == DEV_MAT + 0x40u) {
                alt = 32.0f;
                memcpy(&alt_bits, &alt, 4u);
            } else if (sources[i] == L_SPOT + 96u) {
                alt = 0.2f;
                memcpy(&alt_bits, &alt, 4u);
            } else if (sources[i] == L_SPOT + 100u) {
                alt = 0.8f;
                memcpy(&alt_bits, &alt, 4u);
            } else {
                memcpy(&alt_bits, &alt, 4u);
            }
            *recomp_memory_u32(sources[i]) = alt_bits;
            DOA3_LIGHT_DRAW(&cur);
            passed &= expect_u32("source mutation changed output", memcmp(&cur, &base, sizeof base) != 0, 1u);
            *recomp_memory_u32(sources[i]) = saved;
            DOA3_LIGHT_DRAW(&cur);
            passed &= expect_u32("source restore matches bit-for-bit", memcmp(&cur, &base, sizeof base) == 0, 1u);
        }
    }

    /* Specular toggle must update view without losing packed lights. */
    {
        RecompD3dDirectionalLighting cur;
        *recomp_memory_u32(LIGHTING + 4u) = 0u;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("specular off zeroes view", cur.view[2] == 0.0f && cur.view[3] == 0.0f, 1u);
        passed &= expect_u32("specular off keeps count", cur.count, 3u);
        *recomp_memory_u32(LIGHTING + 4u) = 1u;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("specular restore matches bit-for-bit", memcmp(&cur, &base, sizeof base) == 0, 1u);
    }

    /* Unlinking and relinking a light node via head or next pointer. */
    {
        RecompD3dDirectionalLighting cur;
        *recomp_memory_u32(L_PT + 0x8cu) = 0u;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("unlink spot count", cur.count, 2u);
        *recomp_memory_u32(L_PT + 0x8cu) = L_SPOT;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("relink spot matches bit-for-bit", memcmp(&cur, &base, sizeof base) == 0, 1u);

        *recomp_memory_u32(DEV_LIGHTS) = 0u;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("head null count", cur.count, 0u);
        *recomp_memory_u32(DEV_LIGHTS) = L_DIR;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("head restore matches bit-for-bit", memcmp(&cur, &base, sizeof base) == 0, 1u);
    }

    /* Per-draw world matrix change while lights and material stay cached. */
    {
        RecompD3dDirectionalLighting cur;
        float moved[16] = {0};
        moved[0] = moved[5] = moved[10] = moved[15] = 1.0f;
        moved[12] = 9.0f;
        memcpy(recomp_memory_u32(DEV_XF + 6u * 0x40u), moved, sizeof moved);
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("world update applied", cur.world_transforms[0][12] == 9.0f, 1u);
        passed &= expect_u32("normal update applied", cur.normal_transforms[0][0] == 1.0f, 1u);
        passed &= expect_u32("lights kept on world update", cur.count, 3u);
    }

    /* Failure (NaN material) leaves draw unlit and must not poison cache. */
    {
        RecompD3dDirectionalLighting cur;
        const uint32_t saved = *recomp_memory_u32(DEV_MAT);
        *recomp_memory_u32(DEV_MAT) = 0x7fc00000u;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("nan material disables lighting", cur.enabled, 0u);
        *recomp_memory_u32(DEV_MAT) = saved;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("recover after nan material", cur.enabled == 1u && cur.count == 3u, 1u);
    }

    /* Device reset must clear cache cleanly. */
    recomp_d3d_draw_adapter_reset();
    {
        RecompD3dDirectionalLighting cur;
        DOA3_LIGHT_DRAW(&cur);
        passed &= expect_u32("draw after reset enabled", cur.enabled == 1u && cur.count == 3u, 1u);
    }

    #undef DOA3_LIGHT_DRAW
    recomp_d3d_frame_adapter_close_window();
    return passed;
}
#endif
