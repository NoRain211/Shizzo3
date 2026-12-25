"""Convert a Dead or Alive Ultimate costume to the Dead or Alive 3 costume format.

:func:`convert_costume` rewrites a DOA2U pair as a DOA3 one.  The two cats name
the same bones, so every object keeps its bone; a DOA3 costume of the same
character supplies the skeleton to fit and what DOA2U keeps in its executable.
See ``docs/doa2u-costumes.md`` for both formats and ``doa2u_format`` for the readers.
"""

from __future__ import annotations

import logging
import math
import statistics
import struct
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field

from doa2u_face import build_face_section
from doa2u_format import (
    BONES, DOA3_AXES, HAND_PARENTS, IDENTITY, MASK32, MATERIAL_BLOCK, MDL_OFFSET, MODEL_TAG,
    OBJECT_TABLE, OBJECT_TAG, ORIGIN, PARENTS, TO_DOA3, TURNS, VERTEX_SIZE, WEIGHTED_BONES, WRIST_FRAMES, XPR_MAGIC,
    CostumeError, CostumeLayout, Joint, Lists, Object, ObjectLayout, Vec, add, bank_textures, decrypt_cat,
    decrypt_xpr, doa2u_commands, doa2u_lists, doa3_lists, parse_doa2u, parse_doa3, plain_doa3_cat, read_joints,
    texture_stages, turn, u32,
)
from doa2u_physics import build_physics_section, link_object_turns, soft_body_bones

log = logging.getLogger(__name__)

DATA_ALIGN = 0x80
#: Retail banks keep their header (records and resource table) 2 KiB aligned.
HEADER_ALIGN = 0x800
#: DOA3's object table holds 128 pointers a fighter; the last one is kept free.
MAX_OBJECTS = 127
#: DOA3's joint table holds 16 records a fighter (FUN_0004f4b9).
MAX_JOINTS = 16
#: Textures the port gives a save costume (COSTUME_MAX_TEXTURES).
MAX_TEXTURES = 256
#: The largest files the port loads for a save costume (COSTUME_BLOCK_XPR, COSTUME_BLOCK_CAT).
MAX_XPR, MAX_CAT = 0xC00000, 0x400000
#: Texture stages a DOA3 material may name: the game clears the one after the
#: last (FUN_00157700), and the device has four.
MAX_STAGES = 3
#: Stage texture number for "no texture".
NO_TEXTURE = 0x888


def _align(value: int, alignment: int) -> int:
    return value + (-value) % alignment


def _sphere(vertices: bytes, indices) -> tuple[float, float, float, float]:
    """The bounding sphere the fight culls by: the box centre and the farthest vertex."""
    points = [struct.unpack_from("<3f", vertices, VERTEX_SIZE * index)
              for index in set(indices)]
    if not points:
        return (0.0, 0.0, 0.0, 0.0)
    centre = [(min(p[axis] for p in points) + max(p[axis] for p in points)) / 2 for axis in range(3)]
    return (*centre, max(math.dist(point, centre) for point in points))


def _curve(weight: int) -> tuple[float, float, float]:
    """The blend of both games' joints (DOA3's table at 0x2fd420).

    How much of the child's pivot, the parent's and the middle one a vertex
    with ``weight`` sixteenths of the parent follows.
    """
    t = weight / 16
    return 1 - 3 * t + 2 * t * t, 2 * t * t - t, 4 * t * (1 - t)


def _pivot(pivots: list[Vec], offset: Vec, weight: int) -> Vec:
    """Where the joint's curve is at ``weight`` in bind pose, in the child's space."""
    child, parent, middle = _curve(weight)
    point = add(ORIGIN, pivots[0], child)
    point = add(point, add(pivots[1], offset, -1), parent)
    return add(add(point, add(pivots[2], offset, -1), middle / 2), pivots[3], middle / 2)


def _joint_offset(joint: Joint, obj: Object, axes=IDENTITY) -> Vec | None:
    """The child bone's origin in the parent's space, from the joint's own rows.

    ``axes`` are the rows that turn the object's vertices into DOA2U's axes.

    In bind pose a row lands on the vertex it writes, so each run gives the
    offset; the full-weight runs give it directly.
    """
    full, partial = [], []
    for weight, position, _, vertices in joint.runs:
        gap = add(position, turn(axes, obj.position(vertices[0])), -1)
        if weight == 16:
            full.append(gap)
            continue
        child, parent, middle = _curve(weight)
        share = parent + middle / 2
        if share > 0.2:
            point = add(add(gap, joint.pivots[0], child), joint.pivots[1], parent)
            point = add(add(point, joint.pivots[2], middle / 2), joint.pivots[3], middle / 2)
            partial.append(tuple(value / share for value in point))
    gaps = full or partial
    return tuple(statistics.median(axis) for axis in zip(*gaps)) if gaps else None


