"""Tests for tools/doa2u_physics.py, on synthetic bytes only."""

import struct
import unittest

import doa2u_physics as physics
from doa2u_format import TURNS, CostumeError, CostumeLayout, ObjectLayout, parse_doa2u, u32
from test_doa2u_costume import build_doa2u, mesh

TABLE = 0x800  # room for the effect table before a test's records
SHOWN = 1

#: A bone with the same axes in both games, and one whose move turns its points
#: into DOA3's axes, (x, y, z) -> (z, y, -x), and then takes them half a metre up.
STILL, LIMB = 1, 14


def limb_move(point):
    return point[2], point[1] + 0.5, -point[0]


#: Objects 0 and 1 joined others in the output. Object 9 is not converted.
LAYOUT = CostumeLayout({STILL: tuple, LIMB: limb_move}, {0: ObjectLayout(5, 10, 4), 1: ObjectLayout(6, 50, 400)})

POINTS = [(0.0, 0.0, 0.0), (0.25, 0.0, 0.0), (0.0, 0.5, 0.0), (0.0, 0.0, 0.125)]
MODEL = parse_doa2u(build_doa2u([mesh(POINTS)]))


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def floats(data, offset, count):
    return struct.unpack_from("<%df" % count, data, offset)


class Source:
    """A DOA2U section 1 under construction."""

    def __init__(self):
        self.table = []
        self.data = b""
        self.drawn = []  # (bone, object) pairs the costume draws

    def add(self, data):
        offset = TABLE + len(self.data)
        self.data += data + bytes(-len(data) % 4)
        return offset

    def words(self, *words):
        return self.add(struct.pack("<%dI" % len(words), *words))

    def nodes(self, lists):
        end = struct.pack("<4f", 999.0, 999.0, 999.0, 0.0)
        return self.add(b"".join(
            b"".join(struct.pack("<4f", *node, 1.0) for node in nodes) + end for nodes in lists))

    def entry(self, kind, offset):
        self.table.append((kind, offset))
        return offset

    def strand(self, nodes=(((0.0, 0.0, 0.0),),), references=(0,), bone=STILL, name=0, anchor=0,
               colliders=0, chain=0, links=None, ids=None, push=None):
        """A strand that hangs down, or lies along ``push``."""
        record = bytearray(0x64)
        record[0], record[1], record[2], record[3] = links or len(nodes), bone, name, 1
        struct.pack_into("<f", record, 8, 0.0 if push else 1.0)
        struct.pack_into("<3f", record, 0x24, *(push or (0.0, 0.0, 0.0)))
        struct.pack_into("<3f", record, 0x14, 0.25, 0.5, 0.75)
        ids = self.add(struct.pack("<2H", 0xFFFE, name) if ids is None else ids)
        struct.pack_into("<7I", record, 0x44, anchor, colliders, ids, self.nodes(nodes),
                         self.words(*references), 0, chain)
        return self.add(bytes(record))

    def node(self, name=0, bone=STILL, mode=SHOWN, angles=(0, 0, 0)):
        return self.add(struct.pack("<H2B4f3H2x", name, mode, bone, 1.0, 2.0, 3.0, 0.0, *angles))

    def sheet(self, columns, rows, name=0, drawn=1, ring=0, flags=0,
              references=None, nodes=None):
        record = bytearray(0x5C)
        record[:8] = bytes((ring, 1, STILL, drawn, name, columns, rows, 0xFF))
        struct.pack_into("<I", record, 8, flags)
        roots = self.add(b"".join(struct.pack("<4f", c, 0.0, 0.0, 1.0) for c in range(columns)))
        references = references or [0] * (columns * rows)
        struct.pack_into("<2I", record, 0x40, roots, self.words(*references))
        struct.pack_into("<I", record, 0x58, self.nodes(nodes) if nodes else 0)
        return self.add(bytes(record))

    def chain(self, references, targets=((12,),)):
        """One triangle over the first three points."""
        positions = self.words(*references)
        strips = self.words(3, 0xFFFFFFFF, 0, 1, 2, 0)
        lists = [list(found) for found in targets] + [[]] * (len(references) - len(targets))
        normals = self.words(*(word for found in lists for word in (len(found), *found)))
        return self.words(len(references), positions, 0, strips, normals, 0)

    def cat(self):
        table = b"".join(struct.pack("<b3xI", *entry) for entry in self.table)
        table += struct.pack("<b3xI", -1, 0)
        section = table.ljust(TABLE, b"\0") + self.data
        lists = struct.pack("<4I", 16, 1, 0, 0)
        lists += b"".join(bytes((1, *pair)) for pair in self.drawn) + b"\0"
        lists += bytes(-len(lists) % 4)
        end = 20 + len(lists)
        return struct.pack("<5I", 0x20, 20, end, *[end + len(section)] * 2) + lists + section


