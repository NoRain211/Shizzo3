/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_check.h"
#include "costume_pages_adapter.h"
#include "d3d_frame_adapter.h"
#include "doa3_build.h"
#include "game_state.h"
#include "input_pulse_source.h"
#include "runtime.h"
#include "screenshot.h"
#include "stop_report.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A model slot's object table holds a pointer per part of the loaded .xpr,
   ended by 0; a part's record has up to four (vertex count, vertex buffer)
   pairs from +0x10. The bone bank holds 23 world matrices. Europe's object
   table is not known, so the check stays off there. */
enum {
    OBJECTS = DOA3(0x00484360, 0x0059c670, 0), OBJECTS_STRIDE = 0x200, MAX_OBJECTS = 128,
    BONES = DOA3(0x004785d0, 0x00590850, 0x00591290), BONE_COUNT = 23,

    SHOW_BEFORE = 10,       /* presents drawn up to each saved frame, and after it */
    STAND_AFTER = 30,       /* presents into the round before the standing frame */
    HIT_AFTER = 5,          /* presents after a loss of life */
    DOWN_AFTER = 4,
    REST = 60,              /* presents checked after the last frame is saved */
    TAG_EVERY = 300,        /* a tag team's shots come mid-way between its tags */
    /* Presents after character select appears. */
    SELECT_FIGHTER = 60, SELECT_ROW = 180, SELECT_SHOT = 360, SELECT_SHOT_AGAIN = 480, SELECT_LEAVE = 500,
    GIVE_UP = 5400,         /* presents of fighting without all three */
    FAULT_LINES = 24,
};
/* Every costume the game ships and every mod pack keeps its parts nearer to
   a bone than this; see docs/runtime-options.md. */
static const float FAR_LIMIT = 1.1f;

enum { SHOT_STAND, SHOT_HIT, SHOT_DOWN, SHOTS };
static const char *const shot_names[SHOTS] = {"stand", "hit", "down"};

/* One costume's test; it starts again at the battle after it is done. */
static struct {
    bool started, done;
    unsigned slot;          /* the model slot player 1 draws from, 0 or 2 */
    uint32_t present, fought, last_fighting;
    uint32_t due[SHOTS];    /* fought count at which to save the frame, 0 none */
    bool saved[SHOTS];
    uint32_t finish;
    uint32_t show_until;    /* fought count; frames past it are not sent to the GPU */
    uint16_t life;
    float standing;         /* bone height span while standing */
    uint32_t fight_draws, present_draws, empty_presents;
    uint32_t bad_index, foreign_vertices, unknown_part, garbage, far_vertices, dropped, faults;
    float farthest;
    uint32_t farthest_part;
    uint8_t drawn[MAX_OBJECTS], moved[MAX_OBJECTS];
    uint32_t vertex_hash[MAX_OBJECTS];
} check;
static unsigned entry;      /* the RECOMP_FORCE_COSTUME entry on test */

enum { CHECK_OFF, CHECK_VERSUS, CHECK_TAG, CHECK_SELECT };

int recomp_costume_check_enabled(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *setting = getenv("RECOMP_COSTUME_CHECK");
        mode = setting == NULL || OBJECTS == 0 ? CHECK_OFF : strcmp(setting, "1") == 0 ? CHECK_VERSUS :
            strcmp(setting, "tag") == 0 ? CHECK_TAG : strcmp(setting, "select") == 0 ? CHECK_SELECT : CHECK_OFF;
    }
    return mode;
}

unsigned recomp_costume_check_battle(void)
{
    if (check.done) {
        memset(&check, 0, sizeof check);
        ++entry;
    }
    return entry;
}