def _offsets(joints: list[Joint], objects: list[Object], doa3: bool) -> dict[int, Vec]:
    """Bone -> its origin in its parent's space, for the joints a costume has."""
    offsets = {}
    for joint in joints:
        if joint.parent == HAND_PARENTS.get(joint.bone, PARENTS.get(joint.bone)):
            axes = DOA3_AXES.get(joint.bone, IDENTITY) if doa3 else IDENTITY
            offset = _joint_offset(joint, objects[joint.obj], axes)
            if offset:
                offsets[joint.bone] = offset
    return offsets


def _parent_weight(obj: Object, vertex: int) -> int:
    """A weighted vertex's share of the parent bone, in sixteenths."""
    if not obj.weights:
        return 0
    own = struct.unpack_from("<f", obj.vertices, vertex * obj.vertex_size + 12)[0]
    return min(16, max(0, math.floor(16 * (1 - own) + 0.5)))


def _seam_offset(child: Object, parent: Object) -> Vec | None:
    """The offset of a weighted object, whose joint has no rows to give it.

    The object's vertices that follow only the parent lie on the parent mesh's
    edge, so the difference that most of them share is the offset.
    """
    ring = [child.position(v) for v in range(child.vertex_count) if _parent_weight(child, v) == 16]
    mesh = {parent.position(v) for v in range(parent.vertex_count)}
    votes: dict[tuple[int, ...], list[Vec]] = {}
    for point in ring:
        for other in mesh:
            gap = add(other, point, -1)
            votes.setdefault(tuple(round(value * 2000) for value in gap), []).append(gap)
    best = max(votes.values(), key=len, default=[])
    if 2 * len(best) <= len(ring):
        return None
    return tuple(statistics.median(axis) for axis in zip(*best))


#: Joints this close are at one place: skeletons differ by 19 mm or more, and a
#: costume's own rows can be off by 2 mm.
SAME_JOINT = 0.005


class _Skeleton:
    """Moves DOA2U bone-space points onto the DOA3 costume's skeleton.

    Most fighters have one skeleton in both games.  Where a limb's length
    differs its points move along with the joint at its end, and the torso and
    hips spread the difference between their joints.  Vectors use DOA2U's axes.
    """

    #: Limb bone -> the bone at its far end.
    ENDS = {4: 5, 8: 4, 10: 11, 14: 10, 6: 7, 7: 3, 12: 13, 13: 9, 19: 5, 20: 11}

    def __init__(self, source: dict[int, Vec], target: dict[int, Vec]) -> None:
        self.source = dict(source)
        #: Bone -> how far its origin moves in its parent's space.
        self.change = {}
        for bone in source.keys() & target.keys():
            change = add(target[bone], source[bone], -1)
            if math.hypot(*change) > SAME_JOINT:
                self.change[bone] = change
        for elbow, wrist in ((4, 5), (10, 11)):
            if elbow in self.change and wrist not in target:
                # No joint at the base's wrist to measure: only the elbow moves
                # along the arm between the games, so the forearm makes up for it.
                self.change[wrist] = add(ORIGIN, self.change[elbow], -1)
                self.source.setdefault(wrist, source[elbow])

    def shift(self, bone: int, point: Sequence[float]) -> Vec:
        """How far a point of a DOA3-numbered bone moves."""
        if not self.change:
            return ORIGIN
        if bone in self.ENDS:
            end = self.ENDS[bone]
            if end not in self.change:
                return ORIGIN
            axis = self.source[end]
            along = sum(p * a for p, a in zip(point, axis)) / sum(a * a for a in axis)
            return add(ORIGIN, self.change[end], min(1.0, max(0.0, along)))
        left = point[0] > 0
        if bone == 0 and 1 in self.source and 8 in self.source:
            up = min(1.0, max(0.0, point[1] / self.source[1][1]))
            out = min(1.0, abs(point[0] / self.source[8][0]))
            neck = self.change.get(1, ORIGIN)
            arm = self.change.get(8 if left else 14, ORIGIN)
            return add(ORIGIN, add(neck, add(arm, neck, -1), out), up)
        if bone == 2 and 0 in self.source:
            up = min(1.0, max(0.0, point[1] / self.source[0][1]))
            thigh, waist = self.change.get(6 if left else 12, ORIGIN), self.change.get(0, ORIGIN)
            return add(thigh, add(waist, thigh, -1), up)
        return ORIGIN

    def fit(self, bone: int, point: Sequence[float]) -> Vec:
        return add(point, self.shift(bone, point))


# ---- Materials ---------------------------------------------------------------

#: Real triangles per strip command the rebuild writes; even, so every command
#: after the first starts at an even strip position and keeps its winding.
STRIP_CHUNK = 60
RECORD_TRAILER = struct.pack("<2I", 0, 0x12345678)


