"""Convert a Dead or Alive Ultimate costume to the Dead or Alive 3 costume format.

Both games keep a costume in two files:

* ``<name>.xpr``: an ``XPR0`` bank holding an ``MDL`` model (objects, vertex and
  index data, materials) and the textures it names.
* ``<name>.cat``: the companion script, four sections: the object lists, the
  soft bodies, the face shapes and the joints.

:func:`convert_costume` rewrites a DOA2U pair as a DOA3 one.  The two cats name
the same bones, so every object keeps its bone; a DOA3 costume of the same
character supplies the skeleton to fit and what DOA2U keeps in its executable.
See ``docs/doa2u-costumes.md`` for both formats.
"""

from __future__ import annotations

import argparse
import importlib
import math
import statistics
import struct
import sys
from collections.abc import Callable, Iterator, Sequence
from dataclasses import dataclass, field
from pathlib import Path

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
DATA_ALIGN = 0x80
#: Retail banks keep their header (records and resource table) 2 KiB aligned.
HEADER_ALIGN = 0x800
#: DOA3's object table holds 128 pointers a fighter; the last one is kept free.
MAX_OBJECTS = 127
#: DOA3's joint table holds 16 records a fighter (FUN_0004f4b9).
MAX_JOINTS = 16
#: Texture stages a DOA3 material may name: the game clears the one after the
#: last (FUN_00157700), and the device has four.
MAX_STAGES = 3
#: Stage texture number for "no texture".
NO_TEXTURE = 0x888

Vec = tuple[float, float, float]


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
    #: Absolute output ``.xpr`` file offset of the object's 32-byte vertices.
    vertex_offset: int
    #: ``vertex_map[source vertex] == output vertex`` (within the object).
    vertex_map: list[int]


@dataclass
class CostumeLayout:
    """How a converted costume maps back to its DOA2U source.

    :func:`convert_costume` passes this to the physics and face converters.
    Object numbers are the games' own, in both models: 0 is the first entry of
    the object list at file offset 0x28, and a cat names objects by them.
    """

    #: DOA2U object number -> its place in the output.  An object that is not
    #: listed is not in the output model.
    objects: dict[int, ObjectLayout]
    #: DOA2U bone number, as DOA2U's cat writes it (0-14, 17 and 21 the eyes,
    #: 0x80/0x81 and 24/25 the second forearm segments) -> DOA3 bone number as
    #: a DOA3 cat writes it.
    bones: dict[int, int]
    #: DOA2U bone number -> 3x3 rows turning a DOA2U bone-space vector into the
    #: DOA3 bone's space (``out[i] == sum(row[i][j] * v[j])``).  Every listed
    #: bone has an entry; the identity where the two games' axes agree.
    turns: dict[int, list[list[float]]]
    #: DOA2U bone number -> function taking a DOA2U bone-space position to the
    #: DOA3 bone-space position the converted mesh has there: the turn plus the
    #: stretch onto the DOA3 skeleton.  Use this for positions, ``turns`` for
    #: directions.
    move: dict[int, Callable[[Sequence[float]], tuple[float, float, float]]]


def _read_objects(data: bytes, doa2u: bool) -> list[Object]:
    if (len(data) < OBJECT_TABLE or _u32(data, 0) != XPR_MAGIC
            or data[MDL_OFFSET:MDL_OFFSET + 4] != MODEL_TAG):
        raise CostumeError("no MDL model at the start of the .xpr")
    objects = []
    for index in range(_u32(data, MDL_OFFSET + 4)):
        start = _u32(data, OBJECT_TABLE + 4 * index)
        if data[start:start + 4] != OBJECT_TAG:
            raise CostumeError(f"object {index} at {start:#x} has no OBJ tag")
        if doa2u != (_u32(data, start + 8) == 4):
            raise CostumeError(f"the .xpr is not a {'DOA2U' if doa2u else 'DOA3'} model")
        weights = _u32(data, start + 4) if doa2u else 0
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


# ---- The cats ----------------------------------------------------------------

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


def _add(a: Sequence[float], b: Sequence[float], scale: float = 1.0) -> Vec:
    return (a[0] + scale * b[0], a[1] + scale * b[1], a[2] + scale * b[2])


