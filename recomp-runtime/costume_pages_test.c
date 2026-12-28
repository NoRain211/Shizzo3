#include "costume_pages.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

static CostumeTables tables;

static uint8_t xpr_file[0x40000];

static uint32_t get(uint32_t at)
{
    uint32_t value;
    memcpy(&value, xpr_file + at, sizeof value);
    return value;
}

static void put(uint32_t at, uint32_t value) { memcpy(xpr_file + at, &value, sizeof value); }

enum { MATERIAL_DWORDS = 0x2b, OBJECT_SIZE = 0x60 + 4 * MATERIAL_DWORDS + 4 };

/* An .xpr of empty objects, each with a vertex buffer, an index list and one
   material without textures but with room for four, and textures of 128
   bytes. Returns its size; *resources is the first record after the model
   block. */
static uint32_t make_xpr(uint32_t objects, uint32_t textures, uint32_t *resources)
{
    memset(xpr_file, 0, sizeof xpr_file);
    const uint32_t model = 0x14u, first = model + 0x14u + 4u * objects;
    put(0u, 0x30525058u);
    put(0xcu, 0x80000000u);
    put(0x10u, first + OBJECT_SIZE * objects - model);
    put(model, 0x004c444du);
    put(model + 4u, objects);
    for (uint32_t i = 0u; i < objects; ++i) {
        const uint32_t object = first + OBJECT_SIZE * i;
        put(model + 0x14u + 4u * i, object); /* from 0x14 before the block */
        put(object + 0x10u, 3u);
        put(object + 0x18u, 3u);
        put(object + 0x60u, 0x80000000u);
        put(object + 0x64u, MATERIAL_DWORDS);
    }
    uint32_t at = first + OBJECT_SIZE * objects;
    *resources = at;
    for (uint32_t i = 0u; i < objects; ++i, at += 12u) {
        put(at, 0x00800001u);
        put(at + 4u, i * 32u);
    }
    for (uint32_t i = 0u; i < textures; ++i, at += 20u) {
        put(at, 0x00840001u);
        put(at + 4u, objects * 32u + i * 128u);
    }
    put(at, 0xffffffffu);
    const uint32_t header = (at + 0x7ffu) & ~0x7ffu, total = header + objects * 32u + textures * 128u;
    put(4u, total);
    put(8u, header);
    return total;
}

static bool problem_is(uint32_t size, const char *expected)
{
    const char *problem = costume_xpr_problem(xpr_file, size);
    return expected == NULL ? problem == NULL : problem != NULL && strcmp(problem, expected) == 0;
}

/* A .cat with something in every section. Each word that the game follows as
   an offset, and each end mark, is then broken in turn. */
