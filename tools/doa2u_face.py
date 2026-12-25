"""DOA2U face, chest and hand shapes, rebuilt for a costume converted to DOA3.

Both games animate a face by moving the head's vertices between modelled
shapes: blinks, mouth shapes, expressions, and the same for the chest's bounce
and the fingers.  DOA2U keeps the shapes in section 2 of the costume ``.cat``
(``apv``) and which pose uses which shape in section 0 (``apa``); DOA3 keeps
both in section 2 (``LNK``).  ``docs/doa2u-physics.md`` describes the two.

Everything here is stdlib only and works on bytes the caller already holds.
"""

from __future__ import annotations

import logging
import math
import struct
from dataclasses import dataclass

import doa2u_costume

__all__ = ["FaceError", "build_face_section", "convert_face_section"]

log = logging.getLogger(__name__)

#: DOA3 stores positions as 16-bit fractions of a metre, normals as fractions.
POSITION_SCALE = 32768
NORMAL_SCALE = 32767

#: DOA2U's shape sets, in file order, and the DOA2U bone each one's mesh is on.
RIGHT_HAND, LEFT_HAND, EYES, MOUTH, CHEST = range(5)
SET_BONES = (11, 5, 1, 1, 0)
#: The set's name, and its DOA3 entries for positions and for normals.
SET_ENTRIES = (("right hand", 6, 8), ("left hand", 5, 7), ("eyes", 0, None),
               ("mouth", 2, None), ("chest", 3, None))
ENTRY_COUNT = 9

#: Poses DOA3 has room for, frames in one, and shapes its blender can mix.
FACE_POSES = 24
HAND_POSES = 28
HAND_FRAMES = 6
FACE_SHAPES = 23

#: DOA3 pose -> DOA2U pose, matched by comparing the shapes of every fighter's
#: costumes in both games.  A pose that is not here is another shape in each.
EYE_POSES = {1: 1}
MOUTH_POSES = {2: 2, 3: 3, 4: 6, 5: 4, 6: 5, 7: 7}
#: The fighter's own expressions, which DOA2U numbers differently each time.
OWN_POSES = (8, 9)
#: How alike two movements must be (their cosine) to be the same expression,
#: and how far apart the same place on two games' heads may be.
ALIKE = 0.75
SAME_PLACE = 0.004

#: DOA3 hand pose -> the DOA2U poses to try, best first.
HAND_SOURCES = {1: (1,), 3: (3,), 4: (6,), 6: (6,), 7: (7, 8), 8: (8, 9), 9: (9, 8), 10: (10,),
                11: (13, 11), 13: (13, 16, 11), 14: (14,), 16: (16,), 27: (6,)}
#: How the chest bounces: the game's own numbers (0x2eecfc), and every costume's.
CHEST_SPRING = struct.pack("<4f", 0.128, 0.85, 20.0, 0.25)

#: DOA3's 27 is only the start of closing the hand.
HALF_CLOSED = 27
#: DOA2U lists two poses as 10; the one without in-between frames is another.
THREE_FRAME_POSES = (10,)


class FaceError(ValueError):
    """The bytes handed in are not shapes this module reads."""


@dataclass
class _Shapes:
    """One ``apv`` set, with the left hand's mirroring undone."""

    mesh: int
    vertices: list
    positions: list  # per shape, one point per vertex; shape 0 is the rest pose
    normal_vertices: list
    normals: list


def _u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def _triples(data, offset, count, flip):
    values = struct.unpack_from("<%df" % (3 * count), data, offset)
    return [(flip * values[i], values[i + 1], values[i + 2]) for i in range(0, 3 * count, 3)]


