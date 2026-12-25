"""DOA2U costume soft-body data, rebuilt for a costume converted to DOA3.

Both games keep a costume's swinging parts (hair, cloth, ribbons, props) in
section 1 of the costume ``.cat``: a table of eight-byte ``(kind, offset)``
entries, a 0xff kind, and the data the entries point at.  Every pointer is
relative to the section's start; DOA3 adds the section's address to each one
while loading.

The two games read almost the same records.  What differs is what they name: a
converted costume has other object numbers, vertex order and bone axes, and
DOA3 has less room.  So every record is written again, with its own copy of
whatever DOA3 relocates.  ``docs/doa2u-physics.md`` describes the records.

Everything here is stdlib only and works on bytes the caller already holds.
"""

from __future__ import annotations

import logging
import math
import struct
from dataclasses import dataclass

import doa2u_costume

__all__ = [
    "EffectEntry",
    "PhysicsError",
    "build_physics_section",
    "convert_physics_section",
    "link_object_turns",
    "read_effect_table",
]

log = logging.getLogger(__name__)

#: ``.cat`` version word. DOA2U writes 0x20, DOA3 writes 1.
DOA2U_CAT_VERSION = 0x20

#: ``(kind, offset)`` pairs, one per record, and the kind that ends them.
EFFECT_ENTRY_SIZE = 8
EFFECT_TERMINATOR = -1

#: A strand's descriptor, the longest one.
DESCRIPTOR_SIZE = 0x64

#: The effects both games have, and how many records of each DOA3 holds.
#:
#: - 0: an emitter that follows a bone (DOA2U 0x4db40, DOA3 0x3bb60).
#: - 1: a strand (hair, tails, cords).
#: - 2: a cloth sheet (skirt, sleeve, cape).
#: - 3: an attachment node: one object at a fixed place on a bone.
#: - 5: separate points that swing about a rest place.
#: - -5: normals recomputed for an object another record moves.
#: - -6: vertices copied from one object to another.
#:
#: A -2 entry is another record for the entry before it, used in some scenes.
#: DOA2U's kinds 7, 8, 9, 0xc and 0xe have no reader in DOA3, or one nobody has
#: compared with DOA2U's.
KIND_CAPACITY = {0: 3, 1: 40, 2: 8, 3: 2, 5: 16, -5: 4, -6: 8}

#: Variants an entry may have, and entries with variants per fighter.
VARIANTS = 3
VARIANT_GROUPS = 4

#: Most columns and rows one DOA3 cloth sheet holds, links in one strand, and
#: matrices in the pool all of a fighter's records share (0xC800 bytes).
GRID_COLUMNS = 16
GRID_ROWS = 24
STRAND_LINKS = 16
MATRIX_POOL = 800
#: Points one normal chain may load into the game's scratch arrays.
CHAIN_POINTS = 400

NO_CHANGE = 0xFFFFFFFF
NO_VERTEX = 0xFFFFFFFF
NODE_END = 999.0

#: DOA2U's physics records also name limb bones 0x82-0x89, matrices it builds
#: each frame (DOA2.xbe 0x4b920) in the axes DOA3's own limb bones have.
LIMB_AXIS_BONES = {0x82: 6, 0x83: 7, 0x84: 8, 0x85: 4, 0x86: 12, 0x87: 13, 0x88: 14, 0x89: 10}
#: The matrix a strand's -3 marker stores, and its number in DOA3.
MARKER_BONE = 0x80
DOA3_MARKER_BONE = 0xFF

#: A cloth sheet's limb record names joint positions; the four extra points
#: past the skeleton (toes, hands) are numbered differently.
EXTRA_JOINTS = {18: 17, 22: 18, 0x20: 15, 0x21: 16}

#: Capsule colliders: the axes their two centre values lie on, by span axis.
CAPSULE_AXES = ((2, 1), (0, 2), (0, 1))

IDENTITY = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


class PhysicsError(ValueError):
    """The bytes handed in are not a costume ``.cat`` this module reads."""


@dataclass(frozen=True)
class EffectEntry:
    """One ``(kind, offset)`` pair of a costume's effect table."""

    kind: int
    offset: int
    index: int


class _Drop(Exception):
    """A record DOA3 cannot show; the message says why."""


def _u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def _u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def _floats(data, offset, count):
    return struct.unpack_from("<%df" % count, data, offset)


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def _unit(v):
    length = math.hypot(*v)
    return tuple(x / length for x in v) if length > 1e-9 else None


def _turn(rows, v):
    return tuple(sum(row[j] * v[j] for j in range(3)) for row in rows)


def _transpose(rows):
    return tuple(zip(*rows))


def _product(a, b):
    return tuple(tuple(sum(row[k] * b[k][j] for k in range(3)) for j in range(3)) for row in a)


def _same_axes(turn):
    return all(abs(turn[i][j] - (i == j)) < 1e-4 for i in range(3) for j in range(3))


def _axis_after(turn, axis):
    """The axis and sign that ``axis`` has after an axis-aligned turn."""
    column = [row[axis] for row in turn]
    out = max(range(3), key=lambda i: abs(column[i]))
    return out, math.copysign(1.0, column[out])