class PhysicsCase(unittest.TestCase):
    def setUp(self):
        self.source = Source()

    def build(self):
        """The converted section, its ``(kind, offset)`` pairs and the dropped lines."""
        section, dropped = physics.build_physics_section(self.source.cat(), LAYOUT, MODEL)
        return section, physics._effects(section), dropped

    def assertNear(self, found, expected):
        self.assertEqual(len(found), len(expected))
        for a, b in zip(found, expected):
            self.assertAlmostEqual(a, b, places=5)


class StrandTest(PhysicsCase):
    def test_everything_it_names_is_renumbered(self):
        nodes = [[(0.0, 0.0, 0.0), (1.0, 2.0, 3.0)], []]
        self.source.entry(1, self.source.strand(nodes, [0 | 1, 32, 3 * 32], links=2))
        section, [(kind, at)], dropped = self.build()
        self.assertEqual((kind, dropped), (1, []))
        self.assertEqual(tuple(section[at:at + 4]), (2, 1, 0, 1))
        self.assertNear(floats(section, at + 0x14, 3), (0.25, 0.5, 0.75))
        ids, points, references = struct.unpack_from("<3I", section, at + 0x4C)
        self.assertEqual(struct.unpack_from("<2H", section, ids), (0xFFFE, 5))
        self.assertEqual(floats(section, points + 16, 3), (1.0, 2.0, 3.0))
        self.assertEqual(struct.unpack_from("<3I", section, references), (10 * 32 | 1, 11 * 32, 13 * 32))

    def test_a_limb_turns_its_root_and_its_nodes(self):
        self.source.entry(1, self.source.strand([[(1.0, 2.0, 3.0)]], bone=LIMB))
        section, [(_, at)], _ = self.build()
        self.assertEqual(section[at + 1], LIMB)
        self.assertNear(floats(section, at + 0x14, 3), (0.75, 1.0, -0.25))
        # It hangs down in both, so its links' axes turn with the bone's.
        self.assertNear(floats(section, u32(section, at + 0x50), 3), (3.0, 2.0, -1.0))

    def test_a_link_across_a_limb_twists_as_well(self):
        # Along X its axes are (0, -1, 0), (-1, 0, 0), (0, 0, -1), so the node is
        # at (-2, -1, -3), which the limb turns into (-3, -1, 2).  The link now
        # runs along -Z with the axes (1, 0, 0), (0, 0, 1), (0, -1, 0).
        self.source.entry(1, self.source.strand([[(1.0, 2.0, 3.0)]], bone=LIMB,
                                                push=(1.0, 0.0, 0.0)))
        section, [(_, at)], _ = self.build()
        self.assertNear(floats(section, u32(section, at + 0x50), 3), (-3.0, 2.0, 1.0))

    def test_a_vertex_outside_the_object_is_refused(self):
        for reference in (4 * 32, 8):
            self.source = Source()
            self.source.entry(1, self.source.strand(references=[reference]))
            with self.assertRaises(CostumeError):
                self.build()

    def test_an_object_or_bone_left_out_of_the_model_drops_it(self):
        self.source.entry(1, self.source.strand(name=9))
        self.source.entry(1, self.source.strand(bone=22))
        _, entries, dropped = self.build()
        self.assertEqual(entries, [])
        self.assertIn("object 9", dropped[0])
        self.assertIn("bone 22", dropped[1])

    def test_a_vertex_it_hangs_from_becomes_its_root(self):
        self.source.entry(1, self.source.strand(bone=LIMB, anchor=32))
        section, [(_, at)], _ = self.build()
        self.assertNear(floats(section, at + 0x14, 3), limb_move(POINTS[1]))
        self.assertEqual(u32(section, at + 0x44), 0)

    def test_too_many_links(self):
        self.source.entry(1, self.source.strand([[]] * 17, links=17))
        _, entries, dropped = self.build()
        self.assertEqual((entries, len(dropped)), ([], 1))
        self.assertIn("17 links", dropped[0])

    def test_colliders_turn_with_their_bone(self):
        rows = [(LIMB, 0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0), (0x80, 3, 1.0, 2.0, 3.0, 4.0, 0.0, 0.0),
                (22, 3, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0), (0, 0xFF, *[0.0] * 6)]
        at = self.source.add(b"".join(struct.pack("<2B2x6f", *row) for row in rows))
        self.source.entry(1, self.source.strand(colliders=at))
        section, [(_, at)], dropped = self.build()
        at = u32(section, at + 0x48)
        self.assertEqual(tuple(section[at:at + 2]), (LIMB, 0))
        self.assertNear(floats(section, at + 4, 6), (5.0, 6.0, 3.5, 4.5, -2.0, -1.0))
        self.assertEqual(tuple(section[at + 28:at + 30]), (0xFF, 3))
        self.assertEqual(section[at + 57], 0xFF)
        self.assertIn("bone 22", dropped[0])

    def test_objects_drawn_one_per_link(self):
        ids = struct.pack("<2H", 0, 1)
        self.source.entry(1, self.source.strand([[], []], bone=LIMB, ids=ids))
        section, [(_, at)], _ = self.build()
        self.assertEqual(struct.unpack_from("<2H", section, u32(section, at + 0x4C)), (5, 6))
        turns = physics.link_object_turns(self.source.cat(), MODEL)
        self.assertEqual(sorted(turns), [0, 1])
        for row, expected in zip(turns[0], TURNS[LIMB]):
            self.assertNear(row, expected)

    def test_objects_on_a_bone_with_the_same_axes_need_no_turn(self):
        self.source.entry(1, self.source.strand([[]], ids=struct.pack("<2H", 0, 0)))
        self.assertEqual(physics.link_object_turns(self.source.cat(), MODEL), {})


