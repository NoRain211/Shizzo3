# DOA2U costume physics

How a Dead or Alive 2 Ultimate costume stores the motion of hair, cloth,
ribbons and props, how Dead or Alive 3 reads the same kind of data, and what
`tools/doa2u_physics.py` converts. Every address below was read in the
retail executables: `DOA2.xbe` for DOA2U and `default.xbe` (USA) for DOA3.

## Where the data is

A costume is an AFS pair `<chr><NN>.xpr` / `.cat`. The swinging parts live in
section 1 of the `.cat`, not in section 2 and not in the `.xpr`:

| Section | Tag | Holds |
|---|--|--|
| 0 | (dword stream) | object, material and bone setup; DOA2U also has an `apa\0` block in it |
| 1 | none | **the soft-body table** |
| 2 | `apv\0` (DOA2U), `LNK\0` `0100` (DOA3) | morph sets; DOA3's block was not decoded |
| 3 | none | bind matrices and their offset table |

Section 2 is not physics. In DOA2U it carries the morph sets: the tag and the
header shape (a set count, then one offset a set) match the body-morph section
described for DOAXBV in doaxbv-re `docs/body-morph.md`, and the costume set
hands it to `0x60360` (`FUN_00060360`), not to any of the code below. The
`apa\0` block sits inside section 0 and is reached from section 0's own
`(offset, tag)` stream as tag 5 (`FUN_0005b9f0`, `0x5b9f0`).

### The header and the decrypt

`DOA2.xbe` `0x289de0` decrypts a costume `.cat` in place. The seed is the
version word XOR `0x20`; the version word becomes `0x20`; the byte count is the
first nonzero of header words 4, 3, 2, 1 read in that order (which is the
fourth section offset); and each following 32-bit word is XORed with
`mt19937_next() + 0x31415926`. The stream reaches 20 bytes into the last
section, which is why its first five words look random in the raw file.

Header word 0 is `0x20` for DOA2U and `1` for DOA3; words 1 to 4 are the four
section offsets, relative to the file start. `FUN_0005c240` (`0x5c240`) turns
them into pointers and hands section 1 to `FUN_0005a710` → `FUN_0005a250`
(`0x5a250`), which relocates it.

## Section 1

```
0x00  entry 0   u8 kind, 3 pad, u32 offset       (offset relative to this section)
...   entry n
      terminator: u8 0xff, 3 pad, u32 0
      data
```

`FUN_0005a250` walks the table until the kind byte is `0xff`, adds the section
base to every stored pointer that is smaller than the section pointer, and
calls `FUN_00057370` (`0x57370`) to relocate inside the record by kind.

The table offset points at a **0x64-byte descriptor**. Immediately before each
descriptor sits a 0x14-byte *second draw pass* header: five section-relative
pointers `{id list, positions, indices, x, y}`. For every record after the
first that header is simply the tail of the record before it, so the table
offsets step by exactly 0x78 and the first record gets a header of its own
0x14 bytes before it. The descriptor's `+0x60` points at the header; the loader
relocates it as five pointers, and the draw pass then runs a second time with
them swapped into the id list, positions and indices slots.

Kind values, and the builder each game calls for it:

| kind | DOA2U builder | runtime size | DOA3 builder | runtime size |
|--:|--|--|--|--|
| 0 | `0x4db40` | 0x80 | `0x3bb60` | 0x70 |
| 1 | `0x4bed0` | 0x68 | `0x3a0f0` | 0x68 |
| 2 | `0x4cad0` | 0x7c | `0x3adf0` | 0x280 |
| 3 | `0x4e0f0` | 8 | `0x3ce40` | 8 |
| 4 | `0x56a40` | 0x58 | `0x42d20` | 0x47d4 |
| 5 | `0x4e200` | 0x0c | `0x3ceb0` | 0x0c |
| -2 | (second draw pass for the entry above) | | | |
| -5, -6 | `0x4ec90` (-5), `0x4e750` (-6) relocate them | | | |

The per-frame task walks the same arrays: DOA2U `fighter_render_task`
`0x5a740`, DOA3 `FUN_00043a60` (`0x43a60`). The table walk itself is
`FUN_000587f0` (`0x587f0`) in DOA2U and `FUN_00043570` (`0x43570`) in DOA3.

### Kind 1: a strand (hair, tail, cord)

Fields of the descriptor, as `FUN_0004bed0` (`0x4bed0`) and `FUN_0003a0f0`
(`0x3a0f0`) read them into the 0x68-byte run-time record:

