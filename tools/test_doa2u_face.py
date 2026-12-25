"""Tests for tools/doa2u_face.py, on synthetic bytes only."""

import struct
import unittest

import doa2u_costume as costume
import doa2u_face as face

HEAD, RIGHT, LEFT, CHEST = 1, 11, 5, 0
#: Object numbers: chest, head, right hand, left hand.
DRAWN = ((1, CHEST, 0), (1, HEAD, 1), (1, RIGHT, 2), (1, LEFT, 3))
#: The right hand's axes: (x, y, z) -> (z, y, -x), then a quarter metre up.
HAND_TURN = ((0.0, 0.0, 1.0), (0.0, 1.0, 0.0), (-1.0, 0.0, 0.0))
IDENTITY = costume.IDENTITY
REST = [(0.0, 0.0, 0.0), (0.125, 0.0, 0.0), (0.0, 0.25, 0.0)]
UP = [(0.0, 0.0, 1.0)] * 3


def layout(vertices=(12, 10, 11), numbers=(7, 8, 9, 6)):
    return costume.CostumeLayout(
        objects={i: costume.ObjectLayout(n, 0, list(vertices)) for i, n in enumerate(numbers)},
        bones={bone: bone for bone in (CHEST, HEAD, RIGHT, LEFT)},
        turns={CHEST: IDENTITY, HEAD: IDENTITY, LEFT: IDENTITY, RIGHT: HAND_TURN},
        move={CHEST: tuple, HEAD: tuple, LEFT: tuple,
              RIGHT: lambda p: (p[2], p[1] + 0.25, -p[0])})


def moved(x=0.0, y=0.0, z=0.0, vertices=(0, 1, 2)):
    return [tuple(a + b for a, b in zip(point, (x, y, z))) if i in vertices else point
            for i, point in enumerate(REST)]


def shape_set(mesh, *shapes, mirrored=False, references=(0, 32, 64)):
    return mesh | mirrored << 31, (REST, *shapes), references


def make_apv(sets):
    out = bytearray(struct.pack("<4sI", b"apv\0", len(sets)) + bytes(4 * len(sets)))
    for number, (mesh, shapes, references) in enumerate(sets):
        at = len(out)
        struct.pack_into("<I", out, 8 + 4 * number, at)
        table = at + 28
        body = table + 8 * len(shapes)
        out += struct.pack("<7I", len(shapes), mesh, 3, 3, table, body, body + 12)
        points = body + 24
        out += b"".join(struct.pack("<2I", points + 72 * i, points + 72 * i + 36)
                        for i in range(len(shapes)))
        out += struct.pack("<3I", *references) + struct.pack("<3I", 12, 44, 76)
        for shape in shapes:
            out += struct.pack("<18f", *(v for row in (*shape, *UP) for v in row))
    return bytes(out)


def make_cat(sets, hands=(), eyes=(), mouth=(), between=()):
    """``hands``, ``eyes`` and ``mouth`` hold (pose, shape) pairs.

    ``between`` holds a hand shape and the in-between shapes on the way to it.
    """
    # The directory, the bone list, then the poses; offsets count from 0x14.
    names = b"".join(map(bytes, DRAWN)) + b"\0"
    names += bytes(-len(names) % 4)
    start = 24 + len(names)
    apa = bytearray(struct.pack("<4sI", b"apa\0", 3) + bytes(12))
    for number, pairs in enumerate((hands, eyes, mouth)):
        chain = b"".join(bytes((shape, len(on_way), *on_way, *bytes(2 - len(on_way))))
                         for shape, on_way in between) + b"\xff\0\0\0"
        at = start + len(apa)
        struct.pack_into("<I", apa, 8 + 4 * number, at)
        apa += struct.pack("<4I", len(pairs), at + 24 + len(chain), 1, at + 16)
        apa += struct.pack("<2I", 0, at + 24) + chain
        apa += b"".join(map(bytes, pairs))
        apa += bytes(-len(apa) % 4)
    section = struct.pack("<6I", 24, 1, start, 6, 0, 0) + names + apa
    shapes = make_apv(sets)
    first = 20 + len(section)
    end = first + 8 + len(shapes)
    return (struct.pack("<5I", 0x20, 20, first, first + 8, end) + section
            + struct.pack("<2I", 0xFF, 0) + shapes + bytes(4))


