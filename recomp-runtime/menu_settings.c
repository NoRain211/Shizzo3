/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "menu_settings.h"
#include "d3d_texture_model.h"
#include "doa3_build.h"
#include "kernel_abi.h"
#include "xbox_memory_layout.h"

#include <stdio.h>
#include <string.h>

/* The game half of the native settings pages: the rows that open them and the
   primitives that draw them. docs/doa3-settings-menus.md gives the evidence
   for each address. */

enum {
    PLAY_SOUND = DOA3(0x0009fd00u, 0x000a5610u, 0x000a5760u),
    SOUND_CONFIRM = 0x24u,

    /* 2D primitives. Positions are 12-bit x and y with the layer above them;
       a lower layer is in front. */
    DRAW_RECT = DOA3(0x0006d4b0u, 0x0006e330u, 0x0006e0d0u),    /* edges, colours, layer, texture */
    DRAW_OUTLINE = DOA3(0x0006d6b0u, 0x0006e5a0u, 0x0006e340u), /* one packed box */
    DRAW_BOX = DOA3(0x0006d560u, 0x0006e3d0u, 0x0006e170u),
    DRAW_SPRITE = DOA3(0x0006d140u, 0x0006df00u, 0x0006dca0u),  /* sprite id and packed position */
    DRAW_RESET = DOA3(0x000694e0u, 0x0006e2a0u, 0x0006e040u),
    DRAW_STATE = DOA3(0x0049a8e4u, 0x005b12c4u, 0x005b1d04u), DRAW_STATE_BYTES = 0x38u,
    DRAW_BRIGHTNESS = DOA3(0x0049a900u, 0x005b12e0u, 0x005b1d20u),
    DRAW_OFFSET = DOA3(0x0049a908u, 0x005b12e8u, 0x005b1d28u),  /* u16 x, y */
    COMMANDS = DOA3(0x0049a98cu, 0x00c659b4u, 0x00c20a24u), /* the frame's list: start, end */
    SPRITES_QUEUED = DOA3(0x0049a8d0u, 0x005b12b0u, 0x005b1cf0u),
    RECTS_QUEUED = DOA3(0x0049a928u, 0x005b1308u, 0x005b1d48u),
    SPRITE_RECORDS = DOA3(0x002fd668u, 0x003049b8u, 0x003053b8u), /* 12 bytes per id: l, t, r, b (u16); slot */
    SPRITE_SLOTS = DOA3(0x0048f288u, 0x005a75a0u, 0x005a7fe0u),   /* 8 bytes per slot: texture, palette */
    SCREEN_WIDTH = DOA3(0x0047e778u, 0x00596a88u, 0x005974c8u), SCREEN_HEIGHT = DOA3(0x0048a3a0u, 0x005a26d0u, 0x005a3110u),
    INFORMATION_BAR = DOA3(0x000cace0u, 0x000d2ab0u, 0x000d2a90u),
    HELP_TEXT = DOA3(0x00491ae0u, 0x005a882cu, 0x005a926cu),
    HELP_SHOWN = DOA3(0x00491af0u, 0x00c59444u, 0x00c144bcu),     /* 0 none of it, 0xffff all */

    /* Options. */
    OPTIONS_PAGE = DOA3(0x0085d090u, 0x009b3a10u, 0x0096ea70u), OPTIONS_ROW = OPTIONS_PAGE + 2u,
    OPTIONS_COUNTS = DOA3(0x00367ec0u, 0x0029e36cu, 0x0029ed74u),  /* u8: rows per page */
    OPTIONS_PRESSED = DOA3(0x0085ced8u, 0x009b37d4u, 0x0096e834u), /* every pad's buttons */
    OPTIONS_BACKDROP = DOA3(0x000bf650u, 0x000c48a0u, 0x000c49a0u),
    OPTIONS_PLATE = DOA3(0x000bc6b0u, 0x000c6fa0u, 0x000c7020u),
    OPTIONS_LIST_ROW = DOA3(0x000bed60u, 0x000c9d80u, 0x000c9e00u),
    OPTIONS_FADE = DOA3(0x00367f6cu, 0x0029e3e4u, 0x0029edecu),    /* float: 0 to 1 as the page comes and goes */
    HELP_TEXTS = DOA3(0x0048f280u, 0x005a7598u, 0x005a7fd8u), /* the help lines' pointers, by number */
    OPTIONS_EXIT_HELP = 0x6cu / 4u + 7u,
    OPTIONS_ROWS = DOA3(8u, 8u, 7u), OPTIONS_EXIT = OPTIONS_ROWS - 1u, /* the disc's rows; Exit is last */

    /* The fight's pause menu. */
    PAUSE_STATE = DOA3(0x004b8398u, 0x005c93b8u, 0x005c9e08u),    /* 0 its list, 1 a yes or no */
    PAUSE_ROW = PAUSE_STATE + 2u,
    PAUSE_FRAME = PAUSE_STATE + 8u,
    PAUSE_LIST = PAUSE_STATE + 12u,                      /* the list of ids, 0xff ends it */
    PAUSE_COUNT = PAUSE_STATE + 16u,
    PAUSE_PAD = DOA3(0x0047e714u, 0x00596a24u, 0x00597464u),
    PAUSE_ROWS = 4u, PAUSE_QUIT = PAUSE_ROWS - 1u,       /* the disc's rows; QUIT is last */
    PAUSE_COLOURS = DOA3(0x00305998u, 0x003047f4u, 0x003051f4u),  /* per pad: the bar, then its outline */
    PAUSE_OUTLINE = DOA3(0x0030593cu, 0x0030479cu, 0x0030519cu),
    PAUSE_BAR = DOA3(0x00305950u, 0x003047b0u, 0x003051b0u),
    PAUSE_HELP = DOA3(0x0030595cu, 0x003047bcu, 0x003051bcu),     /* u16 help number per row */
    QUICK_ID = 0x0eu,                                    /* an id the menu's switch ignores */
    PAD_PRESSED = DOA3(0x005e5ee0u, 0x0073c8d8u, 0x006f7938u), PAD_STRIDE = 0x2cu,
    BUTTON_A = 0x100u, BUTTON_START = 0x10u,

