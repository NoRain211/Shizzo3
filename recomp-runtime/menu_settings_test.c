/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "menu_settings.h"
#include "doa3_build.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    static uint8_t ram[0x4000000u];
    if (address >= sizeof ram || width > sizeof ram - address) abort();
    return ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }

static uint32_t heap = XBOX_HEAP_BASE, slots;
uint32_t xbox_HeapAlloc(uint32_t size, uint32_t alignment)
{
    heap = (heap + alignment - 1u) & ~(alignment - 1u);
    const uint32_t address = heap;
    heap += size;
    if (size == 128u && alignment == 8u) slots = address; /* the labels' */
    return address;
}
void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)address; (void)saved_esp; (void)member; (void)line;
}
void recomp_fpu_context_save(RecompFpuContext *context) { (void)context; }
void recomp_fpu_context_restore(const RecompFpuContext *context) { (void)context; }

enum {
    LIST = DOA3(0x0030a410u, 0x002fffd0u, 0x003009d0u),
    PAUSE = DOA3(0x004b8398u, 0x005c93b8u, 0x005c9e08u), PAUSE_ROW = PAUSE + 2u, PAUSE_LIST = PAUSE + 12u,
    PAUSE_COUNT = PAUSE + 16u,
    PRESSED = DOA3(0x005e5ee0u, 0x0073c8d8u, 0x006f7938u),
    OPTIONS = DOA3(0x0085d090u, 0x009b3a10u, 0x0096ea70u), OPTIONS_ROW = OPTIONS + 2u,
    OPTIONS_PRESSED = DOA3(0x0085ced8u, 0x009b37d4u, 0x0096e834u),
    COUNTS = DOA3(0x00367ec0u, 0x0029e36cu, 0x0029ed74u), DISC_ROWS = DOA3(8u, 8u, 7u),
#ifdef RECOMP_DOA3_JP_BINDINGS
    GLOWS = DOA3_4134(0x0029e2ecu, 0x0029ecfcu) + 4u * DISC_ROWS,
#endif
    HELP_TEXT = DOA3(0x00491ae0u, 0x005a882cu, 0x005a926cu),
    SPARRING_ROW = DOA3(0x00b1f7e0u, 0x00c58e1cu, 0x00c13e8cu),
    SPARRING_POPUP = DOA3(0x00b1f7f2u, 0x00c58e2eu, 0x00c13e9eu),
    SPARRING_OPEN = DOA3(0x00b1f7feu, 0x00c58e3au, 0x00c13eaau),
    BUTTON_A = 0x100u,
    RECORDS = DOA3(0x002fd668u, 0x003049b8u, 0x003053b8u), SLOTS = DOA3(0x0048f288u, 0x005a75a0u, 0x005a7fe0u),
    TEXTURE = 0x01000000u, TEXELS = 0x01010000u,
};

static uint8_t *b(uint32_t address) { return recomp_memory(address, 1u); }
static uint32_t *w(uint32_t address) { return recomp_memory_u32(address); }