| offset | type | meaning |
|--:|--|--|
| `+0x00` | u8 | segments in the chain (0 skips it) |
| `+0x01` | u8 | bone matrix slot; `0x80` and up select the shared matrix table |
| `+0x02` | u8 | copied to run-time `+0x03` |
| `+0x03` | u8 | drawing pass kind, copied to run-time `+0x02` |
| `+0x04` | f32 | length every segment is scaled to |
| `+0x08` | f32 | gravity taken off the vertical step |
| `+0x0c` | f32 | how far the rest pose bends the chain |
| `+0x10` | f32 | scale of the running displacement |
| `+0x14` | f32[3] | root position in the bone's frame |
| `+0x20` | f32 | not read (the run-time record holds 1.0 here) |
| `+0x24` | f32[3] | rest direction of the chain |
| `+0x34` | f32 | shrink applied to the axis per segment |
| `+0x38` | f32 | pull of a segment towards the axis |
| `+0x3c` | f32 | scale of this frame's world offset |
| `+0x40` | f32 | longest a segment may get |
| `+0x44` | u32 | byte offset of the root vertex, 0 = none |
| `+0x48` | ptr | attachment chain walked by `0x4bfe0` |
| `+0x4c` | ptr | `{int16 root id; int16 object slot; ...}`, drives the draw pass |
| `+0x50` | ptr | one vec4 a segment, `999.0f` ends the list |
| `+0x54` | ptr | vertex indices the skinning pass walks |
| `+0x58` | ptr | copied to run-time `+0x5c`, not read per frame |
| `+0x5c` | ptr | optional second chain descriptor, five pointers |
| `+0x60` | ptr | this record's second draw pass header |

The simulation is `FighterStrand` in doa2u-re `recomp-runtime/game_fighter_mesh.c`
(DOA2U `0x591a0`); DOA3's is `FUN_00042540` (`0x42540`), same 0x68-byte record
and the same fields.

### Kind 2: a cloth sheet (skirt, sleeve, cape)

`FUN_0004cad0` (`0x4cad0`) and `FUN_0003adf0` (`0x3adf0`) read the same
descriptor but expand it into differently sized run-time records, and their
formulas read two parameters one float apart:

| offset | meaning |
|--:|--|
| `+0x00` | subtype (0 or 1) |
| `+0x01` | axis mode for the initial spread: 0 = x, 1 = y, else z |
| `+0x04` | byte copied to the record |
| `+0x05` | rows, strands across the sheet (DOA2U clamps 0x1c, DOA3 0x10) |
| `+0x06` | links per row (both clamp 0x18) |
| `+0x07` | start angle, 0xff = rows/2 |
| `+0x08` | a float in DOA2U (run-time `+0x0c`), a byte in DOA3 |
| `+0x0c` | default value of a row |
| `+0x0c..+0x30` | floats: gravity, follow, damping, spread, stiffness |
| `+0x34`, `+0x38`, `+0x3c` | pointers to per-row value, angle and scale arrays |
| `+0x40..+0x58` | pointers, relocated by both games |

DOA2U builds the spread from `+0x20` (radius) and `+0x24` (axis); DOA3 from
`+0x1c` and `+0x20`. The descriptor is copied unchanged, so a ported cloth
keeps the DOA2U numbers but is stepped by DOA3's formula.

### Kind 3, 5, 0

- Kind 3: an attachment node. Byte `+0x02` picks a matrix slot, `+0x00` names a
  node, `+0x04..+0x0c` is a translation (three floats) and `+0x14/+0x16/+0x18`
  are x/y/z rotations in 16-bit turns (`FUN_0003eba0`, `0x3eba0`).
- Kind 5: a simulated point list. `+0x1c` points at vec4s that end at `999.0f`;
  the update is `FUN_00042a90` (`0x42a90`).
- Kind 0: an emitter that follows a bone through a small state machine
  (`FUN_0003dcb0`, `0x3dcb0`); `+0x04..+0x24` are offsets and
  `+0x2c/+0x2e/+0x30` are three ids.

## The conversion

The two games read kinds 0, 1, 2, 3, 5, -2, -5 and -6 out of the same bytes, so
a DOA2U section carries over as it is. `tools/doa2u_physics.py`:

1. decrypts the `.cat` if it is still ciphertext, and slices out section 1;
2. reads the `(kind, offset)` table;
3. keeps the portable kinds, drops the rest, and drops a `-2` pass whose
   anchor record was dropped;
4. applies DOA3's per-fighter array sizes as caps, because DOA3 holds fewer
   records than DOA2U in two arrays (see below);
5. rewrites the table in place, zero-fills the rest of the old table area, and
   leaves every byte after it untouched;
6. optionally rewrites the bone matrix slot (`+0x01`) of kind 1 through a
   caller-supplied map.

Leaving the data region untouched is what makes the conversion safe: every
pointer in the section is relative to the section start, so as long as the
caller copies the section as one block and points header word 1 at it, no
pointer inside it has to be recomputed.