    /* Sparring's menu. */
    SPARRING_PAD = DOA3(0x00b1f7dau, 0x00c58e17u, 0x00c13e87u),
    SPARRING_ROW = DOA3(0x00b1f7e0u, 0x00c58e1cu, 0x00c13e8cu),
    SPARRING_POPUP = DOA3(0x00b1f7f2u, 0x00c58e2eu, 0x00c13e9eu),
    SPARRING_OPEN = DOA3(0x00b1f7feu, 0x00c58e3au, 0x00c13eaau),
    SPARRING_COMMANDS = DOA3(0x00b1f7ffu, 0x00c58e3bu, 0x00c13eabu), /* the command list drawn in its place */
    SPARRING_PLATE = DOA3(0x0015e200u, 0x00186310u, 0x00186c70u),
    SPARRING_LABEL = DOA3(0x0015e480u, 0x00186580u, 0x00186ee0u),
    SPARRING_LABEL_X = DOA3(0x003bbc40u, 0x0021c348u, 0x0021cc88u),
    SPARRING_QUIT = 8u, SPARRING_NONE = 9u,
    SPARRING_MARGIN = DOA3(5, 0, 0),                     /* clear columns right of each of its words */

    LANGUAGES = 8u,        /* the 4134 builds step a word's slot by the language */
    PAUSE_LABELS_CUT = DOA3(1, 0, 0),
    LETTERS_WIDTH = 256, LETTERS_HEIGHT = 64,
    LETTERS_BYTES = LETTERS_WIDTH * (LETTERS_HEIGHT + 32), /* the glow's 32 rows follow them */
    QUICK_TOP = 0, QUICK_HEIGHT = DOA3(24, 18, 18), PC_TOP = 24, PC_HEIGHT = DOA3(12, 18, 18),
#ifdef RECOMP_DOA3_JP_BINDINGS
    OPTIONS_WORDS = DOA3_4134(0x0029e2ecu, 0x0029ecfcu),  /* a sprite id per row */
    OPTIONS_GLOWS = OPTIONS_WORDS + 4u * OPTIONS_ROWS,
    PC_WIDTH = 255, GLOW_WIDTH = 256, GLOW_HEIGHT = 32,   /* its words and their glows, all to the right */
    LANGUAGE = DOA3_4134(0x0059ffaeu, 0x005a09eeu),       /* u8 */
    PAUSE_LABELS = DOA3_4134(0x00304390u, 0x00304d90u),   /* per language: its table of label texts */
    PAUSE_QUIT_LABEL = 0x3cu,
    TEXT_DRAW = DOA3_4134(0x00059970u, 0x00059890u),      /* esi: a text descriptor */
    LABEL_FONT_SCALE = DOA3_4134(0x0030467cu, 0x0030507cu), /* float: that of font 2, which centres a label */
#endif
};

static bool ready;
static void (*open_page)(bool options);
static uint32_t scratch;        /* 0x80 bytes for a primitive's arguments */
static uint32_t pause_list;     /* the pause menu's ids with ours */
static uint32_t letters, letters_slot; /* the labels' texels; their slot's index in the game's table */
static uint32_t options_help, quick_help, quick_label;
static uint32_t help_override;  /* the next help line's text, 0 for the game's */
static int quick_width, pc_width;
static bool sparring_on_quick, pause_on_quit;

static uint32_t u32(uint32_t address) { return *recomp_memory_u32(address); }
static uint16_t u16(uint32_t address) { uint16_t v; memcpy(&v, recomp_memory(address, 2u), 2u); return v; }
static uint8_t u8(uint32_t address) { return *recomp_memory(address, 1u); }
static void set_u32(uint32_t address, uint32_t v) { *recomp_memory_u32(address) = v; }
static void set_u16(uint32_t address, uint16_t v) { memcpy(recomp_memory(address, 2u), &v, 2u); }
static void set_u8(uint32_t address, uint8_t v) { *recomp_memory(address, 1u) = v; }
static void set_f32(uint32_t address, float v) { memcpy(recomp_memory(address, 4u), &v, 4u); }
static uint32_t bits(float v) { uint32_t b; memcpy(&b, &v, 4u); return b; }

/* The registers the 4134 compiler passes arguments in; USA reads bl and al in Sparring's. */
typedef struct Passed { uint32_t eax, ebx, ecx, edx, esi; } Passed;

/* A game function called with the caller's registers and x87 kept. */
static void call(uint32_t address, const uint32_t *arguments, unsigned count, Passed in)
{
    RecompFpuContext fpu;
    const RecompRegisters registers = recomp_runtime.registers;
    recomp_fpu_context_save(&fpu);
    recomp_runtime.registers.eax = in.eax;
    recomp_runtime.registers.ebx = in.ebx;
    recomp_runtime.registers.ecx = in.ecx;
    recomp_runtime.registers.edx = in.edx;
    recomp_runtime.registers.esi = in.esi;
    kernel_call_guest(address, arguments, count);
    recomp_fpu_context_restore(&fpu);
    recomp_runtime.registers = registers;
}

void recomp_menu_page_sound(uint32_t sound)
{
    const uint32_t arguments[2] = {sound, 0u};
    call(PLAY_SOUND, arguments, DOA3(2u, 0u, 0u), (Passed){.eax = sound});
}

