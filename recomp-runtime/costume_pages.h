#ifndef DOA3_COSTUME_PAGES_H
#define DOA3_COSTUME_PAGES_H

#include <stdbool.h>
#include <stdint.h>

/* The game's save-folder costumes, held by the runtime instead of the game's
   7-per-character table, and the select menu's pages of 9 rows
   (docs/doa3-costumes.md). */

enum {
    COSTUME_PREFIXES = 19,   /* the scan's character prefixes */
    COSTUME_MAX = 64,        /* IDs 0x40-0x7f: the menu's signed-byte maths */
    COSTUME_NAMES = COSTUME_PREFIXES * COSTUME_MAX * 2, /* an .xpr and a .cat each */
    COSTUME_NAME_SIZE = 16,  /* the game's name table entries */
    COSTUME_PAGE_ROWS = 9,   /* the rows the portrait panel holds */
};

/* Each player's model buffers, and what the game's per-player tables hold
   ("Size limits" in docs/doa3-costumes.md). A file over its buffer goes into
   the player's block of memory above the game's 64 MiB instead. */
enum {
    COSTUME_BUFFER_XPR = 0x00200000,
    COSTUME_BUFFER_CAT = 0x00080000,
    COSTUME_BUFFER_CAT_OFFSET = 0x00218000, /* from the .xpr buffer */
    COSTUME_BLOCK_XPR = 0x00c00000,
    COSTUME_BLOCK_CAT = 0x00400000,
    COSTUME_BLOCK_SIZE = COSTUME_BLOCK_XPR + COSTUME_BLOCK_CAT,
    COSTUME_MAX_OBJECTS = 127,
    COSTUME_MAX_TEXTURES = 256,
    COSTUME_MAX_VERTEX_BUFFERS = 512,
    COSTUME_MAX_INDEX_BUFFERS = 512,
    COSTUME_MAX_STAGES = 3,
};

typedef struct {
    uint8_t key;             /* the two hex digits after the prefix */
    int16_t xpr, cat;        /* file indices, -1 until found */
} CostumeSlot;

typedef struct {
    char name[COSTUME_NAME_SIZE];
    uint32_t size;           /* bytes, as the scan saw it */
} CostumeFile;

typedef struct {
    CostumeFile files[COSTUME_NAMES];
    unsigned file_count;
    CostumeSlot slots[COSTUME_PREFIXES][COSTUME_MAX];
    unsigned slot_count[COSTUME_PREFIXES];
} CostumeTables;

void costume_tables_reset(CostumeTables *tables);
/* Adds a file the scan found for a prefix, as the game does: the first
   COSTUME_MAX distinct keys in folder order get a slot, later ones are
   dropped, and a key needs both its .xpr and .cat to count. */
void costume_tables_add(CostumeTables *tables, unsigned prefix, const char *name, uint32_t size);
/* The costumes with both files, in slot order. */
unsigned costume_tables_count(const CostumeTables *tables, unsigned prefix);
/* The index'th complete costume's files; false past the count. */
bool costume_tables_get(const CostumeTables *tables, unsigned prefix, unsigned index,
    const CostumeFile **xpr, const CostumeFile **cat);

/* NULL when the game's tables can hold the model a costume's .xpr describes,
   or what is wrong with it. bytes holds the file as read, unregistered. */
const char *costume_xpr_problem(const uint8_t *bytes, uint32_t size);
/* The same for its .cat: the game follows the four section offsets unchecked. */
const char *costume_cat_problem(const uint8_t *bytes, uint32_t size);
/* The game's D3DResource_Register keeps 26 bits of a resource's address. For
   a registered .xpr held above the game's 64 MiB, adds the offset it cut from
   every vertex buffer and texture, and returns how many there are. */
unsigned costume_xpr_raise(uint8_t *bytes, uint32_t header_size, uint32_t offset);

/* The rows a menu of `rows` shows around the selected row: first and the
   count, at most COSTUME_PAGE_ROWS. */
void costume_page_rows(unsigned rows, unsigned selected, unsigned *first, unsigned *count);
/* The row Left (step -1) or Right (+1) moves the selection to: the same
   place on the previous or next page, wrapping, and the last row if that
   page is shorter. A menu of one page keeps its row. */
unsigned costume_page_flip(unsigned rows, unsigned selected, int step);

/* Whether the select menu keeps a player off a costume row, for mirror
   matches. A row of one costume closes once an opponent stands on or holds
   it, as in the game. A row of several variants (colour swaps) stays open
   until opponents hold all of them: the player picks a free one by button,
   and the confirm refuses a variant an opponent holds. */
bool costume_row_locked(unsigned variants, bool opponent_on_row, unsigned variants_held);

#endif