def _shape_sets(cat):
    base = _u32(cat, 12)
    if cat[base:base + 4] != b"apv\0":
        return []
    sets = []
    for number in range(_u32(cat, base + 4)):
        at = base + _u32(cat, base + 8 + 4 * number)
        shapes, mesh, count, normal_count, table, places, normal_places = struct.unpack_from(
            "<7I", cat, at)
        flip = -1.0 if mesh >> 31 else 1.0
        offsets = [struct.unpack_from("<2I", cat, base + table + 8 * i) for i in range(shapes)]
        references = struct.unpack_from("<%dI" % count, cat, base + places)
        normal_references = struct.unpack_from("<%dI" % normal_count, cat, base + normal_places)
        if any(r % 32 for r in references) or any(r % 32 != 12 for r in normal_references):
            raise FaceError("shape set %d is not aligned to vertices" % number)
        sets.append(_Shapes(
            mesh & 0x7FFFFFFF, [r // 32 for r in references],
            [_triples(cat, base + position, count, flip) for position, _ in offsets],
            [r // 32 for r in normal_references],
            [_triples(cat, base + normal, normal_count, flip) for _, normal in offsets]))
    return sets


def _pose_tables(cat):
    """Per table (hands, eyes, mouth): pose -> its shapes, the in-betweens first.

    Offsets in this block count from file offset 0x14.
    """
    entry = 0x14
    while _u32(cat, entry) and _u32(cat, entry + 4) != 6:
        entry += 8
    block = 0x14 + _u32(cat, entry)
    if block == 0x14 or cat[block:block + 4] != b"apa\0":
        return [{}, {}, {}]
    tables = []
    for number in range(_u32(cat, block + 4)):
        count, poses, chain_count, chains = struct.unpack_from(
            "<4I", cat, 0x14 + _u32(cat, block + 8 + 4 * number))
        between = {}
        lists = [struct.unpack_from("<2I", cat, 0x14 + chains + 8 * i) for i in range(chain_count)]
        for _start, at in sorted(lists, key=lambda item: item[0] != 0):
            at += 0x14
            while cat[at] != 0xFF:
                between.setdefault(cat[at], list(cat[at + 2:at + 2 + min(cat[at + 1], 2)]))
                at += 4
        table = {}
        for i in range(count):
            pose, shape = cat[0x14 + poses + 2 * i:0x16 + poses + 2 * i]
            table.setdefault(pose, []).append([*between.get(shape, []), shape])
        tables.append(table)
    return tables


def _pack(values, scale, clamp=False):
    limit = 32767
    packed = [round(value * scale) for value in values]
    if clamp:
        # A normal that turns right over changes by up to 2, twice the range.
        packed = [min(limit, max(-limit, value)) for value in packed]
    if any(abs(value) > limit for value in packed):
        raise FaceError("a shape reaches further than DOA3's 16 bits hold")
    return packed


def _entry(vertices, shapes, scale, clamp=False):
    """One DOA3 shape entry: vertex groups, the rest pose, then differences.

    Vertices that move alike share one row.
    """
    rest = shapes[0]
    groups = {}
    for i, vertex in enumerate(vertices):
        row = [tuple(_pack(rest[i], scale))]
        for shape in shapes[1:]:
            row.append(tuple(_pack([a - b for a, b in zip(shape[i], rest[i])], scale, clamp)))
        groups.setdefault(tuple(row), []).append(vertex)
    words = [word for group in groups.values() for word in (len(group), *group)] + [0]
    chunks = [struct.pack("<%dH" % len(words), *words)]
    for column in zip(*groups):
        chunks.append(struct.pack("<%dh" % (3 * len(column)), *(v for row in column for v in row)))
    offset = 4 + 4 * len(chunks)
    head = [len(shapes) - 1]
    for chunk in chunks:
        head.append(offset)
        offset += len(chunk)
    return struct.pack("<%dI" % len(head), *head) + b"".join(chunks)


def _face_table(poses, count):
    """``poses`` maps a pose to a shape; ``count`` stands for the rest pose."""
    shapes = [{0: count, **poses}.get(pose, -1) for pose in range(FACE_POSES)]
    return struct.pack("<2I%di" % FACE_POSES, count, FACE_POSES, *shapes)


def _hand_table(poses, count):
    offset = 8 + 8 * HAND_POSES
    head, lists = [count, HAND_POSES], []
    for pose in range(HAND_POSES):
        frames = poses.get(pose, [])
        head += [len(frames), offset + 4 * len(lists)]
        lists += frames
    return struct.pack("<%dI" % (len(head) + len(lists)), *head, *lists)


def _with_offsets(parts):
    """A count, one offset per part (-1 for a missing one), then the parts."""
    offsets, body = [], b""
    start = 4 + 4 * len(parts)
    for part in parts:
        offsets.append(-1 if part is None else start + len(body))
        body += part or b""
        body += bytes(-len(body) % 4)
    return struct.pack("<I%di" % len(parts), len(parts), *offsets) + body


class _Base:
    """The face data of the DOA3 costume that is replaced."""

    def __init__(self, cat):
        self.start = _u32(cat, 12)
        self.cat = cat
        self.known = cat[self.start:self.start + 4] == b"LNK\0"
        if self.known:
            self.entries = self.start + _u32(cat, self.start + 0x10)
            self.tables = self.start + _u32(cat, self.start + 0x14)

    def movement(self, entry, table, pose):
        """Where a face pose moves the base's own head, as ``(from, by)`` pairs."""
        cat, start = self.cat, self.tables + _u32(self.cat, self.tables + 4 + 4 * table)
        offset = struct.unpack_from("<i", cat, self.entries + 4 + 4 * entry)[0]
        if offset < 0 or pose >= _u32(cat, start + 4):
            return []
        at = self.entries + offset
        shape = struct.unpack_from("<i", cat, start + 8 + 4 * pose)[0]
        if not 0 <= shape < _u32(cat, at):
            return []
        rest, change = _u32(cat, at + 8), _u32(cat, at + 12 + 4 * shape)
        count = (_u32(cat, at + 12) - rest) // 6
        points = [[tuple(v / POSITION_SCALE for v in struct.unpack_from("<3h", cat, at + o + 6 * i))
                   for i in range(count)] for o in (rest, change)]
        return list(zip(*points))


def _closest(movement, shapes):
    """The shape that moves the face most like ``movement``, or None."""
    rest = shapes.positions[0]
    pairs = []
    for place, by in movement:
        near = min(range(len(rest)), key=lambda i: math.dist(rest[i], place))
        if math.dist(rest[near], place) < SAME_PLACE:
            pairs.append((near, by))
    best, found = ALIKE, None
    for shape in range(1, len(shapes.positions)):
        moves = [[a - b for a, b in zip(shapes.positions[shape][i], rest[i])] for i, _ in pairs]
        size = math.hypot(*(v for move in moves for v in move))
        size *= math.hypot(*(v for _, by in pairs for v in by))
        dot = sum(a * b for move, (_, by) in zip(moves, pairs) for a, b in zip(move, by))
        if size and dot / size > best:
            best, found = dot / size, shape
    return found


def _face_poses(table, sources, shapes, base, entry, number):
    poses = {pose: table[source][-1][-1:] for pose, source in sources.items() if source in table}
    for pose in OWN_POSES if base.known else ():
        shape = _closest(base.movement(entry, number, pose), shapes)
        if shape is not None:
            poses[pose] = [shape]
    return poses


def _hand_poses(table):
    poses = {}
    for pose, sources in HAND_SOURCES.items():
        for source in sources:
            frames = [f for f in table.get(source, ()) if pose not in THREE_FRAME_POSES or f[1:]]
            if frames:
                poses[pose] = frames[-1][:1] if pose == HALF_CLOSED else frames[-1][-HAND_FRAMES:]
                break
    return poses


def _mapped(vertices, places, mesh):
    out = []
    for vertex in vertices:
        if vertex >= len(places) or places[vertex] is None or places[vertex] < 0:
            raise FaceError("object %d has no vertex %d for its shapes" % (mesh, vertex))
        if places[vertex] > 0x7FFF:
            raise FaceError("vertex %d is past the 15 bits DOA3 reads" % places[vertex])
        out.append(places[vertex])
    return out


def _turn(rows, v):
    return tuple(sum(row[j] * v[j] for j in range(3)) for row in rows)


def _wanted(base, number):
    """The poses of a table that the base costume has a shape for."""
    if not base.known:
        return set()
    at = base.tables + _u32(base.cat, base.tables + 4 + 4 * number)
    count = _u32(base.cat, at + 4)
    if number < 2:
        shapes = struct.unpack_from("<%di" % count, base.cat, at + 8)
        return {pose for pose in range(1, count) if shapes[pose] >= 0}
    return {pose for pose in range(1, count) if _u32(base.cat, at + 8 + 8 * pose)}


def build_face_section(cat, base_cat, layout) -> tuple[bytes, list[str]]:
    """Return the DOA3 section 2 and a line for each shape that stays at rest.

    See :func:`convert_face_section`.
    """
    cat = doa2u_costume.decrypt_cat(cat)
    base, missing = _Base(base_cat), []
    try:
        sets, pose_tables = _shape_sets(cat), _pose_tables(cat)
        drawn = {}
        for bone, number in doa2u_costume._doa2u_lists(cat).high:
            drawn.setdefault(bone, number)
        entries = [None] * ENTRY_COUNT
        tables = [_face_table({}, 0), _face_table({}, 0), _hand_table({}, 0), _hand_table({}, 0),
                  CHEST_SPRING]
        for number, (name, entry, normal_entry) in enumerate(SET_ENTRIES):
            if number >= len(sets):
                if number != CHEST:
                    missing.append("%s: the costume has no shapes" % name)
                continue
            shapes, bone = sets[number], SET_BONES[number]
            place, shown = layout.objects.get(shapes.mesh), layout.objects.get(drawn.get(bone))
            if not place or not shown or place.index != shown.index:
                missing.append("%s: DOA3 draws bone %d with another object" % (name, bone))
                continue
            table = {EYES: 0, MOUTH: 1, RIGHT_HAND: 2, LEFT_HAND: 3}.get(number)
            if number == CHEST:
                if len(shapes.positions) < 3:
                    missing.append("chest: the costume has no up and down shapes")
                    continue
                poses = {1: [1], 2: [2]}  # up, then down
            elif number == EYES:
                poses = _face_poses(pose_tables[1], EYE_POSES, shapes, base, entry, table)
            elif number == MOUTH:
                poses = _face_poses(pose_tables[2], MOUTH_POSES, shapes, base, entry, table)
            else:
                poses = _hand_poses(pose_tables[0])
            if table is not None:
                lost = sorted(_wanted(base, table) - poses.keys())
                if lost:
                    missing.append("%s: poses %s stay at rest" % (name, ", ".join(map(str, lost))))
            used = list(dict.fromkeys(shape for frames in poses.values() for shape in frames))
            if any(shape >= len(shapes.positions) for shape in used):
                raise FaceError("%s: a pose names a shape that is not there" % name)
            if table is not None and table < 2 and len(used) > FACE_SHAPES:
                raise FaceError("%s: %d shapes, DOA3 mixes %d" % (name, len(used), FACE_SHAPES))
            if not used or not shapes.vertices:
                continue
            move, turn = layout.move[bone], layout.turns[bone]
            entries[entry] = _entry(
                _mapped(shapes.vertices, place.vertex_map, shapes.mesh),
                [[move(point) for point in shapes.positions[s]] for s in (0, *used)],
                POSITION_SCALE)
            if normal_entry is not None and shapes.normal_vertices:
                entries[normal_entry] = _entry(
                    _mapped(shapes.normal_vertices, place.vertex_map, shapes.mesh),
                    [[_turn(turn, normal) for normal in shapes.normals[s]] for s in (0, *used)],
                    NORMAL_SCALE, clamp=True)
            order = {shape: i for i, shape in enumerate(used)}
            numbered = {pose: [order[shape] for shape in frames] for pose, frames in poses.items()}
            if table is not None and table < 2:
                tables[table] = _face_table({p: f[0] for p, f in numbered.items()}, len(used))
            elif table is not None:
                tables[table] = _hand_table(numbered, len(used))
    except (struct.error, IndexError) as error:
        raise FaceError("the shapes run past the end of the .cat") from error
    first = _with_offsets(entries)
    head = struct.pack("<4s4s6I", b"LNK\0", b"0100", 2, 0x10, 0x20, 0x20 + len(first), 0, 0)
    return head + first + _with_offsets(tables), missing


def convert_face_section(cat, xpr, base_cat, base_xpr, layout) -> bytes:
    """Rebuild a DOA2U costume's face, chest and hand shapes for DOA3.

    ``layout`` is the converter's :class:`doa2u_costume.CostumeLayout`.  A pose
    DOA3 has and the DOA2U costume lacks stays at the modelled rest and is
    logged.  A shape vertex outside the converted costume's own object raises
    :class:`FaceError`.  ``base_cat`` tells what the fighter's own expressions
    look like in DOA3; the two models are not needed.
    """
    section, missing = build_face_section(cat, base_cat, layout)
    for line in missing:
        log.info("face: %s", line)
    return section