/* The corners' colours run left to right. */
static void rect(float x, float y, float width, float height, uint32_t left, uint32_t right, uint8_t layer)
{
    const float edges[8] = {x, y, width, 0.0f, x, y + height, width, 0.0f};
    for (uint32_t i = 0u; i < 8u; ++i) set_f32(scratch + 4u * i, edges[i]);
    for (uint32_t i = 0u; i < 4u; ++i) set_u32(scratch + 32u + 4u * i, i % 2u == 0u ? left : right);
    set_u8(scratch + 48u, layer);
#ifndef RECOMP_DOA3_JP_BINDINGS
    const uint32_t arguments[4] = {scratch, scratch + 32u, scratch + 48u, 0u};
    call(DRAW_RECT, arguments, 4u, (Passed){0});
#else
    const uint32_t arguments[3] = {scratch, scratch + 48u, 0u};
    call(DRAW_RECT, arguments, 3u, (Passed){.eax = scratch + 32u});
#endif
}

/* ---- The labels --------------------------------------------------------- */

/* The menus' words are pictures, so the runner's labels are cut from their
   letters, the first time their menu draws. The art stays on the disc. */

typedef struct Art { uint32_t pixels, mask_x, mask_y; int left, top; } Art;

/* The A8 texels under a sprite; false if it is not the size measured. */
static bool find_art(Art *art, uint32_t id, int width, int height)
{
    const uint32_t record = SPRITE_RECORDS + 12u * id;
    const uint32_t texture = u32(SPRITE_SLOTS + 8u * u32(record + 8u));
    if (texture == 0u || u16(record + 4u) - u16(record) != width || u16(record + 6u) - u16(record + 2u) != height)
        return false;
    const uint32_t format = u32(texture + 12u);
    if (((format >> 8) & 0xffu) != 0x19u) return false;
    recomp_d3d_texture_swizzle_masks(1u << ((format >> 20) & 0xfu), 1u << ((format >> 24) & 0xfu),
        &art->mask_x, &art->mask_y);
    art->pixels = u32(texture + 4u) & 0x03ffffffu;
    art->left = u16(record);
    art->top = u16(record + 2u);
    return true;
}

static uint8_t texel(const Art *art, int x, int y)
{
    return u8(art->pixels + recomp_d3d_texture_swizzle_offset((uint32_t)(art->left + x), (uint32_t)(art->top + y),
        art->mask_x, art->mask_y));
}

static uint32_t letter_address(int x, int y)
{
    uint32_t mask_x, mask_y;
    recomp_d3d_texture_swizzle_masks(LETTERS_WIDTH, LETTERS_HEIGHT, &mask_x, &mask_y);
    return letters + recomp_d3d_texture_swizzle_offset((uint32_t)x, (uint32_t)y, mask_x, mask_y);
}

/* A letter's columns in one of the game's words, and the clear columns after it. */
typedef struct Letter { char letter; uint16_t id; uint8_t from, width, gap; } Letter;

#ifndef RECOMP_DOA3_JP_BINDINGS
/* QUICK SETTINGS comes from the pause menu's CONTINUE, COMMAND LIST and QUIT,
   PC from Options' RANKING and CONTROLLER. K and the bar that turns a C into a
   G are drawn here; P is the R without its leg. */
enum {
    CONTINUE_ID = 0x180u, COMMAND_ID = 0x183u, QUIT_ID = 0x185u,
    RANKING_ID = 0x2eau, CONTROLLER_ID = 0x2e5u,
    SETTINGS_ID = 0x2e8u, MEMORY_ID = 0x2e9u, /* a word the list never draws */
    GLOW = 0x0bu,                             /* a word's glow is the sprite this far below it */
    GAME_GLOW_ID = 0x2d7u,
    OPTIONS_WORDS = 0x00367e80u,              /* two sprite ids per row */
    QUIT_LABEL = 0x003058fcu,                 /* the pause menu's QUIT: sprite id, packed position */
    LETTER_ROWS = 12, CAP_TOP = 6,            /* a pause word's texels sit 6 rows into ours */
};

static const Letter QUICK[] = {
    {'Q', QUIT_ID, 0, 12, 2}, {'U', QUIT_ID, 14, 10, 3}, {'I', QUIT_ID, 27, 4, 2}, {'C', CONTINUE_ID, 0, 11, 2},
    {'K', 0, 0, 11, 7}, {'S', COMMAND_ID, 116, 9, 2}, {'E', CONTINUE_ID, 83, 9, 1}, {'T', CONTINUE_ID, 38, 10, 1},
    {'T', CONTINUE_ID, 38, 10, 2}, {'I', CONTINUE_ID, 50, 4, 3}, {'N', CONTINUE_ID, 26, 10, 2},
    {'G', CONTINUE_ID, 0, 11, 2}, {'S', COMMAND_ID, 116, 9, 0},
};

/* A K in the words' weight: a stem, an arm and a leg, 4x4 samples a texel. */
static uint8_t k_texel(int column, int row)
{
    int covered = 0;
    for (int i = 0; i < 16; ++i) {
        const float x = (float)column + ((float)(i % 4) + 0.5f) / 4.0f;
        const float y = (float)row - 1.0f + ((float)(i / 4) + 0.5f) / 4.0f; /* 0 to 10, the capitals' height */
        const float arm = 2.6f + (7.2f - y) * 0.88f, leg = 3.7f + (y - 3.8f) * 0.58f;
        covered += y >= 0.0f && y < 10.0f && (x < 3.0f || (y < 7.2f && x >= arm && x < arm + 3.9f) ||
            (y >= 3.8f && x >= leg && x < leg + 3.9f));
    }
    return (uint8_t)(covered * 255 / 16);
}

