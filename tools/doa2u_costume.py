"""Convert a Dead or Alive Ultimate costume to the Dead or Alive 3 costume format.

This is a prototype.  It reads the player's own DOA2U disc, takes one costume's
geometry, and lays it into a DOA3 costume file that keeps the DOA3 costume's
skeleton, materials and draw plan.  See ``docs/doa2u-costumes.md`` for the field
map and for what does not convert.

Both games keep a costume in two files:

* ``<name>.xpr``: an ``XPR0`` bank holding an ``MDL`` model (objects, vertex and
  index data, materials) and the textures it names.
* ``<name>.cat``: the companion script (bone table, draw plan, cloth data).

The DOA2U versions are the newer generation of both formats, so their XPR is
converted and their CAT is not.
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

MASK32 = 0xFFFFFFFF
XPR_MAGIC = 0x30525058
CAT_MAGIC = 0x20
MT_ADD = 0x31415926
MDL_OFFSET = 0x14
OBJECT_TAG = b"OBJ\0"
MODEL_TAG = b"MDL\0"
DOA3_VERTEX_STRIDE = 0x20
OBJECT_TABLE = MDL_OFFSET + 24
DOA2U_LAYOUT_BLOCKS = 0x30
DOA3_MATERIALS = 0x20
VERTEX_TABLE_TAG = 0x00800001
BANK_TOTAL_WORD = 0x04
BANK_HEADER_WORD = 0x08
BANK_TABLE_WORD = 0x10
# DOA3's costume select reads a costume .xpr into a 2 MiB buffer at 0x824d8000.
COSTUME_SELECT_LIMIT = 0x200000
RESOURCE_KIND = 0x70000
TEXTURE_KIND = 0x40000
TEXTURE_ALIGN = 0x80
# Retail banks keep their header (records and resource table) 2 KiB aligned.
HEADER_ALIGN = 0x800
# A DOA2U record keeps its material commands after its vertex-layout blocks.
DOA2U_COMMANDS = 0xA0


class CostumeError(Exception):
    """A costume or archive could not be read or converted."""


class MT19937:
    """The standard MT19937 generator, as the two games use it."""

    def __init__(self, seed: int) -> None:
        self.state = [0] * 624
        self.state[0] = seed & MASK32
        for index in range(1, 624):
            previous = self.state[index - 1]
            self.state[index] = (1812433253 * (previous ^ (previous >> 30)) + index) & MASK32
        self.index = 624

    def next_u32(self) -> int:
        if self.index >= 624:
            for slot in range(624):
                current = self.state[slot]
                following = self.state[(slot + 1) % 624]
                mixed = (current & 0x80000000) | (following & 0x7FFFFFFF)
                value = self.state[(slot + 397) % 624] ^ (mixed >> 1)
                if mixed & 1:
                    value ^= 0x9908B0DF
                self.state[slot] = value
            self.index = 0
        value = self.state[self.index]
        self.index += 1
        value ^= value >> 11
        value ^= (value << 7) & 0x9D2C5680
        value ^= (value << 15) & 0xEFC60000
        value ^= value >> 18
        return value & MASK32


def _u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def _xor_stream(data: bytearray, start: int, length: int, seed: int) -> None:
    """XOR whole words of ``data`` from ``start`` with the game's keystream."""
    generator = MT19937(seed)
    end = min(len(data) - 3, start + (length & ~3))
    for offset in range(start, end, 4):
        key = (generator.next_u32() + MT_ADD) & MASK32
        struct.pack_into("<I", data, offset, _u32(data, offset) ^ key)


def decrypt_xpr(data: bytes) -> bytes:
    """Undo the XPR bank encryption (DOA2.xbe 0x289e40)."""
    buffer = bytearray(data)
    magic = _u32(buffer, 0)
    if magic == XPR_MAGIC:
        return bytes(buffer)
    total = _u32(buffer, 4)
    if total < 12 or total > len(buffer):
        raise CostumeError(f"XPR size {total} does not fit in {len(buffer)} bytes")
    struct.pack_into("<I", buffer, 0, XPR_MAGIC)
    _xor_stream(buffer, 12, total - 12, magic ^ XPR_MAGIC)
    return bytes(buffer)


def encrypt_xpr(data: bytes, seed: int = 1) -> bytes:
    """The inverse of :func:`decrypt_xpr`.

    A bank whose first word already equals the magic is read as plaintext, so
    the seed must be nonzero for the result to be encrypted at all.
    """
    if not seed:
        raise CostumeError("a zero seed leaves the magic in place")
    buffer = bytearray(data)
    if _u32(buffer, 0) != XPR_MAGIC:
        raise CostumeError("not an XPR0 bank")
    total = _u32(buffer, 4)
    _xor_stream(buffer, 12, total - 12, seed)
    struct.pack_into("<I", buffer, 0, XPR_MAGIC ^ seed)
    return bytes(buffer)


def is_doa3_cat(data: bytes) -> bool:
    """True for a plaintext DOA3-generation cat.

    A DOA2U disc carries both generations: its own costumes are the newer
    ``0x20`` scripts, and ``datadvd.afs`` also holds the DOA3-format ones it
    borrowed (``kasA0.cat`` and friends, opened from ``char_doa3`` paths).  A
    DOA3 cat is version 1 with section A at its header's first offset, and
    section A starts with the 0x100 flags word the DOA3 reader tests.
    """
    if len(data) < 0x18 or _u32(data, 0) != 1:
        return False
    section = _u32(data, 4)
    if section < 0x14 or section + 4 > len(data):
        return False
    return _u32(data, section) == 0x100


def decrypt_cat(data: bytes) -> bytes:
    """Undo the CAT header encryption (DOA2.xbe 0x289de0).

    A plaintext DOA3-generation cat is returned unchanged: its first word is
    the version (1), not this format's magic, and feeding it to the keystream
    would destroy its sections.
    """
    buffer = bytearray(data)
    magic = _u32(buffer, 0)
    if magic == CAT_MAGIC or is_doa3_cat(bytes(buffer)):
        return bytes(buffer)
    size = 0
    for index in (4, 3, 2, 1):
        candidate = _u32(buffer, 4 * index)
        if candidate:
            size = candidate
            break
    struct.pack_into("<I", buffer, 0, CAT_MAGIC)
    _xor_stream(buffer, 20, size, magic ^ CAT_MAGIC)
    return bytes(buffer)


def encrypt_cat(data: bytes, seed: int = 1) -> bytes:
    """The inverse of :func:`decrypt_cat`."""
    if not seed:
        raise CostumeError("a zero seed leaves the magic in place")
    buffer = bytearray(data)
    if _u32(buffer, 0) != CAT_MAGIC:
        raise CostumeError("not a CAT header")
    size = 0
    for index in (4, 3, 2, 1):
        candidate = _u32(buffer, 4 * index)
        if candidate:
            size = candidate
            break
    _xor_stream(buffer, 20, size, seed)
    struct.pack_into("<I", buffer, 0, CAT_MAGIC ^ seed)
    return bytes(buffer)


@dataclass
class Afs:
    """An AFS archive with its name table."""

    path: Path
    data: bytes
    names: list[str]
    entries: list[tuple[int, int]]

    @classmethod
    def open(cls, path: Path) -> "Afs":
        data = Path(path).read_bytes()
        if data[:4] != b"AFS\0":
            raise CostumeError(f"{path} is not an AFS archive")
        count = _u32(data, 4)
        entries = []
        for index in range(count):
            entries.append(struct.unpack_from("<II", data, 8 + index * 8))
        table_offset = _u32(data, 8 + count * 8)
        names = []
        for index in range(count):
            start = table_offset + index * 48
            record = data[start:start + 48]
            if len(record) < 32:
                names.append("")
                continue
            names.append(record[:32].split(b"\0")[0].decode("latin-1"))
        return cls(Path(path), data, names, entries)

    def read(self, name: str) -> bytes:
        if name not in self.names:
            raise CostumeError(f"{name} is not in {self.path}")
        offset, size = self.entries[self.names.index(name)]
        return self.data[offset:offset + size]


