"""Readers for Dead or Alive Ultimate's costume files, and for DOA3's.

Both games keep a costume in two files:

* ``<name>.xpr``: an ``XPR0`` bank holding an ``MDL`` model (objects, vertex and
  index data, materials) and the textures it names.
* ``<name>.cat``: the companion script, four sections: the object lists, the
  soft bodies, the face shapes and the joints.

See ``docs/doa2u-costumes.md`` for both formats.
"""

from __future__ import annotations

import random
import re
import struct
from array import array
from collections.abc import Callable, Sequence
from contextlib import closing
from dataclasses import dataclass, field
from pathlib import Path
import sys

try:
    import numpy as np
except ImportError:
    np = None

from disc_source import open_source
from xact import afs_index

#: The archive of the Ultimate disc that holds every costume.
COSTUME_ARCHIVE = "DOA2/datahdd2.afs"

MASK32 = 0xFFFFFFFF
XPR_MAGIC = 0x30525058
CAT_MAGIC = 0x20
MT_ADD = 0x31415926
MDL_OFFSET = 0x14
OBJECT_TAG = b"OBJ\0"
MODEL_TAG = b"MDL\0"
#: File offset of the model's object list; a cat numbers objects from here.
OBJECT_TABLE = MDL_OFFSET + 0x14
VERTEX_SIZE = 0x20
BANK_TOTAL_WORD = 0x04
BANK_HEADER_WORD = 0x08
RESOURCE_KIND = 0x70000
TEXTURE_KIND = 0x40000
MATERIAL_BLOCK = 0x80000000

Vec = tuple[float, float, float]


class CostumeError(Exception):
    """A costume could not be read or converted."""


def u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def list_costumes(disc: Path) -> list[str]:
    """The name of every costume on a DOA2U disc, an image or an extracted folder."""
    with closing(open_source(disc)) as source:
        files = afs_index(source, COSTUME_ARCHIVE)
    return sorted(name[:-4] for name in files
                  if re.fullmatch(r"[a-z]{3}[0-9]{2}\.xpr", name) and f"{name[:-4]}.cat" in files)


def read_costume(disc: Path, name: str) -> tuple[bytes, bytes]:
    """A costume's encrypted (xpr, cat) from a DOA2U disc."""
    with closing(open_source(disc)) as source:
        files = afs_index(source, COSTUME_ARCHIVE)
        return tuple(source.read_at(COSTUME_ARCHIVE, *files[f"{name}.{kind}"]) for kind in ("xpr", "cat"))