/* What makes a G of a C, 0 where the C's own texel stays. */
static uint8_t g_texel(int column, int row)
{
    if (column < 6 || column > 10) return 0u;
    if (row == 6 || row == 7) return 255u;
    return column >= 8 && (row == 8 || row == 9) ? 255u : 0u;
}

static bool find_word(Art *art, uint32_t id)
{
    return id == 0u || find_art(art, id, id == CONTINUE_ID ? 92 : id == COMMAND_ID ? 128 : 43, id == QUIT_ID ? 13 : 12);
}

static uint8_t letter_texel(const Letter *letter, const Art *art, int column, int row)
{
    if (letter->id == 0u) return k_texel(column, row);
    if (letter->letter == 'G' && g_texel(column, row) != 0u) return g_texel(column, row);
    return texel(art, letter->from + column, row);
}

static bool cut_pc(void)
{
    enum { LETTER = 11, STEM = 5, BOWL_ROWS = 6 };
    Art r, c;
    if (!find_art(&r, RANKING_ID, 78, 12) || !find_art(&c, CONTROLLER_ID, 109, 12)) return false;
    for (int row = 0; row < PC_HEIGHT; ++row)
        for (int column = 0; column < LETTER; ++column) {
            set_u8(letter_address(column, PC_TOP + row), row < BOWL_ROWS || column < STEM ? texel(&r, column, row) : 0u);
            set_u8(letter_address(LETTER + column, PC_TOP + row), texel(&c, column, row));
        }
    pc_width = 2 * LETTER;
    return true;
}

#else
/* QUICK SETTINGS comes from words of Sparring's menus: QUIT, a kick,
   CHARACTER SELECT and SPARRING. PC SETTINGS is the end of Options'
   CONTROLLER SETTINGS after its C and RANKING's R without the leg. */
enum {
    QUIT_ID = DOA3_4134(0x5cau, 0x5cbu), KICK_ID = DOA3_4134(0x5e8u, 0x5e9u), CHARACTER_ID = DOA3_4134(0x5c9u, 0x5cau),
    SPARRING_ID = DOA3_4134(0x5c6u, 0x5c7u), CONTROLLER_ID = DOA3_4134(0x3b0u, 0x3b1u), RANKING_ID = DOA3_4134(0x3b2u, 0x3b3u),
    LETTER_ROWS = 18, CAP_TOP = 0,
};

static const Letter QUICK[] = {
    {'Q', QUIT_ID, 38, 12, 2}, {'U', QUIT_ID, 52, 10, 3}, {'I', QUIT_ID, 65, 4, 2}, {'C', KICK_ID, 72, 11, 2},
    {'K', KICK_ID, 85, 11, 7}, {'S', CHARACTER_ID, 147, 10, 2}, {'E', CHARACTER_ID, 159, 9, 1},
    {'T', CHARACTER_ID, 203, 10, 1}, {'T', CHARACTER_ID, 203, 10, 2}, {'I', SPARRING_ID, 110, 4, 3},
    {'N', SPARRING_ID, 117, 10, 2}, {'G', SPARRING_ID, 129, 11, 2}, {'S', CHARACTER_ID, 147, 10, 0},
};

static bool find_word(Art *art, uint32_t id)
{
    return find_art(art, id, id == QUIT_ID ? 81 : id == KICK_ID ? 133 : id == CHARACTER_ID ? 213 : 140, LETTER_ROWS);
}

static uint8_t letter_texel(const Letter *letter, const Art *art, int column, int row)
{
    return texel(art, letter->from + column, row);
}

/* A word's glow: the word grown by three texels and softened, as an index in
   the game's palette, where 254 is solid and 255 clear. */
static void cut_glow(void)
{
    enum { REACH = 3, ACROSS = 7, DOWN = 7, SOLID = 6 }; /* the glow's word is 7 texels left of ours and 7 below */
    uint32_t mask_x, mask_y;
    recomp_d3d_texture_swizzle_masks(GLOW_WIDTH, GLOW_HEIGHT, &mask_x, &mask_y);
    for (int y = 0; y < GLOW_HEIGHT; ++y)
        for (int x = 0; x < GLOW_WIDTH; ++x) {
            int sum = 0;
            for (int j = -REACH; j <= REACH; ++j)
                for (int i = -REACH; i <= REACH; ++i) {
                    const int column = x + ACROSS + i, row = y - DOWN + j;
                    if (i * i + j * j <= REACH * REACH + 1 && column >= 0 && column < PC_WIDTH && row >= 0 && row < PC_HEIGHT)
                        sum += u8(letter_address(column, PC_TOP + row));
                }
            const int alpha = sum / SOLID < 255 ? sum / SOLID : 255;
            set_u8(letters + LETTERS_WIDTH * LETTERS_HEIGHT +
                recomp_d3d_texture_swizzle_offset((uint32_t)x, (uint32_t)y, mask_x, mask_y), (uint8_t)(alpha - 1));
        }
}

static bool cut_pc(void)
{
    enum { P_FROM = 181, P_WIDTH = 10, P_AT = 144, STEM = 5, BOWL_ROWS = 10, C_FROM = 57, C_WIDTH = 11, C_AT = 154,
           SETTINGS_FROM = 170 };
    Art ranking, controller;
    if (!find_art(&ranking, RANKING_ID, PC_WIDTH, PC_HEIGHT) || !find_art(&controller, CONTROLLER_ID, PC_WIDTH, PC_HEIGHT))
        return false;
    for (int row = 0; row < PC_HEIGHT; ++row) {
        for (int column = 0; column < P_WIDTH; ++column)
            if (row < BOWL_ROWS || column < STEM)
                set_u8(letter_address(P_AT + column, PC_TOP + row), texel(&ranking, P_FROM + column, row));
        for (int column = 0; column < C_WIDTH; ++column) {
            const uint8_t value = texel(&controller, C_FROM + column, row);
            if (value != 0u) set_u8(letter_address(C_AT + column, PC_TOP + row), value);
        }
        for (int column = SETTINGS_FROM; column < PC_WIDTH; ++column)
            set_u8(letter_address(column, PC_TOP + row), texel(&controller, column, row));
    }
    pc_width = PC_WIDTH;
    cut_glow();
    return true;
}
#endif