```python
result = doa2u_physics.convert_physics(cat, bone_map={2: 3})
new_cat = base + result.section            # header word 1 = its offset
print(result.kind_counts, result.dropped)  # what survived, what did not
```

What the model conversion must keep, because the physics points into it:

- the object slot numbers the id lists and the `-5`/`-6` records name (indexes
  into the fighter's object table, `0x80b7a4` in DOA2U, `0x3c8404` in DOA3);
- the vertex buffer byte offsets in `+0x44`, `+0x50` and `+0x54`;
- the bone numbering behind the kind-1 `+0x01` slot, unless `bone_map` says
  otherwise.

### Per-fighter array sizes

| kind | DOA2U base (block `0xf994`) | DOA2U holds | DOA3 base (block `0x215a0`) | DOA3 holds |
|--:|--|--:|--|--:|
| 1 | `0x80b7b8` | 80 | `0x3c8414` | 40 |
| 2 | `0x80d838` | 8 | `0x3c9454` | 8 |
| 0 | `0x80dc18` | 3 | `0x3ca854` | 3 |
| 4 | `0x80df80` | 4 | `0x3cb10c` | 4 |
| 3 | `0x80df00` | 16 | `0x3cb0fc` | 2 |
| 5 | `0x80e0e0` | 16 | `0x3dd05c` | 16 |
| -6 / -5 | slots | 8 / 4 | slots | 8 / 4 |

Neither game bounds-checks these writes, so the caps matter: DOA2U's Bass
costume 03 has 51 strands (DOA3 holds 40) and Zack's costume 01 uses 10
attachment nodes (DOA3 holds 2).

## What is lossy

- **Kinds DOA2U added.** 4 is read through a different record in DOA3; 7, 8, 9,
  `0x0c`, `0x0e`, `0x0f` and `0x10` have no DOA3 reader at all. Across the
  retail DOA2U character costumes the dropped kinds are 7 (3 files), 8 (13),
  9 (2), `0x0c` (1) and `0x0e` (1). Those garments stop moving with the newer
  simulation; their mesh stays with the model.
- **Capped records.** Strands beyond 40 and attachment nodes beyond 2 are
  dropped (1 file for strands, 5 files for nodes).
- **Cloth formula.** Kind 2 keeps the DOA2U parameters but DOA3 steps them with
  its own spread offsets and smaller row limit, so a skirt may hang or swing a
  little differently.

## What the port does not do

A converted costume's physics section is the DOA2U section byte for byte, and
two kinds of reference in it still name DOA2U values:

- **Object slots.** A strand's id list — the pointer at `descriptor + 0x4c`,
  which DOA3's `FUN_0003a0f0` copies to run-time `+0x50`, and the second pass's
  list in the header at `descriptor - 0x14` — is a run of `(id, object slot)`
  pairs. In `kas00` the first ones read `(-2, 1), (-2, 0)`. The slot indexes the
  fighter's object table: DOA2U's costume has 74 objects, DOA3's 69, and
  `doa2u_costume` puts object `k` into the DOA3 slot whose bone it follows, so
  every slot in the list has to go through that object-to-slot map. It does not,
  so a ported strand drives whichever object sits at the DOA2U index, and the
  `-5`/`-6` vertex copies move vertices between the wrong parts.
- **Vertex offsets.** `descriptor + 0x44` is a byte offset into the named
  object's vertex buffer (its index lists at `+0x54` are vertex numbers in the
  same space). An object that keeps its vertex order converts in place, so the
  offset stays valid — unless the DOA2U object stored explicit weights, whose
  vertices shrink from `32 + 4 * weights` to 32 bytes and need
  `offset / old_stride * 32`. They are not rescaled.

Both are why this prototype ships `--drop-physics`: the converted costume keeps
the reference cat's soft-body table emptied (and says so) instead of driving the
wrong objects. Doing it right needs the model conversion to hand
`convert_physics` its object-to-slot map and each object's old stride, and a
fight to check the result in.

## How this was checked

- Every costume `.cat` in the reference DOA3 save makes the converter reproduce
  section 1 byte for byte (all except `samA0.cat`, which uses kind `0x0b` and is
  reported as dropped).
- Every DOA2U character costume in `datahdd2.afs` converts, and the region after
  the table stays byte-identical to the source.
- `tools/test_doa2u_physics.py` covers the decrypt, the table, the drop and cap
  rules, the bone map and the layout preservation with synthetic bytes.

Not verified: a converted costume played in the port. The hair and cloth
descriptors name the DOA2U model's object slots and vertex offsets (see
[What the port does not do](#what-the-port-does-not-do)), so that check needs
those references remapped first.
