# DOA2U costumes in DOA3

Status: prototype. Kasumi's `kas00`, picked as costume 4 in Versus, draws as a
whole body in the fight (see [What the fight reads](#what-the-fight-reads)), but
with `kasA0`'s textures and one material per part, so its colours are wrong. A
Dead or Alive Ultimate costume is read from the player's own DOA2U disc,
decrypted, and its geometry is laid into a DOA3 costume file by the bone each
part follows. The DOA3 costume's skeleton, cat and draw plan are kept. Nothing
from either disc is tracked in this repository: `tools/doa2u_costume.py` reads
the disc at run time.

## The disc

DOA2U keeps costumes as named entries in AFS archives, `<chr><NN>.xpr` and
`<chr><NN>.cat` (`kas00` is in `datahdd2.afs`). The archive is `AFS\0`, an
entry count, that many (offset, size) pairs, then a name-table offset and size;
each name record is 48 bytes with the name in the first 32.

Both files are MT19937-encrypted (DOA2.xbe `xpr_bank_decrypt` `0x289e40`, the
CAT variant `0x289de0`, the stream at `0x289da0`). The generator is standard
MT19937 (seeding `1812433253`, standard tempering); each key word is
`mt_next() + 0x31415926` XORed into consecutive little-endian words.

| File | Seed | Range | Stored header |
|---|---|---|---|
| `.xpr` | `word0 ^ 'XPR0'` | `word1 - 12` bytes from offset 12 | `word0` becomes `'XPR0'` |
| `.cat` | `word0 ^ 0x20` | the first nonzero of `word4, word3, word2, word1`, from offset 20 | `word0` becomes `0x20` |

A word 0 that already holds the magic is read as plaintext.

## `.xpr`: the model

The bank is `XPR0`, total size, header size, then resources. The model starts
at 0x14 with `MDL\0`. Both games' object tables use **file** offsets and their
objects start with `OBJ\0`. They differ after that:

| Offset | DOA2U | DOA3 |
|---|---|---|
| 4 | explicit float weight count, 0-3 | zero |
| 8 | 4 (constant) | zero |
| 0xc | index count | vertex count split, two `u16` halves |
| 0x10 | bounding box, four floats | vertex count, the sum of the halves |
| 0x14 | (bounding box continues) | vertex data offset |
| 0x18 | (bounding box continues) | index count |
| 0x1c | (bounding box continues) | index data offset |
| 0x20 | vertex count | reserved, then material blocks |
| 0x24 | vertex data offset | |
| 0x28 | index count | |
| 0x2c | index data offset | |
| 0x30 | zero through 0x9f | |
| 0xa0 | `[0x80000000\|flags]`, `[0x90]`, then 0x90-byte material commands | |

The 0x20-byte vertex is the same in both games when the DOA2U object has no
explicit weights: float3 position, float3 normal, float2 UV. With weights the
DOA2U stride is `32 + 4 * weight_count` (position, weights, normal, UV), so
dropping the weight floats turns one into a DOA3 vertex. Indices are `u16` in
both. A DOA3 object's record and its index list are contiguous: the next object
starts where the list ends.

Geometry offsets in DOA3 point past the `MDL` resource, into the vertex buffers
the XPR lists at its 0x1992c-style table (12-byte entries: a `0x00800001` word,
a header-relative offset, zero).

### Bank layout and growth

`kasA0.xpr` reads as: `XPR0`, the total size, the header size, a flag word, the
resource table's offset, then the `MDL` at 0x14. Everything up to the header
size is one packed blob — object records with their index lists right after
them, then the resource table — and the vertex data starts at the header size,
which is where the table's offsets are relative to. The table opens with five
type-pair words and then 12-byte entries; its first entry is a spare, so entry
`k + 1` holds object `k`'s vertex offset (`header + entry = object
vertex_offset` for all 69 objects of `kasA0`).

Capacity is the reason this matters: `kasA0` holds 21,671 indices and `kas00`
38,018, so laying a DOA2U costume over the reference slots in place runs out of
room. `convert_by_bone(..., grow=True)` instead gives every slot at least its
reference-sized vertex buffer: a slot whose geometry fits its reference
`vertex_count` is written over its own range, and one that needs more is
appended past the end of the bank with that much room, followed by every
slot's indices.

**The game still writes the reference vertex counts.** Some slots are deformed
every frame as if they held the reference costume's vertices: a strand stepper
(`FUN_000418e0`, called from `FUN_000430f0`) writes vertex 4408 of `kasA0`'s
4,894-vertex slot 4. A converted slot with fewer vertices than its reference
then takes writes past its own data. When the layout packed slots tightly
(reusing freed ranges first-fit), those writes landed in neighbouring slots and
the appended index lists: in game the mesh shattered, and a costume-geometry
probe (`RECOMP_COSTUME_PROBE=1`) found index values such as 48,417 and 64,971
in lists the file held as at most 237, overwritten with vertex position floats
every frame, which drew screen-filling, flickering triangles. A write watch on
one of those words named the stepper. Keeping each slot's reference room keeps
those writes inside the slot's own spare vertices. `kas00` laid into `kasA0`
writes 227,936 bytes in place, appends 338,464 and the bank is 1,963,064 bytes.

A bank longer than `0x200000` is refused: DOA3's costume select reads a costume
`.xpr` into a 2 MiB buffer at `0x824d8000`. The slot's record (`+0x0c` split,
`+0x10` vertex count, `+0x14` vertex offset, `+0x18` index count, `+0x1c` index
offset) and its vertex-table entry are repointed, and the total-size word is
rewritten. Nothing already in the file moves, so every other offset stays
valid, and the object count and cat are untouched, which the bone binding
depends on.

DOA3's material blocks (0x94 bytes each, ending in `[0x80][word][2][0]` and the
`0x12345678` sentinel) have a different shape from DOA2U's 144-byte material
commands, whose geometry record at +128 carries the declaration word, a first
index and a strip triangle count. This prototype therefore keeps the DOA3
costume's material blocks, textures and draw plan, and replaces only geometry.

## `.cat`: the companion script

DOA3's cat is plain: version 1, four file offsets, then typed sections
(`xpr_bank`-style relocation at `FUN_00046b40`, section A parsed at
`FUN_00046820`, the section table at `FUN_00042240` dispatching to
`FUN_0003d2f0`/`0x3d3b0`/`0x3d4b0`/`0x3d5c0`/`0x3d2d0`/`0x3d660`). DOA3
`kasA0.cat` holds the bone table in section A, a 24-entry typed table in
section B, the `LNK\0` cloth block in section C and the draw-plan offset table
in section D.

DOA2U's cat has the same five-word header shape (version `0x20`, first offset
`0x14`) but its payload is not the same structure: section A begins
`(2, -1), (0x46d, 1)` and then the words no longer parse as the
`(value, type)` pairs `FUN_0005b9f0` reads, section B is high-entropy packed
data rather than a typed table, and the `apa\0`/`apv\0` blocks the DOA2U code
relocates (`FUN_000602f0`, called from `FUN_00060360`) do not appear as tags at
the header's section offsets. No seed in the family of the header words turns
it into a clean DOA3-style cat. **This is the piece with no DOA3 equivalent in
this prototype**: the DOA2U bone order, draw bytecode and cloth data are not
recovered, so the converted costume uses the DOA3 costume's cat and skeleton.

### The two generations share a disc

`datadvd.afs` also holds **DOA3-generation cats and models**, which the DOA2U
engine opens from its `D:\doa2\dat\char_doa3\` paths (`samA0`, `kasA0`,
`gokA0`, ...). Those are plaintext version-1 cats, and `kasA0.xpr` there is
byte-identical to the DOA3 disc's own. So a DOA3 cat is not "the other game's
format": DOA2U reads it, and `tools/doa2u_costume.py` must not run the
MT19937 cat decryption over one (`is_doa3_cat`; its first word is the version,
not this format's magic, and decrypting it destroys the sections).

### What DOA3's sections hold

Reading the DOA3 handlers rather than guessing:

- **Section A** is a list of `(u32 type, u32 offset)` records ended by type 0.
  Types 1 and 3 relocate one word, type 4 a nested list
  (`FUN_00046820`). `FUN_000469a0` then gives each type its meaning: type 1
  runs the byte list at the pointer through `FUN_00046680`. That parser walks
  bytes and fills seven per-costume lists selected by `0xf6`, `0xf7`, `0xf8`,
  `0xf9`, `0xfb`, `0xfd`, `0xfe`; `0xe0`/`0xe1` escape a literal `0xff`/`0xfe`
  into the current list, and a raw `0xff` ends the script. In `kasA0` the
  script is 60 bytes at `0x2c`..`0x67`; the default (`0xfe`) list fills with
  `1,5,6,13,14,16,17,20,21,28,29,31,32,35,36`, the `0xf9` list with `40`..`54`
  and the `0xf8` list with `55`..`69`. The bytes are indices into the
  per-fighter table at `DAT_00484360` (used again by section D), which is how
  the joint code (`FUN_0004efa0`) reaches a matrix for each entry. What each
  list *means* is not established: they are not the object draw plan the model
  needs, and no list has room for all 70 objects.
- **Section B** is the typed table `FUN_00042240` walks. Its type 1
  (`FUN_0003a0f0`) copies a 0x68-byte record and its type 2
  (`FUN_0003adf0`) parses a node with `+5` children and `+6` extra
  sub-nodes, allocating `(1 + sub-nodes) * children` 0x40-byte matrix blocks
  and storing each block's pointer in the node record (`+0x58`, stride
  `0x1c`). `kasA0` has 11 type-1 and 3 type-2 nodes, and the count is far
  above a fighter's 23 bones, so this is the costume's **cloth/accessory node
  tree**, not the body skeleton.
- **Section D** is a list of 14 item records ended by a zero offset.
  `FUN_0004f4b9` reads each as `{data offset, second offset, table index,
  order, byte, flags, copy list, transform list}` and stores it in a
  16-entry per-character array. The `flags` bit `0x10`/`0x20` selects the
  copy/transform lists; the byte at `+0xa` is remapped (`0x13`/`0x14` are
  swapped by `^7`) and stored beside the item. Fourteen items with a
  per-character table index and copy/transform lists read as attachments
  (hair, ties, cloth), not as one entry per object.

### What the model record does not hold

The per-object record was checked for a bone index in both games and has
none. In `kasA0` the object table has 70 entries, one of them zero, and the
model's 70th drawable is the `OBJ` that sits at the table's end (`0x144`,
752 vertices); the draw list's `55`..`69` range ends on it, which places that
object at index 69. For every table object the
words at `+0x04` and `+0x08` are zero, and so are `+0x20`..`+0x33`; `+0x0c` is
the split word whose two halves always sum to the vertex count (`0`, `2208`;
`1188`, `3706`; ...), so it is a vertex partition, not two bone ids. The DOA2U
record's `+0x30`..`+0x9f` are zero too (the "four 32-byte vertex-layout
blocks" this document used to claim are not there); its 0x90-byte material
commands begin at `+0xa0` with `[0x80000000|flags][0x90 = size]`, and its
`+0x04` is the weight count, `+0x08` is 4 for every object, `+0x10`..`+0x1c`
are four bounding floats.

The XPR does hold a vertex-buffer table: `+0x10` of the bank points at a
12-byte-entry list (`0x00800001`, a header-relative offset, zero) starting a
little past that pointer, and the header also carries two auxiliary `OBJ`
records outside the object table (one at the table's end, one inside the
header, with its own index list). None of those carries a per-object bone.

The runtime, not the file, is where a part meets its matrix: the work-draw
`FUN_00156f10(display list, matrix array, count)` walks `count` 0x40-byte
matrices and draws the same index range once per matrix, and
`FUN_0008cbd0` builds such a part table from records of `0x44` bytes with a
**bone index at `+0x1c`** and reads that part's matrix from a table at
`base + 0x40000`. Whoever fills that record is the code that assigns bones;
that is the next thing to find.

## Using the tool

```
python tools/doa2u_costume.py --disc <DOA2U disc folder> --name kas00 \
    --base <DOA3 costume>.xpr --base-cat <DOA3 costume>.cat \
    --out <folder> --as kas04 [--bones <tables>.json] [--physics]
```

`--base` is a DOA3 costume of the same character (the player's Booster Disc
files, or one read from their own DOA3 disc). `--report` prints both structures
instead of writing. `--geometry-only` writes DOA2U vertices over the reference
objects without changing any count or slot, to isolate the vertex data.

`--bones` names the object-to-bone tables (below); without it the built-in table
for `--name` is used, and `--write-tables` dumps the one a run used. `--physics`
appends the DOA2U soft-body section to the DOA3 cat and rewrites the strand
matrix slots through the same bone map ([physics](doa2u-physics.md));
`--drop-physics` instead empties the reference costume's soft-body table.

Each DOA2U object goes into the reference slot whose bone it follows, so the
reference costume's cat, skeleton, material blocks and draw plan stay valid and
only geometry moves. By default the slots grow (see below); `--no-grow` keeps
each reference slot's size, which fits `kas00`'s body but not its indices.

The output pair goes in the title's save folder
(`.recomp-storage/partition1/TDATA/54430001`) under a name the game offers as a
costume for that character: `kas04` adds a fourth entry to Kasumi's costume
list, while `kas30` is not a slot the game reads (it opened no file and the list
stayed at six entries).

## In game

Setup: a hard-linked view of the DOA3 disc, its own `.recomp-storage` holding a
copy of the player's save folder, `kas04.xpr`/`kas04.cat` from this tool, and
the runner started with `--xbe <view>/default.xbe`. `kas04` is the slot the game
lists as Kasumi's fourth costume: it opens `t:\kas04.cat` and `t:\kas04.xpr` and
draws that entry. (`kas30` is not a slot the game reads: it opened no file and
the list stayed at six entries.)

Reference run, to separate the costume from the harness: with `kas04` holding a
copy of the DOA3 `kasA0` pair, costume 4 shows the DOA3 model and the game runs
on.

Three conversions were tried.

**`--geometry-only` renders.** DOA2U vertices written over the reference
objects, with the reference's own counts, index lists and materials, load and
draw: Kasumi stands and fights in the DOA3 school uniform's materials but with
DOA2U vertex positions, so the silhouette is torn - a spike from the chest, a
spike for an arm, gaps at the head - because each DOA3 index list addresses
vertices that belong to a different part of the DOA2U mesh. The game keeps
running. Evidence: `private/doa2u-evidence/geometry-only-fight.png`.

So the vertex format converts: 32-byte position/normal/UV vertices are accepted
and drawn, and a costume with DOA2U positions renders.

**Reassigning objects in place stops the game.** With DOA2U objects laid into
reference slots by size, each object's counts, split word and index list
rewritten inside the reference's room, the game opens the pair, leaves costume
4's model pane empty, and stops on an undeclared access in `sub_0004C560`
through the character-select code. Evidence:
`private/doa2u-evidence/full-conversion-stop.txt`.

**By bone, with the bank grown, it renders.** `kas00` laid into `kasA0` by the
tables below places all 74 objects in the 69 slots and grows the bank from
1,548,288 to 2,191,000 bytes; with its physics section appended the cat is
354,384 bytes. The pair was installed as the save folder's `kasA0` (the run
folder's own `.recomp-storage`, original kept aside) because Story Mode always
loads that costume, and the input script that reaches it is `START` at poll
11,600 and `A` at 11,900, 12,600, 13,300 and 14,000 (polls are port-0 samples,
one a frame): title, Story Mode, character select with Kasumi already under the
cursor, then the fight against Bass on the snow stage at swap ~13,000. Kasumi
stands, fights and falls over as a whole model - the blue dress, the white
sleeves and leggings, the ponytail and its ribbon all in place, no spikes and no
gaps - and the game keeps running through a lost round into the continue
prompt. Evidence: `private/doa2u-evidence/kas00-fight-143.png`,
`kas00-fight-149.png`, `kas00-fight-152.png`, `kas00-fight-158.png`.

That run is the converted mesh and not the reference, checked from the same
log: of 9,162 draw lines, 284 have all four vertex positions in the converted
bank's mesh and 212 in the original `kasA0` bank's (the two share the body
mesh, which is why the reference still scores).

An earlier attempt that laid the objects into reference slots by size stopped
the game at an undeclared access in `sub_0004C560`
(`private/doa2u-evidence/full-conversion-stop.txt`). The bone binding is the
difference: a slot's mesh has to be the part its bone moves, and the bank
growth is what lets each slot hold its own.

**Picked as costume 4 in Versus.** The tightly packed layouts shattered in
game (above). The reference-room layout (1,963,064 bytes, physics dropped) is
installed as the save folder's `kas04` for a hand test. Scripted runs that
reach a Story Mode fight draw the disc's own Kasumi (the run opens
`t:\kasA0.xpr` but never reads it), so the costume has to be picked in
Versus by hand.


## What the fight reads

These were found from the game code and from `RECOMP_COSTUME_PROBE` runs of
costume 4 in Versus. Some earlier text in this document predates them.

**A part is drawn from the list after its record.** The part drawer
(`FUN_00157700`) walks the record's material blocks from `+0x60`. A block is
`[0x80000000][dword count]`, a 0x70-byte material whose word at `+0x68` is the
stage count `S`, `S` 16-byte texture stages, a group of strip commands and one
spare zero word: `29 + 4S + 4n` dwords. The last word of the last stage is the
group's command count `n`, and the word after it picks one of four
vertex/index buffer pairs in the record (`+0x14`/`+0x1c` to `+0x44`/`+0x4c`).
A command is `(size, start, triangles, next)`: the game draws the whole group
as one strip from the index list, and reads each command's cull and parity
word from the next command's slot. The record ends with `0, 0x12345678`. The
index list sits right after that trailer; the record's `+0x1c` pointer is only
used by the costume-select preview. `kasA0`'s part bounding sphere is at
`+0x50`, and the draw is gated on it (`FUN_00155e70`).

So the converter rewrites every record with its own list after it, cuts the
converted strip into commands of at most 60 triangles, and puts them all in
the first material block. The header grows by a 4 KiB multiple, and the vertex
data, the resource table entries and the cat's vertex offsets move with it.
A costume whose header grows, rebuilt from `kasA0`'s own geometry, draws whole.

**The cat has four sections.** The header words at 4, 8, 0xc and 0x10 start
them (`0x14`, `0x400`, `0x7280`, `0x47ed8` in `kasA0.cat`):

| Section | Holds |
|---|---|
| 0 | the part table; emptying it hides every part that blends two bones (torso, head, hips, hands) |
| 1 | the soft-body table ([physics](doa2u-physics.md)): `(kind, offset)` entries, then the records, which name model vertices by absolute `.xpr` offset |
| 2 | packed 16-bit data; many short pairs look like vertex offsets (`0x50000` is 5 and 0) but are not |
| 3 | face morphs: lists of head vertex indices with base positions and deltas, which `FUN_00048300` writes into the head's vertex buffer |

Only section 1 holds vertex offsets, so only section 1 moves when the vertex
data moves. Moving section 2's look-alikes corrupted the face morphs and
crashed the fight. `--drop-physics` replaces section 1 with an empty table.

**The parts pair by shape, not only by bone.** Both models hold the same
sets in the same order: three tiny parts (12, 8 and 4 vertices), the two eyes
on bones 15 and 16, a low-detail body (DOA3 39-53, DOA2U 59-73) and fifteen
volumes about 1.0 across (DOA3 54-68, DOA2U 44-58). `KASUMI.pairs` pins those
slots to their objects. By bone alone, the volumes landed in body slots and
drew as giant spikes.

**DOA2U limbs use other local axes.** Slot 0 is the head (bone 0). The
forearm, thigh, shin and foot bones (4, 6, 7, 8 and 10, 12, 13, 14) have other
local axes in DOA2U, so those limbs drew turned 90 degrees. `KASUMI.frames`
turns each slot's positions and normals by a rotation fitted over the 24 axis
rotations against the low-detail body; every right-side frame is its left one
mirrored. DOA2U objects 4 and 7 are the thighs.

## Runtime bone binding

Neither file names a bone for an object; the pairing is built while the model
loads. A debug-only hook now logs it at the draw instead of guessing:

| | DOA3 (USA 1.0) | DOA2U |
|---|---|---|
| Per-part draw | `D3DDevice_DrawIndexedVertices` `0x001B3940`, rebound in `d3d_draw_adapter.c` | `D3DDevice_DrawIndexedVertices` `0x348450`, rebound in `d3d8_draw_adapter.c` |
| Index-data base | global `0x001C017C` (set by `D3DDevice_SetIndices`) | global `0x00355054` |
| Part matrix | WORLD transform (state 6) in the device | WORLD transform at `device + 0xde0` in the D3D8 device |
| Bone bank | 4 fighters at `0x004785D0`, stride `0x5C0`, 23 bones of 64 bytes | 4 fighters at `0x00875C20`, stride `0x800`, 32 bones of 64 bytes |

Set `RECOMP_PART_BONE_LOG=1` to enable it (DOA3 also accepts
`RECOMP_PART_BONE_START=<swap>`), in both ports. It prints one line per
distinct object/bone pair: the index-data pointer, the vertex buffer it read,
the present it was drawn at, the index list's first eight and last four
indices, the first four referenced vertex positions, the fighter, the matched
bone, the alignment score and the 16 matrix floats. Each fighter's bone bank is
printed once. The hook reads one environment variable and returns when off.

The match compares each part matrix's three axis rows (or columns) with every
candidate bone's, after normalising scale; a part matrix is the bone matrix
times a per-part translation, so its rotation is the bone's. In DOA3 the draw
is one segment of an object's index list, so the log's `count` is not the
object's index count; the object is identified by its vertex buffer and the
referenced positions, not by the count.

### The two tables

Each side was read from a fight reached with scripted input, and every draw was
identified two ways: the index values it logged (eight from the head, four from
the tail of the fan segment; they come from the object's index list and survive
whatever the game did to the vertices) and the four vertex positions (they are
that object's vertices unless the game deformed them, which it does for hair,
cloth and faces). The bone is the world matrix the fighter's bank matched, at
`score` 0.999 or better. The vertex-buffer pointer (`vdata`) that the log now
carries groups a frame's draws by object before the vote.

Kasumi's DOA2U costume `kas00` (74 objects, 32-bone bank; bones 0-16 carry
geometry) was captured in a Time Attack fight: title, profile, mode select,
character select, all on the default selections, which are Kasumi in `kas00`:

```
bone  0: 6 9 10 43 44 49 55 59
bone  1: 0 1 2 29 45 47 48 50 51 53 54 56 57 60
bone  2: 3 14 15 16 17 24 25 36 37 42 46 61 67 73
bone  3: 18 21 62 66    bone  4: 20 22    bone  5: 23 28 63 64
bone  6: 5              bone  7: 26 41    bone  8: 19 27
bone  9: 4 7 11 12 30 33 68 72
bone 10: 13 32 34 65 71 bone 11: 35 40 69 70
bone 12: 8 52 58        bone 13: 38      bone 14: 31 39
```

Her DOA3 costume `kasA0` (69 objects, 23-bone bank) was captured in the Story
Mode fight the same input reaches. The capture itself only identified 18
objects, so this table keeps the earlier partial capture's entries and fills
the rest from geometry:

```
bone  0: 0 38 39 54 59 65
bone  1: 4 6 7 22 37 40 55 57 58 60 61 63 64 66 67
bone  2: 5 18 41 56      bone  3: 8 12 42    bone  4: 2 13 14 43
bone  5: 15 44           bone  6: 16 45      bone  7: 17 19 46
bone  8: 20 47           bone  9: 1 23 27 33 48
bone 10: 3 9 10 24 25 28 29 35 49
bone 11: 21 30 36 50     bone 12: 31 32 51 62 68
bone 13: 34 52           bone 14: 53         bone 15: 11    bone 16: 26
```

Two things are inferred, and `tools/doa2u_costume.py` says so where it holds
the tables. A DOA2U object the capture never saw — the four weighted objects
(4, 6, 7, 9, whose `0x24`-byte vertices the hook skips) and the small hair and
ribbon pieces the game deforms before drawing — takes the bone of the DOA3 slot
its vertices overlap, at a 2 cm threshold. A slot the DOA3 capture never saw
takes the bone of the DOA2U object it overlaps. An entry the capture matched
against two bones keeps the one the other game also names, so each body part
has a slot on both sides.

### The bone correspondence

`bones` is the identity over bones 0-22: both games number the same skeleton,
and the capture shows it. The arm and leg pairs land on the same numbers — DOA2U
objects 21 and 33 are the two 724-vertex sleeves on bones 3 and 9, DOA3 slots 42
and 48 are the same pair on 3 and 9; DOA2U 23/35 (818 vertices, bones 5/11) pair
with DOA3 44/50. What each bone is can be read from where its geometry sits in
model space (y up, x to the character's left):

| bone | DOA2U geometry | reads as |
|---|---|---|
| 0 | y -0.18..1.21, a 1.4 m column | root/spine, the costume's long pieces |
| 1 | y -0.32..1.03, the torso mesh (2760 + 1210 vertices) | spine/chest |
| 2 | y -0.58..0.24, x +/-0.28 | hips, skirt and legs |
| 3 | y -0.41..0.05 | thighs |
| 4, 5 | x +0.04..0.23, y -0.06..0.06 | right arm, upper and lower |
| 6, 7, 8 | y -0.39..0.01 | right leg joints |
| 9 | y -0.41..0.13 | left thigh |
| 10, 11 | x -0.23..0.02 | left arm, upper and lower |
| 12 | y -0.38..1.08 with z -0.46 | the long hair |
| 13, 14 | y -0.39..0.08 | left leg joints |

Bones 15-22 hold no geometry on either side in these two costumes.

## What is missing

- Textures and materials. The bank keeps `kasA0`'s textures, which do not fit
  DOA2U's UVs (the face repeats across the head), and every part draws with its
  first material block only.
- `kasA0`'s ponytail still draws: it is the record the object table skips
  (`0x144`, drawn on bone 1).
- The neck shatters: the soft-body records still weld onto `kasA0`'s vertex
  positions, and section 3's face morphs write `kasA0`'s face vertex indices
  into the DOA2U head.
- Physics is dropped, so nothing swings.
- Explicit vertex weights are dropped, so a part is rigid where DOA2U skinned
  it.
- The DOA2U bones of objects 6, 9, 14, 41, 42 and the thin strands (24, 25, 36,
  37) are guesses: they are cloth and ribbons DOA2U's physics moves.
- Only `kas00` was tried.