static bool cut_quick(void)
{
    int x = 0;
    for (size_t i = 0u; i < sizeof QUICK / sizeof QUICK[0]; ++i) {
        Art art = {0};
        if (!find_word(&art, QUICK[i].id)) return false;
        for (int row = 0; row < LETTER_ROWS; ++row)
            for (int column = 0; column < QUICK[i].width; ++column)
                set_u8(letter_address(x + column, QUICK_TOP + CAP_TOP + row), letter_texel(&QUICK[i], &art, column, row));
        x += QUICK[i].width + QUICK[i].gap;
    }
    quick_width = x;
    return true;
}

/* Points a sprite id at one of the runner's labels until give_back: the
   queued command keeps the slot's address and the corners, not the record. */
typedef struct Loan { uint32_t record; uint8_t saved[12]; } Loan;

static Loan lend(uint32_t id, int top, int width, int height, uint32_t slot)
{
    Loan loan = {SPRITE_RECORDS + 12u * id, {0}};
    memcpy(loan.saved, recomp_memory(loan.record, 12u), 12u);
    set_u16(loan.record, 0u);
    set_u16(loan.record + 2u, (uint16_t)top);
    set_u16(loan.record + 4u, (uint16_t)width);
    set_u16(loan.record + 6u, (uint16_t)(top + height));
    set_u32(loan.record + 8u, slot);
    return loan;
}

static void give_back(const Loan *loan) { memcpy(recomp_memory(loan->record, 12u), loan->saved, 12u); }

static uint32_t guest_text(const char *text)
{
    const size_t size = strlen(text) + 1u;
    const uint32_t address = xbox_HeapAlloc((uint32_t)size, 4u);
    if (address != 0u) memcpy(recomp_memory(address, size), text, size);
    return address;
}

void recomp_menu_settings_install(bool rows, void (*open)(bool options))
{
    ready = sparring_on_quick = pause_on_quit = false;
    quick_width = pc_width = 0;
    help_override = 0u;
    open_page = open;
#ifndef RECOMP_DOAXBV_BINDINGS
    /* Taken whatever rows says, so both sides of a session boot with one heap. */
    scratch = xbox_HeapAlloc(0x80u, 4u);
    pause_list = xbox_HeapAlloc(8u, 4u);
    options_help = guest_text("Changes the settings of this PC version");
    quick_help = guest_text("Changes the settings without leaving the fight");
    quick_label = guest_text("QUICK SETTINGS");
    const uint32_t entry = xbox_HeapAlloc(16u * LANGUAGES, 8u), header = xbox_HeapAlloc(40u, 4u);
    letters = xbox_HeapAlloc(LETTERS_BYTES, 0x1000u);
    if (scratch == 0u || pause_list == 0u || options_help == 0u || quick_help == 0u || quick_label == 0u || entry == 0u || header == 0u ||
        letters == 0u) {
        fprintf(stderr, "recomp menu settings: no guest memory\n");
        return;
    }
    memset(recomp_memory(letters, LETTERS_BYTES), 0, LETTERS_BYTES);
    memset(recomp_memory(header, 40u), 0, 40u);
    set_u32(header, 0x00040001u);
    set_u32(header + 4u, letters);
    set_u32(header + 12u, 6u << 24 | 8u << 20 | 1u << 16 | 0x19u << 8 | 0x2au); /* 256 by 64, one level, A8 */
    set_u32(header + 20u, 0x00040001u);
    set_u32(header + 24u, letters + LETTERS_WIDTH * LETTERS_HEIGHT);
    set_u32(header + 32u, 5u << 24 | 8u << 20 | 1u << 16 | 0x0bu << 8 | 0x2au); /* the glow: 256 by 32, a palette's indices */
    for (uint32_t i = 0u; i < 2u * LANGUAGES; ++i) {
        set_u32(entry + 8u * i, i < LANGUAGES ? header : header + 20u);
        set_u32(entry + 8u * i + 4u, 0u);
    }
    letters_slot = (entry - SPRITE_SLOTS) / 8u;
    set_u8(OPTIONS_COUNTS, rows ? OPTIONS_ROWS + 1u : OPTIONS_ROWS);
    ready = rows;
#endif
}

void recomp_menu_settings_help(RecompFunction original)
{
    if (help_override != 0u) {
        set_u32(HELP_TEXT, help_override);
        if (u32(HELP_SHOWN) == 0u) set_u32(HELP_SHOWN, 0xffffu); /* Exercise has no line for a tenth row */
    }
    help_override = 0u;
    original();
}

/* ---- Options ------------------------------------------------------------ */