@dataclass
class Object:
    """One mesh object, as either game stores it."""

    index: int = 0
    weights: int = 0
    vertex_count: int = 0
    vertex_offset: int = 0
    index_count: int = 0
    index_offset: int = 0
    split: tuple[int, int] = (0, 0)
    record_start: int = 0
    record_end: int = 0
    material: bytes = b""
    vertices: bytes = b""
    indices: bytes = b""


@dataclass
class Model:
    """The MDL part of an XPR bank."""

    object_count: int
    word8: int
    word12: int
    header_end: int
    objects: list[Object] = field(default_factory=list)


def _read_objects(data: bytes, starts: list[int], kind: str) -> list[Object]:
    objects = []
    for index, start in enumerate(starts):
        if not start:
            continue
        if data[start:start + 4] != OBJECT_TAG:
            raise CostumeError(f"object {index} at {start:#x} has no OBJ tag")
        if kind == "doa2u":
            weights = _u32(data, start + 4)
            index_count = _u32(data, start + 0x28)
            index_offset = _u32(data, start + 0x2C)
            stride = DOA3_VERTEX_STRIDE + 4 * weights
            vertex_count = _u32(data, start + 0x20)
            vertex_offset = _u32(data, start + 0x24)
            material = data[start + DOA2U_LAYOUT_BLOCKS:index_offset]
        else:
            weights = 0
            index_count = _u32(data, start + 0x18)
            index_offset = _u32(data, start + 0x1C)
            vertex_count = _u32(data, start + 0x10)
            vertex_offset = _u32(data, start + 0x14)
            stride = DOA3_VERTEX_STRIDE
            material = data[start + DOA3_MATERIALS:index_offset]
        if vertex_count and vertex_offset + vertex_count * stride > len(data):
            raise CostumeError(f"object {index} vertex data runs past the file")
        if index_count and index_offset + 2 * index_count > len(data):
            raise CostumeError(f"object {index} index data runs past the file")
        split_word = _u32(data, start + 0x0C)
        split = (0, 0) if kind == "doa2u" else (split_word >> 16, split_word & 0xFFFF)
        objects.append(
            Object(
                index=index,
                weights=weights,
                vertex_count=vertex_count,
                vertex_offset=vertex_offset,
                index_count=index_count,
                index_offset=index_offset,
                split=split,
                record_start=start,
                record_end=index_offset,
                material=material,
                vertices=data[vertex_offset:vertex_offset + vertex_count * stride],
                indices=data[index_offset:index_offset + 2 * index_count],
            )
        )
    return objects


def _read_model(data: bytes, kind: str) -> Model:
    if len(data) < MDL_OFFSET + 24 or data[MDL_OFFSET:MDL_OFFSET + 4] != MODEL_TAG:
        raise CostumeError("no MDL resource at 0x14")
    model = Model(
        object_count=_u32(data, MDL_OFFSET + 4),
        word8=_u32(data, MDL_OFFSET + 8),
        word12=_u32(data, MDL_OFFSET + 12),
        header_end=MDL_OFFSET + _u32(data, MDL_OFFSET + 20),
    )
    starts = [_u32(data, OBJECT_TABLE + 4 * i) for i in range(model.object_count)]
    model.objects = _read_objects(data, starts, kind)
    return model


def parse_doa2u(data: bytes) -> Model:
    """Read a DOA2U generation model (the newer ``OBJ`` record).

    ====== ========================================================
    0      ``OBJ\\0``
    4      explicit float weight count, zero through three
    8      vertex-layout block count, four here
    0xc    index count
    0x10   unused word
    0x14   bounding box, three floats
    0x20   vertex count
    0x24   vertex data offset
    0x28   index count
    0x2c   index data offset
    0x30   four 32-byte vertex-layout blocks, then materials
    ====== ========================================================

    Vertices are ``32 + 4 * weight_count`` bytes: position, explicit weights,
    normal, UV.  Indices are unsigned 16-bit.  Offsets are file offsets.
    """
    return _read_model(data, "doa2u")


def parse_doa3(data: bytes) -> Model:
    """Read a DOA3 generation model (the older ``OBJ`` record).

    ====== ========================================================
    0      ``OBJ\\0``
    0xc    vertex count split, two unsigned 16-bit halves
    0x10   vertex count, the sum of the halves
    0x14   vertex data offset, 32-byte vertices
    0x18   index count, unsigned 16-bit
    0x1c   index data offset
    0x20   reserved words, then the material blocks
    ====== ========================================================

    Vertices are position, normal and UV with no explicit weights.  The object's
    record and its index list are contiguous; the next object starts where the
    list ends.
    """
    return _read_model(data, "doa3")


def _slot_room(model: Model, length: int, attribute: str) -> dict[int, int]:
    """Bytes free at every data slot, bounded by the next record or slot.

    A slot must not grow into a neighbouring object's record: the base costume
    interleaves records with their index lists, so a slot's end is the nearest
    boundary above its offset, not the next slot of the same kind.
    """
    boundaries = {length}
    for obj in model.objects:
        boundaries.add(obj.record_start)
        if obj.vertex_offset:
            boundaries.add(obj.vertex_offset)
        if obj.index_offset:
            boundaries.add(obj.index_offset)
    ordered = sorted(boundaries)
    room = {}
    for obj in model.objects:
        offset = getattr(obj, attribute)
        if not offset:
            continue
        above = [boundary for boundary in ordered if boundary > offset]
        room[offset] = (above[0] if above else length) - offset
    return room


def _repack_vertices(vertices: bytes, weight_count: int) -> bytes:
    """Drop explicit weights: a DOA3 vertex is position, normal and UV."""
    stride = DOA3_VERTEX_STRIDE + 4 * weight_count
    if weight_count == 0:
        return vertices
    if len(vertices) % stride:
        raise CostumeError("vertex data is not a whole number of vertices")
    packed = bytearray()
    for start in range(0, len(vertices), stride):
        packed += vertices[start:start + 12]
        packed += vertices[start + 12 + 4 * weight_count:start + stride]
    return bytes(packed)


def _convert_geometry_only(source: Model, base: Model, base_xpr: bytes) -> tuple[bytes, dict]:
    """Write DOA2U vertices over the reference objects of the same index."""
    by_index = {obj.index: obj for obj in source.objects}
    buffer = bytearray(base_xpr)
    written = 0
    used = set()
    for slot in base.objects:
        origin = by_index.get(slot.index)
        if origin is None or not slot.vertex_count or not slot.vertex_offset:
            continue
        vertices = _repack_vertices(origin.vertices, origin.weights)
        available = slot.vertex_count * DOA3_VERTEX_STRIDE
        take = min(len(vertices), available) // DOA3_VERTEX_STRIDE * DOA3_VERTEX_STRIDE
        if not take:
            continue
        buffer[slot.vertex_offset:slot.vertex_offset + take] = vertices[:take]
        written += take // DOA3_VERTEX_STRIDE
        used.add(slot.index)
    report = {
        "objects": len(source.objects),
        "placed": len(used),
        "slots": len(base.objects),
        "vertices": written,
        "missing": [obj.index for obj in source.objects if obj.vertex_count and obj.index not in used],
    }
    return bytes(buffer), report