bool recomp_costume_check_pad(uint32_t port, RecompInputGamepad *pad)
{
    static uint32_t frame, arrived;
    const int mode = recomp_costume_check_enabled();
    if (port > (mode == CHECK_TAG ? 1u : 0u)) return false;
    *pad = (RecompInputGamepad){0};
    if (port == 1u) {
        /* The ladder picks its own opponents, so a second player joins. */
        if (arrived == 0u) return true;
        if (check.fought % TAG_EVERY == TAG_EVERY / 2u) pad->analog_buttons[4] = RECOMP_INPUT_ANALOG_PRESSED;
        else if (frame % 16u == 8u && !recomp_game_round_live()) {
            if (frame % 32u == 8u) pad->buttons = RECOMP_INPUT_BUTTON_START;
            else pad->analog_buttons[RECOMP_INPUT_ANALOG_A] = RECOMP_INPUT_ANALOG_PRESSED;
        }
        return true;
    }
    ++frame;
    if (arrived == 0u) {
        const bool there = mode == CHECK_TAG ? recomp_game_walk_to_tag_select(frame, pad) :
            recomp_game_walk_to_versus(frame, true, pad);
        if (there) arrived = frame;
        /* The port's own Versus menu reads the pad as it draws. */
        const bool show = there ? mode == CHECK_SELECT : recomp_game_at_main_menu();
        recomp_d3d_frame_adapter_set_suppressed(!show, !show);
        return true;
    }
    const uint32_t since = frame - arrived;
    if (mode == CHECK_SELECT && since <= SELECT_LEAVE) {
        /* The first fighter, then Up to the last costume row, a save costume
           when there is one, and time for its preview to load and turn. */
        if (since == SELECT_LEAVE) recomp_d3d_frame_adapter_set_suppressed(true, true);
        else if (since == SELECT_FIGHTER) pad->analog_buttons[RECOMP_INPUT_ANALOG_A] = RECOMP_INPUT_ANALOG_PRESSED;
        else if (since == SELECT_ROW) pad->buttons = 1u;
        else if (since == SELECT_SHOT || since == SELECT_SHOT_AGAIN) recomp_screenshot_request();
        return true;
    }
    if (mode == CHECK_TAG && check.fought % TAG_EVERY == TAG_EVERY / 2u)
        pad->analog_buttons[4] = RECOMP_INPUT_ANALOG_PRESSED; /* F+P+K tags the partner in */
    else if (frame % 16u == 0u && !recomp_game_round_live())
        pad->analog_buttons[RECOMP_INPUT_ANALOG_A] = RECOMP_INPUT_ANALOG_PRESSED;
    return true;
}

static uint32_t physical(uint32_t address) { return address & (RECOMP_XBOX_RAM_SIZE - 1u); }

static const float *bone(unsigned index)
{
    return (const float *)(const void *)recomp_memory(BONES + index * 0x40u, 0x40u);
}

static float bone_height_span(void)
{
    float low = FLT_MAX, high = -FLT_MAX;
    for (unsigned i = 0u; i < BONE_COUNT; ++i) {
        const float y = bone(i)[13];
        if (y < low) low = y;
        if (y > high) high = y;
    }
    return high - low;
}

static void summary(const char *when, const RecompLoadedCostume *costume)
{
    unsigned parts = 0u, drawn = 0u, moving = 0u;
    for (; parts < MAX_OBJECTS && *recomp_memory_u32(OBJECTS + OBJECTS_STRIDE * check.slot + 4u * parts) != 0u; ++parts) {
        drawn += check.drawn[parts];
        moving += check.moved[parts];
    }
    fprintf(stderr, "recomp costume-check: %s entry=%u file=%s xpr=0x%08" PRIx32 " bytes=%" PRIu32 " present=%" PRIu32
        " fought=%" PRIu32 " draws=%" PRIu32 " parts=%u/%u moving=%u empty-presents=%" PRIu32 " bad-index=%" PRIu32
        " foreign-vertices=%" PRIu32 " unknown-part=%" PRIu32 " garbage=%" PRIu32 " far=%" PRIu32
        " farthest=%.3f@%" PRIu32 " dropped=%" PRIu32 " shots=%d%d%d\n",
        when, entry, costume->name[0] != '\0' ? costume->name : "disc", costume->xpr, costume->total_size, check.present,
        check.fought, check.fight_draws, drawn, parts, moving, check.empty_presents, check.bad_index,
        check.foreign_vertices, check.unknown_part, check.garbage, check.far_vertices, check.farthest,
        check.farthest_part, check.dropped, check.saved[SHOT_STAND], check.saved[SHOT_HIT], check.saved[SHOT_DOWN]);
}

static void save_frame(unsigned shot)
{
    fprintf(stderr, "recomp costume-check: shot=%s entry=%u present=%" PRIu32 " life=%u span=%.3f\n",
        shot_names[shot], entry, check.present, check.life, bone_height_span());
    check.saved[shot] = true;
    check.show_until = check.fought + SHOW_BEFORE;
    recomp_screenshot_request();
}