/* The list with PC SETTINGS in Exit's place and Exit on a ninth row below. */
void recomp_menu_settings_options_list(RecompFunction original)
{
    if (!ready || (pc_width == 0 && !cut_pc())) {
        if (ready) set_u8(OPTIONS_COUNTS, OPTIONS_ROWS); /* no art, no row */
        original();
        return;
    }
    set_u8(OPTIONS_COUNTS, OPTIONS_ROWS + 1u);
#ifndef RECOMP_DOA3_JP_BINDINGS
    const uint32_t selected = kernel_arg(1u), exit_words = OPTIONS_WORDS + 8u * OPTIONS_EXIT;
    const uint32_t exit_word = u32(exit_words), exit_second = u32(exit_words + 4u);
    const Loan word = lend(MEMORY_ID, PC_TOP, pc_width, PC_HEIGHT, letters_slot);
    const Loan glow = lend(MEMORY_ID - GLOW, 0, pc_width + 13, 25, u32(SPRITE_RECORDS + 12u * GAME_GLOW_ID + 8u));
    set_u32(exit_words, MEMORY_ID);
    set_u32(exit_words + 4u, SETTINGS_ID);
    original();
    give_back(&word);
    give_back(&glow);
    set_u32(exit_words, exit_word);
    set_u32(exit_words + 4u, exit_second);
    const uint32_t arguments[5] = {exit_words, bits(242.0f), bits((float)(0x60u + 0x1au * OPTIONS_ROWS)),
        selected == OPTIONS_ROWS, 2u};
    call(OPTIONS_LIST_ROW, arguments, 5u, (Passed){0});
#else
    const uint32_t selected = recomp_runtime.registers.edi;
    /* Options loads its art anew, so the glow takes the game's palette each time. */
    const uint32_t game = u32(SPRITE_RECORDS + 12u * u32(OPTIONS_GLOWS) + 8u);
    for (uint32_t i = 0u; i < LANGUAGES; ++i)
        set_u32(SPRITE_SLOTS + 8u * (letters_slot + LANGUAGES + i) + 4u, u32(SPRITE_SLOTS + 8u * game + 4u));
    const uint32_t word_id = u32(OPTIONS_WORDS + 4u * OPTIONS_EXIT), glow_id = u32(OPTIONS_GLOWS + 4u * OPTIONS_EXIT);
    const Loan word = lend(word_id, PC_TOP, pc_width, PC_HEIGHT, letters_slot);
    const Loan glow = lend(glow_id, 0, GLOW_WIDTH, GLOW_HEIGHT, letters_slot + LANGUAGES);
    original();
    give_back(&word);
    give_back(&glow);
    const uint32_t exit_glow[3] = {bits(-5.0f), bits((float)(0x56u + 0x1au * OPTIONS_ROWS)), 3u};
    const uint32_t exit_word[3] = {bits(-12.0f), bits((float)(0x5du + 0x1au * OPTIONS_ROWS)), 2u};
    if (selected == OPTIONS_ROWS) call(OPTIONS_LIST_ROW, exit_glow, 3u, (Passed){.eax = glow_id, .ecx = 1u});
    call(OPTIONS_LIST_ROW, exit_word, 3u, (Passed){.eax = word_id, .ecx = selected == OPTIONS_ROWS});
#endif
    /* The backdrop shades the disc's rows and rules a line beside them; carry both on to the ninth. */
    float fade;
    memcpy(&fade, recomp_memory(OPTIONS_FADE, 4u), 4u);
    const uint32_t alpha = (uint32_t)(fade * 255.0f) << 24;
    rect(0.0f, 90.0f + 26.0f * OPTIONS_ROWS, 542.0f, 22.0f, alpha, 0u, 10u);
    rect(253.0f, 87.0f + 26.0f * OPTIONS_ROWS, 2.0f, 26.0f, alpha | 0x808080u, alpha | 0x808080u, 9u);
}

void recomp_menu_settings_options_update(RecompFunction original)
{
    const uint8_t row = u8(OPTIONS_ROW);
    if (!ready || pc_width == 0 || u8(OPTIONS_PAGE) != 0u || row < OPTIONS_EXIT) {
        original();
        return;
    }
    if (row == OPTIONS_EXIT) {
        help_override = options_help;
        if ((u32(OPTIONS_PRESSED) & (BUTTON_A | BUTTON_START)) != 0u) {
            recomp_menu_page_sound(SOUND_CONFIRM);
            open_page(true);
            kernel_return_caller_cleanup(recomp_runtime.registers.eax);
            return;
        }
    } else {
        help_override = u32(u32(HELP_TEXTS) + 4u * OPTIONS_EXIT_HELP);
    }
    original();
}

/* ---- The fight's pause menu --------------------------------------------- */

static bool pause_has_quick(void) { return ready && u32(PAUSE_LIST) == pause_list; }

/* The menu picks one of two lists of four ids; ours adds QUICK SETTINGS
   before the last, QUIT. */
void recomp_menu_settings_pause_begin(RecompFunction original)
{
    original();
    const uint32_t list = u32(PAUSE_LIST);
    if (!ready || u8(PAUSE_COUNT) != PAUSE_ROWS || (PAUSE_LABELS_CUT && quick_width == 0 && !cut_quick())) return;
    for (uint32_t i = 0u; i < PAUSE_QUIT; ++i) set_u8(pause_list + i, u8(list + i));
    set_u8(pause_list + PAUSE_QUIT, QUICK_ID);
    set_u8(pause_list + PAUSE_ROWS, u8(list + PAUSE_QUIT));
    set_u8(pause_list + PAUSE_ROWS + 1u, 0xffu);
    set_u32(PAUSE_LIST, pause_list);
    set_u8(PAUSE_COUNT, PAUSE_ROWS + 1u);
}

void recomp_menu_settings_pause_frame(RecompFunction original)
{
    if (!pause_has_quick()) {
        original();
        return;
    }
    const bool list = u8(PAUSE_STATE) == 0u;
#ifndef RECOMP_DOA3_JP_BINDINGS
    /* Its yes or no finds QUIT by position, not in the list. */
    pause_on_quit = u8(PAUSE_STATE) == 1u && u8(PAUSE_ROW) == PAUSE_ROWS;
    if (pause_on_quit) set_u8(PAUSE_ROW, PAUSE_QUIT);
    original();
    if (pause_on_quit) set_u8(PAUSE_ROW, PAUSE_ROWS);
    pause_on_quit = false;
#else
    original();
#endif
    if (list && u8(PAUSE_ROW) == PAUSE_QUIT &&
        (u32(PAD_PRESSED + PAD_STRIDE * u8(PAUSE_PAD)) & (BUTTON_A | BUTTON_START)) == BUTTON_A) {
        recomp_menu_page_sound(SOUND_CONFIRM);
        open_page(false);
    }
}