def _xor_stream(data: bytearray, start: int, length: int, seed: int) -> None:
    """XOR whole words of ``data`` from ``start`` with the games' MT19937 keystream."""
    end = min(len(data) - 3, start + (length & ~3))
    if end <= start:
        return
    word_count = ((end - 1 - start) // 4) + 1
    body_len = 4 * word_count
    state = [seed & MASK32]
    for index in range(1, 624):
        state.append((1812433253 * (state[-1] ^ (state[-1] >> 30)) + index) & MASK32)
    # Python's generator is the same MT19937, only its seed() fills the state another way.
    generator = random.Random()
    generator.setstate((3, (*state, 624), None))
    raw = generator.randbytes(body_len)  # each word little-endian on every host
    if np is not None:
        stream = np.frombuffer(raw, "<u4") + np.uint32(MT_ADD)
        target = np.frombuffer(memoryview(data)[start:start + body_len], "<u4")
        target ^= stream
        return
    words = array("I", raw)
    if sys.byteorder != "little":
        words.byteswap()
    stream = array("I", [(v + MT_ADD) & MASK32 for v in words])
    if sys.byteorder != "little":
        stream.byteswap()
    view = memoryview(data)[start:start + body_len]
    xored = int.from_bytes(view, "little") ^ int.from_bytes(stream.tobytes(), "little")
    view[:] = xored.to_bytes(body_len, "little")


def decrypt_xpr(data: bytes) -> bytes:
    """Undo the XPR bank encryption (DOA2.xbe 0x289e40)."""
    magic = u32(data, 0)
    if magic == XPR_MAGIC:
        return bytes(data)
    total = u32(data, 4)
    if total < 12 or total > len(data):
        raise CostumeError(f"XPR size {total} does not fit in {len(data)} bytes")
    buffer = bytearray(data)
    struct.pack_into("<I", buffer, 0, XPR_MAGIC)
    _xor_stream(buffer, 12, total - 12, magic ^ XPR_MAGIC)
    return bytes(buffer)


def decrypt_cat(data: bytes) -> bytes:
    """Undo the CAT header encryption (DOA2.xbe 0x289de0)."""
    magic = u32(data, 0)
    if magic == CAT_MAGIC:
        return bytes(data)
    if magic == 1:  # a DOA2U disc also holds the DOA3 costumes it borrowed, never encrypted
        raise CostumeError("the costume is already a DOA3 one")
    size = next((end for number in (4, 3, 2, 1) if (end := u32(data, 4 * number))), 0)
    buffer = bytearray(data)
    struct.pack_into("<I", buffer, 0, CAT_MAGIC)
    _xor_stream(buffer, 20, size, magic ^ CAT_MAGIC)
    return bytes(buffer)


# ---- Models ------------------------------------------------------------------

@dataclass
class Object:
    """One mesh object, as either game stores it."""

    index: int
    weights: int
    #: ``VERTEX_SIZE + 4 * weights`` bytes each: position, weights, normal, UV.
    vertices: bytes
    indices: bytes
    #: The record's material commands or blocks.
    material: bytes

    @property
    def vertex_size(self) -> int:
        return VERTEX_SIZE + 4 * self.weights

    @property
    def vertex_count(self) -> int:
        return len(self.vertices) // self.vertex_size

    def position(self, vertex: int) -> Vec:
        return struct.unpack_from("<3f", self.vertices, vertex * self.vertex_size)


@dataclass
class ObjectLayout:
    """Where one DOA2U object went in the converted DOA3 model."""

    #: Object number in the output model, as the DOA3 cat names it.
    index: int
    #: The output vertex its vertex 0 became; the others follow in order.
    first: int
    count: int

    def vertex(self, number: int) -> int:
        """The output number of a source vertex."""
        if number >= self.count:
            raise CostumeError(f"output object {self.index} has no vertex {number}")
        return self.first + number


@dataclass
class CostumeLayout:
    """How a converted costume maps back to its DOA2U source, for the physics and face.

    Object numbers are the games' own, in both models: 0 is the first entry of
    the object list at file offset 0x28, and a cat names objects by them.
    """

    #: DOA2U bone number -> function taking a DOA2U bone-space position to the
    #: DOA3 bone-space position the converted mesh has there: the turn plus the
    #: stretch onto the DOA3 skeleton.  Use this for positions, ``TURNS`` for
    #: directions.
    move: dict[int, Callable[[Sequence[float]], Vec]]
    #: DOA2U object number -> its place in the output.  An object that is not
    #: listed is not in the output model.
    objects: dict[int, ObjectLayout] = field(default_factory=dict)


def _read_objects(data: bytes, doa2u: bool) -> list[Object]:
    if (len(data) < OBJECT_TABLE or u32(data, 0) != XPR_MAGIC
            or data[MDL_OFFSET:MDL_OFFSET + 4] != MODEL_TAG):
        raise CostumeError("no MDL model at the start of the .xpr")
    objects = []
    for index in range(u32(data, MDL_OFFSET + 4)):
        start = u32(data, OBJECT_TABLE + 4 * index)
        if data[start:start + 4] != OBJECT_TAG:
            raise CostumeError(f"object {index} at {start:#x} has no OBJ tag")
        if doa2u != (u32(data, start + 8) == 4):
            raise CostumeError(f"the .xpr is not a {'DOA2U' if doa2u else 'DOA3'} model")
        weights = u32(data, start + 4) if doa2u else 0
        vertex_count, vertex_offset, index_count, index_offset = struct.unpack_from(
            "<4I", data, start + (0x20 if doa2u else 0x10))
        obj = Object(
            index=index,
            weights=weights,
            vertices=data[vertex_offset:vertex_offset + vertex_count * (VERTEX_SIZE + 4 * weights)],
            indices=data[index_offset:index_offset + 2 * index_count],
            material=data[start + (0xA0 if doa2u else 0x60):index_offset],
        )
        if weights > 3 or obj.vertex_count != vertex_count or len(obj.indices) != 2 * index_count:
            raise CostumeError(f"object {index} runs past the end of the .xpr")
        objects.append(obj)
    return objects


def parse_doa2u(data: bytes) -> list[Object]:
    """Read a DOA2U model's objects.

    A record is ``OBJ\\0``, the float weight count (+4), a constant 4 (+8), the
    index count (+0xc), a bounding sphere (+0x10), then the vertex count, vertex
    offset, index count and index offset (+0x20).  Its material commands start
    at +0xa0.  Offsets are file offsets and indices are unsigned 16-bit.
    """
    return _read_objects(data, True)


def parse_doa3(data: bytes) -> list[Object]:
    """Read a DOA3 model's objects.

    A record is ``OBJ\\0``, two zero words, a vertex partition (+0xc), then the
    vertex count, vertex offset, index count and index offset (+0x10), and the
    bounding sphere (+0x50).  Its material blocks start at +0x60.
    """
    return _read_objects(data, False)


def texture_stages(command: bytes) -> range:
    """The offsets of a DOA2U command's texture stages."""
    return range(0x70, 0x70 + 16 * u32(command, 0x64), 16)


def doa2u_commands(obj: Object) -> list[tuple[bytes, int, int]]:
    """A DOA2U object's material commands as ``(command, first index, index count)``.

    A command is ``[0x8000000x][size in bytes]``, a flags word at +0x0c, a
    D3DMATERIAL8 at +0x20, the stage count ``S`` at +0x64, lighting (bit 0) and
    specular (bit 1) at +0x68, the specular tag at +0x6c, ``S`` 16-byte texture
    stages at +0x70 laid out as DOA3's, then one strip range ``[0x20, first
    index, triangles, flag]``.
    """
    material = obj.material
    commands = []
    cursor = 0
    while cursor + 8 <= len(material) and u32(material, cursor) & MATERIAL_BLOCK:
        size = u32(material, cursor + 4)
        geometry = cursor + 0x70 + 16 * u32(material, cursor + 0x64)
        if geometry + 16 > cursor + size or cursor + size > len(material):
            raise CostumeError(f"object {obj.index} has a material command past its record")
        _, first, triangles, _ = struct.unpack_from("<4I", material, geometry)
        if 2 * (first + triangles + 2) > len(obj.indices):
            raise CostumeError(f"object {obj.index} draws past its index list")
        commands.append((material[cursor:cursor + size], first, triangles + 2))
        cursor += size
    return commands


def bank_textures(xpr: bytes) -> tuple[list[bytes], bytes]:
    """A bank's texture entries, re-based on the texture data it also returns.

    The resource table follows the model: 12-byte vertex-buffer entries, then
    20-byte texture entries (``0x00040001``, an offset from the header's end,
    zero, format, size), then ``0xffffffff``.
    """
    header = u32(xpr, BANK_HEADER_WORD)
    cursor = MDL_OFFSET + u32(xpr, MDL_OFFSET - 4)
    entries = []
    while (word := u32(xpr, cursor)) != MASK32:
        if word & RESOURCE_KIND == TEXTURE_KIND:
            entries.append(xpr[cursor:cursor + 20])
            cursor += 20
        elif word & RESOURCE_KIND == 0:
            cursor += 12
        else:
            raise CostumeError(f"the .xpr holds a resource of an unknown kind ({word:#x})")
    first = min((u32(entry, 4) for entry in entries), default=0)
    rebased = [entry[:4] + struct.pack("<I", u32(entry, 4) - first) + entry[8:] for entry in entries]
    return rebased, xpr[header + first:u32(xpr, BANK_TOTAL_WORD)] if entries else b""


# ---- Bones -------------------------------------------------------------------

#: DOA2U bone number -> DOA3 bone number.  Bones 0-14 are the same; 17 and 21
#: are the eyes; DOA3's 19 and 20 are the forearms' wrist halves, which DOA2U
#: calls 0x80/0x81 in its object lists and 24/25 in its joints.  28/29 have the
#: same axes with the origin at the wrist.
BONES = {**{bone: bone for bone in range(15)}, 17: 15, 21: 16,
         0x80: 19, 24: 19, 28: 19, 0x81: 20, 25: 20, 29: 20}
#: DOA2U bones whose origin is at the far end of the DOA3 bone's segment.
WRIST_FRAMES = {28, 29}
#: The DOA2U bone a hand's joint names as its parent.
HAND_PARENTS = {5: 24, 11: 25}
#: Bone -> the bone its joint hangs from.
PARENTS = {1: 0, 0: 2, 3: 7, 8: 0, 4: 8, 7: 6, 6: 2, 5: 4,
           9: 13, 14: 0, 10: 14, 13: 12, 12: 2, 11: 10}
#: DOA2U's two-bone skinning table (DOA2.xbe 0x64c8b0): the number a weighted
#: object is listed with -> (its own bone, the parent it blends to).
WEIGHTED_BONES = {6: (6, 2), 7: (12, 2), 8: (7, 6), 9: (13, 12)}

ORIGIN = (0.0, 0.0, 0.0)
IDENTITY = ((1, 0, 0), (0, 1, 0), (0, 0, 1))
#: DOA3 bone -> 3x3 rows turning a DOA3 bone-space vector into DOA2U's.  Every
#: DOA3 costume's joints chain to these; a bone not listed shares its axes.
DOA3_AXES = {
    4: ((0, 0, -1), (0, 1, 0), (1, 0, 0)), 10: ((0, 0, 1), (0, 1, 0), (-1, 0, 0)),
    6: ((0, -1, 0), (0, 0, -1), (1, 0, 0)), 12: ((0, 1, 0), (0, 0, -1), (-1, 0, 0)),
    7: ((0, -1, 0), (0, 0, 1), (-1, 0, 0)), 13: ((0, 1, 0), (0, 0, 1), (1, 0, 0)),
    8: ((0, 0, 1), (0, 1, 0), (-1, 0, 0)), 14: ((0, 0, -1), (0, 1, 0), (1, 0, 0)),
}
DOA3_AXES[19], DOA3_AXES[20] = DOA3_AXES[4], DOA3_AXES[10]


def add(a: Sequence[float], b: Sequence[float], scale: float = 1.0) -> Vec:
    return (a[0] + scale * b[0], a[1] + scale * b[1], a[2] + scale * b[2])


def turn(rows, v: Sequence[float]) -> Vec:
    return tuple(r[0] * v[0] + r[1] * v[1] + r[2] * v[2] for r in rows)


def transpose(rows):
    return tuple(zip(*rows))


#: DOA3 bone -> rows turning a DOA2U vector of that bone into DOA3's axes.
TO_DOA3 = {bone: transpose(DOA3_AXES.get(bone, IDENTITY)) for bone in range(21)}
#: The same by DOA2U bone number.
TURNS = {bone: TO_DOA3[doa3] for bone, doa3 in BONES.items()}


# ---- The cats ----------------------------------------------------------------

def cat_section(cat: bytes, number: int) -> bytes:
    """Section 1-4 of a cat, up to the one stored after it."""
    start = u32(cat, 4 * number)
    ends = [u32(cat, 4 * other) for other in range(1, 5)] + [len(cat)]
    return cat[start:min(end for end in ends if end > start)]


def plain_doa3_cat(cat: bytes) -> bytes:
    """A DOA3 cat with readable section offsets.

    ``loadfile.afs`` XORs them with a key made from word 0 (FUN_00046b40).
    """
    words = list(struct.unpack_from("<5I", cat, 0))
    if words[1] != 0x14:
        key = words[0] >> 5
        for index in range(1, 5):
            words[index] ^= key
            key = key * 5 // 7
    if words[1] != 0x14 or not words[1] < words[2] < words[3] < words[4] < len(cat):
        raise CostumeError("the base costume's .cat is not a DOA3 one")
    return struct.pack("<5I", 1, *words[1:]) + bytes(cat[0x14:])


def doa3_lists(cat: bytes) -> dict[int, list[int]]:
    """A DOA3 cat's object lists: marker byte -> object numbers."""
    section = u32(cat, 4)
    cursor = section + u32(cat, section + 8)
    lists: dict[int, list[int]] = {}
    current: list[int] = []
    while cat[cursor] != 0xFF:
        value = cat[cursor]
        if value >= 0xF0:
            current = lists.setdefault(value, [])
        else:
            current.append(value)
        cursor += 1
    return lists


@dataclass
class Lists:
    """A DOA2U cat's section 0, with bones in DOA3 numbers."""

    #: (bone, object) pairs drawn rigidly, normal and low detail.
    high: list[tuple[int, int]] = field(default_factory=list)
    low: list[tuple[int, int]] = field(default_factory=list)
    #: (number in DOA2U's skinning table, object) pairs.
    weighted: list[tuple[int, int]] = field(default_factory=list)
    shadow: list[int] = field(default_factory=list)
    extra: list[int] = field(default_factory=list)
    #: (kind, specular tag, object, material, 17 colour floats) overrides.
    materials: list[tuple[int, int, int, int, bytes]] = field(default_factory=list)


def doa2u_lists(cat: bytes) -> Lists:
    """Read section 0 of a DOA2U cat: ``(offset, kind)`` pairs up to kind 0.

    Kinds 1 and 9 list ``(1, bone, object)`` and ``(2, skinning, object)``
    triples, 5 the shadow volumes, 7 the loose parts, 3 the material overrides.
    """
    section = u32(cat, 4)
    lists = Lists()
    cursor = section
    while kind := u32(cat, cursor + 4):
        at = section + u32(cat, cursor)
        if kind == MASK32 and u32(cat, cursor) != 2:
            raise CostumeError(f"DOA2U skeleton version {u32(cat, cursor)}, not 2")
        if kind in (1, 9):
            while cat[at]:
                entry, bone, obj = cat[at:at + 3]
                at += 3
                if entry == 2 and kind == 1 and bone in WEIGHTED_BONES:
                    lists.weighted.append((bone, obj))
                elif entry == 1 and bone in BONES:
                    (lists.high if kind == 1 else lists.low).append((BONES[bone], obj))
                else:
                    raise CostumeError(f"object {obj} is bound by ({entry}, {bone}), "
                                       "which DOA3's skeleton lacks")
        elif kind == 5:
            lists.shadow = list(cat[at + 1:cat.index(0xFE, at)])
        elif kind == 7:
            lists.extra = list(cat[at:cat.index(0xFE, at)])
        elif kind == 3:
            while cat[at] != 0xFF:
                obj, material = struct.unpack_from("<2H", cat, at + 8)
                lists.materials.append(
                    (cat[at], u32(cat, at + 4), obj, material, cat[at + 12:at + 0x50]))
                at += 0x50
        cursor += 8
    return lists


@dataclass
class Joint:
    """One joint record: the vertices of ``obj`` that follow bone ``parent``.

    Vectors use DOA2U's axes and each bone's own origin; ``bone`` is the one
    the object is drawn with.
    """

    obj: int
    bone: int
    parent: int
    #: Child, parent, parent, child: the ends of the curve the blend follows.
    pivots: list[Vec]
    #: (sixteenths of ``parent``, position, normal, vertices).  At 16 the
    #: position is in the parent's space; below, it is relative to the curve.
    runs: list[tuple[int, Vec, Vec, list[int]]]


def read_joints(cat: bytes, doa3: bool) -> list[Joint]:
    """Section 3's joints (the record is in ``docs/doa2u-costumes.md``)."""
    section = u32(cat, 16)
    joints = []
    cursor = section
    while offset := u32(cat, cursor):
        cursor += 4
        if offset == 1:  # DOA2U: this joint's object is weighted instead
            continue
        record = section + offset
        listing, rows = section + u32(cat, record), section + u32(cat, record + 4)
        obj, bone, parent, flags = cat[record + 8:record + 12]
        if listing <= rows:  # an emptied joint
            continue
        child_axes = parent_axes = IDENTITY
        if doa3:
            if bone in HAND_PARENTS:  # older files swap 19 and 20
                parent = HAND_PARENTS[bone]
            child_axes, parent_axes = (DOA3_AXES.get(BONES.get(b), IDENTITY) for b in (bone, parent))
        elif flags & 0x30:
            raise CostumeError(f"joint {bone}>{parent} copies another object's vertices")
        pivots = [turn(axes, struct.unpack_from("<3f", cat, rows + 16 * row)) for row, axes in
                  ((6, child_axes), (7, parent_axes), (8, parent_axes), (9, child_axes))]
        runs = []
        row = rows + 160
        while 0 < (weight := u32(cat, listing)) <= 16:
            listing += 4
            axes = parent_axes if weight == 16 else child_axes
            while u32(cat, listing) != MASK32:
                vertices = []
                while (offset := u32(cat, listing)) != MASK32:
                    vertices.append(offset // VERTEX_SIZE)
                    listing += 4
                runs.append((weight, turn(axes, struct.unpack_from("<3f", cat, row)),
                             turn(axes, struct.unpack_from("<3f", cat, row + 16)), vertices))
                listing += 4
                row += 32
            listing += 4
        joints.append(Joint(obj, bone, parent, pivots, runs))
    return joints


def pose_tables(cat: bytes) -> list[tuple[list[tuple[int, int]], dict[int, list[int]]]]:
    """A DOA2U cat's ``apa`` block: ``([(pose, shape)], {shape: [in-betweens]})`` a table.

    The tables are the hands', the eyes' and the mouth's; a costume may have
    none.  Offsets in this block count from file offset 0x14.
    """
    entry = 0x14
    while u32(cat, entry) and u32(cat, entry + 4) != 6:
        entry += 8
    block = 0x14 + u32(cat, entry)
    if block == 0x14 or cat[block:block + 4] != b"apa\0":
        return []
    tables = []
    for number in range(u32(cat, block + 4)):
        count, poses, chain_count, chains = struct.unpack_from(
            "<4I", cat, 0x14 + u32(cat, block + 8 + 4 * number))
        between: dict[int, list[int]] = {}
        lists = [struct.unpack_from("<2I", cat, 0x14 + chains + 8 * i) for i in range(chain_count)]
        for _start, at in sorted(lists, key=lambda item: item[0] != 0):
            at += 0x14
            while cat[at] != 0xFF:
                between.setdefault(cat[at], list(cat[at + 2:at + 2 + min(cat[at + 1], 2)]))
                at += 4
        at = 0x14 + poses
        tables.append((list(zip(cat[at:at + 2 * count:2], cat[at + 1:at + 2 * count:2])), between))
    return tables