/* Once a present, before its first checked draw. */
static void next_present(const RecompLoadedCostume *costume)
{
    const bool fighting = recomp_game_round_live() && !recomp_game_attract_demo();
    const uint16_t life = *recomp_memory_u16(recomp_game_life_address());
    if (check.started && check.last_fighting && check.present_draws == 0u) ++check.empty_presents;
    check.present_draws = 0u;
    check.last_fighting = fighting;
    if (!fighting) return;
    if (check.fought++ == 0u) {
        check.life = life;
        check.due[SHOT_STAND] = STAND_AFTER;
        if (recomp_costume_check_enabled() == CHECK_TAG) {
            check.due[SHOT_HIT] = TAG_EVERY;
            check.due[SHOT_DOWN] = 2u * TAG_EVERY;
        }
        fprintf(stderr, "recomp costume-check: fight begins present=%" PRIu32 "\n", check.present);
    }
    if (check.fought == STAND_AFTER) check.standing = bone_height_span();
    if (life < check.life && !check.saved[SHOT_HIT] && check.due[SHOT_HIT] == 0u)
        check.due[SHOT_HIT] = check.fought + HIT_AFTER;
    check.life = life;
    if (check.saved[SHOT_STAND] && !check.saved[SHOT_DOWN] && check.due[SHOT_DOWN] == 0u &&
        bone_height_span() < 0.45f * check.standing)
        check.due[SHOT_DOWN] = check.fought + DOWN_AFTER;
    /* Only the frames around a saved one are drawn: the counts come from guest
       memory, and the GPU is most of a run's time. */
    bool show = check.fought <= check.show_until;
    for (unsigned shot = 0u; shot < SHOTS; ++shot)
        show |= !check.saved[shot] && check.due[shot] != 0u && check.fought + SHOW_BEFORE >= check.due[shot];
    recomp_d3d_frame_adapter_set_suppressed(!show, !show);
    for (unsigned shot = 0u; shot < SHOTS; ++shot) {
        if (check.saved[shot] || check.due[shot] == 0u || check.fought < check.due[shot]) continue;
        save_frame(shot);
        break; /* one request a present */
    }
    if (check.finish == 0u && check.saved[SHOT_STAND] && check.saved[SHOT_HIT] && check.saved[SHOT_DOWN])
        check.finish = check.fought + REST;
    if ((check.finish != 0u && check.fought >= check.finish) || check.fought >= GIVE_UP) {
        check.done = true;
        summary(check.finish != 0u ? "result" : "timeout", costume);
        const char *next = getenv("RECOMP_FORCE_COSTUME");
        for (unsigned i = 0u; i <= entry && next != NULL; ++i) {
            next = strchr(next, ';');
            if (next != NULL) ++next;
        }
        if (next == NULL) recomp_stop(0, "costume-check:done");
        /* The next hit ends the round, so the rematch comes sooner. */
        recomp_d3d_frame_adapter_set_suppressed(true, true);
        *recomp_memory_u16(recomp_game_life_address()) = 1u;
        return;
    }
    if (check.fought % 300u == 0u) summary("progress", costume);
}

static void fault(const char *kind, uint32_t part, uint32_t index_data, uint32_t vertex_data, uint32_t count,
    uint32_t index, uint32_t limit, const float at[3], float distance)
{
    if (check.faults++ >= FAULT_LINES) return;
    fprintf(stderr, "recomp costume-check: fault=%s present=%" PRIu32 " part=%" PRIu32 " idx=0x%08" PRIx32
        " vtx=0x%08" PRIx32 " count=%" PRIu32 " index=%" PRIu32 " limit=%" PRIu32 " at=%g,%g,%g distance=%.3f\n",
        kind, check.present, part, index_data, vertex_data, count, index, limit, at[0], at[1], at[2], distance);
}