def _turn(rows, v: Sequence[float]) -> Vec:
    return tuple(r[0] * v[0] + r[1] * v[1] + r[2] * v[2] for r in rows)


def _to_doa3(bone: int):
    """Rows turning a DOA2U vector of a DOA3 bone into its axes (the transpose)."""
    return tuple(zip(*DOA3_AXES.get(bone, IDENTITY)))


def _plain_doa3_cat(cat: bytes) -> bytes:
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


def _doa3_lists(cat: bytes) -> dict[int, list[int]]:
    """A DOA3 cat's object lists: marker byte -> object numbers."""
    section = _u32(cat, 4)
    cursor = section + _u32(cat, section + 8)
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
class _Lists:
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


def _doa2u_lists(cat: bytes) -> _Lists:
    """Read section 0 of a DOA2U cat: ``(offset, kind)`` pairs up to kind 0.

    Kinds 1 and 9 list ``(1, bone, object)`` and ``(2, skinning, object)``
    triples, 5 the shadow volumes, 7 the loose parts, 3 the material overrides.
    """
    section = _u32(cat, 4)
    lists = _Lists()
    cursor = section
    while kind := _u32(cat, cursor + 4):
        at = section + _u32(cat, cursor)
        if kind == MASK32 and _u32(cat, cursor) != 2:
            raise CostumeError(f"DOA2U skeleton version {_u32(cat, cursor)}, not 2")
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
                    (cat[at], _u32(cat, at + 4), obj, material, cat[at + 12:at + 0x50]))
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