def _strip_commands(strip: list[int]) -> tuple[list[int], list[tuple[int, int, int, int]]]:
    """Cut one stitched triangle strip into DOA3 strip commands.

    The fight draws each command as a strip of its own: ``(0, 0x40 + 0x20 * n,
    start, n)`` with ``n`` real triangles.  The first command covers ``n + 2``
    indices; every later one opens with two joiner indices (the previous
    command's last index, then its own first), as the game's own lists do, and
    covers ``n + 4``.  Consecutive commands overlap by two strip indices, so no
    triangle is lost at a cut.
    """
    out: list[int] = []
    commands = []
    start = 0
    while True:
        remaining = len(strip) - start
        count = remaining - 2 if remaining - 2 <= STRIP_CHUNK else STRIP_CHUNK
        piece = strip[start:start + count + 2]
        if out:
            commands.append((0, 0x40 + 0x20 * count, len(out), count))
            out += [out[-1], piece[0]] + piece
        else:
            commands.append((0, 0x40 + 0x20 * count, 0, count))
            out += piece
        if start + count + 2 >= len(strip):
            return out, commands
        start += count


def _fit_stages(command: bytes) -> bytes:
    """A DOA2U command with no more texture stages than DOA3 draws.

    Mode 3 shows a texture and mode 4 blends one over it by the texture's own
    alpha, so a texture blended over itself changes nothing and can go.
    """
    stages = [struct.unpack_from("<4I", command, at) for at in texture_stages(command)]
    if len(stages) <= MAX_STAGES:
        return command
    stages = [stage for number, stage in enumerate(stages)
              if not (number and stages[number - 1] == (stage[0], stage[1], 3, stage[3]) and stage[2] == 4)]
    if len(stages) > MAX_STAGES:
        raise CostumeError(f"a material has {len(stages)} textures, more than DOA3's {MAX_STAGES}")
    return command[:0x64] + struct.pack("<I", len(stages)) + command[0x68:0x70] + b"".join(
        struct.pack("<4I", *stage) for stage in stages)


#: DOA3's lighting word (+0x20) for DOA2U's lighting and specular bits:
#: FUN_00156810 turns LIGHTING and SPECULARENABLE both on for 0, both off for
#: 2, and only lighting on for 4; DOA3 has no specular-only mode.
LIGHTING_MODES = {3: 0, 1: 4, 2: 2, 0: 2}
#: DOA2U draw paths (marker bits 0-2, model_draw) that queue a range for the
#: sorted, blended pass, as DOA3's draw type 1 does (kasA0's hair and eyes).
BLENDED_PATHS = {1, 3, 4, 5}
#: The cull mode a block's first strip command sets, by the cull bits in its
#: flags word (+0x0c), as DOA2U's engine maps them (DOA2.xbe 0x7b0278).
#: Retail DOA3 blocks wound as DOA2U's strips are use 0x900 for flag 1 too.
CULL_MODES = {0: 0, 1: 0x900, 2: 0x901, 3: 0}
#: Stage modes that read the texture's alpha; DOA3 marks those textures.
ALPHA_MODES = {1, 4}