def convert(doa2u_xpr: bytes, base_xpr: bytes, geometry_only: bool = False,
            tables: BoneTables | None = None, grow: bool = False) -> tuple[bytes, dict]:
    """Lay DOA2U geometry into the DOA3 reference costume.

    With ``tables`` each DOA2U object goes into a reference slot bound to the
    same bone (see :func:`convert_by_bone`).  Without them the objects are
    placed by size: each one's vertices and indices go into a free reference
    slot large enough to hold them, the largest objects first.

    The reference costume keeps what DOA2U cannot supply in DOA3's format: the
    material blocks, the vertex-buffer table and the textures.  With ``tables``
    and ``grow`` the DOA2U materials and textures replace them instead.

    With ``geometry_only`` no object is reslotted and no count changes: each
    DOA2U object's vertices are written over the reference object of the same
    index, and the reference keeps its own counts and index lists.  That isolates
    the vertex data from every other difference between the two formats.
    """
    if tables is not None and not geometry_only:
        return convert_by_bone(doa2u_xpr, base_xpr, tables, grow=grow)
    source = parse_doa2u(doa2u_xpr)
    base = parse_doa3(base_xpr)
    if geometry_only:
        return _convert_geometry_only(source, base, base_xpr)
    vertex_room = _slot_room(base, len(base_xpr), "vertex_offset")
    index_room = _slot_room(base, len(base_xpr), "index_offset")
    slots = [obj for obj in base.objects if obj.vertex_offset and obj.index_offset]

    taken: set[int] = set()
    placement: list[tuple[Object, Object, bytes]] = []
    for source_object in sorted(source.objects, key=lambda o: o.vertex_count, reverse=True):
        vertices = _repack_vertices(source_object.vertices, source_object.weights)
        if not vertices:
            continue
        best = None
        for slot in slots:
            if slot.index in taken:
                continue
            room = vertex_room[slot.vertex_offset]
            if room < len(vertices) or index_room[slot.index_offset] < 6:
                continue
            if best is None or room < vertex_room[best.vertex_offset]:
                best = slot
        if best is None:
            continue
        taken.add(best.index)
        placement.append((source_object, best, vertices))

    buffer = bytearray(base_xpr)
    placed: list[tuple[Object, Object, int]] = []
    for source_object, slot, vertices in placement:
        count = len(vertices) // DOA3_VERTEX_STRIDE
        index_room_here = index_room[slot.index_offset]
        indices = [value for value in struct.unpack_from(
            f"<{len(source_object.indices) // 2}H", source_object.indices) if value < count]
        index_data = struct.pack(f"<{len(indices)}H", *indices)[:index_room_here & ~3]
        if len(index_data) < 6:
            continue
        buffer[slot.vertex_offset:slot.vertex_offset + len(vertices)] = vertices
        buffer[slot.index_offset:slot.index_offset + len(index_data)] = index_data
        struct.pack_into("<I", buffer, slot.record_start + 0x0C, count << 16)
        struct.pack_into("<I", buffer, slot.record_start + 0x10, count)
        struct.pack_into("<I", buffer, slot.record_start + 0x14, slot.vertex_offset)
        struct.pack_into("<I", buffer, slot.record_start + 0x18, len(index_data) // 2)
        struct.pack_into("<I", buffer, slot.record_start + 0x1C, slot.index_offset)
        placed.append((source_object, slot, count))

    used = {source.index for source, _, _ in placed}
    report = {
        "objects": len(source.objects),
        "placed": len(placed),
        "slots": len(slots),
        "vertices": sum(count for _, _, count in placed),
        "missing": [obj.index for obj in source.objects if obj.vertex_count and obj.index not in used],
    }
    return bytes(buffer), report


@dataclass
class BoneTables:
    """Which bone each costume object is drawn with, and the map between them.

    ``doa2u_objects`` and ``doa3_objects`` map an object index (the object
    table's slot) to a bone index in that game's skeleton.  ``bones`` maps a
    DOA2U bone to the DOA3 bone that moves the same body part.  The tables come
    from the runtime's ``RECOMP_PART_BONE_LOG`` capture; see
    ``docs/doa2u-costumes.md`` for the Kasumi tables and how they were read.
    """

    doa2u_objects: dict[int, int]
    doa3_objects: dict[int, int]
    bones: dict[int, int]
    #: DOA3 slot -> the DOA2U objects it holds, bypassing the bone match.
    pairs: dict[int, list[int]] = field(default_factory=dict)
    #: DOA3 bone -> 3x3 rotation (rows) from the DOA2U bone's local axes to the
    #: DOA3 bone's; a bone not listed shares its axes.
    frames: dict[int, list[list[int]]] = field(default_factory=dict)
    #: DOA3 slot -> (DOA2U object paired last into it, joint length): the
    #: object's vertices on the parent's side are rewritten from the parent
    #: every frame. See :func:`weld_joints`.
    welds: dict[int, tuple[int, float]] = field(default_factory=dict)

    def bone_for(self, object_index: int) -> int | None:
        """The DOA3 bone a DOA2U object belongs to, or None if unmapped."""
        bone = self.doa2u_objects.get(object_index)
        return None if bone is None else self.bones.get(bone)

    @classmethod
    def load(cls, path: Path) -> "BoneTables":
        """Read the three tables from a JSON object."""
        data = json.loads(Path(path).read_text(encoding="utf-8"))
        return cls(
            doa2u_objects={int(k): int(v) for k, v in data["doa2u_objects"].items()},
            doa3_objects={int(k): int(v) for k, v in data["doa3_objects"].items()},
            bones={int(k): int(v) for k, v in data["bones"].items()},
            pairs={int(k): [int(n) for n in v] for k, v in data.get("pairs", {}).items()},
            frames={int(k): v for k, v in data.get("frames", {}).items()},
            welds={int(k): (int(v[0]), float(v[1])) for k, v in data.get("welds", {}).items()},
        )


#: Kasumi's DOA2U costume ``kas00`` laid into her DOA3 costume ``kasA0``.
#:
#: The DOA2U half comes from a fight captured with ``RECOMP_PART_BONE_LOG``: a
#: draw is identified by the index values it logged (they come from the object's
#: index list) and by the four vertex positions it logged, and its bone is the
#: world matrix the fighter's bank matched.  Three kinds of entry are inferred
#: rather than captured, and are marked here because they are the least certain:
#: the four weighted objects (4, 6, 7, 9), which the hook skips, and the small
#: hair and ribbon pieces, which the game deforms before drawing.  They take the
#: bone of the DOA3 slot their vertices overlap.  The DOA3 half is the earlier
#: ``kasA0`` capture completed the same way.  ``bones`` is the identity: both
#: games number the same skeleton, which the matching limb pairs show (DOA2U
#: bones 3/9 draw the same two arms as DOA3 bones 3/9).
KASUMI = BoneTables(
    doa2u_objects={
        # 4 and 7 are the thighs: their shape matches the thigh parts 65 and 71.
        # 6 and 9 are the knee caps, in their shins' local space (origin at the
        # knee); each leans the same way as its shin, 26 and 38.
        0: 1, 1: 1, 2: 1, 3: 2, 4: 6, 5: 6, 6: 7, 7: 12, 8: 12, 9: 13, 10: 0, 11: 9, 12: 9,
        13: 10, 14: 2, 15: 2, 16: 2, 17: 2, 18: 3, 19: 8, 20: 4, 21: 3, 22: 4, 23: 5, 24: 2,
        25: 2, 26: 7, 27: 8, 28: 5, 29: 1, 30: 9, 31: 14, 32: 10, 33: 9, 34: 10, 35: 11,
        36: 2, 37: 2, 38: 13, 39: 14, 40: 11, 41: 7, 42: 2, 43: 0,
        # 44-58 are the volumes (see pairs); left out, they are not drawn.
        59: 0, 60: 1, 61: 2, 62: 3, 63: 5, 64: 5, 65: 10, 66: 3, 67: 2, 68: 9,
        69: 11, 70: 11, 71: 10, 72: 9, 73: 2,
    },
    doa3_objects={
        # 8-10, 17, 18, 21-25, 32, 33, 36-38: drawn with exactly these bones in the
        # costume-select preview (RECOMP_COSTUME_PROBE); 9, 10, 18, 21, 24, 32 and
        # 33 replace geometry guesses that were wrong.
        0: 0, 1: 9, 2: 4, 3: 10, 4: 1, 5: 2, 6: 1, 7: 1, 8: 3, 9: 8, 10: 4, 11: 15,
        12: 3, 13: 4, 14: 4, 15: 5, 16: 6, 17: 7, 18: 6, 19: 7, 20: 8, 21: 5, 22: 1,
        23: 9, 24: 14, 25: 10, 26: 16, 27: 9, 28: 10, 29: 10, 30: 11, 31: 12, 32: 13,
        # 35 mirrors slot 20 (bone 8), as every slot k mirrors k + 15.
        33: 12, 34: 13, 35: 14, 36: 11, 37: 1, 38: 0, 39: 0, 40: 1, 41: 2, 42: 3, 43: 4,
        44: 5, 45: 6, 46: 7, 47: 8, 48: 9, 49: 10, 50: 11, 51: 12, 52: 13, 53: 14,
        54: 0, 55: 1, 56: 2, 57: 1, 58: 1, 59: 0, 60: 1, 61: 1, 62: 12, 63: 1, 64: 1,
        65: 0, 66: 1, 67: 1, 68: 12,
    },
    bones={bone: bone for bone in range(23)},
    # Sets the two models share in the same order, matched by vertex count and
    # extent; matched by bone alone they landed in the wrong slots.
    pairs={
        # The three tiny parts (12, 8 and 4 vertices).
        1: [11], 2: [12], 3: [13],
        # The eyes (242 vertices, 0.02 across) on the eye bones 15 and 16.
        11: [1], 26: [2],
        # Each knee cap after its shin and each elbow piece after its forearm,
        # where the slot's weld item reaches it.
        17: [26, 6], 32: [38, 9], 10: [22, 20], 25: [34, 32],
        # The low-detail body: hip, torso, chest, then arm, forearm, hand,
        # thigh, shin and foot for each side (bones 0-14).
        **{39 + k: [59 + k] for k in range(15)},
        # The fifteen unit-sized volumes (DOA2U 44-58, about 1.0 across) stay
        # empty. kasA0's own (54-68) are black, untextured parts the cat's part
        # table blends between two bones by kasA0's vertices; the DOA2U ones,
        # untextured and rigid there, drew as white blocks on the joints, and by
        # bone alone they landed in body slots and drew as giant spikes.
        **{54 + k: [] for k in range(15)},
    },
    # The knee caps' tops follow the thighs and the elbow pieces' tops the upper
    # arms, 0.4033 and 0.2397 from the parent, as kasA0's own welds place them.
    welds={17: (6, 0.4033), 32: (9, 0.4033), 10: (20, 0.2397), 25: (32, 0.2397)},
    # Fitted by matching the low-detail body parts (DOA3 39-53, DOA2U 59-73)
    # over the 24 axis rotations; each right-side bone is its left mirrored.
    # Hip, torso, chest, upper arms and hands share their axes. The foot twist
    # is the closest second fit, chosen because it keeps up as up.
    frames={
        4: [[0, 0, 1], [0, 1, 0], [-1, 0, 0]], 10: [[0, 0, -1], [0, 1, 0], [1, 0, 0]],
        6: [[0, 0, 1], [-1, 0, 0], [0, -1, 0]], 12: [[0, 0, -1], [1, 0, 0], [0, -1, 0]],
        7: [[0, 0, -1], [-1, 0, 0], [0, 1, 0]], 13: [[0, 0, 1], [1, 0, 0], [0, 1, 0]],
        8: [[0, 0, -1], [0, 1, 0], [1, 0, 0]], 14: [[0, 0, 1], [0, 1, 0], [-1, 0, 0]],
    },
)

#: Built-in tables, by the DOA2U costume name they convert.
CHARACTER_TABLES: dict[str, BoneTables] = {"kas00": KASUMI}


def _merge_objects(pieces, vertex_room: int, index_room: int):
    """Concatenate DOA2U objects into one DOA3 object's vertex and index data.

    ``pieces`` is a list of ``Object``; each one's vertices are appended (a
    slot may hold several, as the task's mapping joins parts that share a
    bone) and its indices are renumbered to the appended vertices.  The result
    stops at the reference object's room: a piece that does not fit is left out
    whole, so a slot never references vertices it did not receive.

    Both games draw a part as a triangle fan, and one fan cannot be expressed
    as another, so a fan that follows another in one index list draws with the
    first fan's centre.  Only merge objects when the game reads them as
    separate ranges.
    """
    vertices = bytearray()
    indices: list[int] = []
    used = []
    for piece in pieces:
        packed = _repack_vertices(piece.vertices, piece.weights)
        count = len(packed) // DOA3_VERTEX_STRIDE
        first = len(vertices) // DOA3_VERTEX_STRIDE
        if not count:
            continue
        if len(vertices) + len(packed) > vertex_room:
            continue
        words = [value + first for value in struct.unpack_from(f"<{len(piece.indices) // 2}H",
                                                               piece.indices)]
        if len(indices) + len(words) > index_room:
            continue
        vertices += packed
        indices.extend(words)
        used.append(piece.index)
    return bytes(vertices), indices, used


def _write_slot(buffer: bytearray, slot, vertices: bytes, indices: list[int], capacity) -> None:
    """Write a slot's merged data, keeping its record and counts unchanged.

    The reference costume's counts, split word and offsets are what its cat and
    draw plan name, so they stay; the unused tail of the index list is zeroed
    (degenerate fans) and the unused vertices repeat the last one written.
    """
    vertex_room, index_room = capacity
    packed_count = len(vertices) // DOA3_VERTEX_STRIDE
    if packed_count:
        tail = len(vertices) - DOA3_VERTEX_STRIDE
        fill = vertices[tail:tail + DOA3_VERTEX_STRIDE]
        padded = vertices + fill * ((vertex_room - len(vertices)) // DOA3_VERTEX_STRIDE)
        buffer[slot.vertex_offset:slot.vertex_offset + len(padded)] = padded
    data = struct.pack(f"<{len(indices)}H", *indices) if indices else b""
    data += b"\0" * (index_room // 2 * 2 - len(data))
    buffer[slot.index_offset:slot.index_offset + len(data)] = data


def _align(value: int, alignment: int) -> int:
    return value + (-value) % alignment


def vertex_table(data: bytes) -> int:
    """File offset of the bank's first vertex-buffer entry.

    A DOA3 bank's header words are the total size (0x04), the header size
    (0x08) and the resource table's offset (0x10).  The table opens with a few
    type pairs, then 12-byte entries; a vertex-buffer entry is a ``0x00800001``
    word, a header-relative data offset and zero.
    """
    start = _u32(data, BANK_TABLE_WORD)
    if not 0x20 <= start < len(data) - 4:
        raise CostumeError(f"the resource table at {start:#x} lies outside the bank")
    for offset in range(start, min(start + 0x40, len(data) - 4), 4):
        if _u32(data, offset) == VERTEX_TABLE_TAG:
            return offset
    raise CostumeError("the bank has no vertex-buffer entry")


def _resource_entries(data: bytes) -> tuple[list[int], list[int]]:
    """File offsets of a bank's vertex-buffer entries and of its texture entries.

    The resource table opens with 12-byte vertex-buffer entries; 20-byte texture
    entries (``0x00040001``, a header-relative data offset, a lock word, the
    format word and a size word) follow until the ``0xffffffff`` end.
    """
    header = _u32(data, BANK_HEADER_WORD)
    cursor = vertex_table(data)
    vertices: list[int] = []
    textures: list[int] = []
    while cursor + 12 <= header:
        word = _u32(data, cursor)
        if word and not word & RESOURCE_KIND:
            vertices.append(cursor)
            cursor += 12
        elif word & RESOURCE_KIND == TEXTURE_KIND and cursor + 20 <= header:
            textures.append(cursor)
            cursor += 20
        else:
            break
    return vertices, textures


def bank_textures(data: bytes) -> list[tuple[bytes, bytes]]:
    """Each texture of a bank as ``(20-byte resource entry, texel data)``.

    A texture's data runs to the next texture's or to the end of the bank.  Both
    games use the same texture resources, and their material stages name a
    texture by its position in this list.
    """
    header = _u32(data, BANK_HEADER_WORD)
    entries = [data[offset:offset + 20] for offset in _resource_entries(data)[1]]
    starts = sorted({_u32(entry, 4) for entry in entries}) + [_u32(data, BANK_TOTAL_WORD) - header]
    return [(entry, data[header + _u32(entry, 4):header + starts[starts.index(_u32(entry, 4)) + 1]])
            for entry in entries]


def _sphere(vertices: bytes, indices) -> tuple[float, float, float, float]:
    """The bounding sphere the fight culls by: the box centre and the farthest vertex."""
    points = [struct.unpack_from("<3f", vertices, DOA3_VERTEX_STRIDE * index)
              for index in set(indices)]
    if not points:
        return (0.0, 0.0, 0.0, 0.0)
    centre = [(min(p[axis] for p in points) + max(p[axis] for p in points)) / 2 for axis in range(3)]
    return (*centre, max(math.dist(point, centre) for point in points))


def _rotate(vertices: bytes, rows: list[list[int]]) -> bytes:
    """Turn each DOA3 vertex's position and normal by a 3x3 rotation."""
    out = bytearray(vertices)
    for start in range(0, len(out), DOA3_VERTEX_STRIDE):
        for offset in (start, start + 12):
            v = struct.unpack_from("<3f", out, offset)
            struct.pack_into("<3f", out, offset, *(sum(r * c for r, c in zip(row, v)) for row in rows))
    return bytes(out)


EMPTY_VERTEX = struct.pack("<8f", 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0)
EMPTY_INDICES = [0, 0, 0, 0]


def _first_record(data: bytes, model: Model) -> int:
    """The first ``OBJ`` after the object table.

    It can be a record the table does not list: the model's own list starts one
    word earlier, so kasA0's record at 0x144 (its ponytail) is the game's object
    0 and owns the first vertex-buffer entry.
    """
    header = _u32(data, BANK_HEADER_WORD)
    first = OBJECT_TABLE + 4 * model.object_count
    while first < header and data[first:first + 4] != OBJECT_TAG:
        first += 4
    return first


def _grow(buffer: bytearray, model: Model, fills, textures) -> int:
    """Rebuild the reference bank around the converted geometry and textures.

    ``fills`` are ``(table position, record, vertices, blocks)``; each record's
    blocks are ``(material head, strip)`` (see :func:`_material_block`).
    ``textures`` are ``(resource entry, texels)`` from :func:`bank_textures`.
    Returns how far the header rebuild moved the data (see
    :func:`_rebuild_header`, which puts every index list after its record).

    The data after the header is laid out anew: each fill's vertex buffer in
    turn, then the textures, each 128-byte aligned, so the reference's own
    vertices and textures are gone.  The resource table names the data by
    header-relative offset: the entry at table position ``k + 1`` is object
    ``k``'s vertex buffer, which is checked for every fill first, and the
    texture entries after the vertex entries are replaced, so the material
    stages' texture numbers index the new textures.  The object count is
    untouched, so the game's bone binding stays as it was.
    """
    header = _u32(buffer, BANK_HEADER_WORD)
    if not 0x20 <= header < len(buffer):
        raise CostumeError(f"the header size {header:#x} lies outside the bank")
    table = vertex_table(buffer)
    entries = _resource_entries(buffer)[0]
    for position, slot, _, _ in fills:
        entry = table + 12 * (position + 1)
        if entry not in entries:
            raise CostumeError(f"the vertex table has no entry for object {slot.index}")
        if header + _u32(buffer, entry + 4) != slot.vertex_offset:
            raise CostumeError(
                f"vertex table entry {position + 1} does not name object {slot.index}")

    region = bytearray()
    relative = {}
    lists = {}
    for position, slot, vertices, blocks in fills:
        relative[table + 12 * (position + 1)] = len(region)
        region += vertices + b"\0" * (-len(vertices) % 16)
        lists[slot.record_start] = blocks
    resources = bytearray()
    for entry in entries:
        word = bytearray(buffer[entry:entry + 12])
        struct.pack_into("<I", word, 4, relative.get(entry, 0))
        resources += word
    for resource, texels in textures:
        region += b"\0" * (-len(region) % TEXTURE_ALIGN)
        entry = bytearray(resource)
        struct.pack_into("<I", entry, 4, len(region))
        # DOA3's banks put textures on DMA channel B (format bits 0-1 = 2).
        struct.pack_into("<I", entry, 12, _u32(entry, 12) & ~3 | 2)
        resources += entry
        region += texels
    resources += struct.pack("<I", MASK32)
    new_header = _align(table + len(resources), HEADER_ALIGN)

    for position, slot, vertices, _ in fills:
        count = len(vertices) // DOA3_VERTEX_STRIDE
        struct.pack_into("<I", buffer, slot.record_start + 0x0C, count)
        struct.pack_into("<I", buffer, slot.record_start + 0x10, count)
        struct.pack_into("<I", buffer, slot.record_start + 0x14,
                         new_header + relative[table + 12 * (position + 1)])
        struct.pack_into("<4f", buffer, slot.record_start + 0x50,
                         *_sphere(vertices, range(count)))
    buffer[:] = (buffer[:table] + resources + b"\0" * (new_header - table - len(resources))
                 + region)
    struct.pack_into("<I", buffer, BANK_HEADER_WORD, new_header)
    rebuilt, delta = _rebuild_header(bytes(buffer), _first_record(buffer, model), lists)
    buffer[:] = rebuilt
    if len(buffer) > COSTUME_SELECT_LIMIT:
        raise CostumeError(
            f"the grown bank is {len(buffer)} bytes, past the "
            f"{COSTUME_SELECT_LIMIT:#x}-byte costume-select buffer")
    return delta


#: Real triangles per strip command the rebuild writes; even, so every command
#: after the first starts at an even strip position and keeps its winding.
STRIP_CHUNK = 60
RECORD_TRAILER = struct.pack("<2I", 0, 0x12345678)
MATERIAL_BLOCK = 0x80000000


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


def _record_blocks(data: bytes, start: int) -> tuple[list[tuple[int, int]], int]:
    """A DOA3 record's material blocks as ``(offset, length)`` and the record's end.

    A block is ``[0x8000000x][dwords]`` and ``dwords * 4`` bytes long in all;
    the record ends with ``0, 0x12345678``.
    """
    blocks = []
    cursor = start + 0x60
    while _u32(data, cursor) & MATERIAL_BLOCK:
        length = 4 * _u32(data, cursor + 4)
        blocks.append((cursor, length))
        cursor += length
    if data[cursor:cursor + 8] != RECORD_TRAILER:
        raise CostumeError(f"the record at {start:#x} does not end in its trailer")
    return blocks, cursor + 8


def _doa2u_commands(obj: Object) -> list[tuple[bytes, int, int]]:
    """A DOA2U object's material commands as ``(command, first index, index count)``.

    A command is ``[0x8000000x][size in bytes]``, a flags word at +0x0c (bit 2
    turns fog off), a D3DMATERIAL8 at +0x20, the stage count ``S`` at +0x64,
    lighting (bit 0) and specular (bit 1) at +0x68, ``S`` 16-byte texture
    stages at +0x70 laid out as DOA3's, then one strip range ``[0x20, first
    index, triangles, flag]``.  The ranges tile the object's index list, and
    each is drawn as a strip of its own.
    """
    material = obj.material
    commands = []
    cursor = DOA2U_COMMANDS - DOA2U_LAYOUT_BLOCKS
    while cursor + 8 <= len(material) and _u32(material, cursor) & MATERIAL_BLOCK:
        size = _u32(material, cursor + 4)
        geometry = cursor + 0x70 + 16 * _u32(material, cursor + 0x64)
        if geometry + 16 > cursor + size or cursor + size > len(material):
            raise CostumeError(f"object {obj.index} has a material command past its record")
        _, first, triangles, _ = struct.unpack_from("<4I", material, geometry)
        commands.append((material[cursor:cursor + size], first, triangles + 2))
        cursor += size
    return commands


#: DOA3's lighting word (+0x20) for DOA2U's lighting and specular bits:
#: FUN_00156810 turns LIGHTING and SPECULARENABLE both on for 0, both off for
#: 2, and only lighting on for 4; DOA3 has no specular-only mode.
LIGHTING_MODES = {3: 0, 1: 4, 2: 2, 0: 2}
#: DOA2U draw paths (marker bits 0-2, model_draw) that queue a range for the
#: sorted, blended pass, as DOA3's draw type 1 does (kasA0's hair and eyes).
BLENDED_PATHS = {1, 3, 4, 5}
#: The cull mode a block's first strip command sets, by the cull bits in its
#: flags word (+0x0c), as DOA2U's engine maps them (DOA2.xbe 0x7b0278).  kasA0
#: culls its blocks flagged 1 with 0x901, but a DOA2U part culled that way in
#: DOA3 lost its front faces (the chest skin vanished).
CULL_MODES = {0: 0, 1: 0x900, 2: 0x901, 3: 0}


def _doa3_material(command: bytes, sphere) -> bytes:
    """A DOA3 block's head for one DOA2U material command.

    Words 0-8 are the marker (bit 0 turns fog off), the size (set with the
    commands, see :func:`_material_block`), the draw type (1 blended, 0
    plain), the flags word's cull bits, the bounding sphere and the lighting
    word.  The D3DMATERIAL8 and the stages follow as in DOA2U, with ``S`` at
    +0x68 and the
    stages, whose first word is a texture number, at +0x6c.
    """
    stages = _u32(command, 0x64)
    blended = int(_u32(command, 0) & 7 in BLENDED_PATHS)
    flags = _u32(command, 0x0C)
    head = struct.pack("<4I4fI", MATERIAL_BLOCK | (flags >> 2 & 1), 0, blended, flags & 3,
                       *sphere, LIGHTING_MODES[_u32(command, 0x68) & 3])
    return head + command[0x20:0x64] + struct.pack("<I", stages) + command[0x70:0x70 + 16 * stages]


# A command with no texture stage, for a slot that draws nothing.
EMPTY_COMMAND = struct.pack("<I", MATERIAL_BLOCK).ljust(0x70, b"\0")


def _material_block(head: bytes, commands, base: int) -> bytes:
    """A DOA3 material block: ``head``, the strip count, a spare word, the commands.

    The fight draws a block's commands as one strip from the first command's
    first index, culled as the first command says; each is ``(size, first
    index, triangles, cull)``, and a later command's cull of 2 would add a
    parity index, so every command carries the block's mode.  The block is
    ``29 + 4S + 4n`` dwords.
    """
    cull = CULL_MODES[_u32(head, 0x0C) & 3]
    stages = _u32(head, 0x68)
    block = bytearray(head)
    struct.pack_into("<I", block, 4, 29 + 4 * stages + 4 * len(commands))
    block += struct.pack("<2I", len(commands), 0)
    for _, size, start, count in commands:
        block += struct.pack("<4I", size, base + start, count, cull)
    return bytes(block)


def _rebuild_header(data: bytes, first_record: int, lists):
    """Put each record's index list straight after it, as the game reads it.

    The fight draws a part from the list that follows its record, through the
    strip commands in its material blocks, not through the record's index
    pointer.  So the records are walked in file order and rewritten with their
    lists after them: ``lists`` maps a record to ``(material head, strip)``
    blocks that replace its own, each drawing its strip.  The header grows by a
    4 KiB multiple and the data after it moves by the same amount.  Returns the
    bank and that shift.
    """
    header = _u32(data, BANK_HEADER_WORD)
    starts = {}
    region = bytearray()
    cursor = first_record
    records = []
    while cursor < header and data[cursor:cursor + 4] == OBJECT_TAG:
        _, end = _record_blocks(data, cursor)
        count = _u32(data, cursor + 0x18)
        if cursor in lists:
            words: list[int] = []
            record = bytearray(data[cursor:cursor + 0x60])
            for head, strip in lists[cursor]:
                piece, commands = _strip_commands(strip)
                record += _material_block(head, commands, len(words))
                words += piece
            record += RECORD_TRAILER
        else:
            source = _u32(data, cursor + 0x1C)
            words = list(struct.unpack_from(f"<{count}H", data, source))
            record = bytearray(data[cursor:end])
        old_list_end = end + 2 * count
        cursor = old_list_end + (-old_list_end % 4)
        new_start = first_record + len(region)
        starts[len(records)] = new_start
        struct.pack_into("<I", record, 0x18, len(words))
        struct.pack_into("<I", record, 0x1C, new_start + len(record))
        region += record + struct.pack(f"<{len(words)}H", *words)
        region += b"\0" * (-len(region) % 4)
        records.append(record)
    if not records:
        raise CostumeError(f"no object record at {first_record:#x}")
    tail = data[cursor:header]
    grown = first_record + len(region) + len(tail) - header
    delta = _align(max(grown, 0), 0x1000)
    out = bytearray(data[:first_record] + region + tail + b"\0" * (delta - grown) + data[header:])

    struct.pack_into("<I", out, BANK_HEADER_WORD, header + delta)
    struct.pack_into("<I", out, BANK_TABLE_WORD, _u32(data, BANK_TABLE_WORD) + grown)
    old_starts = []
    cursor = first_record
    while cursor < header and data[cursor:cursor + 4] == OBJECT_TAG:
        old_starts.append(cursor)
        _, end = _record_blocks(data, cursor)
        list_end = end + 2 * _u32(data, cursor + 0x18)
        cursor = list_end + (-list_end % 4)
    moved = {old: starts[number] for number, old in enumerate(old_starts)}
    for new_start in moved.values():
        if _u32(out, new_start + 0x14):
            struct.pack_into("<I", out, new_start + 0x14, _u32(out, new_start + 0x14) + delta)
    count = _u32(data, MDL_OFFSET + 4)
    for number in range(count):
        entry = OBJECT_TABLE + 4 * number
        old = _u32(data, entry)
        if old in moved:
            struct.pack_into("<I", out, entry, moved[old])
    struct.pack_into("<I", out, BANK_TOTAL_WORD, len(out))
    return bytes(out), delta


def convert_by_bone(doa2u_xpr: bytes, base_xpr: bytes, tables: BoneTables,
                    grow: bool = False) -> tuple[bytes, dict]:
    """Lay each DOA2U object into a DOA3 slot bound to the corresponding bone.

    The reference costume keeps its records, counts, split words, offsets and
    material blocks, so its cat, skeleton and draw plan stay valid; only the
    vertex and index bytes move.  A bone with more DOA2U objects than slots
    merges the surplus into the bone's slots, up to their room.

    With ``grow`` the slots are no longer bounded by the reference: the data
    after the header is rebuilt from the DOA2U vertices and textures, and every
    record gets a material block per DOA2U material command (see :func:`_grow`),
    so a costume that needs more vertices or indices than its reference still
    converts whole, in its own colours.  A bank past the costume-select buffer
    raises :class:`CostumeError`.  A slot with no object for its bone is then
    written as one degenerate fan instead of keeping the reference costume's
    part.  The reference's vertex layout is gone, so a cat that keeps the
    reference soft-body table welds onto the wrong vertices; drop or replace it.
    """
    source = parse_doa2u(doa2u_xpr)
    base = parse_doa3(base_xpr)

    by_index = {obj.index: obj for obj in source.objects}
    pairs = {slot: [by_index[n] for n in numbers if n in by_index]
             for slot, numbers in tables.pairs.items()}
    paired = {obj.index for objs in pairs.values() for obj in objs}
    bone_by_slot: dict[int, int] = {}
    slots_by_bone: dict[int, list[Object]] = {}
    for slot in base.objects:
        bone = tables.doa3_objects.get(slot.index)
        if bone is not None and slot.index not in pairs:
            bone_by_slot[slot.index] = bone
            slots_by_bone.setdefault(bone, []).append(slot)
    objects_by_bone: dict[int, list[Object]] = {}
    unplaced = []
    for obj in source.objects:
        if obj.index in paired:
            continue
        bone = tables.bone_for(obj.index)
        if bone is None or not obj.vertex_count or not obj.index_count:
            unplaced.append(obj.index)
            continue
        objects_by_bone.setdefault(bone, []).append(obj)

    if grow:
        frames = {slot.index: tables.frames[bone] for slot in base.objects
                  if (bone := tables.doa3_objects.get(slot.index)) in tables.frames}
        return _convert_grown(base, base_xpr, bone_by_slot, objects_by_bone, unplaced,
                              bank_textures(doa2u_xpr), pairs, frames)
    # shortcut: without grow a paired slot keeps the reference part; pairs need grow.

    vertex_room = _slot_room(base, len(base_xpr), "vertex_offset")
    index_room = _slot_room(base, len(base_xpr), "index_offset")
    capacity = {obj.index: (vertex_room[obj.vertex_offset], index_room[obj.index_offset])
                for obj in base.objects if obj.vertex_offset and obj.index_offset}

    buffer = bytearray(base_xpr)
    placed = []
    written = 0
    for bone, slots in slots_by_bone.items():
        remaining = sorted(objects_by_bone.get(bone, []), key=lambda obj: obj.index)
        for slot in slots:
            if slot.index not in capacity:
                continue
            vertices, indices, used = _merge_objects(remaining, *capacity[slot.index])
            remaining = [obj for obj in remaining if obj.index not in used]
            _write_slot(buffer, slot, vertices, indices, capacity[slot.index])
            written += len(vertices) // DOA3_VERTEX_STRIDE
            for number in used:
                placed.append((number, slot.index))
        for obj in remaining:
            unplaced.append(obj.index)

    placed_objects = {source_index for source_index, _ in placed}
    report = {
        "objects": len(source.objects),
        "placed": len(placed_objects),
        "slots": len(capacity),
        "filled": len({slot_index for _, slot_index in placed}),
        "vertices": written,
        "missing": sorted(obj.index for obj in source.objects
                          if obj.vertex_count and obj.index not in placed_objects),
        "unmapped": sorted(unplaced),
    }
    return bytes(buffer), report


def _slot_blocks(pieces, rows=None) -> tuple[bytes, list[tuple[bytes, list[int]]]]:
    """One slot's vertex buffer, and a material block per DOA2U material command.

    The pieces' vertices are concatenated (turned by ``rows`` where the bone's
    axes differ), and each command's strip range is renumbered into them, so
    every range keeps its own material and texture.
    """
    vertices = bytearray()
    ranges = []
    for piece in pieces:
        first = len(vertices) // DOA3_VERTEX_STRIDE
        vertices += _repack_vertices(piece.vertices, piece.weights)
        words = struct.unpack_from(f"<{len(piece.indices) // 2}H", piece.indices)
        commands = _doa2u_commands(piece)
        if not commands:
            raise CostumeError(f"DOA2U object {piece.index} has no material command")
        for command, start, count in commands:
            ranges.append((command, [first + word for word in words[start:start + count]]))
    data = _rotate(bytes(vertices), rows) if rows else bytes(vertices)
    return data, [(_doa3_material(command, _sphere(data, strip)), strip)
                  for command, strip in ranges]


EMPTY_BLOCKS = [(_doa3_material(EMPTY_COMMAND, (0.0, 0.0, 0.0, 0.0)), EMPTY_INDICES)]


def _convert_grown(base: Model, base_xpr: bytes, bone_by_slot, objects_by_bone,
                   unplaced, textures,
                   pairs: dict[int, list[Object]] | None = None,
                   frames: dict[int, list[list[int]]] | None = None) -> tuple[bytes, dict]:
    """Fill every slot with its geometry, materials and the DOA2U textures.

    One object per slot of its bone; a bone with more objects than slots merges
    the rest into its last slot, and a slot with nothing to hold becomes one
    degenerate fan, so no part of the reference costume shows through.  The
    record before the listed ones (kasA0's ponytail, see :func:`_first_record`)
    is emptied the same way: its material named the reference's textures.
    """
    position = {slot.index: index for index, slot in enumerate(base.objects)}
    queues = {bone: sorted(objs, key=lambda obj: -obj.vertex_count)
              for bone, objs in objects_by_bone.items()}
    chosen: dict[int, list[Object]] = {slot.index: [] for slot in base.objects}
    last: dict[int, int] = {}
    for slot in base.objects:
        queue = queues.get(bone_by_slot.get(slot.index))
        if queue:
            chosen[slot.index].append(queue.pop(0))
            last[bone_by_slot[slot.index]] = slot.index
    for bone, queue in queues.items():
        if not queue:
            continue
        if bone in last:
            chosen[last[bone]].extend(queue)
            queue.clear()
        unplaced.extend(obj.index for obj in queue)
    for slot_index, objs in (pairs or {}).items():
        if slot_index in chosen:
            chosen[slot_index] = list(objs)

    fills = []
    first = _first_record(base_xpr, base)
    if first not in {slot.record_start for slot in base.objects}:
        hidden = _read_objects(base_xpr, [first], "doa3")[0]
        hidden.index = -1
        fills.append((-1, hidden, EMPTY_VERTEX, EMPTY_BLOCKS))
    placed = []
    written = 0
    for slot in base.objects:
        pieces = chosen[slot.index]
        if not pieces:
            fills.append((position[slot.index], slot, EMPTY_VERTEX, EMPTY_BLOCKS))
            continue
        vertices, blocks = _slot_blocks(pieces, (frames or {}).get(slot.index))
        written += len(vertices) // DOA3_VERTEX_STRIDE
        placed.extend(obj.index for obj in pieces)
        fills.append((position[slot.index], slot, vertices, blocks))

    buffer = bytearray(base_xpr)
    _grow(buffer, base, fills, textures)
    report = {
        "objects": len(placed),
        "placed": len(placed),
        "slots": len(fills),
        "filled": sum(1 for slot in base.objects if chosen[slot.index]),
        "vertices": written,
        "textures": len(textures),
        "missing": sorted(unplaced),
        "unmapped": sorted(unplaced),
    }
    return bytes(buffer), report


def attach_physics(base_cat: bytes, section: bytes) -> bytes:
    """Point a DOA3 costume cat's section 1 at an appended physics section.

    The sections already in the file keep their offsets, so nothing inside them
    has to move: section 1 is the soft-body table both games read, and every
    pointer in it is relative to the section's own start.  Section 1 starts at
    the header word at 8; the word at 4 starts section 0, the part table, and
    emptying that hides every blended part.
    """
    cat = bytearray(base_cat)
    offset = len(cat) + (-len(cat) % 4)
    cat += b"\0" * (offset - len(cat))
    struct.pack_into("<I", cat, 8, offset)
    return bytes(cat) + section


def empty_physics_section() -> bytes:
    """A soft-body table with no records: the costume keeps nothing swinging."""
    return struct.pack("<b3xI", -1, 0)


def drop_face_animation(cat: bytes) -> bytes:
    """Switch off a DOA3 costume cat's face and joint callbacks.

    Section 2 (header word 0xc) is a ``LNK\\0`` block whose word at 0x10 names
    a table: an entry count, then one data offset per callback.
    ``FUN_0004b920`` enables callback ``i`` of the 13 at ``0x2fd110`` when entry
    ``i + 1`` is not negative; their apply functions (``0x49b30`` and
    ``FUN_00048300``) write positions into the reference model's vertices by
    index, which tears a converted head apart.  A count of 0 enables none.
    """
    out = bytearray(cat)
    section = _u32(out, 0x0C)
    table = section + _u32(out, section + 0x10) if out[section:section + 4] == b"LNK\0" else section
    struct.pack_into("<I", out, table, 0)
    return bytes(out)


def drop_joint_welds(cat: bytes) -> bytes:
    """Switch off the reference model's per-item vertex rewrites.

    Section 3 (header word 0x10) holds offsets to item records.  A record's
    first word points to the destination byte-offset lists ``FUN_0004f5b8``
    uses to weld joints every frame.  Those offsets and the optional source
    lists selected by flag bits 0x10 and 0x20 belong to the reference model,
    not the converted one.  A zero first control word skips the destination
    lists; clearing those bits skips the source copies and transforms.  The
    item records and their matrix offsets stay intact for binding and drawing.
    """
    out = bytearray(cat)
    section = _u32(out, 0x10)
    for item in range(16):
        relative = _u32(out, section + 4 * item)
        if relative == 0:
            break
        record = section + relative
        weld = section + _u32(out, record)
        struct.pack_into("<I", out, weld, 0)
        out[record + 0x0B] &= ~0x30
    return bytes(out)


#: kasA0's shin and forearm weld items turn a child-space point into the
#: parent's space by this rotation (180 degrees about y) plus the joint length
#: along z; every full-weight source row of those items fits it exactly.
WELD_TURN = (-1.0, 1.0, -1.0)
#: The weld transform data starts with a 160-byte header the routine builds its
#: matrices from; one 32-byte source row per run follows.
WELD_HEADER = 160


def weld_joints(cat: bytes, xpr: bytes, doa2u_xpr: bytes, tables: BoneTables) -> bytes:
    """Point the reference's weld items at converted weighted parts.

    Section 3's item for a slot (its byte at +8 is the slot plus one) rewrites
    vertices of that slot every frame from another bone, as ``kasA0`` closes its
    knees.  For each ``tables.welds`` slot the item gets a new list: one run per
    vertex of the object that DOA2U weights mostly to the parent (or, for an
    unweighted object, that lies on the parent's side of the joint, ``z > 0`` in
    the child's space, since the parent sits at ``(0, 0, length)`` there), with
    control ``0x10`` (full weight) and the vertex's position and normal in the
    parent's space as its source row.  The reference's 160-byte header is kept;
    the list and data are appended to the file.  Partial-weight controls are not
    used, so each vertex follows one bone.
    """
    out = bytearray(cat)
    section = _u32(out, 0x10)
    source = {obj.index: obj for obj in parse_doa2u(doa2u_xpr).objects}
    slots = {obj.index: obj for obj in parse_doa3(xpr).objects}
    records = {}
    for item in range(16):
        relative = _u32(out, section + 4 * item)
        if relative == 0:
            break
        records[out[section + relative + 8] - 1] = section + relative
    for slot_index, (number, length) in tables.welds.items():
        obj, slot, record = source[number], slots[slot_index], records[slot_index]
        stride = DOA3_VERTEX_STRIDE + 4 * obj.weights
        first = slot.vertex_count - obj.vertex_count
        words, rows = [0x10], bytearray()
        for i in range(obj.vertex_count):
            offset = (first + i) * DOA3_VERTEX_STRIDE
            x, y, z, nx, ny, nz = struct.unpack_from("<6f", slot.vertices, offset)
            if obj.weights:
                if struct.unpack_from("<f", obj.vertices, i * stride + 12)[0] >= 0.5:
                    continue
            elif z <= 0:
                continue
            tx, ty, tz = WELD_TURN
            rows += struct.pack("<8f", tx * x, ty * y, tz * z + length, 1.0,
                                tx * nx, ty * ny, tz * nz, 0.0)
            words += [offset, 0xFFFFFFFF]
        if not rows:
            continue
        words += [0xFFFFFFFF, 0]
        header = bytes(out[section + _u32(out, record + 4):][:WELD_HEADER])
        out += bytes(-len(out) % 16)
        data = len(out)
        out += header + rows
        listing = len(out)
        out += struct.pack(f"<{len(words)}I", *words)
        struct.pack_into("<2I", out, record, listing - section, data - section)
    return bytes(out)


def find_costume(disc: Path, name: str) -> tuple[bytes, bytes]:
    """Read and decrypt one costume from a DOA2U disc folder."""
    archives = [
        "datahdd2.afs", "datadvd.afs", "datahdd.afs",
        "DOA2/datahdd2.afs", "DOA2/datadvd.afs", "DOA2/datahdd.afs",
    ]
    xpr = None
    cat = None
    for relative in archives:
        path = Path(disc) / relative
        if not path.is_file():
            continue
        archive = Afs.open(path)
        if xpr is None and f"{name}.xpr" in archive.names:
            xpr = decrypt_xpr(archive.read(f"{name}.xpr"))
        if cat is None and f"{name}.cat" in archive.names:
            cat = decrypt_cat(archive.read(f"{name}.cat"))
        if xpr is not None and cat is not None:
            break
    if xpr is None:
        raise CostumeError(f"{name}.xpr is not on the disc at {disc}")
    if cat is None:
        raise CostumeError(f"{name}.cat is not on the disc at {disc}")
    return xpr, cat


def describe(model: Model) -> str:
    lines = [f"{model.object_count} objects, word8 {model.word8}, word12 {model.word12}"]
    for obj in model.objects[:8]:
        lines.append(
            f"  {obj.index:2d} @{obj.record_start:#07x}..{obj.record_end:#07x} "
            f"v {obj.vertex_count:5d} @{obj.vertex_offset:#07x} "
            f"i {obj.index_count:5d} @{obj.index_offset:#07x} w {obj.weights}"
        )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--disc", type=Path, required=True, help="DOA2U disc folder")
    parser.add_argument("--name", required=True, help="costume name, e.g. kas00")
    parser.add_argument("--base", type=Path, required=True, help="DOA3 costume .xpr to lay into")
    parser.add_argument("--base-cat", type=Path, help="DOA3 costume .cat")
    parser.add_argument("--out", type=Path, help="output folder; required unless --report")
    parser.add_argument("--as", dest="as_name", help="output costume name (default: --name)")
    parser.add_argument("--geometry-only", action="store_true",
                        help="write vertices over the reference objects and change nothing else")
    parser.add_argument("--bones", type=Path,
                        help="object-to-bone tables as JSON; default: the built-in table for --name")
    parser.add_argument("--physics", action="store_true",
                        help="append the DOA2U soft-body section to --base-cat (needs --base-cat)")
    parser.add_argument("--drop-physics", action="store_true",
                        help="empty the costume's soft-body table (needs --base-cat)")
    parser.add_argument("--write-tables", type=Path,
                        help="write the object-to-bone tables this run used as JSON")
    parser.add_argument("--no-grow", action="store_true",
                        help="keep the reference slot sizes instead of appending geometry")
    parser.add_argument("--report", action="store_true", help="print both structures only")
    args = parser.parse_args(argv)

    xpr, cat = find_costume(args.disc, args.name)
    base_xpr = args.base.read_bytes()
    tables = BoneTables.load(args.bones) if args.bones else CHARACTER_TABLES.get(args.name)
    if args.report:
        print("DOA2U source")
        print(describe(parse_doa2u(xpr)))
        print("DOA3 reference")
        print(describe(parse_doa3(base_xpr)))
        print(f"DOA2U .cat: {len(cat)} bytes")
        if tables:
            print(f"bones: {len(tables.doa2u_objects)} DOA2U objects, "
                  f"{len(tables.doa3_objects)} DOA3 objects, {len(tables.bones)} bones")
        return 0

    if not args.out:
        parser.error("--out is required unless --report")
    # Every conversion puts DOA2U geometry over the reference's.
    base_cat = (drop_joint_welds(drop_face_animation(args.base_cat.read_bytes()))
                if args.base_cat else None)
    converted, report = convert(xpr, base_xpr, geometry_only=args.geometry_only, tables=tables,
                                grow=not args.no_grow)
    if base_cat is not None and tables is not None and not args.geometry_only:
        base_cat = weld_joints(base_cat, converted, xpr, tables)
    args.out.mkdir(parents=True, exist_ok=True)
    name = args.as_name or args.name
    (args.out / f"{name}.xpr").write_bytes(converted)
    if args.write_tables and tables is not None:
        args.write_tables.write_text(json.dumps({
            "doa2u_objects": {str(k): v for k, v in sorted(tables.doa2u_objects.items())},
            "doa3_objects": {str(k): v for k, v in sorted(tables.doa3_objects.items())},
            "bones": {str(k): v for k, v in sorted(tables.bones.items())},
        }, indent=2) + "\n", encoding="utf-8")
    if base_cat is not None:
        if args.physics and args.drop_physics:
            parser.error("--physics and --drop-physics are exclusive")
        if args.physics:
            import doa2u_physics
            physics = doa2u_physics.convert_physics(
                cat, bone_map=tables.bones if tables else None)
            (args.out / f"{name}.cat").write_bytes(attach_physics(base_cat, physics.section))
            print(f"physics: {physics.kind_counts}, dropped {physics.dropped_kinds}")
        elif args.drop_physics:
            (args.out / f"{name}.cat").write_bytes(
                attach_physics(base_cat, empty_physics_section()))
        else:
            (args.out / f"{name}.cat").write_bytes(base_cat)
    print(
        f"{name}: {report['placed']} of {report['objects']} objects placed in "
        f"{report['slots']} slots, {report['vertices']} vertices; "
        f"unplaced {report['missing']}"
    )
    if "textures" in report:
        print(f"bank {len(converted)} bytes, {report['textures']} textures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