def _read_joints(cat: bytes, doa3: bool) -> list[Joint]:
    """Section 3's joints (the record is in ``docs/doa2u-costumes.md``)."""
    section = _u32(cat, 16)
    joints = []
    cursor = section
    while offset := _u32(cat, cursor):
        cursor += 4
        if offset == 1:  # DOA2U: this joint's object is weighted instead
            continue
        record = section + offset
        listing, rows = section + _u32(cat, record), section + _u32(cat, record + 4)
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
        pivots = [_turn(axes, struct.unpack_from("<3f", cat, rows + 16 * row)) for row, axes in
                  ((6, child_axes), (7, parent_axes), (8, parent_axes), (9, child_axes))]
        runs = []
        row = rows + 160
        while 0 < (weight := _u32(cat, listing)) <= 16:
            listing += 4
            axes = parent_axes if weight == 16 else child_axes
            while _u32(cat, listing) != MASK32:
                vertices = []
                while (offset := _u32(cat, listing)) != MASK32:
                    vertices.append(offset // VERTEX_SIZE)
                    listing += 4
                runs.append((weight, _turn(axes, struct.unpack_from("<3f", cat, row)),
                             _turn(axes, struct.unpack_from("<3f", cat, row + 16)), vertices))
                listing += 4
                row += 32
            listing += 4
        joints.append(Joint(obj, bone, parent, pivots, runs))
    return joints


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
    point = _add(ORIGIN, pivots[0], child)
    point = _add(point, _add(pivots[1], offset, -1), parent)
    return _add(_add(point, _add(pivots[2], offset, -1), middle / 2), pivots[3], middle / 2)


def _joint_offset(joint: Joint, obj: Object, axes=IDENTITY) -> Vec | None:
    """The child bone's origin in the parent's space, from the joint's own rows.

    ``axes`` are the rows that turn the object's vertices into DOA2U's axes.

    In bind pose a row lands on the vertex it writes, so each run gives the
    offset; the full-weight runs give it directly.
    """
    full, partial = [], []
    for weight, position, _, vertices in joint.runs:
        gap = _add(position, _turn(axes, obj.position(vertices[0])), -1)
        if weight == 16:
            full.append(gap)
            continue
        child, parent, middle = _curve(weight)
        share = parent + middle / 2
        if share > 0.2:
            point = _add(_add(gap, joint.pivots[0], child), joint.pivots[1], parent)
            point = _add(_add(point, joint.pivots[2], middle / 2), joint.pivots[3], middle / 2)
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
            gap = _add(other, point, -1)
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
            change = _add(target[bone], source[bone], -1)
            if math.hypot(*change) > SAME_JOINT:
                self.change[bone] = change
        for elbow, wrist in ((4, 5), (10, 11)):
            if elbow in self.change and wrist not in target:
                # No joint at the base's wrist to measure: only the elbow moves
                # along the arm between the games, so the forearm makes up for it.
                self.change[wrist] = _add(ORIGIN, self.change[elbow], -1)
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
            return _add(ORIGIN, self.change[end], min(1.0, max(0.0, along)))
        left = point[0] > 0
        if bone == 0 and 1 in self.source and 8 in self.source:
            up = min(1.0, max(0.0, point[1] / self.source[1][1]))
            out = min(1.0, abs(point[0] / self.source[8][0]))
            neck = self.change.get(1, ORIGIN)
            arm = self.change.get(8 if left else 14, ORIGIN)
            return _add(ORIGIN, _add(neck, _add(arm, neck, -1), out), up)
        if bone == 2 and 0 in self.source:
            up = min(1.0, max(0.0, point[1] / self.source[0][1]))
            thigh, waist = self.change.get(6 if left else 12, ORIGIN), self.change.get(0, ORIGIN)
            return _add(thigh, _add(waist, thigh, -1), up)
        return ORIGIN

    def fit(self, bone: int, point: Sequence[float]) -> Vec:
        return _add(point, self.shift(bone, point))


# ---- Materials ---------------------------------------------------------------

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


def _doa2u_commands(obj: Object) -> list[tuple[bytes, int, int]]:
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
    while cursor + 8 <= len(material) and _u32(material, cursor) & MATERIAL_BLOCK:
        size = _u32(material, cursor + 4)
        geometry = cursor + 0x70 + 16 * _u32(material, cursor + 0x64)
        if geometry + 16 > cursor + size or cursor + size > len(material):
            raise CostumeError(f"object {obj.index} has a material command past its record")
        _, first, triangles, _ = struct.unpack_from("<4I", material, geometry)
        if 2 * (first + triangles + 2) > len(obj.indices):
            raise CostumeError(f"object {obj.index} draws past its index list")
        commands.append((_fit_stages(material[cursor:cursor + size]), first, triangles + 2))
        cursor += size
    return commands


def _fit_stages(command: bytes) -> bytes:
    """A DOA2U command with no more texture stages than DOA3 draws.

    Mode 3 shows a texture and mode 4 blends one over it by the texture's own
    alpha, so a texture blended over itself changes nothing and can go.
    """
    stages = [struct.unpack_from("<4I", command, at) for at in _stages(command)]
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
    stages = bytearray(command[0x70:0x70 + 16 * _u32(command, 0x64)])
    for stage in range(0, len(stages), 16):
        struct.pack_into("<I", stages, stage + 4, _u32(stages, stage) in alpha)
    flags = _u32(command, 0x0C)
    draw_type = (_u32(command, 0) & 7 in BLENDED_PATHS) | (0x20000 if flags & 8 else 0)
    head = struct.pack("<4I4fI", MATERIAL_BLOCK | (flags >> 2 & 1), 0, draw_type, flags & 3,
                       *sphere, LIGHTING_MODES[_u32(command, 0x68) & 3])
    return head + colours + struct.pack("<I", len(stages) // 16) + bytes(stages)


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


def _doa3_blocks(obj: Object) -> list[bytearray]:
    """A DOA3 object's material blocks."""
    blocks = []
    cursor = 0
    while cursor + 8 <= len(obj.material) and _u32(obj.material, cursor) & MATERIAL_BLOCK:
        size = 4 * _u32(obj.material, cursor + 4)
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
    section = _u32(cat, 4)
    cursor = section + 4
    while kind := _u32(cat, cursor):
        at = section + _u32(cat, cursor + 4)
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
        if owner == head and not _u32(block, 8) & 1:
            return bytes(block[0x24:0x68])
    return None


def _colours(objects: list[Object], lists: _Lists,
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
        for command, _, _ in _doa2u_commands(objects[head]):
            if _u32(command, 0) & 7 not in BLENDED_PATHS:
                tagged.setdefault((None, _u32(command, 0x6C)), skin)
                break

    def colours(obj: int, number: int, command: bytes) -> bytes:
        tag = _u32(command, 0x6C)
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


def _bank_textures(xpr: bytes) -> tuple[list[bytes], bytes]:
    """A bank's texture entries, re-based on the texture data it also returns.

    The resource table follows the model: 12-byte vertex-buffer entries, then
    20-byte texture entries (``0x00040001``, an offset from the header's end,
    zero, format, size), then ``0xffffffff``.
    """
    header = _u32(xpr, BANK_HEADER_WORD)
    cursor = MDL_OFFSET + _u32(xpr, MDL_OFFSET - 4)
    entries = []
    while (word := _u32(xpr, cursor)) != MASK32:
        if word & RESOURCE_KIND == TEXTURE_KIND:
            entries.append(xpr[cursor:cursor + 20])
            cursor += 20
        elif word & RESOURCE_KIND == 0:
            cursor += 12
        else:
            raise CostumeError(f"the .xpr holds a resource of an unknown kind ({word:#x})")
    first = min((_u32(entry, 4) for entry in entries), default=0)
    rebased = [entry[:4] + struct.pack("<I", _u32(entry, 4) - first) + entry[8:] for entry in entries]
    return rebased, xpr[header + first:_u32(xpr, BANK_TOTAL_WORD)] if entries else b""


def _stages(command: bytes) -> range:
    """The offsets of a DOA2U command's texture stages."""
    return range(0x70, 0x70 + 16 * _u32(command, 0x64), 16)


def _write_bank(meshes: list[_Mesh], textures: list[bytes], texels: bytes) -> tuple[bytes, list[int]]:
    """Build the DOA3 ``.xpr``; also returns each object's vertex data offset.

    The header holds the object records, each followed by its index list as the
    fight reads it (FUN_00157700), and the resource table.  The data after it
    is every object's vertex buffer, then the textures.
    """
    used = [(_u32(command, stage), _u32(command, stage + 8))
            for mesh in meshes for command, _, _ in mesh.ranges for stage in _stages(command)]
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
    return bytes(out), [header + offset for offset in relative]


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
        child, parent = _to_doa3(joint.bone), _to_doa3(joint.parent)
        rows = bytearray()
        for axis in IDENTITY:
            # The parent-space direction that is this axis of the child's.
            match = _turn(parent, _turn(DOA3_AXES.get(joint.bone, IDENTITY), axis))
            rows += struct.pack("<8f", *axis, 0.0, *match, 0.0)
        for pivot, axes in zip(joint.pivots, (child, parent, parent, child)):
            rows += struct.pack("<4f", *_turn(axes, pivot), 1.0)
        listing = bytearray()
        for weight in (16, *range(1, 16)):
            runs = [run for run in joint.runs if run[0] == weight]
            if not runs:  # a weight with no runs would be read as one
                continue
            axes = parent if weight == 16 else child
            listing += struct.pack("<I", weight)
            for _, position, normal, vertices in runs:
                rows += struct.pack("<8f", *_turn(axes, position), 1.0, *_turn(axes, normal), 0.0)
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


def _section(cat: bytes, number: int) -> bytes:
    start = _u32(cat, 4 * number)
    ends = [_u32(cat, 4 * other) for other in range(1, 5)] + [len(cat)]
    return cat[start:min(end for end in ends if end > start)]


def empty_physics_section() -> bytes:
    """A soft-body table with no records: the parts it would draw are absent."""
    return struct.pack("<2I", 0xFF, 0)


def still_face_section() -> bytes:
    """A face section with every callback off, as one retail costume has.

    The section is a count, then a data offset for each callback, negative for
    off; ``FUN_0004b920`` reads it so when it has no ``LNK\\0`` header.  The
    callbacks move vertices by number, so another head's data would tear this
    one apart.
    """
    return struct.pack("<8I", 7, *(MASK32,) * 7)


def _hook(module: str, name: str) -> Callable[..., bytes] | None:
    """An optional converter; a costume converts without it."""
    try:
        return getattr(importlib.import_module(module), name, None)
    except ImportError:
        return None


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


def _physics_bones(cat: bytes) -> Iterator[tuple[int, int, bool]]:
    """``(object, DOA2U bone, stretches)`` for the objects the soft bodies draw.

    Entries are ``(kind, offset)``; kind 0xfe repeats the kind before it.  A
    strand (1) and a cloth (2) are in their bone's space and stretch with it; a
    prop (3) has its own origin.
    """
    section = _section(cat, 2)
    cursor = kind = 0
    while (entry := section[cursor]) != 0xFF:
        kind = kind if entry == 0xFE else entry
        at = _u32(section, cursor + 4)
        cursor += 8
        if at + 0x50 > len(section):
            continue
        if kind == 1:
            if _u32(section, at + 0x44):  # without it the strand names no object, and the byte is 0
                yield section[at + 2], section[at + 1], True
            binding = _u32(section, at + 0x4C)
            if binding and binding + 4 <= len(section):
                tag, obj = struct.unpack_from("<2H", section, binding)
                if tag >= 0xFFFE:
                    yield obj, section[at + 1], True
        elif kind == 2:
            yield section[at + 4], section[at + 2], True
        elif kind == 3:
            yield struct.unpack_from("<H", section, at)[0], section[at + 3], False


def _fit_joint(joint: Joint, obj: Object, skeleton: _Skeleton, offset: Vec) -> tuple[Joint, list[Vec]]:
    """A joint on DOA3's skeleton, and its object's positions in the child's space.

    ``offset`` is the child's origin in the parent's space in DOA2U.  Each run
    is taken where the game draws it: the parent's side moves as the parent's
    mesh does, the child's as its own, and the blend in proportion.
    """
    bone, parent = joint.bone, joint.parent
    change = skeleton.change.get(bone, ORIGIN) if any(offset) else ORIGIN
    new_offset = _add(offset, change)
    pivots = [skeleton.fit(side, pivot)
              for side, pivot in zip((bone, parent, parent, bone), joint.pivots)]
    positions = [skeleton.fit(bone, obj.position(vertex)) for vertex in range(obj.vertex_count)]
    runs = []
    for weight, position, normal, vertices in joint.runs:
        if weight == 16:
            position = skeleton.fit(parent, position)
            drawn = _add(position, new_offset, -1)
        else:
            point = _add(position, _pivot(joint.pivots, offset, weight))
            own = skeleton.shift(bone, point)
            other = _add(skeleton.shift(parent, _add(point, offset)), change, -1)
            drawn = _add(point, _add(own, _add(other, own, -1), weight / 16))
            position = _add(drawn, _pivot(pivots, new_offset, weight), -1)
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
            runs.append((weight, _add(position, offset) if weight == 16 else position,
                         normal, [vertex]))
    return Joint(obj.index, bone, parent, [ORIGIN, offset, offset, ORIGIN], runs)


def convert_costume(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    """Convert a DOA2U costume, encrypted or plain, to a DOA3 ``(xpr, cat)`` pair.

    ``base_xpr`` and ``base_cat`` are a DOA3 costume of the target character.
    It gives the skeleton to fit and the skin's colours.  Raises
    :class:`CostumeError` on anything DOA3 cannot hold.
    """
    try:
        cat = decrypt_cat(cat)
        if is_doa3_cat(cat):
            raise CostumeError("the costume is already a DOA3 one")
        return _convert(decrypt_xpr(xpr), cat, bytes(base_xpr), _plain_doa3_cat(base_cat))
    except (struct.error, LookupError, ValueError, ArithmeticError) as error:
        raise CostumeError(f"malformed costume: {error}") from error


def _convert(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    objects, base_objects = parse_doa2u(xpr), parse_doa3(base_xpr)
    lists, base_lists = _doa2u_lists(cat), _doa3_lists(base_cat)
    joints = _read_joints(cat, False)
    named = {obj for _, obj in lists.high + lists.low + lists.weighted}
    named.update(lists.shadow, lists.extra, (joint.obj for joint in joints))
    if named and max(named) >= len(objects):
        raise CostumeError(f"the .cat names object {max(named)} of {len(objects)}")
    if len(lists.shadow) not in (0, 15) or len(lists.extra) > 4:
        raise CostumeError(f"{len(lists.shadow)} shadow volumes and {len(lists.extra)} loose parts, "
                           "not DOA3's 15 and 4")

    source_offsets = _offsets(joints, objects, False)
    target_offsets = _offsets(_read_joints(base_cat, True), base_objects, True)
    high_objects = {bone: obj for bone, obj in reversed(lists.high)}
    joint_objects = {joint.obj for joint in joints}  # one stock costume lists them twice
    weighted = [(obj, *WEIGHTED_BONES[number]) for number, obj in lists.weighted if obj not in joint_objects]
    for obj, bone, parent in weighted:
        if bone in source_offsets:
            continue
        seam = _seam_offset(objects[obj], objects[high_objects[parent]]) if parent in high_objects else None
        target = target_offsets.get(bone)
        if not (seam or target):
            raise CostumeError(f"weighted object {obj} has no edge on its parent bone {parent}")
        near = seam and target and math.dist(seam, target) <= SAME_JOINT
        source_offsets[bone] = target if near or not seam else seam
    skeleton = _Skeleton(source_offsets, target_offsets)
    # DOA2U's 28 and 29 -> where their origin is on the forearm.
    wrists = {joint.parent: _add(ORIGIN, _joint_offset(joint, objects[joint.obj]) or ORIGIN, -1)
              for joint in joints if joint.parent in WRIST_FRAMES}
    eye = _eye_shift(base_objects, base_lists)
    eye_shifts = {15: eye, 16: (-eye[0], eye[1], eye[2])} if any(eye) else {}

    def fit(bone: int, point: Sequence[float]) -> Vec:
        """A point of a DOA2U-numbered bone on DOA3's skeleton, in DOA2U's axes."""
        point = _add(point, wrists.get(bone, ORIGIN))
        bone = BONES[bone]
        return _add(point, eye_shifts[bone]) if bone in eye_shifts else skeleton.fit(bone, point)

    fitted = []
    for joint in joints:
        offset = source_offsets.get(joint.bone) or target_offsets.get(joint.bone) or ORIGIN
        if joint.parent in WRIST_FRAMES:
            origin, offset = wrists[joint.parent], ORIGIN
            joint.pivots[1:3] = (_add(pivot, origin) for pivot in joint.pivots[1:3])
            joint.runs = [(weight, _add(position, origin) if weight == 16 else position, normal, run)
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
    for obj, bone, stretches in _physics_bones(cat):
        if bone in BONES and obj < len(objects) and obj not in named:
            bones.setdefault(obj, (bone, stretches))
    # Two stock costumes also list a joint's object, with the joint's own bone.
    clash = [obj for obj in joint_positions.keys() & bones.keys()
             if BONES[bones[obj][0]] != joint_positions[obj][0]]
    if clash or len(joint_positions) != len(fitted):
        raise CostumeError("an object belongs to a joint and to something else")

    layout = CostumeLayout(
        objects={},
        bones=dict(BONES),
        turns={bone: [list(row) for row in _to_doa3(doa3)] for bone, doa3 in BONES.items()},
        move={bone: (lambda point, bone=bone: _turn(_to_doa3(BONES[bone]), fit(bone, point)))
              for bone in BONES},
    )
    link_turns = _hook("doa2u_physics", "link_object_turns")
    links = link_turns(cat, layout) if link_turns else {}
    vertices = []
    for obj in objects:
        rows, positions = links.get(obj.index), None
        if obj.index in joint_positions:
            bone, positions = joint_positions[obj.index]
            rows = _to_doa3(bone)
        elif obj.index in bones:
            bone, stretches = bones[obj.index]
            rows = _to_doa3(BONES[bone])
            if stretches:
                positions = [fit(bone, obj.position(vertex)) for vertex in range(obj.vertex_count)]
        elif obj.weights:
            raise CostumeError(f"object {obj.index} is weighted but not listed as a joint")
        vertices.append(_doa3_vertices(obj, rows, positions))

    # DOA3 draws one object a bone, so join the ones DOA2U draws with the same bone.
    pieces = [[obj.index] for obj in objects]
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

    if any(not pieces[obj] for obj in joint_positions):
        raise CostumeError("a joint's object shares its bone with another one")

    colours = _colours(objects, lists,
                       _base_skin(base_cat, base_objects, base_lists.get(0xFE, [0, 0])[1]))
    meshes, places = [], {}
    for index, numbers in enumerate(pieces):
        mesh = _Mesh()
        for number in numbers:
            piece = objects[number]
            first = len(mesh.vertices) // VERTEX_SIZE
            if number == index or not pieces[number]:
                places[number] = (index, first)
            mesh.vertices += vertices[number]
            words = struct.unpack(f"<{len(piece.indices) // 2}H", piece.indices)
            for slot, (command, start, count) in enumerate(_doa2u_commands(piece)):
                strip = [first + word for word in words[start:start + count]]
                if max(strip) >= first + piece.vertex_count:
                    raise CostumeError(f"object {number} draws a vertex it does not have")
                mesh.ranges.append((command, colours(number, slot, command), strip))
        meshes.append(mesh)

    high, low = ([lead.get(bone) for bone in range(15)] for lead in leads)
    drawn = [(0xFE, high), (0xFD, [leads[0].get(bone) for bone in (15, 16)]),
             (0xFB, [leads[0].get(bone) for bone in (19, 20)]), (0xF9, low)]
    drawn = [(marker, numbers) for marker, numbers in drawn if any(n is not None for n in numbers)]
    # Each list needs every entry; a bone with no object gets one that draws nothing.
    empty = next((index for index, mesh in enumerate(meshes) if not mesh.ranges), len(meshes))
    if empty == len(meshes) and any(None in numbers for _, numbers in drawn):
        meshes.append(_Mesh())
    drawn = [(marker, [empty if number is None else number for number in numbers])
             for marker, numbers in drawn]
    drawn.append((0xF8, lists.shadow))
    # 0xe0 stands for 0xff, no object.
    drawn.append((0xF7, lists.extra and (lists.extra + [0xE0] * 4)[:4]))
    if len(meshes) > MAX_OBJECTS:
        raise CostumeError(f"{len(meshes)} objects, more than DOA3's {MAX_OBJECTS}")
    for mesh in meshes:
        if not mesh.ranges:
            mesh.vertices = mesh.vertices or bytearray(EMPTY_VERTEX)
            mesh.ranges = [(EMPTY_COMMAND, EMPTY_COMMAND[0x20:0x64], [0, 0, 0, 0])]

    out_xpr, vertex_offsets = _write_bank(meshes, *_bank_textures(xpr))
    layout.objects = {number: ObjectLayout(index, vertex_offsets[index],
                                           list(range(first, first + objects[number].vertex_count)))
                      for number, (index, first) in places.items()}
    physics = _hook("doa2u_physics", "convert_physics_section")
    face = _hook("doa2u_face", "convert_face_section")
    return out_xpr, _write_cat((
        _write_lists(drawn),
        physics(cat, base_cat, layout, xpr) if physics else empty_physics_section(),
        face(cat, xpr, base_cat, base_xpr, layout) if face else still_face_section(),
        _write_joints([joint for joint, _ in fitted]),
    ))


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
            struct.pack_into("<6f", out, at, *_turn(rows, position), *_turn(rows, normal))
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



def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--disc", type=Path, required=True, help="DOA2U disc folder")
    parser.add_argument("--name", required=True, help="costume name, e.g. kas00")
    parser.add_argument("--base", type=Path, required=True,
                        help="a DOA3 costume .xpr of the character, with its .cat beside it")
    parser.add_argument("--out", type=Path, required=True, help="output folder")
    parser.add_argument("--as", dest="as_name", help="output costume name (default: --name)")
    args = parser.parse_args(argv)

    xpr, cat = convert_costume(*find_costume(args.disc, args.name), args.base.read_bytes(),
                               args.base.with_suffix(".cat").read_bytes())
    args.out.mkdir(parents=True, exist_ok=True)
    name = args.as_name or args.name
    (args.out / f"{name}.xpr").write_bytes(xpr)
    (args.out / f"{name}.cat").write_bytes(cat)
    print(f"{name}: .xpr {len(xpr)} bytes, .cat {len(cat)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
