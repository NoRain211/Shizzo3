#include "costume_pages.h"

#include <string.h>

void costume_tables_reset(CostumeTables *tables)
{
    memset(tables, 0, sizeof *tables);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void costume_tables_add(CostumeTables *tables, unsigned prefix, const char *name)
{
    if (prefix >= COSTUME_PREFIXES || strlen(name) < 5) return;
    int high = hex_digit(name[3]), low = hex_digit(name[4]);
    /* The game reads the key with "%2X"; a name without one has no slot. */
    if (high < 0 || low < 0) return;
    const char *dot = strchr(name, '.');
    bool xpr = dot != NULL && strcmp(dot + 1, "xpr") == 0;
    bool cat = dot != NULL && strcmp(dot + 1, "cat") == 0;
    if (!xpr && !cat) return;

    uint8_t key = (uint8_t)(high << 4 | low);
    CostumeSlot *slots = tables->slots[prefix];
    unsigned *count = &tables->slot_count[prefix];
    unsigned i = 0;
    while (i < *count && slots[i].key != key) ++i;
    if (i == *count) {
        if (*count == COSTUME_MAX) return;
        slots[i] = (CostumeSlot){key, -1, -1};
        ++*count;
    }
    /* A second file for the same half (kas0Aold.xpr after kas0A.xpr) replaces
       the first in its entry, so names never outnumber the slot halves the
       table is sized for. */
    int16_t half = xpr ? slots[i].xpr : slots[i].cat;
    unsigned index = half >= 0 ? (unsigned)half : tables->name_count++;
    strncpy(tables->names[index], name, COSTUME_NAME_SIZE - 1);
    tables->names[index][COSTUME_NAME_SIZE - 1] = '\0';
    if (xpr) slots[i].xpr = (int16_t)index; else slots[i].cat = (int16_t)index;
}

unsigned costume_tables_count(const CostumeTables *tables, unsigned prefix)
{
    if (prefix >= COSTUME_PREFIXES) return 0;
    unsigned complete = 0;
    for (unsigned i = 0; i < tables->slot_count[prefix]; ++i) {
        const CostumeSlot *slot = &tables->slots[prefix][i];
        if (slot->xpr >= 0 && slot->cat >= 0) ++complete;
    }
    return complete;
}

bool costume_tables_get(const CostumeTables *tables, unsigned prefix, unsigned index,
    const char **xpr, const char **cat)
{
    if (prefix >= COSTUME_PREFIXES) return false;
    for (unsigned i = 0; i < tables->slot_count[prefix]; ++i) {
        const CostumeSlot *slot = &tables->slots[prefix][i];
        if (slot->xpr < 0 || slot->cat < 0) continue;
        if (index-- == 0) {
            *xpr = tables->names[slot->xpr];
            *cat = tables->names[slot->cat];
            return true;
        }
    }
    return false;
}

enum { VERTEX_BUFFER = 0x00000u, TEXTURE = 0x40000u, VERTEX_SIZE = 32u };

static uint32_t get32(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

/* The next resource record from *at, as the game's registration (USA
   0x80f10, Japan 0x86f90) walks them: its offset, and its type; 0 past the
   last. The model block (0x80000000) carries its own size and is skipped;
   *model gets its offset. */
static uint32_t next_resource(const uint8_t *bytes, uint32_t header_size, uint32_t *at,
    uint32_t *type, uint32_t *model)
{
    while (*at + 8u <= header_size) {
        const uint32_t record = *at, common = get32(bytes + record);
        if (common == 0x80000000u) {
            const uint32_t size = get32(bytes + record + 4u);
            if (size > header_size - record - 8u) return 0u;
            *model = record + 8u;
            *at = record + 8u + size;
            continue;
        }
        *type = common & 0x70000u;
        const uint32_t size = *type == VERTEX_BUFFER ? 12u : *type == TEXTURE ? 20u : 0u;
        if (size == 0u || size > header_size - record) return 0u;
        *at = record + size;
        return record;
    }
    return 0u;
}

const char *costume_xpr_problem(const uint8_t *bytes, uint32_t size)
{
    if (size < 0x28u || get32(bytes) != 0x30525058u) return "is not an XPR0 file";
    const uint32_t total = get32(bytes + 4u), header_size = get32(bytes + 8u);
    if (total > size || header_size > total || header_size < 0x28u) return "is cut short";
    uint32_t at = 0xcu, type = 0u, model = 0u, record, buffers = 0u, textures = 0u;
    while ((record = next_resource(bytes, header_size, &at, &type, &model)) != 0u) {
        if (get32(bytes + record + 4u) >= total - header_size) return "has data past its end";
        if (type == TEXTURE) ++textures; else ++buffers;
    }
    if (model == 0u) return "has no model";
    if (textures > COSTUME_MAX_TEXTURES) return "has more than 256 textures";
    if (buffers > COSTUME_MAX_VERTEX_BUFFERS) return "has more than 512 vertex buffers";
    /* The model block: a tag, the object count at 4, and from 0x14 each
       object's offset from 0x14 before the block. */
    if (header_size - model < 0x14u) return "has no model";
    const uint32_t objects = get32(bytes + model + 4u), base = model - 0x14u;
    if (objects > COSTUME_MAX_OBJECTS) return "has more than 127 objects";
    if (objects > (header_size - model - 0x14u) / 4u) return "is cut short";
    uint32_t buffer_at = 0xcu, ignored, index_lists = 0u;
    for (uint32_t i = 0u; i < objects; ++i) {
        const uint32_t offset = get32(bytes + model + 0x14u + 4u * i);
        if (offset > header_size - base || header_size - base - offset < 0x60u) return "has an object past its header";
        const uint8_t *object = bytes + base + offset;
        for (uint32_t pair = 0u; pair < 4u; ++pair) {
            const uint32_t vertices = get32(object + 0x10u + 0x10u * pair);
            const uint32_t indices = get32(object + 0x18u + 0x10u * pair);
            if (vertices != 0u) {
                /* Vertex lists take the file's vertex buffers in turn. */
                do record = next_resource(bytes, header_size, &buffer_at, &type, &ignored);
                while (record != 0u && type != VERTEX_BUFFER);
                if (record == 0u) return "has fewer vertex buffers than its objects use";
                if (vertices > (total - header_size - get32(bytes + record + 4u)) / VERTEX_SIZE)
                    return "has vertices past its end";
            }
            if (indices != 0u) {
                const uint32_t list = get32(object + 0x1cu + 0x10u * pair);
                if (list > header_size - base || indices > (header_size - base - list) / 2u)
                    return "has indices past its header";
                ++index_lists;
            }
        }
        /* Its material blocks, up to a zero: a marker, the size in dwords, and
           at 0x68 the texture stages, each 16 bytes with its texture first
           (0x888 for none). The game clears the stage after the last, and the
           device has four. */
        uint32_t block = base + offset + 0x60u;
        while (header_size - block >= 4u && get32(bytes + block) != 0u) {
            if (header_size - block < 0x74u) return "has a damaged material";
            const uint32_t dwords = get32(bytes + block + 4u), stages = get32(bytes + block + 0x68u);
            if (stages > COSTUME_MAX_STAGES) return "has a material with more than 3 textures";
            if (dwords < 0x1du || dwords < 0x1bu + 4u * stages || dwords > (header_size - block) / 4u)
                return "has a damaged material";
            for (uint32_t stage = 0u; stage < stages; ++stage) {
                const uint32_t texture = get32(bytes + block + 0x6cu + 16u * stage);
                if (texture >= textures && texture != 0x888u) return "has a material without its texture";
            }
            block += 4u * dwords;
        }
        if (header_size - block < 4u) return "has a damaged material";
    }
    if (index_lists > COSTUME_MAX_INDEX_BUFFERS) return "has more than 512 index lists";
    return NULL;
}

/* The .cat's sections. The game follows the offsets below unchecked, and writes
   through most as it loads the file. `room` is the file from the section's
   start on, at least 4 bytes. The vertices and numbers that the offsets lead to
   are not checked. */

/* Whether a record has `count` offsets from +first on, each in the file or 0. */
static bool offsets_fit(const uint8_t *section, uint32_t room, uint32_t record, uint32_t first, uint32_t count)
{
    if (record > room || room - record < first + 4u * count) return false;
    for (uint32_t i = 0u; i < count; ++i)
        if (get32(section + record + first + 4u * i) > room - 4u) return false;
    return true;
}

/* Kinds up to a 0; 1, 3 and 4 have an offset (USA 0x46820). The entries of a
   damaged file can all lead to one long list, which must not be read again for
   each: a script has its end if the section's last 0xff is not before it, and
   the lists of kind 4 share `room` steps, four for each word there is. */
static bool object_lists_fit(const uint8_t *section, uint32_t room)
{
    uint32_t scripts_end = room, steps = room;
    while (scripts_end != 0u && section[scripts_end - 1u] != 0xffu) --scripts_end;
    for (uint32_t at = 4u; at <= room - 4u; at += 4u) {
        const uint32_t kind = get32(section + at);
        if (kind == 0u) return true;
        if (kind != 1u && kind != 3u && kind != 4u) continue;
        if (!offsets_fit(section, room, at, 4u, 1u)) return false;
        at += 4u;
        uint32_t list = get32(section + at);
        if (kind == 1u && list >= scripts_end) return false;
        for (; kind == 4u && get32(section + list) != 0u; list += 4u)
            if (steps-- == 0u || !offsets_fit(section, room, list, 0u, 2u)) return false;
    }
    return false;
}

static bool normal_chain_fits(const uint8_t *section, uint32_t room, uint32_t chain)
{
    return chain == 0u || offsets_fit(section, room, chain, 4u, 5u);
}

/* (kind, offset) pairs up to kind 0xff; 0xfe is another record of the kind
   before it, or -1 (USA 0x42240 and 0x3f060, docs/doa2u-physics.md). The game
   follows no offsets in the records of kinds 0 and 3. */
static bool soft_bodies_fit(const uint8_t *section, uint32_t room)
{
    static const struct { uint8_t kind, first, count, chain; } records[] = {
        {1u, 0x48u, 7u, 0x5cu}, {2u, 0x34u, 10u, 0x4cu}, {4u, 0x38u, 11u, 0x50u}, {5u, 0x1cu, 6u, 0x28u},
        {0xfau, 8u, 1u, 0u}, {0xfbu, 4u, 1u, 4u}};
    uint8_t kind = 0xffu;
    for (uint32_t at = 0u; at <= room - 4u; at += 8u) {
        if (section[at] == 0xffu) return true;
        if (room - at < 8u) return false;
        const uint32_t record = get32(section + at + 4u);
        if (section[at] != 0xfeu) kind = section[at];
        else if (kind == 0xffu) return false;
        else if (record == 0xffffffffu) continue;
        if (record > room - 4u) return false;
        for (unsigned i = 0u; i < sizeof records / sizeof *records; ++i) {
            if (records[i].kind != kind) continue;
            if (record == 0u || !offsets_fit(section, room, record, records[i].first, records[i].count)) return false;
            if (records[i].chain != 0u && !normal_chain_fits(section, room, get32(section + record + records[i].chain)))
                return false;
            const uint32_t second_pass = kind == 1u ? get32(section + record + 0x60u) : 0u;
            if (second_pass != 0u && (!offsets_fit(section, room, second_pass, 0u, 5u) ||
                !normal_chain_fits(section, room, get32(section + second_pass + 0x10u)))) return false;
        }
    }
    return false;
}

/* One block, or LNK\0 and two: a count, then offsets from the block, negative
   for none (USA 0x4b920). */
static bool shapes_fit(const uint8_t *section, uint32_t room)
{
    const bool linked = get32(section) == 0x004b4e4cu;
    if (linked && (room < 0x18u || get32(section + 8u) < 2u)) return false;
    for (uint32_t i = 0u; i < (linked ? 2u : 1u); ++i) {
        const uint32_t block = linked ? get32(section + 0x10u + 4u * i) : 0u;
        if (block > room - 4u) return false;
        const uint32_t count = get32(section + block);
        if (count > (room - block - 4u) / 4u) return false;
        for (uint32_t entry = 1u; entry <= count; ++entry) {
            const uint32_t offset = get32(section + block + 4u * entry);
            if (offset < 0x80000000u && offset > room - block - 4u) return false;
        }
    }
    return true;
}

/* Up to 16 records, ended by a 0: two offsets, four bytes, and two more
   offsets that the last byte switches on (USA 0x4f4b9). */
static bool joints_fit(const uint8_t *section, uint32_t room)
{
    for (uint32_t i = 0u; i < 16u; ++i) {
        if (4u * i > room - 4u) return false;
        const uint32_t record = get32(section + 4u * i);
        if (record == 0u) return true;
        if (record > room || room - record < 0xcu || !offsets_fit(section, room, record, 0u, 2u)) return false;
        const uint8_t flags = section[record + 0xbu];
        if ((flags & 0x10u) != 0u && !offsets_fit(section, room, record, 0xcu, 1u)) return false;
        if ((flags & 0x20u) != 0u && !offsets_fit(section, room, record, 0x10u, 1u)) return false;
    }
    return true;
}

const char *costume_cat_problem(const uint8_t *bytes, uint32_t size)
{
    static bool (*const section_fits[4])(const uint8_t *, uint32_t) = {
        object_lists_fit, soft_bodies_fit, shapes_fit, joints_fit};
    enum { HEADER = 0x14 };
    if (size < HEADER + 4u) return "has a .cat that is cut short";
    /* The offsets as the game decodes them (USA 0x46b40): a disc file hides
       them with a key from word 0, which is 1 in a plain file. All but the
       first may be 0, for none. */
    const bool plain = get32(bytes + 4u) == HEADER;
    uint32_t key = plain ? 0u : get32(bytes) >> 5;
    if (plain && get32(bytes) != 1u) return "has a .cat that is damaged or another game's";
    for (uint32_t i = 0u; i < 4u; ++i, key = key * 5u / 7u) {
        const uint32_t offset = get32(bytes + 4u + 4u * i) ^ key;
        if (i == 0u ? offset != HEADER : offset != 0u && (offset < HEADER || offset > size - 4u))
            return "has a .cat that is damaged or another game's";
        if (offset != 0u && !section_fits[i](bytes + offset, size - offset)) return "has a .cat that is damaged";
    }
    return NULL;
}

unsigned costume_xpr_raise(uint8_t *bytes, uint32_t header_size, uint32_t offset)
{
    uint32_t at = 0xcu, type = 0u, model = 0u, record;
    unsigned count = 0u;
    while ((record = next_resource(bytes, header_size, &at, &type, &model)) != 0u) {
        const uint32_t data = get32(bytes + record + 4u) + offset;
        memcpy(bytes + record + 4u, &data, sizeof data);
        ++count;
    }
    return count;
}

void costume_page_rows(unsigned rows, unsigned selected, unsigned *first, unsigned *count)
{
    if (selected >= rows) selected = 0;
    *first = selected / COSTUME_PAGE_ROWS * COSTUME_PAGE_ROWS;
    *count = rows - *first < COSTUME_PAGE_ROWS ? rows - *first : COSTUME_PAGE_ROWS;
}

unsigned costume_page_flip(unsigned rows, unsigned selected, int step)
{
    unsigned pages = (rows + COSTUME_PAGE_ROWS - 1) / COSTUME_PAGE_ROWS;
    if (pages < 2 || selected >= rows) return selected;
    unsigned page = selected / COSTUME_PAGE_ROWS;
    page = (page + pages + (step < 0 ? pages - 1 : 1)) % pages;
    unsigned target = page * COSTUME_PAGE_ROWS + selected % COSTUME_PAGE_ROWS;
    return target < rows ? target : rows - 1;
}

bool costume_row_locked(unsigned variants, bool opponent_on_row, unsigned variants_held)
{
    if (variants < 2) return opponent_on_row || variants_held > 0;
    return variants_held >= variants;
}
