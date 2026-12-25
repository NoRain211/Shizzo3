# DOA2U costume physics, faces and hands

How a Dead or Alive 2 Ultimate costume stores the motion of hair, cloth,
ribbons, faces and fingers, how Dead or Alive 3 reads the same things, and what
the converters do:

- `tools/doa2u_physics.py` writes section 1 of the DOA3 `.cat` (soft bodies).
- `tools/doa2u_face.py` writes section 2 (face, chest and hand shapes).

`tools/doa2u_costume.py` converts the model and calls both. Addresses are from
the retail executables: `DOA2.xbe` for DOA2U and the USA `default.xbe` for DOA3.

**Status.** The converted data was checked offline, and the costumes with cloth
were looked at in a fight (see [How this was checked](#how-this-was-checked)).

## Where the data is

A costume is a pair of files, `.xpr` (model) and `.cat`. Header word 0 of the
`.cat` is `0x20` for DOA2U and 1 for DOA3; words 1 to 4 are the offsets of four
sections. DOA2U encrypts the file (`0x289de0`); DOA3 hides the offsets with a
key made from word 0. `doa2u_costume` undoes both.

| Section | DOA2U | DOA3 |
|--:|--|--|
| 0 | object and bone lists, and `apa\0`: which pose uses which shape | object lists |
| 1 | soft bodies | soft bodies |
| 2 | `apv\0`: the shapes | `LNK\0` `0100`: the shapes and the poses |
| 3 | joints | joints |

## Section 1: soft bodies

A table of `u8 kind, 3 pad, u32 offset` entries, ended by kind `0xff`, then the
records. Offsets count from the start of the section.

- Kind -2 is another record for the entry before it, which the game can switch
  to in some scenes. Offset `0xffffffff` there means "no change".
- DOA3 adds the section's address to every pointer each time an entry names a
  record (`0x42240`, `0x3f060`). Two entries must therefore never share a
  record, a normal chain or a second-pass header. DOA2U files do share them.

| Kind | What it is | DOA2U builder | DOA3 builder | DOA3 holds |
|--:|--|--|--|--:|
| 0 | emitter that follows a bone | `0x4db40` | `0x3bb60` | 3 |
| 1 | strand: hair, tail, cord | `0x4bed0` | `0x3a0f0` | 40 |
| 2 | cloth sheet: skirt, sleeve, cape | `0x4cad0` | `0x3adf0` | 8 |
| 3 | attachment node: an object at a fixed place on a bone | `0x4e0f0` | `0x3ce40` | 2 |
| 5 | points that swing about a rest place | `0x4e200` | `0x3ceb0` | 16 |
| -5 | normals recomputed for a moving object | `0x4ec90` | | 4 |
| -6 | vertices copied from one object to another | `0x4e750` | | 8 |

DOA2U holds 80 strands and 16 nodes. Neither game checks these limits. DOA3 has
four more:

- One pool of 800 matrices for each fighter. A strand takes one for each link, a
  sheet `columns * (rows + 1)`, a kind 5 record one for each point.
- 16 links in a strand; 16 columns and 24 rows in a sheet.
- 400 points in a normal chain.
- 4 entries with variants for each fighter, with up to 3 variants each.

A vertex reference is a byte offset into the object's 32-byte vertices. In most
lists bit 0 means that another reference follows for the same node.

`0xffffffff` stands for no reference, but both games stop there: DOA3 (`0x3ec50`,
`0x3f890`, `0x3fa50`) does not step over it, so every later node or cell of the
record finds it again and moves nothing. No retail record of kind 1, 2 or 5 in
either game has one. A cell that moves nothing gets an empty list of nodes, which
takes no reference at all.

### Strand (kind 1)

| Offset | Type | Meaning |
|--:|--|--|
| `+0x00` | u8 | links |
| `+0x01` | u8 | bone |
| `+0x02` | u8 | object of the vertex at `+0x44` |
| `+0x03` | u8 | draw pass; 0 and 4 only draw, with angles in degrees at `+0x24` |
| `+0x04` | f32 | length of a link |
| `+0x08` | f32 | gravity |
| `+0x10` | f32 | how much of the last movement stays |
| `+0x14` | f32[3] | root, in the bone's space |
| `+0x24` | f32[3] | a small steady push |
| `+0x34` | f32[4] | stiffness and the longest a link may get |
| `+0x44` | u32 | vertex the root follows, 0 for none |
| `+0x48` | ptr | colliders |
| `+0x4c` | ptr | what it draws |
| `+0x50` | ptr | nodes: a list of vec4 for each link, each ended by 999.0 |
| `+0x54` | ptr | one vertex reference list for each node |
| `+0x5c` | ptr | normal chain |
| `+0x60` | ptr | a second pass: five pointers that replace `+0x4c` to `+0x5c` |

The list at `+0x4c` starts with a tag. -2: the strand moves vertices of the
object that follows. -1: it draws that object at its root too. Otherwise it is
one or more object numbers for each link.

Nodes are in the link's own axes. Y runs back along the link and the bone's X
axis settles the twist, so the twist changes when the bone's axes do.

DOA3 adds `+0x44` to the address of the object's *record*, not of its vertices
(`0x425be`). No retail DOA3 costume uses the field.

### Cloth sheet (kind 2)

Both games use the same offsets.

| Offset | Type | Meaning |
|--:|--|--|
| `+0x00` | u8 | 0 for a ring, 1 for an open strip |
| `+0x01` | u8 | axis the ring goes round |
| `+0x02` | u8 | bone |
| `+0x03` | u8 | whether it draws the object itself |
| `+0x04` | u8 | object |
| `+0x05`, `+0x06` | u8 | columns, rows |
| `+0x07` | u8 | middle column, `0xff` for the default |
| `+0x08` | u32 | flags, below |
| `+0x34`, `+0x38`, `+0x3c` | ptr | values for each row, for each column, and the columns' angles |
| `+0x40` | ptr | roots: a vec4 for each column |
| `+0x44` | ptr | vertex references for each cell |
| `+0x48` | ptr | colliders |
| `+0x4c` | ptr | normal chain |
| `+0x50` | ptr | vertices the roots follow (flag 8) |
| `+0x54` | ptr | how the sheet bends with a joint |
| `+0x58` | ptr | nodes for each cell (flag `0x80`) |

Flags: 2 slit, 4 the edges collide too, 8 the roots follow vertices, `0x10`
rigid distances, `0x40` one more row of references at the bottom, `0x80` nodes.
Only DOA2U has `0x100`: nodes in the axes of the cloth, which turn with it.

The record at `+0x54` names joints. DOA2U numbers four of them differently (18,
22, `0x20`, `0x21` are DOA3's 17, 18, 15, 16), and DOA3 only bends along Z.

### Points (kind 5)

Both games use the same offsets: `+0x00` u8 bone, `+0x02` u16 object, `+0x04` six
floats, `+0x1c` rest places, `+0x20` nodes, `+0x24` vertex references, `+0x28`
normal chain, `+0x2c` how far each point may go.

The game takes a rest place through the bone's matrix, swings it, takes it back
through the same matrix and writes the vertex (DOA3 `0x42a90`, `0x3ec50`). The
rest place is therefore the vertex as modelled, in the axes of the bone that
*draws* the object. DOA2U's trouser records often name another bone: the hip for
an object on the thigh, the thigh for one on the shin. That is harmless there,
because all of DOA2U's limb bones share the hip's axes. In DOA3 they do not.

### Vertex copy (kind -6)

A u16 tag, the object copied from, the object copied to, and at `+0x08` a list:
a source vertex, then its targets. DOA2U (`0x4e390`) copies when the tag is
`0xffff` or even; every stock record has `0xffff`. DOA3 (`0x3ef90`) copies for an
even tag always, but for an odd one, which all its own records have, only on
stage `0x3f`. Tag 0 is never copied.

### Colliders

Rows of 28 bytes: bone, shape, six floats; shape `0xff` ends them. Shapes 0 to 7
mean the same in both games. DOA2U also names bones `0x82` to `0x89`: its limb
bones, already in DOA3's axes.

## The soft-body conversion

`build_physics_section(cat, layout, xpr)` writes every record again and returns
the section and one line for each thing it left out.
`convert_physics_section(cat, base_cat, layout, xpr)` logs those lines and
returns the section. The base costume's own records are not used.

- Object numbers, vertices and bones go through the converter's `CostumeLayout`.
  A vertex outside the converted object raises `PhysicsError`, so no record can
  write to another object.
- Positions, directions, nodes, colliders, angles and the normal chain's fixed
  normals turn into the DOA3 bone's axes.
- `link_object_turns` tells the model converter how to turn objects that a
  strand draws one for each link.
- Attachment nodes past the second become strands that only draw.
- A sheet wider than 16 columns becomes overlapping open strips. Each vertex is
  written by one strip only; the cells that a strip only simulates have no nodes.
- Kind 5 records get the bone that draws their object.
- Vertex copies get the tag 2, so that they always run.

When something does not fit, records that draw nothing of their own go first,
then those with the fewest vertices.

### What is lost

- Kinds 7, 8, 9, `0xc` and `0xe`. DOA3 has no reader for them, or (9) one that
  was not compared with DOA2U's.
- Strands past 40, variant sets past 4, normals of chains over 400 points and
  bends that are not along Z.
- A strand or sheet edge that follows a vertex stays where the vertex was
  modelled. It needs `xpr`; without it such a strand is dropped.
- A slit in a sheet wider than 16 columns opens from the top. DOA2U keeps its
  first rows closed.
- Nodes in the cloth's axes keep the angle they were modelled at.
- DOA2U's glow (node mode 4) is drawn once, not as several faded copies.

## Section 2: faces, chest and hands

Both games move a mesh's vertices from a rest pose to modelled shapes.

### DOA2U

`apv\0`, a count and one offset for each set: right hand, left hand, eyes,
mouth, chest. Offsets count from the tag.

A set is seven words: shapes, object, positions, normals, then the offsets of
the shape table, the position references and the normal references. Bit 31 of the
object means that X is mirrored (the left hand). The shape table holds two
offsets for each shape, to its positions and its normals, as floats. Shape 0 is
the rest pose. Positions are absolute.

`apa\0` is the block of kind 6 in section 0. It holds a count and offsets of
three tables: hands, eyes, mouth. Offsets count from `0x14` in the file. A table
is a count, an offset to `(pose, shape)` byte pairs, and lists of in-between
shapes to show on the way to a shape.

### DOA3

`LNK\0`, `0100`, the words 2, `0x10`, then the offsets of two blocks. Each block
is a count and offsets from the block's start; -1 switches an entry off.
`0x4b920` reads them.

The nine entries are shapes:

| Entry | Shapes |
|--:|--|
| 0 | eyes |
| 2 | mouth |
| 3 | chest: up, down |
| 5, 6 | left hand, right hand: positions |
| 7, 8 | left hand, right hand: normals |

An entry is a shape count and offsets of its chunks. Chunk 0 groups the vertices
that move alike: `u16 length, vertices...`, ended by 0. Chunk 1 is the rest pose
and the others are differences from it, one `i16[3]` for each group. Positions
are divided by 32768 and normals by 32767.

The five tables are poses:

| Table | Content |
|--:|--|
| 0, 1 | eyes, mouth: a shape count, 24, then the shape for each pose; -1 for none |
| 2, 3 | right hand, left hand: a shape count, 28, then for each pose a count and offset of its frames (up to 6) |
| 4 | four floats: how the chest bounces |

A pose without a shape shows the rest pose.

### The conversion

`build_face_section(cat, base_cat, layout)` returns the section and a line for
each pose that stays at rest although the base costume has it.
`convert_face_section(cat, xpr, base_cat, base_xpr, layout)` logs the lines. A
vertex outside the object that the bone draws raises `FaceError`.

The games number their poses differently. The pairs below come from comparing
how the shapes move the same faces and hands in both games:

| Table | DOA3 pose from DOA2U pose |
|--|--|
| Eyes | 1 from 1 |
| Mouth | 2 from 2, 3 from 3, 4 from 6, 5 from 4, 6 from 5, 7 from 7 |
| Hands | 1, 3, 6, 14, 16 from the same; 4 from 6; 7 from 7 or 8; 8 from 8 or 9; 9 from 9 or 8; 10 from the 10 with in-betweens; 11 from 13 or 11; 13 from 13, 16 or 11; 27 from the first frame of 6 |

Face poses 8 and 9 are the fighter's own expressions and have no fixed number in
DOA2U. The converter takes the DOA2U shape that moves the face most like the
base costume's, if the two are alike enough (a cosine of 0.75). A base costume
without an `LNK` block has nothing to compare, so 8 and 9 stay at rest.

The chest uses the spring that every retail DOA3 costume has.

## How this was checked

The unit tests use synthetic data. The rest was run on the owner's own discs,
with every stock DOA2U costume except Tengu's (164) and 80 costumes made from
Dead or Alive 4's:

- All convert. A separate reader followed every record and found each offset,
  count and vertex reference in bounds and inside the costume's own objects, no
  record relocated twice, and no DOA3 limit exceeded. The same held with object
  numbers and vertices shuffled at random.
- The rest position that DOA3's formulas give for each soft-body vertex was
  compared with the model. The median error is 0; 99% are within 5.3 mm. Most
  of the larger ones are in the DOA2U data as well.
- Every face and hand shape equals a DOA2U shape, and the face's rest pose is
  within 0.5 mm of the converted mesh.
- 60 DOA3 costumes were converted to DOA2U with the sister project's tool and
  back. The table and most fields return the same. The differences come from
  DOA3's own kinds and fields that DOA2U lacks, from skeletons of other lengths,
  and from shapes that the first tool replaces.

- Every costume was run in the game. Standing, their skirts lay over the thighs,
  their trousers on the legs and their trims on the capes. Twenty of them were
  also looked at while hit or knocked down.

Not checked: other moves and stages, and the same poses in DOA2U.
