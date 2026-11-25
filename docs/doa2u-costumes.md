# DOA2U costumes in DOA3

Status: prototype. A Dead or Alive Ultimate costume is read from the player's
own DOA2U disc, decrypted, and its geometry is laid into a DOA3 costume file.
The vertex format converts and draws in game; the companion `.cat` has no DOA3
equivalent here, so the DOA3 costume's skeleton, materials and draw plan are
kept and only vertices move (see [In game](#in-game)). Nothing from either disc
is tracked in this repository: `tools/doa2u_costume.py` reads the disc at run
time.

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
    --out <folder> --as kas04
```

`--base` is a DOA3 costume of the same character (the player's Booster Disc
files, or one read from their own DOA3 disc). `--report` prints both structures
instead of writing. `--geometry-only` writes DOA2U vertices over the reference
objects without changing any count or slot, to isolate the vertex data.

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

Two conversions were tried.

**`--geometry-only` renders.** DOA2U vertices written over the reference
objects, with the reference's own counts, index lists and materials, load and
draw: Kasumi stands and fights in the DOA3 school uniform's materials but with
DOA2U vertex positions, so the silhouette is torn — a spike from the chest, a
spike for an arm, gaps at the head — because each DOA3 index list addresses
vertices that belong to a different part of the DOA2U mesh. The game keeps
running. Evidence: `private/doa2u-evidence/geometry-only-fight.png`.

So the vertex format converts: 32-byte position/normal/UV vertices are accepted
and drawn, and a costume with DOA2U positions renders.

**Reassigning objects stops the game.** With the full conversion — DOA2U
objects laid into reference slots by size, each object's counts, split word and
index list rewritten — the game opens the pair, leaves costume 4's model pane
empty, and stops:

```
recomp runtime: undeclared 4-byte guest memory access at 0xbf802180
recomp runtime: undeclared access registers eax=0xbf802180 ... edi=0xbf800000
recomp runtime: dispatch frame 0 target=0x0004a630 ... function=sub_0004C560
recomp stop: memory:0xbf802180 ... kind=runtime-error exit_code=2
```

`edi` holds `-1.0`, a UV word from a vertex; the access comes from the
character-select code's call into `0x0004a630`. Evidence:
`private/doa2u-evidence/full-conversion-stop.txt`.

The difference between the two runs is which object holds which vertices: the
DOA3 cat names objects and bones, so an object's vertex count and split word are
part of the skeleton binding, not free data. The prototype can only move
vertices, not objects.

## Runtime bone binding

Neither file names a bone for an object; the pairing is built while the model
loads. A debug-only hook now logs it at the draw instead of guessing:

| | DOA3 (USA 1.0) | DOA2U |
|---|---|---|
| Per-part draw | `D3DDevice_DrawIndexedVertices` `0x001B3940`, rebound in `d3d_draw_adapter.c` | `D3DDevice_DrawIndexedVertices` `0x348450`, rebound in `d3d8_draw_adapter.c` |
| Index-data base | global `0x001C017C` (set by `D3DDevice_SetIndices`) | global `0x00355054` |
| Part matrix | WORLD transform (state 6) in the device | vertex-program constants, shadow at `0x00354440` |
| Bone bank | 4 fighters at `0x004785D0`, stride `0x5C0`, 23 bones of 64 bytes | 4 fighters at `0x00875C20`, stride `0x800`, 32 bones of 64 bytes |

Set `RECOMP_PART_BONE_LOG=1` to enable it (DOA3 also accepts
`RECOMP_PART_BONE_START=<swap>`), in both ports. It prints one line per
distinct object/bone pair: the index-data pointer, the index list's first
eight and last four indices, the first four referenced vertex positions, the
fighter, the matched bone, the alignment score and the 16 matrix floats. Each
fighter's bone bank is printed once. The hook reads one environment variable
and returns when off.

The match compares each part matrix's three axis rows (or columns) with every
candidate bone's, after normalising scale; a part matrix is the bone matrix
times a per-part translation, so its rotation is the bone's. In DOA3 the draw
is a triangle-strip *segment* of an object, so the log's `count` is not the
object's index count; the object is identified by the index buffer pointer
and the referenced positions, not by the count.

### What was observed in DOA3

Kasumi's costume 4 (`kasA0`) was selected in a fight
(`private/doa2u-evidence/kasA0-costume-select.png`,
`kasA0-fight.png`). The hook reported these object/bone pairs for fighter 0
(objects 0-53 of the costume's 70-entry table, bones 0-16). A slash separates
runs that matched more than one bone, which is not yet resolved and may be a
mis-identification:

```
0:0  5:2  11:15  12:3  13:4  14:4/19  16:6  17:6/7  19:6/7  20:4/8
25:10  26:16  27:9  28:10  29:10/20  31:12  32:12  34:12/13
35:10/14  37:1  39:0  40:1  41:2  42:3  43:4  44:5  45:6
46:6/7  47:4/8  48:9  49:10  50:11  51:12  52:12/13  53:10/14
```

The remaining objects produced no confident match in the captured frames
(the log's 5000-line cap and the run's camera/costume state leave gaps), so
this is a partial table, not the finished one. Bones are the DOA3 bank slots
0-22; what each slot is anatomically is not established here.

The DOA2U hook compiles and was built, but the capture run did not reach a
fight inside its watchdog: it spent the run in the archive checks that follow
boot. No DOA2U object/bone table and no cross-game bone correspondence are
therefore reported. The same log is the way to get both once a run reaches
`kas00` in a fight.

## What is missing

- Object identity. With the DOA3 cat unchanged, each object's index and counts
  are what the draw code names, so a mesh may only be moved into the object
  that body part already occupies. The runtime builds a per-part table of
  0x44-byte records with a bone index at `+0x1c` (`FUN_0008cbd0` reads it,
  and `FUN_00156f10` draws one index range per 0x40-byte matrix). The
  `RECOMP_PART_BONE_LOG` hook (above) reads the same draw and has produced a
  partial DOA3 object/bone table; the DOA2U half and the cross-game bone
  correspondence are still open, so the converter cannot place objects by
  bone yet.
- The DOA2U cat itself: bone order, draw bytecode, cloth. `apa\0`/`apv\0`
  blocks (`FUN_000602f0`) and the section A pair list (`FUN_0005b9f0`) are the
  entry points; the rest of the payload is packed and not yet decoded.
- The DOA3 material block's tail (`[0x80][word][2][0]`) is not understood. It is
  copied from the reference object, so a DOA2U mesh with more vertices than the
  reference object can leave the block understating the object.
- Explicit vertex weights are dropped, so a loaded mesh is rigid where DOA2U
  skinned it: elbows, knees and joints would not bend.
- Only `kas00` was tried. Another costume needs its own reference object counts
  to check the slot fit, and the texture ordinals in the kept material blocks
  stay the DOA3 costume's.

The next step is a DOA2U cat reader for its section A pair list, so objects can
be matched by bone rather than by size, then a real `.cat` conversion for the
skeleton itself.
