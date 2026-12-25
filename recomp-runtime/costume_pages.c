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

enum { VERTEX_BUFFER = 0x00000u, TEXTURE = 0x40000u };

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
    uint32_t vertex_lists = 0u, index_lists = 0u;
    for (uint32_t i = 0u; i < objects; ++i) {
        const uint32_t offset = get32(bytes + model + 0x14u + 4u * i);
        if (offset > header_size - base || header_size - base - offset < 0x60u) return "has an object past its header";
        const uint8_t *object = bytes + base + offset;
        for (uint32_t pair = 0u; pair < 4u; ++pair) {
            vertex_lists += get32(object + 0x10u + 0x10u * pair) != 0u;
            index_lists += get32(object + 0x18u + 0x10u * pair) != 0u;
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
    if (vertex_lists > buffers) return "has fewer vertex buffers than its objects use";
    if (index_lists > COSTUME_MAX_INDEX_BUFFERS) return "has more than 512 index lists";
    return NULL;
}

const char *costume_cat_problem(const uint8_t *bytes, uint32_t size)
{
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