def _link_frame(direction, draw_pass=1):
    """The axes both games give a strand link that points along ``direction``.

    Y runs back along the link. The bone's X axis (pass 1) or Y axis (pass 3)
    settles the twist, so the frame changes when the bone's axes do.
    """
    y = tuple(-x for x in direction)
    if draw_pass == 1:
        z = _unit((0.0, direction[2], -direction[1])) or (0.0, 0.0, -1.0)
    else:
        z = _unit((-direction[2], 0.0, direction[0])) or (-1.0, 0.0, 0.0)
    return _transpose((_cross(y, z), y, z))


def _twist(frame, turn, draw_pass=1):
    """Take link-space points to the frame DOA3 gives the same link."""
    direction = [-row[1] for row in frame]
    after = _link_frame(_turn(turn, direction), draw_pass)
    return _product(_transpose(after), _product(turn, frame))


def _triangle_axes(a, b, c):
    first = _unit(_sub(b, a))
    third = first and _unit(_cross(first, _sub(c, a)))
    return third and _transpose((first, _cross(third, first), third))


def _fit_rotation(pairs):
    """The rotation taking each pair's first point to its second, or None."""
    if len(pairs) < 3:
        return None
    a = pairs[0]
    b = max(pairs, key=lambda p: math.dist(p[0], a[0]))
    side = _sub(b[0], a[0])
    c = max(pairs, key=lambda p: math.hypot(*_cross(side, _sub(p[0], a[0]))))
    if math.hypot(*_cross(side, _sub(c[0], a[0]))) < 1e-7:
        return None
    before = _triangle_axes(a[0], b[0], c[0])
    after = _triangle_axes(a[1], b[1], c[1])
    return after and _product(after, _transpose(before))


def _turn_angle(raw, axis, out, turn):
    """Turn a sheet column's angle about ``axis`` into one about ``out``."""
    if raw == 0xFFFFFFFF or _same_axes(turn):
        return raw
    # Angles start at Z, or at Y about the Z axis.
    angle = (raw + (0x4000 if axis else 0)) * math.tau / 0x10000
    sine, cosine = math.sin(angle), math.cos(angle)
    x, y, z = _turn(turn, ((0.0, sine, cosine), (cosine, 0.0, sine), (cosine, sine, 0.0))[axis])
    angle = math.atan2(*((y, z), (z, x), (y, x))[out])
    return (round(angle * 0x10000 / math.tau) - (0x4000 if out else 0)) & 0xFFFF


def _convert_collider(shape, values, turn, move):
    if shape in (0, 1, 5):
        low, high = move(values[0::2]), move(values[1::2])
        return shape, [f(a, b) for a, b in zip(low, high) for f in (min, max)]
    if shape in (3, 4):
        radii = values[3:]
        if shape == 4:
            radii = _turn([[abs(x) for x in row] for row in turn], radii)
        return shape, (*move(values[:3]), *radii)
    if shape == 7:
        axis, (cu, cv, radius, far, start, end) = 2, values
    else:
        (axis, cu, cv, radius, start, end), far = values, 0.0
        axis = int(axis)
    u, v = CAPSULE_AXES[axis]
    ends = []
    for along in (start, end):
        point = [0.0, 0.0, 0.0]
        point[u], point[v], point[axis] = cu, cv, along
        ends.append(move(point))
    out, _sign = _axis_after(turn, axis)
    if ends[0][out] > ends[1][out]:
        ends.reverse()
        if shape == 7:
            radius, far = far, radius
    u, v = CAPSULE_AXES[out]
    centre = [(ends[0][i] + ends[1][i]) / 2 for i in (u, v)]
    span = ends[0][out], ends[1][out]
    if shape == 7 and out == 2:
        return 7, (*centre, radius, far, *span)
    if shape == 7:
        shape, radius = 2, max(radius, far)  # a cone only runs along Z
    return shape, (float(out), *centre, radius, *span)


def section_offsets(cat: bytes) -> tuple[int, int, int, int]:
    """Return the four section offsets of a plaintext costume ``.cat``."""
    if len(cat) < 20:
        raise PhysicsError("costume .cat shorter than its header")
    offsets = struct.unpack_from("<IIII", cat, 4)
    for offset in offsets:
        if offset < 20 or offset > len(cat):
            raise PhysicsError("section offset %#x outside the file" % offset)
    if list(offsets) != sorted(offsets):
        raise PhysicsError("section offsets are not in order")
    return offsets


def read_effect_table(section: bytes) -> tuple[EffectEntry, ...]:
    """Read the ``(kind, offset)`` table at the start of section 1."""
    entries = []
    position = 0
    while True:
        if position + EFFECT_ENTRY_SIZE > len(section):
            raise PhysicsError("effect table runs past the section")
        kind = struct.unpack_from("<b", section, position)[0]
        if kind == EFFECT_TERMINATOR:
            return tuple(entries)
        offset = struct.unpack_from("<I", section, position + 4)[0]
        entries.append(EffectEntry(kind=kind, offset=offset, index=len(entries)))
        position += EFFECT_ENTRY_SIZE