class SheetTest(PhysicsCase):
    def references(self, section, at, count):
        return struct.unpack_from("<%dI" % count, section, u32(section, at + 0x44))

    def test_a_sheet_is_renumbered(self):
        self.source.entry(2, self.source.sheet(2, 2, references=[0, 32, 64, 0xFFFFFFFF]))
        section, [(_, at)], dropped = self.build()
        self.assertEqual((tuple(section[at:at + 8]), dropped), ((0, 1, 1, 1, 5, 2, 2, 0xFF), []))
        self.assertEqual(self.references(section, at, 4), (10 * 32, 11 * 32, 12 * 32, 0xFFFFFFFF))

    def written(self, section, at):
        """``(column, node, vertex)`` as DOA3 (0x3fa50) reads them: a cell whose
        list of vertices is empty would stop it there."""
        nodes, words = u32(section, at + 0x58), u32(section, at + 0x44)
        found = []
        for cell in range(section[at + 5] * section[at + 6]):
            while (node := floats(section, nodes, 3))[0] != 999.0:
                word = u32(section, words)
                self.assertEqual(word & 1, 0)
                found.append((cell // section[at + 6], node, word // 32))
                nodes, words = nodes + 16, words + 4
            nodes += 16
        return found

    def test_a_wide_ring_becomes_strips_that_write_each_vertex_once(self):
        for nodes in (None, [[(0.0, 0.5, 0.0)]] * 20):
            self.source = Source()
            self.source.entry(2, self.source.sheet(20, 1, name=1, flags=0x86 if nodes else 6,
                                                   references=range(0, 640, 32), nodes=nodes))
            section, entries, _ = self.build()
            self.assertEqual([kind for kind, _ in entries], [2, 2])
            vertices = []
            for _, at in entries:
                self.assertLessEqual(section[at + 5], physics.GRID_COLUMNS)
                # An open strip, without the slit of the whole ring.
                self.assertEqual((section[at], u32(section, at + 8)), (1, 0x84))
                roots = u32(section, at + 0x40)
                for column, node, vertex in self.written(section, at):
                    vertices.append(vertex)
                    self.assertEqual(node, nodes[0][0] if nodes else (0.0, 0.0, 0.0))
                    # Vertex n of object 1 went to 50 + n, and hangs at x = n.
                    self.assertEqual(floats(section, roots + 16 * column, 1)[0], vertex - 50)
            self.assertEqual(sorted(vertices), list(range(50, 70)))

    def test_the_matrix_pool_drops_the_least_visible(self):
        for drawn in (1, 0, 1):
            self.source.entry(2, self.source.sheet(15, 24, drawn=drawn))
        section, entries, dropped = self.build()
        self.assertEqual([section[at + 3] for _, at in entries], [1, 1])
        self.assertIn("matrix pool", dropped[0])


class OtherKindsTest(PhysicsCase):
    def test_kinds_doa3_has_not(self):
        self.source.entry(8, TABLE)
        self.source.entry(-2, TABLE)
        self.source.entry(3, self.source.node())
        _, entries, dropped = self.build()
        self.assertEqual([kind for kind, _ in entries], [3])
        self.assertEqual(len(dropped), 1)

    def test_a_node_on_a_limb(self):
        self.source.entry(3, self.source.node(bone=LIMB, mode=4))
        section, [(_, at)], _ = self.build()
        self.assertEqual((u16(section, at), section[at + 2], section[at + 3]), (5, 2, LIMB))
        self.assertNear(floats(section, at + 4, 3), (3.0, 2.5, -1.0))

    def test_a_third_node_is_drawn_by_a_strand(self):
        for _ in range(3):
            self.source.entry(3, self.source.node(angles=(0x4000, 0, 0x8000)))
        section, entries, dropped = self.build()
        self.assertEqual(([kind for kind, _ in entries], dropped), ([3, 3, 1], []))
        at = entries[2][1]
        self.assertEqual(tuple(section[at:at + 4]), (1, 1, 0, 0))
        self.assertEqual(floats(section, at + 0x14, 3), (1.0, 2.0, 3.0))
        self.assertEqual(floats(section, at + 0x24, 3), (90.0, 0.0, 180.0))
        self.assertEqual(u16(section, u32(section, at + 0x4C)), 5)

    def test_a_node_that_is_never_shown(self):
        self.source.entry(3, self.source.node(mode=0))
        _, entries, dropped = self.build()
        self.assertEqual((entries, len(dropped)), ([], 1))

    def points(self, bone):
        rows = self.source.add(struct.pack("<8f", 1.0, 2.0, 3.0, 0.5, *[999.0] * 4))
        record = bytearray(0x34)
        record[0] = bone
        struct.pack_into("<I", record, 0x1C, rows)
        struct.pack_into("<I", record, 0x24, self.source.words(32))
        self.source.entry(5, self.source.add(bytes(record)))
        return self.build()

    def test_points(self):
        section, [(_, at)], _ = self.points(LIMB)
        self.assertEqual((section[at], u16(section, at + 2)), (LIMB, 5))
        self.assertNear(floats(section, u32(section, at + 0x1C), 4), (3.0, 2.5, -1.0, 0.5))
        self.assertEqual(u32(section, u32(section, at + 0x24)), 11 * 32)

    def test_points_follow_the_bone_that_draws_their_object(self):
        self.source.drawn = [(LIMB, 0)]
        section, [(_, at)], _ = self.points(STILL)
        self.assertEqual(section[at], LIMB)
        self.assertNear(floats(section, u32(section, at + 0x1C), 3), (3.0, 2.5, -1.0))

    def test_an_emitter(self):
        record = bytearray(0x34)
        record[1] = LIMB
        struct.pack_into("<3f", record, 0x1C, 1.0, 2.0, 3.0)
        self.source.entry(0, self.source.add(bytes(record)))
        section, [(_, at)], _ = self.build()
        self.assertEqual((section[at + 1], u16(section, at + 0x32)), (LIMB, 5))
        self.assertNear(floats(section, at + 0x1C, 3), (3.0, 2.5, -1.0))

    def test_copied_vertices(self):
        words = self.source.words(32, 0 | 1, 64, 0xFFFFFFFF)
        self.source.entry(-6, self.source.add(struct.pack("<3H2xI", 0xFFFF, 0, 1, words)))
        section, [(_, at)], _ = self.build()
        # An odd tag would copy on one stage only.
        self.assertEqual(struct.unpack_from("<3H", section, at), (2, 5, 6))
        self.assertEqual(struct.unpack_from("<4I", section, u32(section, at + 8)),
                         (11 * 32, 50 * 32 | 1, 52 * 32, 0xFFFFFFFF))

    def test_moving_normals(self):
        chain = self.source.chain([0, 32, 64])
        self.source.entry(-5, self.source.words(0, chain))
        section, [(_, at)], dropped = self.build()
        self.assertEqual((u16(section, at), dropped), (5, []))
        at = u32(section, at + 4)
        self.assertEqual(u16(section, at), 3)
        self.assertEqual(struct.unpack_from("<3I", section, u32(section, at + 4)), (10 * 32, 11 * 32, 12 * 32))
        self.assertEqual(struct.unpack_from("<2I", section, u32(section, at + 0x10)), (1, 10 * 32 + 12))

    def test_too_many_moving_normals(self):
        self.source.entry(-5, self.source.words(1, self.source.chain([0] * 401, ())))
        _, entries, dropped = self.build()
        self.assertEqual(entries, [])
        self.assertIn("401 points", dropped[0])


class CapacityTest(PhysicsCase):
    def test_the_41st_strand_is_the_one_that_moves_least(self):
        for number in range(41):
            words = [32] if number == 20 else [0 | 1, 32]
            self.source.entry(1, self.source.strand(references=words))
        section, entries, dropped = self.build()
        self.assertEqual((len(entries), len(dropped)), (40, 1))
        self.assertIn("DOA3 holds 40", dropped[0])
        for _, at in entries:
            self.assertEqual(u32(section, u32(section, at + 0x54)), 10 * 32 | 1)

    def test_entries_that_share_a_record_get_their_own(self):
        at = self.source.strand()
        self.source.entry(1, at)
        self.source.entry(1, at)
        _, [(_, first), (_, second)], _ = self.build()
        self.assertNotEqual(first, second)

    def test_variants(self):
        for _ in range(5):
            self.source.entry(1, self.source.strand())
            self.source.entry(-2, 0xFFFFFFFF)
            self.source.entry(-2, self.source.strand())
        _, entries, dropped = self.build()
        self.assertEqual([kind for kind, _ in entries], [1, -2, -2] * 4 + [1])
        self.assertEqual(entries[1][1], 0xFFFFFFFF)
        self.assertIn("DOA3 holds 4 sets", dropped[0])

    def test_a_variant_that_cannot_be_written_changes_nothing(self):
        self.source.entry(1, self.source.strand())
        self.source.entry(-2, self.source.strand(name=9))
        _, entries, dropped = self.build()
        self.assertEqual((entries[1], len(dropped)), ((-2, 0xFFFFFFFF), 1))


class SoftBodyBonesTest(PhysicsCase):
    def test_a_strand_names_the_object_it_hangs_from_only_with_an_offset(self):
        for anchor, expected in ((0, [(0, STILL, True)]), (32, [(0, STILL, True), (0, STILL, True)])):
            self.source = Source()
            self.source.entry(1, self.source.strand(anchor=anchor))
            self.assertEqual(list(physics.soft_body_bones(self.source.cat())), expected)

    def test_a_cloth_and_a_prop(self):
        self.source.entry(2, self.source.sheet(2, 2, name=1))
        self.source.entry(3, self.source.node(name=0, bone=LIMB))
        self.assertEqual(list(physics.soft_body_bones(self.source.cat())),
                         [(1, STILL, True), (0, LIMB, False)])


if __name__ == "__main__":
    unittest.main()