static void check_cat_sections(void)
{
    enum { LISTS = 0x14, BODIES = 0x40, SHAPES = 0x180, JOINTS = 0x1c0, SIZE = 0x200 };
    static const struct { uint32_t at, value; } words[] = {
        {0u, 1u}, {4u, LISTS}, {8u, BODIES}, {0xcu, SHAPES}, {0x10u, JOINTS},
        /* Lists: a script, and two overrides behind a list of their own. */
        {LISTS, 0x100u}, {LISTS + 4u, 1u}, {LISTS + 8u, 0x18u}, {LISTS + 0xcu, 4u}, {LISTS + 0x10u, 0x1cu},
        {LISTS + 0x18u, 0xff0100feu}, {LISTS + 0x1cu, 0x18u},
        /* A strand with a second pass, its variant "no change", and a sheet. */
        {BODIES, 1u}, {BODIES + 4u, 0x20u}, {BODIES + 8u, 0xfeu}, {BODIES + 0xcu, 0xffffffffu},
        {BODIES + 0x10u, 2u}, {BODIES + 0x14u, 0xa0u}, {BODIES + 0x18u, 0xffu},
        {BODIES + 0x20u + 0x48u, 0x100u}, {BODIES + 0x20u + 0x5cu, 0x100u}, {BODIES + 0x20u + 0x60u, 0x84u},
        {BODIES + 0x84u + 0x10u, 0x100u}, {BODIES + 0xa0u + 0x58u, 0x100u}, {BODIES + 0x100u + 0x14u, 0x100u},
        /* Shapes: two blocks, the first with an entry switched off. */
        {SHAPES, 0x004b4e4cu}, {SHAPES + 8u, 2u}, {SHAPES + 0x10u, 0x18u}, {SHAPES + 0x14u, 0x24u},
        {SHAPES + 0x18u, 2u}, {SHAPES + 0x1cu, 0xffffffffu}, {SHAPES + 0x20u, 0xcu}, {SHAPES + 0x24u, 0u},
        /* A joint that copies another object's vertices. */
        {JOINTS, 8u}, {JOINTS + 8u, 0x20u}, {JOINTS + 0xcu, 0x20u}, {JOINTS + 0x10u, 0x10000000u},
        {JOINTS + 0x14u, 0x20u},
    };
    static const struct { uint32_t at, value; const char *what; } breaks[] = {
        {LISTS + 8u, 0x1000u, "a script outside the file"},
        {LISTS + 0x10u, 0x1000u, "a list outside the file"},
        {LISTS + 0x1cu, 0x1000u, "a list's entry outside the file"},
        {BODIES + 4u, 0x1000u, "a strand outside the file"},
        {BODIES + 4u, 0x1a0u, "a strand cut by the file's end"},
        {BODIES + 4u, 0u, "a strand without a record"},
        {BODIES, 0xfeu, "a variant of nothing"},
        {BODIES + 0xcu, 0x1000u, "a strand's variant outside the file"},
        {BODIES + 0x20u + 0x48u, 0x1000u, "a strand's list outside the file"},
        {BODIES + 0x20u + 0x5cu, 0x1b0u, "a normal chain cut by the file's end"},
        {BODIES + 0x20u + 0x60u, 0x1000u, "a second pass outside the file"},
        {BODIES + 0x84u + 0x10u, 0x1b0u, "a second pass's normal chain cut by the file's end"},
        {BODIES + 0xa0u + 0x58u, 0x1000u, "a sheet's list outside the file"},
        {BODIES + 0x100u + 0x14u, 0x1000u, "a normal chain's list outside the file"},
        {SHAPES + 8u, 1u, "shapes without poses"},
        {SHAPES + 0x14u, 0x1000u, "poses outside the file"},
        {SHAPES + 0x18u, 0x1000u, "more shapes than the file holds"},
        {SHAPES + 0x20u, 0x1000u, "a shape outside the file"},
        {JOINTS, 0x1000u, "a joint outside the file"},
        {JOINTS + 0xcu, 0x1000u, "a joint's rows outside the file"},
        {JOINTS + 0x14u, 0x1000u, "a joint's copied vertices outside the file"},
    };
    uint8_t cat[SIZE];
    memset(cat, 0, sizeof cat);
    for (unsigned i = 0u; i < sizeof words / sizeof *words; ++i) memcpy(cat + words[i].at, &words[i].value, 4u);
    check(costume_cat_problem(cat, SIZE) == NULL, "a .cat with every section loads");
    for (unsigned i = 0u; i < sizeof breaks / sizeof *breaks; ++i) {
        uint8_t broken[SIZE];
        memcpy(broken, cat, sizeof broken);
        memcpy(broken + breaks[i].at, &breaks[i].value, 4u);
        const char *problem = costume_cat_problem(broken, SIZE);
        check(problem != NULL && strcmp(problem, "has a .cat that is damaged") == 0, breaks[i].what);
    }

    /* The soft bodies start 4 bytes before the end: no room for an entry or its end. */
    static const uint32_t cut[7] = {1u, 0x14u, 0x18u, 0u, 0u, 0u, 1u};
    check(costume_cat_problem((const uint8_t *)cut, sizeof cut) != NULL, "soft bodies without an end are refused");

    /* 509 entries that all lead to the same list of 1023 offsets. */
    static uint32_t shared[0x800] = {1u, 0x14u};
    for (unsigned i = 6u; i + 2u < 0x400u; i += 2u) { shared[i] = 4u; shared[i + 1u] = 0x1000u - 0x14u; }
    for (unsigned i = 0x400u; i < 0x7ffu; ++i) shared[i] = 4u;
    check(costume_cat_problem((const uint8_t *)shared, sizeof shared) != NULL, "a long list is not read for every entry");
}