/* The pulse of a selected bar: 64 to 230 and back in 120 frames. */
static uint32_t pulse(uint32_t frame)
{
    const uint32_t t = frame % 120u, distance = t > 60u ? t - 60u : 60u - t;
    return 64u + (distance * 166u + 30u) / 60u;
}

/* The game draws four rows by position: QUICK SETTINGS takes QUIT's place in
   them, and QUIT is drawn again below. */
void recomp_menu_settings_pause_draw(RecompFunction original)
{
    if (!pause_has_quick()) {
        original();
        return;
    }
    const uint32_t pad = kernel_arg(1u) & 3u, row = pause_on_quit ? PAUSE_ROWS : u8(PAUSE_ROW);
    const bool list = u8(PAUSE_STATE) != 1u;
    const uint32_t quit_help = u16(PAUSE_HELP + 2u * PAUSE_QUIT), first_help = u16(PAUSE_HELP);
    if (row == PAUSE_QUIT) help_override = quick_help;
    if (row == PAUSE_ROWS) set_u16(PAUSE_HELP, (uint16_t)quit_help); /* it looks the row up modulo 4 */

#ifndef RECOMP_DOA3_JP_BINDINGS
    const uint32_t position = u32(QUIT_LABEL + 4u);
    const Loan label = lend(QUIT_ID, QUICK_TOP + CAP_TOP, quick_width, LETTER_ROWS + 1, letters_slot);
    set_u32(QUIT_LABEL + 4u, (position & ~0xfffu) | (uint32_t)(360 - quick_width / 2));
    set_u8(PAUSE_ROW, (uint8_t)row);
    original();
    if (pause_on_quit) set_u8(PAUSE_ROW, PAUSE_QUIT);
    set_u32(DRAW_OFFSET, 0u); /* the yes or no leaves its own */
    give_back(&label);
    set_u32(QUIT_LABEL + 4u, position + (0x1au << 12));
    set_f32(DRAW_BRIGHTNESS, row == PAUSE_ROWS ? 1.0f : 0.5f);
    const uint32_t sprite[2] = {QUIT_LABEL, 0u};
    call(DRAW_SPRITE, sprite, 2u, (Passed){0});
    set_u32(QUIT_LABEL + 4u, position);
    set_f32(DRAW_BRIGHTNESS, 1.0f);
#else
    const uint32_t label = u32(PAUSE_LABELS + 4u * u8(LANGUAGE)) + PAUSE_QUIT_LABEL, quit = u32(label);
    set_u32(label, quick_label);
    original();
    set_u32(label, quit);
    set_u32(DRAW_OFFSET, 0u); /* the yes or no leaves its own */
    /* The descriptor as the menu fills it for a label: hud_text_doa3.c has its fields. */
    memset(recomp_memory(scratch, 0x24u), 0, 0x24u);
    set_u32(scratch, quit);
    set_f32(scratch + 4u, 1.0f);
    set_f32(scratch + 8u, row == PAUSE_ROWS ? 1.0f : 0.5f);
    set_f32(scratch + 12u, 0.9f);
    set_f32(scratch + 16u, 0.9f);
    set_u16(scratch + 20u, (uint16_t)(u16(SCREEN_WIDTH) / 2u));
    set_u16(scratch + 22u, 0xaeu + 0x1au * PAUSE_ROWS);
    set_u8(scratch + 24u, 9u);
    set_u8(scratch + 25u, 1u);
    set_u32(scratch + 32u, 2u); /* the font */
    set_f32(LABEL_FONT_SCALE, 0.9f);
    call(TEXT_DRAW, NULL, 0u, (Passed){.esi = scratch});
#endif
    set_u16(PAUSE_HELP, (uint16_t)first_help);
    help_override = 0u;

    const bool selected = row == PAUSE_ROWS && list;
    set_u16(DRAW_OFFSET, 0xf3u);
    set_u16(DRAW_OFFSET + 2u, (uint16_t)(0xa8u + 0x1au * PAUSE_ROWS));
    set_u32(PAUSE_OUTLINE + 8u, selected ? u32(PAUSE_COLOURS + 16u + 4u * pad) : 0x808c8c8cu);
    set_u32(PAUSE_BAR + 8u, selected ? pulse(u32(PAUSE_FRAME)) << 24 | (u32(PAUSE_COLOURS + 4u * pad) & 0xffffffu)
                                     : 0x80000000u);
    const uint32_t outline = PAUSE_OUTLINE, bar = PAUSE_BAR;
    call(DRAW_OUTLINE, &outline, 1u, (Passed){.esi = outline});
    call(DRAW_BOX, &bar, 1u, (Passed){.esi = bar});
    set_u32(DRAW_OFFSET, 0u);
}

/* ---- Sparring's menu ---------------------------------------------------- */

/* Its nine rows are fixed in its input and drawing, so ours is a tenth that
   the game takes for QUIT, the ninth: a step that wraps round the list's end
   stops on it. */
static bool on_quick(void) { return ready && sparring_on_quick && u32(SPARRING_ROW) == SPARRING_QUIT; }