def base_cat(section):
    return struct.pack("<5I", 1, 20, 20, 20, 20 + len(section)) + section


#: A base costume with no shapes of its own.
STILL = base_cat(costume.still_face_section())


class Result:
    """Reads a DOA3 section 2 back."""

    def __init__(self, section):
        tag, version, words, one, entries, tables = struct.unpack_from("<4s4s4I", section)
        assert (tag, version, words, one) == (b"LNK\0", b"0100", 2, 0x10)
        self.data = section
        self.entries = self.offsets(entries)
        self.tables = self.offsets(tables)

    def offsets(self, at):
        count, *_ = struct.unpack_from("<I", self.data, at)
        found = struct.unpack_from("<%di" % count, self.data, at + 4)
        return [None if offset < 0 else at + offset for offset in found]

    def shapes(self, entry, scale=32768):
        """Per shape, each vertex's place; shape -1 is the rest pose."""
        at = self.entries[entry]
        count, *_ = struct.unpack_from("<I", self.data, at)
        lists, *chunks = [at + v for v in struct.unpack_from("<%dI" % (count + 2), self.data,
                                                             at + 4)]
        groups = []
        while length := struct.unpack_from("<H", self.data, lists)[0]:
            groups.append(struct.unpack_from("<%dH" % length, self.data, lists + 2))
            lists += 2 + 2 * length
        rows = [[tuple(v / scale for v in struct.unpack_from("<3h", self.data, chunk + 6 * i))
                 for i in range(len(groups))] for chunk in chunks]
        rest = rows[0]
        found = {-1: {v: rest[i] for i, group in enumerate(groups) for v in group}}
        for number, change in enumerate(rows[1:]):
            found[number] = {v: tuple(a + b for a, b in zip(rest[i], change[i]))
                             for i, group in enumerate(groups) for v in group}
        return found

    def face_poses(self, table):
        count, poses = struct.unpack_from("<2I", self.data, self.tables[table])
        shapes = struct.unpack_from("<%di" % poses, self.data, self.tables[table] + 8)
        assert shapes[0] == count
        return {pose: shape for pose, shape in enumerate(shapes) if pose and shape >= 0}

    def hand_poses(self, table):
        at = self.tables[table]
        _count, poses = struct.unpack_from("<2I", self.data, at)
        found = {}
        for pose in range(poses):
            frames, offset = struct.unpack_from("<2I", self.data, at + 8 + 8 * pose)
            if frames:
                found[pose] = struct.unpack_from("<%dI" % frames, self.data, at + offset)
        return found


#: Shape 1 closes the eyes; 1 opens the mouth and 2 widens it.
BLINK, OPEN, WIDE = moved(y=-0.01), moved(y=-0.02, vertices=(0, 1)), moved(x=0.03)


def full_sets(**hand):
    return [shape_set(2, moved(z=0.01), moved(z=0.02), **hand),
            shape_set(3, moved(z=0.01), moved(z=0.02), mirrored=True),
            shape_set(1, BLINK), shape_set(1, OPEN, WIDE),
            shape_set(0, moved(y=0.01), moved(y=-0.01))]


class FaceCase(unittest.TestCase):
    def build(self, cat, base=STILL, place=None):
        section, missing = face.build_face_section(cat, base, place or layout())
        return Result(section), missing

    def assertShape(self, found, expected):
        self.assertEqual(sorted(found), [10, 11, 12])
        for vertex, point in zip((12, 10, 11), expected):
            for a, b in zip(found[vertex], point):
                self.assertAlmostEqual(a, b, delta=1 / 16384)