static void check_models(void)
{
    uint32_t resources, size = make_xpr(127u, 256u, &resources);
    check(problem_is(size, NULL), "a model that fills the game's tables loads");
    check(problem_is(size - 1u, "is cut short"), "a file shorter than its header says is refused");
    put(resources + 4u, get(4u));
    check(problem_is(size, "has data past its end"), "a resource past the file is refused");
    size = make_xpr(128u, 1u, &resources);
    check(problem_is(size, "has more than 127 objects"), "a 128th object would end no list");
    size = make_xpr(2u, 257u, &resources);
    check(problem_is(size, "has more than 256 textures"), "a 257th texture is the next player's");
    size = make_xpr(2u, 1u, &resources);
    put(0x14u + 0x14u, get(8u) + 0x100u);
    check(problem_is(size, "has an object past its header"), "an object outside the header is refused");
    size = make_xpr(2u, 1u, &resources);
    put(0x14u + 0x14u + 8u + 0x20u, 3u); /* a second vertex list on the first object */
    check(problem_is(size, "has fewer vertex buffers than its objects use"), "every vertex list needs a buffer");
    size = make_xpr(2u, 1u, &resources);
    const uint32_t object = 0x14u + 0x14u + 8u, last = object + OBJECT_SIZE;
    put(last + 0x10u, 5u); /* its 32 bytes, and the texture's 128 after them */
    check(problem_is(size, NULL), "vertices up to the file's end load");
    put(last + 0x10u, 6u);
    check(problem_is(size, "has vertices past its end"), "a vertex past the file is refused");
    put(last + 0x10u, 0xffffffffu);
    check(problem_is(size, "has vertices past its end"), "a vertex count that overflows is refused");
    size = make_xpr(2u, 1u, &resources);
    put(object + 0x1cu, get(8u) - 6u);
    check(problem_is(size, NULL), "indices up to the header's end load");
    put(object + 0x18u, 4u);
    check(problem_is(size, "has indices past its header"), "an index past the header is refused");
    put(object + 0x1cu, 0xfffffff0u);
    check(problem_is(size, "has indices past its header"), "an index list outside the file is refused");
    size = make_xpr(2u, 1u, &resources);
    const uint32_t material = 0x14u + 0x14u + 8u + 0x60u;
    put(material + 0x68u, 3u);
    check(problem_is(size, NULL), "three textures load");
    put(material + 0x68u, 4u);
    check(problem_is(size, "has a material with more than 3 textures"), "a fourth texture stops the game");
    put(material + 0x68u, 1u);
    put(material + 0x6cu, 0x888u);
    check(problem_is(size, NULL), "a stage without a texture loads");
    put(material + 0x6cu, 1u);
    check(problem_is(size, "has a material without its texture"), "a texture the file lacks is refused");
    put(material + 0x68u, 0u);
    put(material + 4u, get(8u));
    check(problem_is(size, "has a damaged material"), "a material past the header is refused");
    put(material, 1u);
    put(material + 4u, 0u);
    check(problem_is(size, "has a damaged material"), "a material the game would never step past is refused");
    put(0u, 0u);
    check(problem_is(size, "is not an XPR0 file"), "another file is refused");

    make_xpr(2u, 1u, &resources);
    check(problem_is(0u, "is not an XPR0 file"), "an empty file is refused");
    put(8u, 0x20u);
    check(problem_is(get(4u), "is cut short"), "a header without a model block is refused");

    uint8_t cat[0x40] = {1};
    uint32_t offsets[4] = {0x14u, 0x20u, 0u, 0x30u};
    memcpy(cat + 4, offsets, sizeof offsets);
    cat[0x20] = 0xff; /* no soft bodies */
    check(costume_cat_problem(cat, sizeof cat) == NULL, "a .cat with plain offsets loads, one of them absent");
    check(costume_cat_problem(cat, 0x30u) != NULL && costume_cat_problem(cat, 0x14u) != NULL &&
          costume_cat_problem(cat, 0u) != NULL, "a cut .cat is refused");
    cat[0] = 0x20;
    check(costume_cat_problem(cat, sizeof cat) != NULL, "a DOA2U .cat is refused");
    const uint32_t word = 0x00012340u;
    memcpy(cat, &word, sizeof word);
    for (uint32_t i = 0u, key = word >> 5; i < 4u; ++i, key = key * 5u / 7u) offsets[i] ^= key;
    memcpy(cat + 4, offsets, sizeof offsets);
    check(costume_cat_problem(cat, sizeof cat) == NULL, "a .cat with hidden offsets loads");
    cat[4] ^= 1u;
    check(costume_cat_problem(cat, sizeof cat) != NULL, "a .cat whose offsets make no sense is refused");
    check_cat_sections();
    /* What the game's registration leaves of a block at 0x85000000: the low
       26 bits. The raise puts bit 26 back on both buffers and the texture. */
    make_xpr(2u, 1u, &resources);
    put(resources + 4u, 0x01000800u);
    put(resources + 16u, 0x01000820u);
    put(resources + 28u, 0x01000840u);
    check(costume_xpr_raise(xpr_file, get(8u), 0x04000000u) == 3u, "every resource is raised");
    check(get(resources + 4u) == 0x05000800u && get(resources + 16u) == 0x05000820u &&
          get(resources + 28u) == 0x05000840u, "raised addresses are above the game's memory");
    check(get(resources) == 0x00800001u && get(resources + 24u) == 0x00840001u, "nothing else changes");
    check(COSTUME_BLOCK_SIZE * 4 == 0x04000000, "four players' blocks fill the memory above the game's");
}