class _Group:
    """One table entry and the -2 variants that follow it."""

    def __init__(self, kind, offset):
        self.kind = kind
        self.records = [offset]
        self.static = False  # an attachment node written as a one-link strand


class _Section:
    """Reads a DOA2U section 1 and writes the DOA3 one."""

    def __init__(self, source, layout, xpr, lists):
        self.source = source
        self.layout = layout
        #: The bone that draws each object; 0-14 are the same in both games.
        self.drawn_by = {obj: bone for bone, obj in lists.high + lists.low if bone < 15}
        self.source_objects = doa2u_costume.parse_doa2u(xpr) if xpr else None
        self.sizes = {n: len(place.vertex_map) for n, place in layout.objects.items()}
        self.dropped = []
        self.ghosts = True
        self.blob = bytearray()
        self.base = 0
        self.shared = {}

    # reading

    def groups(self):
        groups = []
        for entry in read_effect_table(self.source):
            if entry.kind != -2:
                groups.append(_Group(entry.kind, entry.offset))
            elif groups:
                groups[-1].records.append(entry.offset)
        return groups

    def nodes(self, offset, count):
        """``count`` lists of nodes, each ended by 999.0."""
        lists = []
        for _ in range(count):
            nodes = []
            while _floats(self.source, offset, 1)[0] != NODE_END:
                nodes.append(_floats(self.source, offset, 4))
                offset += 16
            offset += 16
            lists.append(nodes)
        return lists

    def references(self, offset, count):
        """``count`` lists of vertex offsets; bit 0 means another follows."""
        lists = []
        for _ in range(count):
            found = []
            word = _u32(self.source, offset)
            offset += 4
            while word != NO_VERTEX:
                found.append(word & ~1)
                if not word & 1:
                    break
                word = _u32(self.source, offset)
                offset += 4
            lists.append(found)
        return lists

    def point_count(self, offset):
        at, count = _u32(self.source, offset + 0x1C), 0
        while _floats(self.source, at + 16 * count, 1)[0] < 900.0:
            count += 1
        return count

    def rest(self, number, reference):
        """A source vertex's modelled position, or None without the model."""
        if self.source_objects is None:
            return None
        return self.source_objects[number].position(reference // 32)

    # mapping

    def object(self, number, limit=0x1000):
        place = self.layout.objects.get(number)
        if place is None:
            raise _Drop("object %d is not in the converted model" % number)
        if place.index >= limit:
            raise PhysicsError("object %d does not fit the record's field" % place.index)
        return place.index

    def vertex(self, number, reference, component=0):
        """Map one vertex offset, refusing any outside the object's own part."""
        vertex, at = divmod(reference, 32)
        vertices = self.layout.objects[number].vertex_map
        if at != component or vertex >= len(vertices):
            raise PhysicsError("object %d has no vertex at %#x" % (number, reference))
        mapped = vertices[vertex]
        if mapped is None or mapped < 0:
            raise PhysicsError("vertex %d of object %d was not converted" % (vertex, number))
        return mapped * 32 + component

    def bone(self, number):
        """DOA3's bone number, the turn into its axes and the position map."""
        if number == MARKER_BONE:
            return DOA3_MARKER_BONE, IDENTITY, tuple
        limb = LIMB_AXIS_BONES.get(number)
        number = number if limb is None else limb
        if number not in self.layout.bones:
            raise _Drop("bone %d is not in the converted skeleton" % number)
        out = self.layout.bones[number]
        turn, move = self.layout.turns[number], self.layout.move[number]
        if limb is None:
            return out, turn, move
        back = _transpose(turn)
        return out, IDENTITY, lambda point: move(_turn(back, point))

    # writing

    def add(self, data, share=True):
        """Append ``data`` and return its section offset.

        DOA3 relocates the pointers inside a record, a chain and a second-pass
        header each time an entry names them, so those are never shared.
        """
        data = bytes(data)
        if share and data in self.shared:
            return self.shared[data]
        self.blob += bytes(-len(self.blob) % 4)
        offset = self.base + len(self.blob)
        self.blob += data
        if share:
            self.shared[data] = offset
        return offset

    def add_words(self, words):
        return self.add(struct.pack("<%dI" % len(words), *words))

    def add_nodes(self, lists):
        end = struct.pack("<4f", NODE_END, NODE_END, NODE_END, 0.0)
        return self.add(b"".join(
            b"".join(struct.pack("<4f", *node) for node in nodes) + end for nodes in lists))

    def flagged(self, number, found):
        mapped = [self.vertex(number, reference) for reference in found]
        return [m | 1 for m in mapped[:-1]] + mapped[-1:] if mapped else [NO_VERTEX]

    def add_references(self, number, lists):
        return self.add_words([word for found in lists for word in self.flagged(number, found)])

    def add_chain(self, offset, number, turn):
        """Copy the lists that recompute a moving surface's normals."""
        source = self.source
        count = _u16(source, offset) if offset else 0
        if not count:
            return 0
        if count > CHAIN_POINTS:
            # shortcut: these normals stay as modelled, split the chain into
            # parts of 400 points if the shading of such a cape looks wrong
            self.dropped.append("the moving normals of object %d: %d points, DOA3 holds %d"
                                % (number, count, CHAIN_POINTS))
            return 0
        strips, used = [], set()
        at = _u32(source, offset + 0xC)
        while _u32(source, at):
            head = 1 if _u32(source, at + 4) == NO_VERTEX else 3
            words = struct.unpack_from("<%dI" % (1 + head + _u32(source, at)), source, at)
            if any(point >= count for point in words[2:]):
                raise PhysicsError("a normal chain names a point it does not have")
            used.update(words[2:])
            strips += words
            at += 4 * len(words)
        at = _u32(source, offset + 4)
        # An offset of 0 means "none", but a used point there is vertex 0.
        positions = [self.vertex(number, reference) if reference or point in used else 0
                     for point, reference in enumerate(
                         struct.unpack_from("<%dI" % count, source, at))]
        bias = 0
        at = _u32(source, offset + 8)
        if at:
            rows = b""
            while _u16(source, at) != 0xFFFF:
                if _u16(source, at) >= count:
                    raise PhysicsError("a normal chain names a point it does not have")
                normal = _turn(turn, _floats(source, at + 4, 3))
                rows += source[at:at + 4] + struct.pack("<3f", *normal) + source[at + 16:at + 20]
                at += 20
            bias = self.add(rows + struct.pack("<H18x", 0xFFFF))
        targets = []
        for field in (0x10, 0x14):
            at = _u32(source, offset + field)
            words = []
            for _ in range(count if at else 0):
                length = _u32(source, at)
                words.append(length)
                words += [self.vertex(number, reference, 12) for reference in
                          struct.unpack_from("<%dI" % length, source, at + 4)]
                at += 4 + 4 * length
            targets.append(self.add_words(words) if words else 0)
        return self.add(struct.pack("<H2x5I", count, self.add_words(positions), bias,
                                    self.add_words([*strips, 0]), *targets), share=False)

    def add_colliders(self, offset):
        if not offset:
            return 0
        rows = b""
        while self.source[offset + 1] != 0xFF:
            bone, shape = self.source[offset], self.source[offset + 1]
            values = _floats(self.source, offset + 4, 6)
            offset += 28
            if shape > 7:
                continue  # neither game tests against it
            try:
                bone, turn, move = self.bone(bone)
            except _Drop as why:
                self.dropped.append("a collider: %s" % why)
                continue
            shape, values = _convert_collider(shape, values, turn, move)
            rows += struct.pack("<2B2x6f", bone, shape, *values)
        return self.add(rows + struct.pack("<2B26x", 0, 0xFF))

    # records

    def strand(self, offset):
        record = bytearray(self.source[offset:offset + DESCRIPTOR_SIZE])
        if record[0] > STRAND_LINKS:
            raise _Drop("%d links, DOA3 holds %d" % (record[0], STRAND_LINKS))
        record[1], turn, move = self.bone(record[1])
        root = _floats(record, 0x14, 3)
        anchor = _u32(record, 0x44)
        if anchor:
            # DOA3 takes +0x44 from the object's record, not from its vertices,
            # so the strand hangs from where the vertex was modelled instead.
            root = self.rest(record[2], anchor)
            if root is None:
                raise _Drop("it hangs from a vertex and the DOA2U model was not given")
            struct.pack_into("<I", record, 0x44, 0)
        record[2] = 0
        struct.pack_into("<3f", record, 0x14, *move(root))
        if record[3] in (1, 3):
            struct.pack_into("<3f", record, 0x24, *_turn(turn, _floats(record, 0x24, 3)))
        elif not _same_axes(turn):
            raise _Drop("draw pass %d on a bone with other axes" % record[3])
        first = struct.unpack_from("<5I", record, 0x4C)
        struct.pack_into("<6I", record, 0x48, self.add_colliders(_u32(record, 0x48)),
                         *self.strand_pass(offset, first, turn))
        second = _u32(record, 0x60)
        if second:
            words = self.strand_pass(offset, struct.unpack_from("<5I", self.source, second), turn)
            struct.pack_into("<I", record, 0x60, self.add(struct.pack("<5I", *words), share=False))
        return self.add(record, share=False)

    def strand_pass(self, offset, header, turn):
        ids, nodes, references, _unused, chain = header
        tag, name = struct.unpack_from("<2H", self.source, ids)
        if tag < 0xFFFE:
            return self.add(self.strand_objects(offset, ids)), 0, 0, 0, 0
        number = name & 0xFFF
        ids = self.add(struct.pack("<2H", tag, name & 0xF000 | self.object(number)))
        nodes = self.nodes(nodes, self.source[offset])
        flat = self.references(references, sum(map(len, nodes)))
        if not _same_axes(turn):
            rest = iter(flat)
            frame = None
            for link, points in enumerate(nodes):
                pairs = [(point[:3], self.rest(number, found[0]))
                         for point, found in zip(points, [next(rest) for _ in points])
                         if found and self.source_objects]
                frame = _fit_rotation(pairs) or frame or _link_frame(self.settled(offset))
                twist = _twist(frame, turn)
                nodes[link] = [(*_turn(twist, point), point[3]) for point in points]
        return (ids, self.add_nodes(nodes), self.add_references(number, flat), 0,
                self.add_chain(chain, number, turn))

    def strand_object_numbers(self, offset, at):
        """The words naming what a strand draws, one or more for each link."""
        words = []
        if _u16(self.source, at) == 0xFFFD:
            words.append(0xFFFD)
            at += 2
        for _ in range(self.source[offset]):
            while True:
                words.append(_u16(self.source, at))
                at += 2
                if not words[-1] & 0x8000 or self.source[offset + 3] != 1:
                    break
        return words

    def strand_objects(self, offset, at):
        words = [word if word == 0xFFFD else word & 0xF000 | self.object(word & 0xFFF)
                 for word in self.strand_object_numbers(offset, at)]
        return struct.pack("<%dH" % len(words), *words)

    def settled(self, offset):
        """The way a strand hangs at rest, as the games' own reset works it out."""
        gravity, _pull, damping = _floats(self.source, offset + 8, 3)
        fall = gravity * 0.5 / (1.0 - damping if 0.0 <= damping < 1.0 else 1.0)
        x, y, z = _floats(self.source, offset + 0x24, 3)
        return _unit((x, y - fall, z)) or (0.0, -1.0, 0.0)

    def static(self, offset):
        """An attachment node as a one-link strand that is only drawn."""
        source = self.source
        record = bytearray(DESCRIPTOR_SIZE)
        record[0] = 1
        record[1], turn, move = self.bone(source[offset + 3])
        angles = struct.unpack_from("<3H", source, offset + 0x14)
        if any(angles) and not _same_axes(turn):
            raise _Drop("a turned part on a bone with other axes")
        struct.pack_into("<3f", record, 0x14, *move(_floats(source, offset + 4, 3)))
        struct.pack_into("<3f", record, 0x24, *(a * 360.0 / 0x10000 for a in angles))
        name = struct.pack("<H", self.object(_u16(source, offset)))
        struct.pack_into("<I", record, 0x4C, self.add(name))
        return self.add(record, share=False)

    def node(self, offset):
        record = bytearray(self.source[offset:offset + 0x1C])
        struct.pack_into("<H", record, 0, self.object(_u16(record, 0)))
        if record[2] == 4:
            record[2] = 2  # DOA2U's glow, several faded copies; DOA3 draws one
        record[3], turn, move = self.bone(record[3])
        if any(record[0x14:0x1A]) and not _same_axes(turn):
            raise _Drop("a turned part on a bone with other axes")
        struct.pack_into("<3f", record, 4, *move(_floats(record, 4, 3)))
        return self.add(record, share=False)

    def emitter(self, offset):
        record = bytearray(self.source[offset:offset + 0x34])
        record[1], _turned, move = self.bone(record[1])
        struct.pack_into("<3f", record, 0x1C, *move(_floats(record, 0x1C, 3)))
        struct.pack_into("<H", record, 0x32, self.object(_u16(record, 0x32)))
        return self.add(record, share=False)

    def points(self, offset):
        record = bytearray(self.source[offset:offset + 0x34])
        number = _u16(record, 2)
        struct.pack_into("<H", record, 2, self.object(number))
        # Both games write a point's own coordinates back as the vertex, so they
        # are in the axes of the bone that draws the object, whatever the record says.
        record[0], turn, move = self.bone(self.drawn_by.get(number, record[0]))
        count = length = self.point_count(offset)
        at = _u32(record, 0x1C)
        rows = [_floats(self.source, at + 16 * i, 4) for i in range(count)]
        rows = [(*move(row[:3]), row[3]) for row in rows]
        at, extra = _u32(record, 0x20), 0
        if at:
            lists = self.nodes(at, count)
            length = sum(map(len, lists))
            extra = self.add_nodes([[(*_turn(turn, n), n[3]) for n in nodes] for nodes in lists])
        reach = _u32(record, 0x2C)
        struct.pack_into(
            "<6I", record, 0x1C, self.add_nodes([rows]), extra,
            self.add_references(number, self.references(_u32(record, 0x24), length)),
            self.add_chain(_u32(record, 0x28), number, turn),
            self.add(self.source[reach:reach + 4 * count]) if reach else 0, 0)
        return self.add(record, share=False)

    def normals(self, offset):
        number = _u16(self.source, offset)
        index = self.object(number)
        chain = self.add_chain(_u32(self.source, offset + 4), number, IDENTITY)
        if not chain:
            raise _Drop("it has no normals left to compute")
        return self.add(struct.pack("<H2xI", index, chain), share=False)

    def copies(self, offset):
        _tag, origin, target = struct.unpack_from("<3H", self.source, offset)
        numbers = self.object(origin), self.object(target)
        at, words = _u32(self.source, offset + 8), []
        while _u32(self.source, at) != NO_VERTEX:
            words.append(self.vertex(origin, _u32(self.source, at)))
            found = self.references(at + 4, 1)[0]
            if not found:
                raise PhysicsError("a vertex copy has no target")
            words += self.flagged(target, found)
            at += 4 + 4 * len(found)
        # DOA2U's stage tag means "always". DOA3 (0x3ef90) copies for an even tag
        # always, and for an odd one, which its own records have, on one stage only.
        return self.add(struct.pack("<3H2xI", 2, *numbers, self.add_words([*words, NO_VERTEX])),
                        share=False)

    # cloth sheets

    def pieces(self, offset):
        """The columns of each DOA3 sheet, and which of them it writes.

        A sheet wider than 16 columns becomes open strips that share a seam
        column. Each is widened with columns of its neighbours, simulated but
        not written, so that both sides of a seam move alike.
        """
        ring, columns = self.source[offset] == 0, self.source[offset + 5]
        if columns <= GRID_COLUMNS:
            return [(list(range(columns)), set(range(columns)))]
        edges = columns if ring else columns - 1
        count = -(-edges // (GRID_COLUMNS - 1))
        cuts = [edges * i // count for i in range(count + 1)]
        pieces = []
        for first, last in zip(cuts, cuts[1:]):
            writes = set(range(first, last))
            if last == columns - 1 and not ring:
                writes.add(last)
            while self.ghosts and last - first + 1 < GRID_COLUMNS:
                if (ring or first > 0) and ((last - first) % 2 or last == columns - 1):
                    first -= 1
                else:
                    last += 1
            pieces.append(([c % columns for c in range(first, last + 1)], writes))
        return pieces

    def sheet_nodes(self, offset):
        flags = _u32(self.source, offset + 8)
        return _u32(self.source, offset + 0x58) if flags & 0x180 else 0

    def sheet(self, offset, piece):
        source = self.source
        pieces = self.pieces(offset)
        chosen, writes = pieces[piece]
        record = bytearray(source[offset:offset + 0x5C])
        columns, rows, flags = record[5], record[6], _u32(record, 8)
        if rows > GRID_ROWS:
            raise _Drop("%d rows, DOA3 holds %d" % (rows, GRID_ROWS))
        number = record[4]
        record[4] = self.object(number, 0x100)
        record[2], turn, move = self.bone(record[2])
        axis = record[1]
        record[1], sign = _axis_after(turn, axis)
        if sign < 0.0:
            struct.pack_into("<f", record, 0x20, -_floats(record, 0x20, 1)[0])
        # 2: slit, 4: collide edges, 0x10: rigid distances, 0x40: bottom row.
        kept = flags & 0x56
        if len(pieces) > 1:
            record[0], record[5], record[7] = 1, len(chosen), 0xFF
            kept &= ~2
        for field, items in ((0x34, range(rows)), (0x38, chosen), (0x3C, chosen)):
            at = _u32(record, field)
            if at:
                words = [_u32(source, at + 4 * i) for i in items]
                if field == 0x3C:
                    words = [_turn_angle(word, axis, record[1], turn) for word in words]
                struct.pack_into("<I", record, field, self.add_words(words))

        roots = self.sheet_roots(offset, number)
        written = nodes = 0
        at = _u32(record, 0x44)
        if at:
            cells = columns * rows
            order = [column * rows + row for column in chosen for row in range(rows)]
            nodes = self.sheet_nodes(offset)
            if nodes or len(pieces) > 1:
                # DOA3's list of vertices stops at the first cell with none, so
                # a cell this piece does not write gets no node instead.
                kept |= 0x80
                lists = self.nodes(nodes, cells) if nodes else [[(0.0,) * 4]] * cells
                flat = iter(self.references(at, sum(map(len, lists))))
                found = [[next(flat) for _ in points] for points in lists]
                if nodes and flags & 0x100 and self.source_objects:
                    lists = self.unhinged(number, rows, roots, lists, found)
                order = [cell if cell // rows in writes else None for cell in order]
                nodes = self.add_nodes([
                    [] if cell is None else [(*_turn(turn, n), n[3]) for n in lists[cell]]
                    for cell in order])
                found = [refs for cell in order if cell is not None for refs in found[cell]]
            else:
                found = self.references(at, cells + (columns if flags & 0x40 else 0))
            written = self.add_references(number, found)
        struct.pack_into("<I", record, 8, kept)
        struct.pack_into(
            "<7I", record, 0x40,
            self.add(b"".join(struct.pack("<4f", *move(roots[c][:3]), roots[c][3])
                              for c in chosen)),
            written, self.add_colliders(_u32(record, 0x48)),
            self.add_chain(_u32(record, 0x4C), number, turn) if piece == len(pieces) - 1 else 0,
            0, self.limb(_u32(record, 0x54), turn, move, roots), nodes)
        return self.add(record, share=False)

    def sheet_roots(self, offset, number):
        source = self.source
        at = _u32(source, offset + 0x40)
        roots = [_floats(source, at + 16 * column, 4) for column in range(source[offset + 5])]
        if _u32(source, offset + 8) & 8:
            # DOA3 takes these offsets from the object's record, as with a
            # strand's +0x44, so the edge stays where it was modelled.
            for column, root in enumerate(roots):
                reference = _u32(source, _u32(source, offset + 0x50) + 4 * column)
                if reference != NO_VERTEX and self.source_objects:
                    roots[column] = (*self.rest(number, reference), root[3])
        return roots

    def unhinged(self, number, rows, roots, lists, found):
        """Nodes given in their link's axes, as offsets in the bone's.

        DOA2U can turn a sheet's nodes with the cloth. DOA3 only moves them, so
        they keep the angle the sheet was modelled at.
        """
        turned = []
        for column, root in enumerate(roots):
            cells = range(column * rows, (column + 1) * rows)
            pairs = [[(node[:3], self.rest(number, refs[0]))
                      for node, refs in zip(lists[cell], found[cell]) if refs] for cell in cells]
            frames = [IDENTITY] * rows
            # The angles need the grid points, and the points need the angles.
            for _ in range(40 if rows > 1 else 0):
                # The edge the sheet hangs from, then the end of each segment.
                points = [root[:3]]
                for row in range(rows):
                    if pairs[row]:
                        away = [_sub(v, _turn(frames[row], q)) for q, v in pairs[row]]
                        points.append(tuple(sum(axis) / len(away) for axis in zip(*away)))
                    else:
                        step = _sub(points[-1], points[-2]) if row else (0.0, 0.0, 0.0)
                        points.append(tuple(a + b for a, b in zip(points[-1], step)))
                points = points[1:]
                ways = [_sub(points[max(row, 1)], points[0]) for row in range(rows)]
                ways = [ways[0], *ways[2:], _sub(points[-1], points[-2])]
                frames = [_link_frame(_unit(way) or (0.0, -1.0, 0.0)) for way in ways]
            turned += [[(*_turn(frame, node), node[3]) for node in lists[cell]]
                       for frame, cell in zip(frames, cells)]
        return turned

    def limb(self, offset, turn, move, roots):
        """The record that bends a sleeve or trouser leg with its joint."""
        if not offset:
            return 0
        record = bytearray(self.source[offset:offset + 0x34])
        axis = _u32(record, 0)
        out, sign = _axis_after(turn, axis)
        joints = [EXTRA_JOINTS.get(joint, joint) for joint in record[0x18:0x1A]]
        if out != 2 or any(joint > 18 and joint != 0xFF for joint in joints):
            self.dropped.append("a sheet's bend with its joint: DOA3 only bends along Z")
            return 0
        u, v = CAPSULE_AXES[axis]
        centre = [0.0, 0.0, 0.0]
        centre[u], centre[v] = _floats(record, 4, 2)
        centre[axis] = sum(root[axis] for root in roots) / len(roots)
        struct.pack_into("<I2f", record, 0, out, *move(centre)[:2])
        record[0x18:0x1A] = bytes(joints)
        if sign < 0.0:
            struct.pack_into("<f", record, 0x28, -_floats(record, 0x28, 1)[0])
        return self.add(record)

    # choosing what fits

    def drop(self, group, why):
        self.dropped.append("kind %d record at %#x: %s" % (group.kind, group.records[0], why))

    def weight(self, group):
        """What a record is worth: whether it draws a part itself, then vertices."""
        offset, kind = group.records[0], group.kind
        source, sizes = self.source, self.sizes
        if kind == 1:
            ids = _u32(source, offset + 0x4C)
            tag, name = struct.unpack_from("<2H", source, ids)
            if tag == 0xFFFE:
                nodes = self.nodes(_u32(source, offset + 0x50), source[offset])
                lists = self.references(_u32(source, offset + 0x54), sum(map(len, nodes)))
                return False, sum(map(len, lists))
            names = [name] if tag == 0xFFFF else self.strand_object_numbers(offset, ids)
            return True, sum(sizes.get(word & 0xFFF, 0) for word in names)
        if kind == 2:
            return bool(source[offset + 3]), source[offset + 5] * source[offset + 6]
        if kind in (0, 3):
            return True, sizes.get(_u16(source, offset + (0 if kind else 0x32)), 0)
        return False, self.point_count(offset) if kind == 5 else 0

    def entries(self, group):
        return len(self.pieces(group.records[0])) if group.kind == 2 else 1

    def matrices(self, group, offset):
        """Slots of the shared matrix pool that a record takes."""
        if group.kind == 1:
            return self.source[offset]
        if group.kind == 2:
            rows = self.source[offset + 6] + 1
            return sum(len(columns) for columns, _ in self.pieces(offset)) * rows
        if group.kind == 5:
            return self.point_count(offset)
        return int(group.static)

    def fit(self):
        """The groups DOA3 has room for; the least visible are dropped first."""
        kept = []
        for group in self.groups():
            first, *variants = group.records
            if group.kind not in KIND_CAPACITY or first == NO_CHANGE:
                self.drop(group, "DOA3 has no such effect")
            elif group.kind == 3 and not self.source[first + 2] and not variants:
                self.drop(group, "it is never shown")
            else:
                kept.append(group)
        nodes = sorted((g for g in kept if g.kind == 3), key=lambda g: -len(g.records))
        for group in nodes[KIND_CAPACITY[3]:]:
            # The strand code draws a fixed part too, and has far more room.
            group.static = True
            if group.records[1:]:
                self.drop(group, "its variants only, a third node with variants")
                del group.records[1:]
        for kind, capacity in KIND_CAPACITY.items():
            mine = [g for g in kept if (1 if g.static else g.kind) == kind]
            mine.sort(key=self.weight)
            while sum(map(self.entries, mine)) > capacity:
                least = mine.pop(0)
                kept.remove(least)
                self.drop(least, "DOA3 holds %d of its kind" % capacity)

        def pool():
            return sum(self.matrices(group, group.records[0]) for group in kept)
        self.ghosts = pool() <= MATRIX_POOL
        while pool() > MATRIX_POOL:
            least = min((g for g in kept if g.kind in (1, 2, 5)), key=self.weight)
            kept.remove(least)
            self.drop(least, "the matrix pool holds %d" % MATRIX_POOL)
        varied = 0
        for group in kept:
            if not group.records[1:]:
                continue
            varied += self.entries(group)
            if varied > VARIANT_GROUPS:
                varied -= self.entries(group)
                self.drop(group, "its variants only, DOA3 holds %d sets" % VARIANT_GROUPS)
                del group.records[1:]
            elif len(group.records) > 1 + VARIANTS:
                self.drop(group, "its variants past the third")
                del group.records[1 + VARIANTS:]
        return kept

    def write(self, group, offset, piece):
        if offset == NO_CHANGE:
            return NO_CHANGE
        first = group.records[0]
        wider = group.kind == 2 and len(self.pieces(offset)) != self.entries(group)
        if wider or self.matrices(group, offset) > self.matrices(group, first):
            raise _Drop("a variant larger than the record it replaces")
        if group.kind == 2:
            return self.sheet(offset, piece)
        if group.static:
            return self.static(offset)
        return {0: self.emitter, 1: self.strand, 3: self.node, 5: self.points,
                -5: self.normals, -6: self.copies}[group.kind](offset)

    def build(self):
        groups = self.fit()
        self.base = EFFECT_ENTRY_SIZE * (
            1 + sum(len(group.records) * self.entries(group) for group in groups))
        table = b""
        for group in groups:
            for piece in range(self.entries(group)):
                for number, offset in enumerate(group.records):
                    try:
                        place = self.write(group, offset, piece)
                    except _Drop as why:
                        self.dropped.append("kind %d record at %#x: %s" % (group.kind, offset, why))
                        if not number:
                            break
                        place = NO_CHANGE  # keeps the later variants' numbers
                    kind = -2 if number else 1 if group.static else group.kind
                    table += struct.pack("<b3xI", kind, place)
        table += struct.pack("<b3xI", EFFECT_TERMINATOR, 0)
        self.dropped = list(dict.fromkeys(self.dropped))
        return table.ljust(self.base, b"\0") + bytes(self.blob)


def _open_section(cat, layout, xpr=None):
    plain = doa2u_costume.decrypt_cat(cat)
    if _u32(plain, 0) != DOA2U_CAT_VERSION:
        raise PhysicsError("not a DOA2U costume .cat")
    _, start, end, _ = section_offsets(plain)
    return _Section(plain[start:end], layout, xpr, doa2u_costume._doa2u_lists(plain))


def build_physics_section(cat, layout, xpr=None) -> tuple[bytes, list[str]]:
    """Return the DOA3 section 1 and a line for each thing left out.

    See :func:`convert_physics_section`.
    """
    try:
        section = _open_section(cat, layout, xpr)
        return section.build(), section.dropped
    except (struct.error, IndexError) as error:
        raise PhysicsError("a list or a physics record runs past its section") from error


def convert_physics_section(cat, base_cat, layout, xpr=None) -> bytes:
    """Rebuild a DOA2U costume's physics for its converted DOA3 model.

    ``layout`` is the converter's :class:`doa2u_costume.CostumeLayout`.  Every
    record gets the output's object numbers, vertex offsets and bone axes, and
    what DOA3 has no room or reader for is dropped with a logged warning.  A
    vertex outside the converted costume's own objects raises
    :class:`PhysicsError`.

    ``base_cat`` is not read: no record of the base costume survives.  ``xpr``
    is the plain DOA2U model.  Without it, strands that hang from a vertex are
    dropped, and tilted cloth is taken to hang straight down.
    """
    section, dropped = build_physics_section(cat, layout, xpr)
    for line in dropped:
        log.warning("physics: dropped %s", line)
    return section


def link_object_turns(cat, layout) -> dict[int, tuple]:
    """How to turn the objects that a strand draws one for each link.

    Such an object is modelled in its link's axes, not a bone's.  Those follow
    the bone's axes, which are not DOA3's on the limbs.  Returns DOA2U object
    number -> 3x3 rows for its positions and normals; an object that needs no
    turn is left out.
    """
    section = _open_section(cat, layout)
    source, turns = section.source, {}
    for group in section.groups():
        for offset in group.records:
            if group.kind != 1 or offset == NO_CHANGE or source[offset + 1] not in layout.turns:
                continue
            turn, draw_pass = layout.turns[source[offset + 1]], source[offset + 3]
            ids = _u32(source, offset + 0x4C)
            if _u16(source, ids) >= 0xFFFE or _same_axes(turn):
                continue
            twist = _twist(_link_frame(section.settled(offset), draw_pass), turn, draw_pass)
            for word in section.strand_object_numbers(offset, ids):
                if word != 0xFFFD:
                    turns[word & 0xFFF] = twist
    return turns