void recomp_costume_check_draw(uint32_t swap, uint32_t count, uint32_t index_data,
    uint32_t vertex_data, uint32_t stride, const uint16_t *indices, const float world[16])
{
    static const float nowhere[3];
    RecompLoadedCostume costume;
    if (check.done || count == 0u || stride != 0x20u) return;
    /* A side's costumes take turns in two model slots; the draw's index list,
       in the .xpr's header, tells which one it wears. */
    for (unsigned slot = 0u; slot < 4u; slot += 2u)
        if (recomp_costume_loaded(slot, &costume) &&
            physical(index_data) - physical(costume.xpr) < costume.header_size) check.slot = slot;
    if (!recomp_costume_loaded(check.slot, &costume)) return;
    if (!check.started || swap != check.present) {
        check.present = swap;
        next_present(&costume);
        check.started = true;
    }
    if (check.done || !check.last_fighting) return;

    const uint32_t base = physical(costume.xpr), index_at = physical(index_data) - base;
    const uint32_t vertex_at = physical(vertex_data) - base;
    if (index_at >= costume.header_size) return;
    ++check.fight_draws;
    ++check.present_draws;

    /* The part whose record the list follows. */
    uint32_t part = MAX_OBJECTS, record = 0u;
    for (uint32_t i = 0u; i < MAX_OBJECTS; ++i) {
        const uint32_t object = *recomp_memory_u32(OBJECTS + OBJECTS_STRIDE * check.slot + 4u * i);
        if (object == 0u) break;
        const uint32_t at = physical(object) - base;
        if (at <= index_at && at >= record) { part = i; record = at; }
    }
    if (part == MAX_OBJECTS) {
        ++check.unknown_part;
        fault("unknown-part", part, index_data, vertex_data, count, 0u, 0u, nowhere, 0.0f);
        return;
    }
    check.drawn[part] = 1u;
    uint32_t limit = 0u;
    for (uint32_t pair = 0u; pair < 4u; ++pair) {
        const uint32_t vertices = *recomp_memory_u32(costume.xpr + record + 0x10u + 0x10u * pair);
        const uint32_t buffer = *recomp_memory_u32(costume.xpr + record + 0x14u + 0x10u * pair);
        if (vertices == 0u || buffer == 0u) continue;
        if (physical(*recomp_memory_u32(buffer + 4u)) - base == vertex_at) limit = vertices;
    }
    if (limit == 0u || vertex_at >= costume.total_size || limit > (costume.total_size - vertex_at) / stride) {
        ++check.foreign_vertices;
        fault("foreign-vertices", part, index_data, vertex_data, count, 0u, limit, nowhere, 0.0f);
        return;
    }

    /* Skinned seams and cloth: the game rewrites their vertices every frame. */
    if (check.vertex_hash[part] == 0u || (check.finish != 0u && !check.moved[part])) {
        const uint8_t *bytes = recomp_memory(vertex_data, limit * stride);
        uint32_t hash = 2166136261u;
        for (uint32_t i = 0u; i < limit * stride; ++i) hash = (hash ^ bytes[i]) * 16777619u;
        if (check.vertex_hash[part] == 0u) check.vertex_hash[part] = hash | 1u;
        else if (check.vertex_hash[part] != (hash | 1u)) check.moved[part] = 1u;
    }

    /* A shadow volume's matrix lays its x and y along the ground and runs its z
       along the light, at less than half a body part's unit length, so its
       vertices belong to no bone. */
    const float z_row = world[8] * world[8] + world[9] * world[9] + world[10] * world[10];
    const bool shadow = z_row < 0.5f;

    float bones[BONE_COUNT][3];
    for (unsigned i = 0u; i < BONE_COUNT; ++i) memcpy(bones[i], bone(i) + 12, sizeof bones[i]);
    uint32_t far_index = 0u, far_count = 0u;
    float far_at[3] = {0}, far_distance = 0.0f, closest = FLT_MAX;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t index = indices[i];
        if (index >= limit) {
            ++check.bad_index;
            fault("index", part, index_data, vertex_data, count, index, limit, nowhere, 0.0f);
            continue;
        }
        float p[3], at[3], nearest = FLT_MAX;
        memcpy(p, recomp_memory(vertex_data + index * stride, sizeof p), sizeof p);
        for (unsigned lane = 0u; lane < 3u; ++lane)
            at[lane] = p[0] * world[lane] + p[1] * world[4u + lane] + p[2] * world[8u + lane] + world[12u + lane];
        if (!isfinite(at[0]) || !isfinite(at[1]) || !isfinite(at[2])) {
            ++check.garbage;
            fault("garbage", part, index_data, vertex_data, count, index, limit, p, 0.0f);
            continue;
        }
        if (shadow) continue;
        for (unsigned b = 0u; b < BONE_COUNT; ++b) {
            const float x = at[0] - bones[b][0], y = at[1] - bones[b][1], z = at[2] - bones[b][2];
            const float square = x * x + y * y + z * z;
            if (square < nearest) nearest = square;
        }
        nearest = sqrtf(nearest);
        if (nearest < closest) closest = nearest;
        if (nearest > far_distance) {
            far_distance = nearest;
            far_index = index;
            memcpy(far_at, at, sizeof far_at);
        }
        far_count += nearest > FAR_LIMIT;
    }
    /* A hit knocks off glasses and hats: from then on a whole draw may leave
       the body. A draw stretched away from it keeps vertices near a bone. */
    if (far_count != 0u && closest > 0.5f * FAR_LIMIT && check.due[SHOT_HIT] != 0u) {
        ++check.dropped;
        return;
    }
    if (far_distance > check.farthest) {
        check.farthest = far_distance;
        check.farthest_part = part;
    }
    if (far_count != 0u) {
        check.far_vertices += far_count;
        fault("far", part, index_data, vertex_data, count, far_index, limit, far_at, far_distance);
    }
}