class PoseTest(FaceCase):
    def test_blink_and_mouth(self):
        cat = make_cat(full_sets(), eyes=[(1, 1)], mouth=[(2, 1), (6, 2)])
        result, missing = self.build(cat)
        self.assertEqual((result.face_poses(0), missing), ({1: 0}, []))
        self.assertShape(result.shapes(0)[-1], REST)
        self.assertShape(result.shapes(0)[0], BLINK)
        # DOA2U's mouth pose 6 is DOA3's 4.
        self.assertEqual(result.face_poses(1), {2: 0, 4: 1})
        self.assertShape(result.shapes(2)[0], OPEN)
        self.assertShape(result.shapes(2)[1], WIDE)

    def test_the_chest_goes_up_then_down(self):
        result, _ = self.build(make_cat(full_sets()))
        self.assertShape(result.shapes(3)[0], moved(y=0.01))
        self.assertShape(result.shapes(3)[1], moved(y=-0.01))
        self.assertEqual(result.data[result.tables[4]:][:16], face.CHEST_SPRING)

    def test_hands_play_their_in_betweens(self):
        cat = make_cat(full_sets(), hands=[(1, 1), (6, 2)], between=[(2, (1,))])
        result, _ = self.build(cat)
        for table in (2, 3):
            # Pose 27 is only the first frame of closing the hand.
            self.assertEqual(result.hand_poses(table), {1: (0,), 4: (0, 1), 6: (0, 1), 27: (0,)})

    def test_hands_take_their_bones_axes(self):
        result, _ = self.build(make_cat(full_sets(), hands=[(1, 1)]))
        self.assertShape(result.shapes(6)[0],
                         [(z, y + 0.25, -x) for x, y, z in moved(z=0.01)])
        self.assertShape(result.shapes(8, 32767)[0], [(1.0, 0.0, 0.0)] * 3)

    def test_the_left_hand_is_stored_mirrored(self):
        result, _ = self.build(make_cat(full_sets(), hands=[(1, 1)]))
        self.assertShape(result.shapes(5)[0], [(-x, y, z) for x, y, z in moved(z=0.01)])

    def test_own_expressions_are_matched_by_how_the_face_moves(self):
        entry = face._entry(range(3), [REST, moved(x=0.02)], face.POSITION_SCALE)
        tables = [face._face_table({}, 0), face._face_table({5: 0, 8: 0}, 1),
                  face._hand_table({}, 0), face._hand_table({}, 0), face.CHEST_SPRING]
        first = face._with_offsets([None, None, entry] + [None] * 6)
        head = struct.pack("<4s4s6I", b"LNK\0", b"0100", 2, 0x10, 0x20, 0x20 + len(first), 0, 0)
        base = base_cat(head + first + face._with_offsets(tables))
        result, missing = self.build(make_cat(full_sets(), mouth=[(2, 1)]), base)
        self.assertEqual(result.face_poses(1), {2: 0, 8: 1})
        self.assertShape(result.shapes(2)[1], WIDE)
        self.assertEqual(missing, ["mouth: poses 5 stay at rest"])


class MissingTest(FaceCase):
    def test_a_costume_without_shapes_stays_still(self):
        result, missing = self.build(make_cat([]))
        self.assertEqual(result.entries, [None] * 9)
        self.assertEqual(len(missing), 4)

    def test_shapes_of_an_object_the_bone_does_not_draw(self):
        sets = full_sets()
        sets[2] = shape_set(3, BLINK)
        result, missing = self.build(make_cat(sets, eyes=[(1, 1)], mouth=[(2, 1)]))
        self.assertEqual((result.entries[0], result.face_poses(0)), (None, {}))
        self.assertIsNotNone(result.entries[2])
        self.assertIn("eyes", missing[0])

    def test_missing_poses_are_logged(self):
        with self.assertLogs("doa2u_face", "WARNING") as logs:
            face.convert_face_section(make_cat([]), b"", STILL, b"", layout())
        self.assertEqual(len(logs.output), 4)


class RefusalTest(FaceCase):
    def refuses(self, cat, place=None):
        with self.assertRaises(face.FaceError):
            self.build(cat, place=place)

    def test_a_vertex_outside_the_object(self):
        self.refuses(make_cat(full_sets(references=(0, 32, 96)), hands=[(1, 1)]))
        self.refuses(make_cat(full_sets(references=(0, 32, 68)), hands=[(1, 1)]))

    def test_a_vertex_doa3_cannot_have(self):
        for vertex in (None, 0x8000):
            self.refuses(make_cat(full_sets(), eyes=[(1, 1)]), layout((0, 1, vertex)))

    def test_a_pose_without_its_shape(self):
        self.refuses(make_cat(full_sets(), eyes=[(1, 9)]))

    def test_a_shape_too_far_away(self):
        sets = full_sets()
        sets[2] = shape_set(1, moved(y=1.5))
        self.refuses(make_cat(sets, eyes=[(1, 1)]))

    def test_shapes_past_the_end(self):
        self.refuses(make_cat(full_sets(), eyes=[(1, 1)])[:-200])


if __name__ == "__main__":
    unittest.main()