void recomp_menu_settings_sparring_frame(RecompFunction original)
{
    const uint32_t row = u32(SPARRING_ROW);
    const bool list = u8(SPARRING_OPEN) != 0u && u8(SPARRING_POPUP) == 0u;
    sparring_on_quick = on_quick() && list;
    if (!ready || !list || quick_width == 0) {
        original();
        return;
    }
    if (sparring_on_quick && (u32(PAD_PRESSED + PAD_STRIDE * u8(SPARRING_PAD)) & BUTTON_A) != 0u) {
        recomp_menu_page_sound(SOUND_CONFIRM);
        open_page(false);
        kernel_return_caller_cleanup(recomp_runtime.registers.eax);
        return;
    }
    original();
    const uint32_t next = u32(SPARRING_ROW);
    if (next == row || u8(SPARRING_POPUP) != 0u) return;
    if (sparring_on_quick) {
        sparring_on_quick = false;
        if (next != 0u) set_u32(SPARRING_ROW, SPARRING_QUIT);
    } else if ((row == SPARRING_QUIT && next == 0u) || (row == 0u && next == SPARRING_QUIT)) {
        sparring_on_quick = true;
        set_u32(SPARRING_ROW, SPARRING_QUIT);
    }
}

void recomp_menu_settings_sparring_draw(RecompFunction original)
{
    if (!ready || u8(SPARRING_OPEN) == 0u || (quick_width == 0 && !cut_quick())) {
        original();
        return;
    }
    const bool selected = on_quick();
    if (selected) {
        help_override = quick_help;
        set_u32(SPARRING_ROW, SPARRING_NONE);
    }
    original();
    if (selected) set_u32(SPARRING_ROW, SPARRING_QUIT);
    help_override = 0u;
    if (u8(SPARRING_COMMANDS) != 0u) return;

    const uint32_t y = bits(100.0f + 30.0f * (SPARRING_QUIT + 1u)), state = selected ? 1u : 0u;
    const uint32_t plate[3] = {bits(42.0f), y, bits(DOA3(200.0f, 224.0f, 224.0f))};
    call(SPARRING_PLATE, plate, 3u, (Passed){.ebx = state});
    set_u32(scratch, QUIT_ID);
    set_u32(scratch + 4u, 0u);
    set_u32(scratch + 8u, 0u);
    const Loan word = lend(QUIT_ID, QUICK_TOP, quick_width + SPARRING_MARGIN, QUICK_HEIGHT, letters_slot);
    const uint32_t label[3] = {scratch, u32(SPARRING_LABEL_X), y};
    call(SPARRING_LABEL, label + DOA3(0u, 1u, 1u), DOA3(3u, 2u, 2u), DOA3(((Passed){.eax = state, .ebx = 2u}),
        ((Passed){.eax = state, .ecx = scratch, .edx = 2u}), ((Passed){.eax = state, .ecx = scratch, .edx = 2u})));
    give_back(&word);
}

/* ---- The page ----------------------------------------------------------- */

static uint8_t state_saved[DRAW_STATE_BYTES];
static bool page_options;
static uint32_t page_frame;

bool recomp_menu_page_begin(bool options)
{
    if (!ready) return false;
    /* What the game queued for this frame: the menu or the HUD under the page. */
    set_u32(COMMANDS + 4u, u32(COMMANDS));
    set_u32(SPRITES_QUEUED, 0u);
    set_u32(RECTS_QUEUED, 0u);
    memcpy(state_saved, recomp_memory(DRAW_STATE, DRAW_STATE_BYTES), DRAW_STATE_BYTES);
    call(DRAW_RESET, NULL, 0u, (Passed){0});
    ++page_frame;
    page_options = options;
    if (options) {
        call(OPTIONS_BACKDROP, NULL, 0u, (Passed){0});
        return true;
    }
    /* Sparring's menu: the picture dimmed, a bar behind the title. */
    rect(0.0f, 0.0f, (float)u16(SCREEN_WIDTH), (float)u16(SCREEN_HEIGHT), 0xa0000000u, 0xa0000000u, 11u);
    rect(42.0f, 43.0f, 636.0f, 40.0f, 0x80000000u, 0x80000000u, 10u);
    const uint32_t bar[2] = {2u, 0u};
    call(INFORMATION_BAR, bar + DOA3(0u, 1u, 1u), DOA3(2u, 1u, 1u), (Passed){.eax = 2u});
    return true;
}

void recomp_menu_page_plate(int x, int y, int width, bool selected)
{
    if (page_options) {
        const uint32_t arguments[4] = {(uint32_t)x, (uint32_t)y, (uint32_t)width, selected};
        call(OPTIONS_PLATE, arguments + DOA3(0u, 2u, 2u), DOA3(4u, 1u, 1u),
            (Passed){.eax = (uint32_t)x, .ecx = selected, .esi = (uint32_t)y});
        return;
    }
    /* Sparring's plate, in the first pad's blue. */
    const uint32_t glow = pulse(page_frame);
    const uint32_t fill = selected ? 0x80000000u | (glow * 113u / 256u) << 8 | glow * 253u / 256u : 0x80000000u;
    rect((float)(x - 1), (float)(y - 1), (float)width, 24.0f, fill, fill, 10u);
    set_u32(scratch + 64u, (uint32_t)(x - 2) | (uint32_t)(y - 2) << 12 | 9u << 24);
    set_u32(scratch + 68u, (uint32_t)(width + 4) | 0x1cu << 16);
    set_u32(scratch + 72u, selected ? 0x80bae6ffu : 0x808c8c8cu);
    set_f32(scratch + 76u, 2.0f);
    set_f32(scratch + 80u, -1.0f);
    const uint32_t box = scratch + 64u;
    call(DRAW_OUTLINE, &box, 1u, (Passed){.esi = box});
}

void recomp_menu_page_end(void)
{
    memcpy(recomp_memory(DRAW_STATE, DRAW_STATE_BYTES), state_saved, DRAW_STATE_BYTES);
}
