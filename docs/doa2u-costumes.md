# DOA2U costumes in DOA3

`tools/doa2u_costume.py` converts a Dead or Alive Ultimate costume into a Dead
or Alive 3 one. It reads the player's own disc files; nothing from either disc
is tracked here.

```python
convert_costume(xpr, cat, base_xpr, base_cat) -> (xpr, cat)
```

`xpr` and `cat` are a DOA2U pair, encrypted or plain. `base_xpr` and `base_cat`
are any DOA3 costume of the target character, as stored in `loadfile.afs` or
plain. Anything DOA3 cannot hold raises `CostumeError` with the reason.

Status: every fighter's stock costumes convert and pass the offline checks
[below](#what-was-checked). The converted files have **not** been run in the
game by this work.

## Fighters

| Fighter | DOA2U | DOA3 | | Fighter | DOA2U | DOA3 |
|---|---|---|---|---|---|---|
| Ayane | `aya` | `aya` | | Kasumi | `kas` | `kas` |
| Bass | `bas` | `bas` | | Hitomi | `kor` | `kor` |
| Bayman | `bay` | `sam` | | Leifang | `lei` | `lei` |
| Ein | `ein` | `kte` | | Leon | `leo` | `bay` |
| Gen Fu | `gen` | `gen` | | Ryu | `ryu` | `ryu` |
| Helena | `hel` | `hik` | | Tina | `tin` | `tin` |
| Jann Lee | `jan` | `jan` | | Zack | `zac` | `zac` |

The pairs were confirmed from the files: each has the same bone lengths (but see
[Skeleton](#skeleton)) and the same eye and head meshes. DOA3's `nin` (Hayate)
has another skeleton and face than `ein`; `kte` matches `ein` exactly. DOA2U's
`tng` (Tengu) has no DOA3 fighter.

## The disc files

DOA2U keeps costumes in AFS archives (`datadvd.afs`, `datahdd*.afs`) as
`<chr><NN>.xpr` and `<chr><NN>.cat`. An archive is `AFS\0`, an entry count, that
many (offset, size) pairs, then a name table's offset and size; a name record is
48 bytes with the name in the first 32.

Both files are XORed with an MT19937 stream (DOA2.xbe `0x289e40`, `0x289de0`,
`0x289da0`). Each key word is `mt_next() + 0x31415926`.

| File | Seed | Range | Word 0 becomes |
|---|---|---|---|
| `.xpr` | `word0 ^ 'XPR0'` | `word1 - 12` bytes from offset 12 | `'XPR0'` |
| `.cat` | `word0 ^ 0x20` | the first nonzero of words 4, 3, 2, 1, from offset 20 | `0x20` |

A word 0 that already holds its magic means a plain file. `datadvd.afs` also has
some plain DOA3 costumes; `is_doa3_cat` tells their cats apart, and they are
refused as input.

DOA3's cats have version 1. In `loadfile.afs` their four section offsets are
XORed with a key: `key = word0 >> 5`, then `key = key * 5 / 7` for each next one
(`FUN_00046b40`).

## `.xpr`: the model

| Offset | Holds |
|---|---|
| 0 | `XPR0`, total size, header size, `0x80000000`, model size |
| 0x14 | `MDL\0`, object count, texture count, count of textures with alpha (0 in DOA2U), object count |
| 0x28 | one file offset for each object |
| | the object records, each followed by its index list |
| model end | the resource table: 12-byte `(0x00800001, offset, 0)` vertex buffers, one for each object; 20-byte `(0x00040001, offset, 0, format, size)` textures; `0xffffffff` |
| header size | vertex buffers, then textures; the table's offsets start here |

**Object numbers start at the entry at 0x28.** The cats use them.

A vertex is float3 position, float3 normal and float2 UV. A weighted DOA2U
object has its float weights after the position. Indices are 16-bit strips.

| Record offset | DOA2U | DOA3 |
|---|---|---|
| 0 | `OBJ\0` | `OBJ\0` |
| 4, 8 | weight count, 4 | 0, 0 |
| 0xc | index count | vertex partition |
| 0x10 | bounding sphere | vertex count and offset, index count and offset |
| 0x20 | vertex count and offset, index count and offset | 0 |
| 0x50 | 0 | bounding sphere (`FUN_00155e70` culls by it) |
| 0x60 | 0 | material blocks |
| 0xa0 | material commands | |

Both material lists end with `0, 0x12345678`. DOA3's fight reads the index list
from right after that trailer (`FUN_00157700`); only the costume select uses the
record's index offset.

### Materials

One DOA2U command becomes one DOA3 block.

| DOA2U command | DOA3 block | Holds |
|---|---|---|
| 0 | 0 | marker `0x80000000`. DOA2U's bits 0-2 pick the draw path; DOA3's bit 0 turns fog off |
| 4, bytes | 4, dwords | size |
| | 8 | draw type: low half 1 is blended, high half 2 leaves the depth buffer alone |
| 0xc | 0xc | flags: bits 0-1 cull. DOA2U: bit 2 fog off, bit 3 no depth write |
| 0x10 | 0x10 | bounding sphere |
| 0x20 | 0x24 | D3DMATERIAL8 |
| 0x64 | 0x68 | stage count |
| 0x68 | 0x20 | lighting. DOA2U: bit 0 lighting, bit 1 specular. DOA3: 0 both, 2 neither, 4 lighting only |
| 0x6c | | specular tag (below) |
| 0x70 | 0x6c | 16-byte stages: texture number (`0x888` none), alpha used (DOA3), combiner mode, coordinates |
| after the stages | after the stages | DOA2U: one strip `(0x20, first index, triangles, flag)`. DOA3: command count, 0, then `(size, first index, triangles, cull)` each |

- DOA2U draw paths 1, 3, 4 and 5 are its blended pass.
- Combiner mode numbers mean the same in both games. Modes 1 and 4 use the
  texture's alpha; DOA3 marks these in the stage and counts them in the `MDL`
  header.
- Cull bits 1 and 2 become `0x900` and `0x901`.
- DOA2U sorts skin and cloth by specular tag. The cat can recolour one material,
  a tag in one object, or a tag everywhere, and these colours are written into
  the blocks. The skin's colours are often in DOA2U's executable instead. When
  the cat has none for the head's first plain material, that tag takes the
  colours that the DOA3 base costume gives its head.

## `.cat`: the companion script

Word 0 is the version, words 1-4 are the offsets of four sections.

| Section | Holds | Converted by |
|---|---|---|
| 0 | object lists | `doa2u_costume` |
| 1 | soft bodies ([physics](doa2u-physics.md)) | `doa2u_physics.convert_physics_section` |
| 2 | face, chest and hand shapes | `doa2u_face.convert_face_section` |
| 3 | joints | `doa2u_costume` |

The physics and face converters are optional. They get a `CostumeLayout`, which
says where each DOA2U object, vertex and bone went. Without the first, section 1
is an empty table, and the parts that only soft bodies draw (most hair, skirts
and ribbons) do not show. Without the second, section 2 is a callback table with
everything off, as retail `kor00` has, and the face is still.

### Section 0: object lists

DOA2U has `(offset, kind)` pairs, ended by kind 0:

| Kind | Holds |
|---|---|
| -1 | skeleton version, 2 (in the offset word) |
| 1 | normal detail: `(1, bone, object)` rigid, `(2, number, object)` weighted, ended by 0 |
| 9 | low detail, the same way |
| 5 | `0xf0`, 15 shadow volumes, `0xfe` |
| 7 | loose parts, `0xfe` |
| 3 | 0x50-byte colour overrides, ended by `0xff`: kind (1 one material, 2 tag in the object, 3 tag everywhere), tag at +4, object and material at +8, 17 floats at +0xc |
| others | texture swaps and variants; not converted |

DOA3 has `0x100`, then `1, script offset`, optional `3, override offset`, then
0. The script is bytes; a marker starts a list:

| Marker | List |
|---|---|
| `0xfe` | normal detail, one object for each of bones 0-14 |
| `0xfd` | left and right eye (bones 15, 16) |
| `0xfb` | the wrist halves of the forearms (bones 19, 20) |
| `0xf9` | low detail, bones 0-14 |
| `0xf8` | 15 shadow volumes |
| `0xf7` | up to 4 loose parts; `0xe0` is an unused place |
| `0xff` | end |

Bones 0-14 have the same numbers in both games. DOA2U's 17 and 21 are the eyes,
and 0x80/0x81 (24/25 in joints) the wrist halves; 28/29 are the wrist halves
with their origin at the wrist. The lists go by position, so objects on one bone
are joined into one, and a bone with no object gets one that draws nothing.

### Section 3: joints

Both games use the same record. The section starts with a list of record
offsets, ended by 0 (in DOA2U, 1 is a skipped place).

| Offset | Holds |
|---|---|
| 0, 4 | offsets of the vertex list and of the rows |
| 8 | object, bone, parent, flags (bytes) |

DOA3 swaps parents 19 and 20 when the flags byte is 0 (`FUN_0004f4b9`), so the
converter writes 1. A joint's object is drawn through its joint, not a list.

The rows are float4: three pairs of axes (the child's, then the same direction
in the parent's space), the child's, parent's, parent's and child's pivots, then
a position and a normal for each run. The vertex list is a weight, its runs of
byte offsets into the object's vertices, each ended by `0xffffffff`, and one
more `0xffffffff`; weight 0 ends the list.

At weight 16 a row is in the parent's space. At 1-15 it is in the child's, and
added to a point on a curve through the pivots. With `t = weight / 16` the
curve is `(1 - 3t + 2t^2) P0 + (2t^2 - t) P1 + 2t(1 - t) (P2 + P3)`.

DOA2U also has weighted objects at hips and knees. The numbers 6, 7, 8 and 9 in
kind 1 stand for bone and parent (6, 2), (12, 2), (7, 6) and (13, 12)
(DOA2.xbe `0x64c8b0`). DOA3 has none, so each becomes a joint with one run for
each vertex that follows the parent, its weight rounded to a sixteenth.

## Skeleton

The limbs' axes differ. `DOA3_AXES` holds DOA3's for bones 4, 6-8, 10, 12-14, 19
and 20; it matches the joints of all 69 costumes on the DOA3 disc. The other
bones have the same axes in both games.

Bone lengths come from both costumes' joints. They are the same in both games
except where the elbow sits:

| | Upper arm, forearm in DOA2U | in DOA3 |
|---|---|---|
| Ryu | .2743, .2743 | .3000, .2486 |
| Helena | .2484, .2484 | .2707, .2261 |

Their upper arms are stretched and their forearms shortened to fit. When the
base costume has no wrist joint, the forearm gives back what the upper arm
gained.

A weighted object has no rows to measure, so its bone length comes from the
seam: its fully parent-bound vertices lie on the parent's mesh. When that is
over 5 mm from the base costume's joint, the thigh or hips stretch to meet it.
DOA4's Christie and Hayate need this, as they come through Hitomi's and Ein's
skeletons.

The eyes' bones are in the executables. They agree except for Kasumi's and
Leifang's, whose eyes are moved by the difference (`EYE_SHIFTS`). The
converter knows these two by the size of the base costume's eyes.

## Limits

| Limit | Effect |
|---|---|
| 127 objects | `CostumeError` |
| 16 joints | `CostumeError` |
| 65,536 vertices in an object | `CostumeError` |
| 3 textures in a material | a texture blended over itself is dropped, then `CostumeError` |
| bones, joints or lists DOA3 lacks | `CostumeError` |
| the game's 2 MiB for an `.xpr` | **not** refused; the port has [more room](doa3-costumes.md#size-limits) |

Costumes made from DOA4 for DOA2U (with doa2u-re's importer) convert too. They
are 3-7 MB, so they need that room.

## Command line

```
python tools/doa2u_costume.py --disc <DOA2U disc folder> --name kas00 \
    --base <DOA3 costume>.xpr --out <folder> [--as kas04]
```

The base's `.cat` must be beside it. `tools/import_costumes.py` installs whole
sets.

## What was checked

On the disc's 164 costumes (all but Tengu's 3) and 75 made from DOA4, with
doa2u-re's reader and a second implementation of the joints:

- every index, texture number, cat offset and joint vertex is in range;
- every body triangle has its DOA2U vertices, winding and texture;
- in bind pose, through each game's own skeleton, vertices land where DOA2U puts
  them. The worst is 3.6 mm, in Ryu's shoulder blend, where the stretch starts.
  Without a stretched arm the worst is 1.5 mm, from joint rows in the source
  that are that far off its own mesh;
- two are over 2 MiB, `bas00` and `ryu04`, by 4,480 bytes each.

Not checked: anything in the game, and the look of the skin colours, blending
and culling, which follow the retail files' statistics.

## Tracing a part in game

`RECOMP_PART_BONE_LOG=1` logs each part's vertex buffer, first vertices and
matching bone at the draw ([runtime options](runtime-options.md)). The matrix's
rotation is the bone's. A part is known by its vertex buffer, not by the draw's
index count, because DOA3 draws an object in pieces.

If vertices move wrongly, a write watch on one names the writer. The usual ones
are the joints (`FUN_0004f5b8`), the soft bodies (section 1) and the face
callbacks (`FUN_0004b920` starts them; callback 3 is `0x49b30`). All of them
write into the vertex buffers by the numbers in the cat.