static int failures;
static void expect(const char *what, int ok)
{
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

static int opened;                     /* 1 from Options, 2 from a fight */
static void open_page(bool options) { opened = options ? 1 : 2; }

static unsigned originals;
static uint8_t seen_row;
static void original(void) { ++originals; seen_row = *b(PAUSE_ROW); recomp_runtime.registers.esp += 4u; }
static void begin_original(void)
{
    original();
    *w(PAUSE_LIST) = LIST;
    *b(PAUSE_COUNT) = 4u;
}
/* The menu draws from its frame, whatever row that frame was shown. */
static uint8_t drawn_row;
static void drawn(void) { original(); drawn_row = seen_row; }
static void prompt_original(void) { recomp_runtime.registers.esp -= 4u; recomp_menu_settings_pause_draw(drawn); original(); }
static uint32_t sparring_next;
static void sparring_original(void) { original(); *w(SPARRING_ROW) = sparring_next; }

static void run(void (*wrapper)(RecompFunction), RecompFunction body)
{
    recomp_runtime.registers.esp = 0x00100f00u;
    originals = 0u;
    opened = 0;
    wrapper(body);
    expect("stack", recomp_runtime.registers.esp == 0x00100f04u);
}

/* The words the labels are cut from: their sizes on the disc, all in one blank A8 picture. */
static void add_words(void)
{
    static const uint16_t words[][3] = {
#ifndef RECOMP_DOA3_JP_BINDINGS
        {0x180u, 92u, 12u}, {0x183u, 128u, 12u}, {0x185u, 43u, 13u}, {0x2eau, 78u, 12u}, {0x2e5u, 109u, 12u},
#else
        {0x5cau, 81u, 18u}, {0x5e8u, 133u, 18u}, {0x5c9u, 213u, 18u}, {0x5c6u, 140u, 18u}, {0x3b0u, 255u, 18u},
        {0x3b2u, 255u, 18u},
#endif
    };
    for (size_t i = 0u; i < sizeof words / sizeof words[0]; ++i) {
        const uint32_t record = RECORDS + 12u * words[i][0];
        *w(record + 4u) = words[i][1] | (uint32_t)words[i][2] << 16;
        *w(record + 8u) = 1u;
    }
    *w(SLOTS + 8u) = TEXTURE;
    *w(TEXTURE + 4u) = TEXELS;
    *w(TEXTURE + 12u) = 8u << 24 | 8u << 20 | 0x19u << 8;
}

#ifdef RECOMP_DOA3_JP_BINDINGS
static uint32_t glow_palette(void) { return *w(slots + 8u * 8u + 4u); }
#endif

static void step(uint32_t next)
{
    sparring_next = next;
    run(recomp_menu_settings_sparring_frame, sparring_original);
}

int main(void)
{
    static const uint8_t retail[5] = {0u, 1u, 2u, 3u, 0xffu}, ours[6] = {0u, 1u, 2u, 0x0eu, 3u, 0xffu};
    memcpy(recomp_memory(LIST, 5u), retail, 5u);

    /* Online and in replays every menu is the disc's. */
    recomp_menu_settings_install(false, open_page);
    expect("retail options", *b(COUNTS) == DISC_ROWS);
    run(recomp_menu_settings_pause_begin, begin_original);
    expect("retail pause", *w(PAUSE_LIST) == LIST && *b(PAUSE_COUNT) == 4u);
    *b(OPTIONS_ROW) = DISC_ROWS - 1u;
    *w(OPTIONS_PRESSED) = BUTTON_A;
    run(recomp_menu_settings_options_update, original);
    expect("retail exit", originals == 1u && opened == 0);
    *b(SPARRING_OPEN) = 1u;
    *w(SPARRING_ROW) = 8u;
    step(0u);
    expect("retail sparring", *w(SPARRING_ROW) == 0u);
    expect("retail page", !recomp_menu_page_begin(false));

    /* Nor is there a row whose label could not be made. */
    recomp_menu_settings_install(true, open_page);
    run(recomp_menu_settings_options_list, original);
    expect("no art, retail options", *b(COUNTS) == DISC_ROWS);
    run(recomp_menu_settings_options_update, original);
    expect("no art, retail exit", originals == 1u && opened == 0);
    run(recomp_menu_settings_sparring_draw, original);
    *w(SPARRING_ROW) = 8u;
    step(0u);
    expect("no art, retail sparring", *w(SPARRING_ROW) == 0u);

    /* The art may load after the first frame, and to another place the next time. */
    add_words();
    run(recomp_menu_settings_options_list, original);
    expect("late art, a row", *b(COUNTS) == DISC_ROWS + 1u);
#ifdef RECOMP_DOA3_JP_BINDINGS
    for (uint32_t row = 0u; row < DISC_ROWS; ++row) *w(GLOWS + 4u * row) = 1u; /* a sprite of slot 0 */
    *w(SLOTS + 4u) = 0x1234u;
    run(recomp_menu_settings_options_list, original);
    expect("the glow's palette follows", glow_palette() == 0x1234u);
#endif

    recomp_menu_settings_install(true, open_page);
    run(recomp_menu_settings_options_list, original);
    run(recomp_menu_settings_sparring_draw, original);
    expect("options count", *b(COUNTS) == DISC_ROWS + 1u);
    run(recomp_menu_settings_options_update, original);
    expect("options opens", originals == 0u && opened == 1);
    *b(OPTIONS_ROW) = DISC_ROWS;
    run(recomp_menu_settings_options_update, original);
    expect("exit is the game's", originals == 1u && opened == 0);
    *b(OPTIONS_ROW) = DISC_ROWS - 1u;
    *b(OPTIONS) = 1u;
    run(recomp_menu_settings_options_update, original);
    expect("only the top list", originals == 1u && opened == 0);

    run(recomp_menu_settings_pause_begin, begin_original);
    expect("pause list", memcmp(recomp_memory(*w(PAUSE_LIST), 6u), ours, 6u) == 0 && *b(PAUSE_COUNT) == 5u);
    expect("disc's list kept", memcmp(recomp_memory(LIST, 5u), retail, 5u) == 0);
    *w(PRESSED) = BUTTON_A;
    for (uint8_t row = 0u; row < 5u; ++row) {
        *b(PAUSE_ROW) = row;
        run(recomp_menu_settings_pause_frame, original);
        expect("pause opens on its row", originals == 1u && seen_row == row && opened == (row == 3u ? 2 : 0));
    }
    *b(PAUSE) = 1u; /* QUIT's yes or no */
    run(recomp_menu_settings_pause_frame, prompt_original);
    expect("quit's prompt drawn", drawn_row == 4u);
    expect("quit's prompt", seen_row == DOA3(3u, 4u, 4u) && *b(PAUSE_ROW) == 4u && opened == 0);
    *b(PAUSE) = 0u;

    /* The tenth row: down from QUIT, down again to CONTINUE, up back onto it, up to QUIT. */
    *w(PRESSED) = 0u;
    *w(SPARRING_ROW) = 8u;
    step(0u);
    expect("down onto it", *w(SPARRING_ROW) == 8u);
    *w(PRESSED) = BUTTON_A;
    step(8u);
    expect("sparring opens", opened == 2 && originals == 0u);
    *w(PRESSED) = 0u;
    step(0u);
    expect("down off it", *w(SPARRING_ROW) == 0u);
    step(8u);
    step(7u);
    expect("up to quit", *w(SPARRING_ROW) == 8u);
    *w(PRESSED) = BUTTON_A;
    step(8u);
    expect("quit is the game's", opened == 0 && originals == 1u);
    *w(PRESSED) = 0u;
    step(7u);
    expect("up from quit", *w(SPARRING_ROW) == 7u);
    *b(SPARRING_POPUP) = 1u;
    *w(SPARRING_ROW) = 8u;
    step(0u);
    expect("a popup's own rows", *w(SPARRING_ROW) == 0u);

    if (failures == 0) printf("menu settings test: PASS\n");
    return failures != 0;
}