def _doa3_material(command: bytes, colours: bytes, sphere, alpha: set[int]) -> bytes:
    """A DOA3 block's head for one DOA2U material command.

    Words 0-8 are the marker (bit 0 turns fog off), the size (set with the
    commands, see :func:`_material_block`), the draw type (low half 1 blended
    or 0 plain; high half 2 leaves the depth buffer alone, DOA2U's flag 8), the
    flags word's cull bits, the bounding sphere and the lighting word.  The
    D3DMATERIAL8 and the stages follow as in DOA2U, with ``S`` at +0x68 and the
    stages, whose first word is a texture number, at +0x6c.
    """
    stages = bytearray(command[0x70:0x70 + 16 * u32(command, 0x64)])
    for stage in range(0, len(stages), 16):
        struct.pack_into("<I", stages, stage + 4, u32(stages, stage) in alpha)
    flags = u32(command, 0x0C)
    draw_type = (u32(command, 0) & 7 in BLENDED_PATHS) | (0x20000 if flags & 8 else 0)
    head = struct.pack("<4I4fI", MATERIAL_BLOCK | (flags >> 2 & 1), 0, draw_type, flags & 3,
                       *sphere, LIGHTING_MODES[u32(command, 0x68) & 3])
    return head + colours + struct.pack("<I", len(stages) // 16) + bytes(stages)


def _material_block(head: bytes, commands, base: int) -> bytes:
    """A DOA3 material block: ``head``, the strip count, a spare word, the commands.

    The fight draws a block's commands as one strip from the first command's
    first index, culled as the first command says; each is ``(size, first
    index, triangles, cull)``, and a later command's cull of 2 would add a
    parity index, so every command carries the block's mode.  The block is
    ``29 + 4S + 4n`` dwords.
    """
    cull = CULL_MODES[u32(head, 0x0C) & 3]
    stages = u32(head, 0x68)
    block = bytearray(head)
    struct.pack_into("<I", block, 4, 29 + 4 * stages + 4 * len(commands))
    block += struct.pack("<2I", len(commands), 0)
    for _, size, start, count in commands:
        block += struct.pack("<4I", size, base + start, count, cull)
    return bytes(block)


def _doa3_blocks(obj: Object) -> list[bytearray]:
    """A DOA3 object's material blocks."""
    blocks = []
    cursor = 0
    while cursor + 8 <= len(obj.material) and u32(obj.material, cursor) & MATERIAL_BLOCK:
        size = 4 * u32(obj.material, cursor + 4)
        if size < 0x74:
            raise CostumeError(f"base object {obj.index} has a malformed material block")
        blocks.append(bytearray(obj.material[cursor:cursor + size]))
        cursor += size
    return blocks


def _base_skin(cat: bytes, objects: list[Object], head: int) -> bytes | None:
    """The colours DOA3 draws the character's skin with.

    That is the head's first plain material after the cat's own overrides
    (section 0, kind 3): 0x4c-byte records ``(kind, object, material, flag, 17
    floats)``, where kind 1 sets one material, 2 every material of the object
    with that one's specular colour, and 3 every such material of the model
    (FUN_000495e0).
    """
    blocks = {(obj.index, number): block for obj in objects
              for number, block in enumerate(_doa3_blocks(obj))}
    section = u32(cat, 4)
    cursor = section + 4
    while kind := u32(cat, cursor):
        at = section + u32(cat, cursor + 4)
        while kind == 3 and cat[at] != 0xFF:
            scope, obj, material = struct.unpack_from("<3H", cat, at)
            if (obj, material) in blocks:
                specular = bytes(blocks[obj, material][0x44:0x50])
                for (owner, number), block in blocks.items():
                    same = block[0x44:0x50] == specular
                    if ((owner, number) == (obj, material) or scope == 2 and owner == obj and same
                            or scope == 3 and same):
                        block[0x24:0x68] = cat[at + 8:at + 0x4C]
            at += 0x4C
        cursor += 8 if kind in (1, 3, 4) else 4
    for (owner, _), block in blocks.items():
        if owner == head and not u32(block, 8) & 1:
            return bytes(block[0x24:0x68])
    return None


def _colours(objects: list[Object], lists: Lists,
             skin: bytes | None) -> Callable[[int, int, bytes], bytes]:
    """How to colour a DOA2U command: ``(object, number, command) -> D3DMATERIAL8``.

    A cat override names a specular tag (+0x6c of a command): kind 1 sets one
    material, 2 the tag in one object, 3 the tag everywhere.  The skin's tag
    often has no override in the cat, because DOA2U's executable colours it for
    each character; it then takes the DOA3 costume's skin.
    """
    single = {(obj, material): colours
              for kind, _, obj, material, colours in lists.materials if kind == 1}
    tagged = {(obj if kind == 2 else None, tag): colours
              for kind, tag, obj, _, colours in lists.materials if kind != 1}
    head = next((obj for bone, obj in lists.high if bone == 1), None)
    if head is not None and skin:
        for command, _, _ in doa2u_commands(objects[head]):
            if u32(command, 0) & 7 not in BLENDED_PATHS:
                tagged.setdefault((None, u32(command, 0x6C)), skin)
                break

    def colours(obj: int, number: int, command: bytes) -> bytes:
        tag = u32(command, 0x6C)
        return (single.get((obj, number)) or tagged.get((obj, tag)) or tagged.get((None, tag))
                or command[0x20:0x64])
    return colours


# ---- Writing the DOA3 pair ---------------------------------------------------

@dataclass
class _Mesh:
    """An output object: DOA3 vertices, and ``(command, colours, strip)`` ranges."""

    vertices: bytearray = field(default_factory=bytearray)
    ranges: list[tuple[bytes, bytes, list[int]]] = field(default_factory=list)


#: One point and a strip of no area, for a bone with nothing to draw.
EMPTY_VERTEX = struct.pack("<8f", 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0)
EMPTY_COMMAND = struct.pack("<I", MATERIAL_BLOCK).ljust(0x70, b"\0")


def _write_bank(meshes: list[_Mesh], textures: list[bytes], texels: bytes) -> bytes:
    """Build the DOA3 ``.xpr``.

    The header holds the object records, each followed by its index list as the
    fight reads it (FUN_00157700), and the resource table.  The data after it
    is every object's vertex buffer, then the textures.
    """
    used = [(u32(command, stage), u32(command, stage + 8))
            for mesh in meshes for command, _, _ in mesh.ranges for stage in texture_stages(command)]
    if len(textures) > MAX_TEXTURES:
        raise CostumeError(f"{len(textures)} textures, more than DOA3's {MAX_TEXTURES}")
    named = {texture for texture, _ in used} - {NO_TEXTURE}
    if named and max(named) >= len(textures):
        raise CostumeError(f"a material names texture {max(named)} of {len(textures)}")
    alpha = {texture for texture, mode in used if mode in ALPHA_MODES} & named

    data = bytearray()
    records = bytearray()
    starts, relative = [], []
    first = OBJECT_TABLE + 4 * len(meshes)
    for number, mesh in enumerate(meshes):
        count = len(mesh.vertices) // VERTEX_SIZE
        if count > 0x10000:
            raise CostumeError(f"object {number} has {count} vertices, more than an index can name")
        starts.append(first + len(records))
        relative.append(len(data))
        data += mesh.vertices + b"\0" * (-len(mesh.vertices) % DATA_ALIGN)
        blocks = bytearray()
        words: list[int] = []
        for command, colours, strip in mesh.ranges:
            piece, strips = _strip_commands(strip)
            head = _doa3_material(command, colours, _sphere(mesh.vertices, strip), alpha)
            blocks += _material_block(head, strips, len(words))
            words += piece
        blocks += RECORD_TRAILER
        record = bytearray(0x60)
        record[:4] = OBJECT_TAG
        # The vertex offset at +0x14 waits for the header's size.
        struct.pack_into("<5I", record, 0x0C, count, count, 0, len(words),
                         starts[-1] + len(record) + len(blocks))
        struct.pack_into("<4f", record, 0x50, *_sphere(mesh.vertices, range(count)))
        records += record + blocks + struct.pack(f"<{len(words)}H", *words)
        records += b"\0" * (-len(records) % 4)
    table = b"".join(struct.pack("<3I", 0x00800001, offset, 0) for offset in relative)
    for entry in textures:
        kind, offset, lock, texture_format, size = struct.unpack("<5I", entry)
        # DOA3's banks put textures on DMA channel B (format bits 0-1 = 2).
        table += struct.pack("<5I", kind, len(data) + offset, lock, texture_format & ~3 | 2, size)
    table += struct.pack("<I", MASK32)
    data += texels
    model_end = first + len(records)
    header = _align(model_end + len(table), HEADER_ALIGN)
    out = bytearray(struct.pack("<5I", XPR_MAGIC, header + len(data), header, MATERIAL_BLOCK,
                                model_end - MDL_OFFSET))
    out += MODEL_TAG + struct.pack("<4I", len(meshes), len(textures), len(alpha), len(meshes))
    out += struct.pack(f"<{len(starts)}I", *starts) + records + table
    out += b"\0" * (header - len(out)) + data
    for start, offset in zip(starts, relative):
        struct.pack_into("<I", out, start + 0x14, header + offset)
    return bytes(out)


def _write_lists(lists: Sequence[tuple[int, list[int]]]) -> bytes:
    """Section 0: the ``0x100`` flags word, kind 1 with its script's offset, the script.

    The script is a byte string of marked lists: 0xfe a normal-detail object
    for each of bones 0-14, 0xfd the eyes, 0xfb the wrist halves of the
    forearms, 0xf9 the low-detail body, 0xf8 the shadow volumes, 0xf7 four
    loose parts.
    """
    script = b"".join(bytes((marker, *numbers)) for marker, numbers in lists if numbers)
    return struct.pack("<4I", 0x100, 1, 16, 0) + script + b"\xff"


def _write_joints(joints: list[Joint]) -> bytes:
    """Section 3: a zero-ended offset table, then each joint's record, rows and list.

    A record is the list's and the rows' offsets, then the object, bone, parent
    and flags bytes.  The rows are three pairs of matching axes (child,
    parent), the four pivots, then a position and a normal for each run.  The
    list is, for each weight, its runs of vertex byte offsets.
    """
    if len(joints) > MAX_JOINTS:
        raise CostumeError(f"{len(joints)} joints, more than DOA3's {MAX_JOINTS}")
    out = bytearray(4 * (len(joints) + 1))
    for number, joint in enumerate(joints):
        child, parent = TO_DOA3[joint.bone], TO_DOA3[joint.parent]
        rows = bytearray()
        for axis in IDENTITY:
            # The parent-space direction that is this axis of the child's.
            match = turn(parent, turn(DOA3_AXES.get(joint.bone, IDENTITY), axis))
            rows += struct.pack("<8f", *axis, 0.0, *match, 0.0)
        for pivot, axes in zip(joint.pivots, (child, parent, parent, child)):
            rows += struct.pack("<4f", *turn(axes, pivot), 1.0)
        listing = bytearray()
        for weight in (16, *range(1, 16)):
            runs = [run for run in joint.runs if run[0] == weight]
            if not runs:  # a weight with no runs would be read as one
                continue
            axes = parent if weight == 16 else child
            listing += struct.pack("<I", weight)
            for _, position, normal, vertices in runs:
                rows += struct.pack("<8f", *turn(axes, position), 1.0, *turn(axes, normal), 0.0)
                listing += struct.pack(f"<{len(vertices) + 1}I",
                                       *(vertex * VERTEX_SIZE for vertex in vertices), MASK32)
            listing += struct.pack("<I", MASK32)
        listing += struct.pack("<I", 0)
        struct.pack_into("<I", out, 4 * number, len(out))
        at = _align(len(out) + 12, 16)
        out += struct.pack("<2I4B", at + len(rows), at, joint.obj, joint.bone, joint.parent, 1)
        out += b"\0" * (at - len(out)) + rows + listing
    return bytes(out)


def _write_cat(sections: Sequence[bytes]) -> bytes:
    out = bytearray(0x14)
    for number, section in enumerate(sections, 1):
        if number > 1:  # the game knows a plain cat by section 0 at 0x14
            out += b"\0" * (-len(out) % 16)
        struct.pack_into("<I", out, 4 * number, len(out))
        out += section
    struct.pack_into("<I", out, 0, 1)
    return bytes(out)


# ---- Conversion --------------------------------------------------------------

#: A base costume's eye radius -> how much further right, up and forward DOA2U
#: sets the character's left eye bone than DOA3 does.  Both games keep these
#: bones in the executable, not in a costume, and they differ for Kasumi and Lei
#: Fang only (measured from both; the other fighters agree to 0.1 mm).
EYE_SHIFTS = {0.0188: (-0.0008, -0.0001, 0.0019), 0.0196: (-0.0004, -0.0016, 0.0056)}


def _eye_shift(objects: list[Object], lists: dict[int, list[int]]) -> Vec:
    if lists.get(0xFD):
        eye = objects[lists[0xFD][0]]
        across = [eye.position(vertex)[0] for vertex in range(eye.vertex_count)]
        for radius, shift in EYE_SHIFTS.items():
            if across and abs((max(across) - min(across)) / 2 - radius) < 1e-4:
                return shift
    return ORIGIN


def _fit_joint(joint: Joint, obj: Object, skeleton: _Skeleton, offset: Vec) -> tuple[Joint, list[Vec]]:
    """A joint on DOA3's skeleton, and its object's positions in the child's space.

    ``offset`` is the child's origin in the parent's space in DOA2U.  Each run
    is taken where the game draws it: the parent's side moves as the parent's
    mesh does, the child's as its own, and the blend in proportion.
    """
    bone, parent = joint.bone, joint.parent
    change = skeleton.change.get(bone, ORIGIN) if any(offset) else ORIGIN
    new_offset = add(offset, change)
    pivots = [skeleton.fit(side, pivot)
              for side, pivot in zip((bone, parent, parent, bone), joint.pivots)]
    positions = [skeleton.fit(bone, obj.position(vertex)) for vertex in range(obj.vertex_count)]
    runs = []
    for weight, position, normal, vertices in joint.runs:
        if weight == 16:
            position = skeleton.fit(parent, position)
            drawn = add(position, new_offset, -1)
        else:
            point = add(position, _pivot(joint.pivots, offset, weight))
            own = skeleton.shift(bone, point)
            other = add(skeleton.shift(parent, add(point, offset)), change, -1)
            drawn = add(point, add(own, add(other, own, -1), weight / 16))
            position = add(drawn, _pivot(pivots, new_offset, weight), -1)
        for vertex in vertices:
            positions[vertex] = drawn
        runs.append((weight, position, normal, vertices))
    return Joint(joint.obj, bone, parent, pivots, runs), positions


def _weighted_joint(obj: Object, bone: int, parent: int, offset: Vec) -> Joint:
    """A DOA2U weighted object as a joint that blends about the child's origin."""
    if obj.weights > 1:
        raise CostumeError(f"object {obj.index} blends more than two bones")
    runs = []
    for vertex in range(obj.vertex_count):
        weight = _parent_weight(obj, vertex)
        if weight:
            position = obj.position(vertex)
            normal = struct.unpack_from("<3f", obj.vertices,
                                        vertex * obj.vertex_size + 12 + 4 * obj.weights)
            runs.append((weight, add(position, offset) if weight == 16 else position,
                         normal, [vertex]))
    return Joint(obj.index, bone, parent, [ORIGIN, offset, offset, ORIGIN], runs)


def convert_costume(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    """Convert a DOA2U costume, encrypted or plain, to a DOA3 ``(xpr, cat)`` pair.

    ``base_xpr`` and ``base_cat`` are a DOA3 costume of the target character.
    It gives the skeleton to fit and the skin's colours.  Raises
    :class:`CostumeError` on anything DOA3 cannot hold.
    """
    try:
        return _convert(decrypt_xpr(xpr), decrypt_cat(cat), bytes(base_xpr), plain_doa3_cat(base_cat))
    except (struct.error, LookupError, ValueError, ArithmeticError) as error:
        raise CostumeError(f"malformed costume: {error}") from error


def _convert(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    objects, base_objects = parse_doa2u(xpr), parse_doa3(base_xpr)
    lists, base_lists = doa2u_lists(cat), doa3_lists(base_cat)
    joints = read_joints(cat, False)
    named = {obj for _, obj in lists.high + lists.low + lists.weighted}
    named.update(lists.shadow, lists.extra, (joint.obj for joint in joints))
    if named and max(named) >= len(objects):
        raise CostumeError(f"the .cat names object {max(named)} of {len(objects)}")
    if len(lists.shadow) not in (0, 15) or len(lists.extra) > 4:
        raise CostumeError(f"{len(lists.shadow)} shadow volumes and {len(lists.extra)} loose parts, "
                           "not DOA3's 15 and 4")

    joint_objects = {joint.obj for joint in joints}  # one stock costume lists them twice
    weighted = [(obj, *WEIGHTED_BONES[number]) for number, obj in lists.weighted if obj not in joint_objects]
    target_offsets = _offsets(read_joints(base_cat, True), base_objects, True)
    source_offsets = _source_offsets(joints, weighted, objects, lists, target_offsets)
    skeleton = _Skeleton(source_offsets, target_offsets)
    # DOA2U's 28 and 29 -> where their origin is on the forearm.
    wrists = {joint.parent: add(ORIGIN, _joint_offset(joint, objects[joint.obj]) or ORIGIN, -1)
              for joint in joints if joint.parent in WRIST_FRAMES}
    eye = _eye_shift(base_objects, base_lists)
    eye_shifts = {15: eye, 16: (-eye[0], eye[1], eye[2])} if any(eye) else {}

    def fit(bone: int, point: Sequence[float]) -> Vec:
        """A point of a DOA2U-numbered bone on DOA3's skeleton, in DOA2U's axes."""
        point = add(point, wrists.get(bone, ORIGIN))
        bone = BONES[bone]
        return add(point, eye_shifts[bone]) if bone in eye_shifts else skeleton.fit(bone, point)

    fitted = []
    for joint in joints:
        offset = source_offsets.get(joint.bone) or target_offsets.get(joint.bone) or ORIGIN
        if joint.parent in WRIST_FRAMES:
            origin, offset = wrists[joint.parent], ORIGIN
            joint.pivots[1:3] = (add(pivot, origin) for pivot in joint.pivots[1:3])
            joint.runs = [(weight, add(position, origin) if weight == 16 else position, normal, run)
                          for weight, position, normal, run in joint.runs]
        if joint.parent not in BONES or joint.bone not in PARENTS:
            raise CostumeError(f"joint {joint.bone}>{joint.parent} is not on DOA3's skeleton")
        joint.parent = BONES[joint.parent]
        fitted.append(_fit_joint(joint, objects[joint.obj], skeleton, offset))
    for obj, bone, parent in weighted:
        offset = source_offsets[bone]
        joint = _weighted_joint(objects[obj], bone, parent, offset)
        fitted.append(_fit_joint(joint, objects[obj], skeleton, offset))
    joint_positions = {joint.obj: (joint.bone, positions) for joint, positions in fitted}

    # The DOA2U bone each other object is drawn with, and whether it stretches.
    bones = {}
    doa2u_bones = {doa3: doa2u for doa2u, doa3 in reversed(BONES.items())}
    for bone, obj in lists.high + lists.low:
        if bones.setdefault(obj, (doa2u_bones[bone], True))[0] != doa2u_bones[bone]:
            raise CostumeError(f"object {obj} is drawn with two bones")
    for obj, bone, stretches in soft_body_bones(cat):
        if bone in BONES and obj < len(objects) and obj not in named:
            bones.setdefault(obj, (bone, stretches))
    # Two stock costumes also list a joint's object, with the joint's own bone.
    clash = [obj for obj in joint_positions.keys() & bones.keys()
             if BONES[bones[obj][0]] != joint_positions[obj][0]]
    if clash or len(joint_positions) != len(fitted):
        raise CostumeError("an object belongs to a joint and to something else")

    links = link_object_turns(cat, objects)
    vertices = []
    for obj in objects:
        rows, positions = links.get(obj.index), None
        if obj.index in joint_positions:
            bone, positions = joint_positions[obj.index]
            rows = TO_DOA3[bone]
        elif obj.index in bones:
            bone, stretches = bones[obj.index]
            rows = TURNS[bone]
            if stretches:
                positions = [fit(bone, obj.position(vertex)) for vertex in range(obj.vertex_count)]
        elif obj.weights:
            raise CostumeError(f"object {obj.index} is weighted but not listed as a joint")
        vertices.append(_doa3_vertices(obj, rows, positions))

    pieces, leads = _join_by_bone(lists, len(objects))
    if any(not pieces[obj] for obj in joint_positions):
        raise CostumeError("a joint's object shares its bone with another one")
    colours = _colours(objects, lists,
                       _base_skin(base_cat, base_objects, base_lists.get(0xFE, [0, 0])[1]))
    layout = CostumeLayout({bone: lambda point, bone=bone: turn(TURNS[bone], fit(bone, point)) for bone in BONES})
    meshes = []
    for index, numbers in enumerate(pieces):
        mesh = _Mesh()
        for number in numbers:
            piece = objects[number]
            first = len(mesh.vertices) // VERTEX_SIZE
            if number == index or not pieces[number]:
                layout.objects[number] = ObjectLayout(index, first, piece.vertex_count)
            mesh.vertices += vertices[number]
            words = struct.unpack(f"<{len(piece.indices) // 2}H", piece.indices)
            for slot, (command, start, count) in enumerate(doa2u_commands(piece)):
                strip = [first + word for word in words[start:start + count]]
                if max(strip) >= first + piece.vertex_count:
                    raise CostumeError(f"object {number} draws a vertex it does not have")
                mesh.ranges.append((_fit_stages(command), colours(number, slot, command), strip))
        meshes.append(mesh)

    drawn = _draw_lists(leads, lists, meshes)
    if len(meshes) > MAX_OBJECTS:
        raise CostumeError(f"{len(meshes)} objects, more than DOA3's {MAX_OBJECTS}")
    for mesh in meshes:
        if not mesh.ranges:
            mesh.vertices = mesh.vertices or bytearray(EMPTY_VERTEX)
            mesh.ranges = [(EMPTY_COMMAND, EMPTY_COMMAND[0x20:0x64], [0, 0, 0, 0])]

    physics, dropped = build_physics_section(cat, layout, objects)
    face, missing = build_face_section(cat, base_cat, layout)
    for line in dropped + missing:
        log.info("left out: %s", line)
    bank = _write_bank(meshes, *bank_textures(xpr))
    out = _write_cat((_write_lists(drawn), physics, face, _write_joints([joint for joint, _ in fitted])))
    if len(bank) > MAX_XPR or len(out) > MAX_CAT:
        raise CostumeError(f"a .xpr of {len(bank)} bytes and a .cat of {len(out)}, more than the port loads")
    return bank, out


def _source_offsets(joints: list[Joint], weighted: list[tuple[int, int, int]], objects: list[Object],
                    lists: Lists, target_offsets: dict[int, Vec]) -> dict[int, Vec]:
    """:func:`_offsets` of the DOA2U costume, with its weighted objects' bones."""
    offsets = _offsets(joints, objects, False)
    high_objects = {bone: obj for bone, obj in reversed(lists.high)}
    for obj, bone, parent in weighted:
        if bone in offsets:
            continue
        seam = _seam_offset(objects[obj], objects[high_objects[parent]]) if parent in high_objects else None
        target = target_offsets.get(bone)
        if not (seam or target):
            raise CostumeError(f"weighted object {obj} has no edge on its parent bone {parent}")
        near = seam and target and math.dist(seam, target) <= SAME_JOINT
        offsets[bone] = target if near or not seam else seam
    return offsets


def _join_by_bone(lists: Lists, count: int) -> tuple[list[list[int]], list[dict[int, int]]]:
    """DOA3 draws one object a bone, so join the ones DOA2U draws with the same bone.

    Returns the source objects each output object is made of, none for one that
    joined another, and bone -> object for the normal and the low detail.
    """
    pieces = [[index] for index in range(count)]
    leads: list[dict[int, int]] = []
    for entries in (lists.high, lists.low):
        leads.append({})
        for bone, obj in entries:
            lead = leads[-1].setdefault(bone, obj)
            if obj not in pieces[lead]:
                pieces[lead].append(obj)
    kept = {obj for lead in leads for obj in lead.values()}
    for obj in {obj for lead in kept for obj in pieces[lead]} - kept:
        pieces[obj] = []
    return pieces, leads


def _draw_lists(leads: list[dict[int, int]], lists: Lists, meshes: list[_Mesh]) -> list[tuple[int, list[int]]]:
    """The lists of :func:`_write_lists`.

    A list needs every entry, so a bone with no object gets one that draws
    nothing, which may be added to ``meshes``.
    """
    high, low = ([lead.get(bone) for bone in range(15)] for lead in leads)
    drawn = [(0xFE, high), (0xFD, [leads[0].get(bone) for bone in (15, 16)]),
             (0xFB, [leads[0].get(bone) for bone in (19, 20)]), (0xF9, low)]
    drawn = [(marker, numbers) for marker, numbers in drawn if any(n is not None for n in numbers)]
    empty = next((index for index, mesh in enumerate(meshes) if not mesh.ranges), len(meshes))
    if empty == len(meshes) and any(None in numbers for _, numbers in drawn):
        meshes.append(_Mesh())
    drawn = [(marker, [empty if number is None else number for number in numbers])
             for marker, numbers in drawn]
    drawn.append((0xF8, lists.shadow))
    # 0xe0 stands for 0xff, no object.
    drawn.append((0xF7, lists.extra and (lists.extra + [0xE0] * 4)[:4]))
    return drawn


def _doa3_vertices(obj: Object, rows, positions: list[Vec] | None) -> bytes:
    """An object's DOA3 vertices: no weights, turned by ``rows``.

    ``positions`` replaces the object's own.  An object without ``rows`` (a
    shadow volume, a loose part) is not in a bone's space and stays as it is.
    """
    size, skip = obj.vertex_size, 12 + 4 * obj.weights
    out = bytearray(b"".join(obj.vertices[at:at + 12] + obj.vertices[at + skip:at + size]
                             for at in range(0, len(obj.vertices), size)))
    if rows:
        for vertex in range(obj.vertex_count):
            at = vertex * VERTEX_SIZE
            position = positions[vertex] if positions else struct.unpack_from("<3f", out, at)
            normal = struct.unpack_from("<3f", out, at + 12)
            struct.pack_into("<6f", out, at, *turn(rows, position), *turn(rows, normal))
    return bytes(out)