int main(void)
{
    costume_tables_reset(&tables);
    /* Folder order: the pack's kas17 before the Booster Disc's kasa0. */
    costume_tables_add(&tables, 5, "kas17.cat");
    costume_tables_add(&tables, 5, "kas17.xpr");
    costume_tables_add(&tables, 5, "kas18.xpr");      /* no .cat: not counted */
    costume_tables_add(&tables, 5, "kasa0.cat");
    costume_tables_add(&tables, 5, "kasa0.xpr");
    costume_tables_add(&tables, 5, "kasxx.xpr");      /* no hex key */
    costume_tables_add(&tables, 5, "kas19.jpg");      /* neither file */
    check(costume_tables_count(&tables, 5) == 2, "complete costumes count");
    const char *xpr, *cat;
    check(costume_tables_get(&tables, 5, 1, &xpr, &cat) &&
          strcmp(xpr, "kasa0.xpr") == 0 && strcmp(cat, "kasa0.cat") == 0,
          "the second complete costume skips the incomplete kas18");
    check(!costume_tables_get(&tables, 5, 2, &xpr, &cat), "nothing past the count");
    check(costume_tables_count(&tables, 0) == 0, "another prefix is empty");

    /* 64 keys get slots and the 65th is dropped, as the game drops the 8th. */
    costume_tables_reset(&tables);
    char name[16];
    for (unsigned key = 0; key < 70; ++key) {
        snprintf(name, sizeof name, "aya%02X.xpr", key);
        costume_tables_add(&tables, 11, name);
        snprintf(name, sizeof name, "aya%02X.cat", key);
        costume_tables_add(&tables, 11, name);
    }
    check(costume_tables_count(&tables, 11) == COSTUME_MAX, "64 costumes at most");
    check(costume_tables_get(&tables, 11, 63, &xpr, &cat) && strcmp(xpr, "aya3F.xpr") == 0,
          "the 64th costume is the 64th key");

    /* A second file for the same key and extension takes the first's entry. */
    costume_tables_reset(&tables);
    costume_tables_add(&tables, 3, "abc00.xpr");
    costume_tables_add(&tables, 3, "abc00old.xpr");
    costume_tables_add(&tables, 3, "abc00.cat");
    check(tables.name_count == 2, "a duplicate name takes no new entry");
    check(costume_tables_get(&tables, 3, 0, &xpr, &cat) && strcmp(xpr, "abc00old.xpr") == 0,
          "the later file wins");

    /* 64 complete costumes for every prefix fit in the file table. */
    costume_tables_reset(&tables);
    for (unsigned prefix = 0; prefix < COSTUME_PREFIXES; ++prefix)
        for (unsigned key = 0; key < COSTUME_MAX; ++key) {
            snprintf(name, sizeof name, "abc%02X.xpr", key);
            costume_tables_add(&tables, prefix, name);
            snprintf(name, sizeof name, "abc%02X.cat", key);
            costume_tables_add(&tables, prefix, name);
        }
    bool all = true;
    for (unsigned prefix = 0; prefix < COSTUME_PREFIXES; ++prefix)
        all = all && costume_tables_count(&tables, prefix) == COSTUME_MAX;
    check(all, "every prefix holds 64 costumes");
    costume_tables_add(&tables, 18, "abc3Fold.cat");
    check(costume_tables_get(&tables, 18, 63, &xpr, &cat) && strcmp(cat, "abc3Fold.cat") == 0,
          "a later file wins in a full table");

    unsigned first, count;
    costume_page_rows(5, 4, &first, &count);
    check(first == 0 && count == 5, "a short menu is one page");
    costume_page_rows(23, 12, &first, &count);
    check(first == 9 && count == 9, "row 12 is on the second page");
    costume_page_rows(23, 22, &first, &count);
    check(first == 18 && count == 5, "the last page is short");

    check(costume_page_flip(9, 4, 1) == 4, "one page keeps its row");
    check(costume_page_flip(23, 4, 1) == 13, "Right keeps the place on the next page");
    check(costume_page_flip(23, 13, 1) == 22, "a shorter last page takes its last row");
    check(costume_page_flip(23, 20, 1) == 2, "Right wraps to the first page");
    check(costume_page_flip(23, 2, -1) == 20, "Left wraps to the last page");

    check(costume_row_locked(1, true, 0), "an opponent's cursor closes a one-costume row");
    check(costume_row_locked(1, false, 1), "an opponent's pick closes a one-costume row");
    check(!costume_row_locked(1, false, 0), "a free one-costume row is open");
    check(!costume_row_locked(3, true, 1), "a row with free variants stays open to a mirror match");
    check(costume_row_locked(2, false, 2), "a row with every variant held is closed");

    check_models();

    if (failures == 0) printf("costume pages: ok\n");
    return failures != 0;
}
