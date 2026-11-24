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
| 8 | vertex-layout block count, 4 | zero |
| 0xc | index count | vertex count split, two `u16` halves |
| 0x10 | unused | vertex count, the sum of the halves |
| 0x14 | bounding box, three floats | vertex data offset |
| 0x18 | unused | index count |
| 0x1c | unused | index data offset |
| 0x20 | vertex count | reserved, then material blocks |
| 0x24 | vertex data offset | |
| 0x28 | index count | |
| 0x2c | index data offset | |
| 0x30 | four 32-byte vertex-layout blocks, then materials | |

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

## What is missing

- Object identity. With the DOA3 cat unchanged, each object's index, split word
  and counts are what the cat's draw bytecode names, so a mesh may only be moved
  into the object the cat already gives that body part. Finding which DOA2U
  object belongs to which DOA3 slot is what the DOA2U cat would say.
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
