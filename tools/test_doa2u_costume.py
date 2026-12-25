"""Tests for tools/doa2u_costume.py, on synthetic bytes only."""

import math
import struct
import unittest
from unittest import mock

import doa2u_costume as costume
import doa2u_format as fmt
from doa2u_format import CostumeError, turn, u32


def command(texture=None, first=0, triangles=1, lighting=3, flags=0, path=0, tag=0, mode=0,
            colour=0.25):
    """One DOA2U material command with at most one texture stage."""
    stages = b"" if texture is None else struct.pack("<4I", texture, 0, mode, 0x400)
    return (struct.pack("<4I4f", 0x80000000 | path, 0x80 + len(stages), 0, flags, 0, 0, 0, 1)
            + struct.pack("<17f", *[colour] * 17)
            + struct.pack("<3I", len(stages) // 16, lighting, tag)
            + stages + struct.pack("<4I", 0x20, first, triangles, 2))


def mesh(points, commands=None, weights=None, indices=(0, 1, 2)):
    """An object for :func:`build_doa2u`; ``weights`` is one float a vertex."""
    return {"points": points, "commands": commands or [command()], "weights": weights,
            "indices": indices}


def build_doa2u(objects, textures=()):
    """A DOA2U ``.xpr``; ``textures`` holds each texture's bytes."""
    data = bytearray(0x28 + 4 * len(objects))
    places = []
    for number, obj in enumerate(objects):
        start = len(data)
        struct.pack_into("<I", data, 0x28 + 4 * number, start)
        commands = b"".join(obj["commands"])
        count = len(obj["indices"])
        record = bytearray(0xA0)
        struct.pack_into("<4s3I", record, 0, b"OBJ\0", 1 if obj["weights"] else 0, 4, count)
        struct.pack_into("<4I", record, 0x20, len(obj["points"]), 0, count,
                         start + 0xA0 + len(commands) + 8)
        data += record + commands + struct.pack("<2I", 0, 0x12345678)
        data += struct.pack(f"<{count}H", *obj["indices"])
        data += bytes(-len(data) % 4)
        places.append(start)
    model_end = len(data)
    data += struct.pack("<3I", 0x00800001, 0, 0) * len(objects)
    table = len(data)
    data += bytes(20 * len(textures)) + struct.pack("<I", 0xFFFFFFFF)
    data += bytes(-len(data) % 0x800)
    header = len(data)
    for start, obj in zip(places, objects):
        struct.pack_into("<I", data, start + 0x24, len(data))
        for number, point in enumerate(obj["points"]):
            weight = struct.pack("<f", obj["weights"][number]) if obj["weights"] else b""
            data += struct.pack("<3f", *point) + weight
            data += struct.pack("<5f", 0.0, 0.0, 1.0, number / 8, 0.5)
    data += bytes(-len(data) % 0x80)
    for number, texels in enumerate(textures):
        struct.pack_into("<5I", data, table + 20 * number,
                         0x00040001, len(data) - header, 0, 0x06610C29, 0)
        data += texels
    struct.pack_into("<5I", data, 0, 0x30525058, len(data), header, 0x80000000, model_end - 0x14)
    struct.pack_into("<4s4I", data, 0x14, b"MDL\0", len(objects), len(textures), 0, len(objects))
    return bytes(data)


def build_joint(obj, bone, parent, runs, offset=(0.0, 0.0, 0.0), flags=1):
    """A DOA2U joint record blending about the child's origin.

    ``runs`` holds ``(weight, position, vertices)``.
    """
    rows = b"".join(struct.pack("<4f", *axis, 0.0) for axis in fmt.IDENTITY for _ in range(2))
    for pivot in ((0.0, 0.0, 0.0), offset, offset, (0.0, 0.0, 0.0)):
        rows += struct.pack("<4f", *pivot, 1.0)
    listing = b""
    for weight, position, vertices in runs:
        rows += struct.pack("<8f", *position, 1.0, 0.0, 0.0, 1.0, 0.0)
        listing += struct.pack("<I", weight)
        listing += struct.pack(f"<{len(vertices)}I", *(32 * vertex for vertex in vertices))
        listing += struct.pack("<2I", 0xFFFFFFFF, 0xFFFFFFFF)
    listing += struct.pack("<I", 0)
    return (12 + len(rows), 12, bytes((obj, bone, parent, flags)), rows + listing)


def build_doa2u_cat(entries, low=(), shadow=(), extra=(), materials=(), joints=(), physics=None):
    """A plain DOA2U ``.cat``; ``entries`` holds kind 1's byte triples."""
    blocks = [(1, b"".join(map(bytes, entries)) + b"\0")]
    if low:
        blocks.append((9, b"".join(bytes((1, *entry)) for entry in low) + b"\0"))
    if shadow:
        blocks.append((5, bytes((0xF0, *shadow, 0xFE))))
    if extra:
        blocks.append((7, bytes((*extra, 0xFE))))
    if materials:
        blocks.append((3, b"".join(
            struct.pack("<B3xI2H17f", kind, tag, obj, material, *[colour] * 17)
            for kind, tag, obj, material, colour in materials) + b"\xff"))
    directory, body = struct.pack("<2I", 2, 0xFFFFFFFF), b""
    start = 8 * (len(blocks) + 2)
    for kind, block in blocks:
        directory += struct.pack("<2I", start + len(body), kind)
        body += block + bytes(-len(block) % 4)
    lists = directory + bytes(8) + body
    table, records = b"", b""
    for listing, rows, names, data in joints:
        at = 4 * (len(joints) + 1) + len(records)
        table += struct.pack("<I", at)
        records += struct.pack("<2I", at + listing, at + rows) + names + data
    physics = physics or struct.pack("<2I", 0xFF, 0)
    sections = [lists, physics, struct.pack("<I", 0), table + bytes(4) + records]
    out = struct.pack("<I", 0x20)
    at = 0x14
    for section in sections:
        out += struct.pack("<I", at)
        at += len(section)
    return out + b"".join(sections)


#: A skeleton both synthetic costumes share: bone -> origin in its parent.
SKELETON = {0: (0.0, 0.25, 0.0), 1: (0.0, 0.25, 0.0), 8: (0.125, 0.25, 0.0),
            4: (0.25, 0.0, 0.0), 6: (0.0625, 0.0, 0.0), 7: (0.0, -0.5, 0.0)}
TRIANGLE = [(0.0, 0.0, 0.0), (0.125, 0.0, 0.0), (0.0, 0.0625, 0.0)]


def full_joint(bone, offset, obj):
    """A joint that pins vertex 0 to the parent."""
    point = TRIANGLE[0]
    return build_joint(obj, bone, fmt.PARENTS[bone],
                       [(16, tuple(p + o for p, o in zip(point, offset)), [0])], offset)


NO_PHYSICS = struct.pack("<2I", 0xFF, 0)
STILL_FACE = struct.pack("<I7i", 7, *[-1] * 7)


def build_base(skeleton=None, eye_radius=0.0125, skin=0.75):
    """A DOA3 costume: a head, two eyes, and one joint object for each bone."""
    skeleton = SKELETON if skeleton is None else skeleton
    colours = struct.pack("<17f", *[skin] * 17)
    points = [TRIANGLE, [(-eye_radius, 0, 0), (eye_radius, 0, 0), (0, 0.01, 0)]]
    points += [TRIANGLE for _ in skeleton]
    meshes = [costume._Mesh(
        bytearray(b"".join(struct.pack("<8f", *p, 0, 0, 1, 0, 0) for p in triangle)),
        [(costume.EMPTY_COMMAND, colours, [0, 1, 2])]) for triangle in points]
    joints = []
    for number, (bone, offset) in enumerate(skeleton.items(), 2):
        axes = fmt.DOA3_AXES.get(bone, fmt.IDENTITY)
        point = turn(axes, TRIANGLE[0])
        joints.append(fmt.Joint(number, bone, fmt.PARENTS[bone],
                                    [fmt.ORIGIN, offset, offset, fmt.ORIGIN],
                                    [(16, fmt.add(point, offset), (0.0, 0.0, 1.0), [0])]))
    xpr = costume._write_bank(meshes, [], b"")
    cat = costume._write_cat((costume._write_lists([(0xFE, [0] * 15), (0xFD, [1, 1])]),
                              NO_PHYSICS, STILL_FACE,
                              costume._write_joints(joints)))
    return xpr, cat


def a_bank():
    return build_base()[0]


def points_of(xpr, index):
    obj = fmt.parse_doa3(xpr)[index]
    return [obj.position(vertex) for vertex in range(obj.vertex_count)]


def encrypt(data, start, size, seed=0x1234):
    """A file as DOA2U stores it, its key in word 0; the cipher is its own inverse."""
    sealed = bytearray(data)
    fmt._xor_stream(sealed, start, size, seed)
    struct.pack_into("<I", sealed, 0, u32(data, 0) ^ seed)
    return bytes(sealed)


class DecryptTest(unittest.TestCase):
    def test_the_keystream_is_mt19937s(self):
        for index, value in ((0, 3499211612), (1, 581869302), (9999, 4123659995)):
            data = bytearray(4 * index + 4)
            fmt._xor_stream(data, 0, len(data), 5489)
            self.assertEqual((u32(data, 4 * index) - fmt.MT_ADD) & 0xFFFFFFFF, value)

    def test_an_xpr_round_trip(self):
        bank = a_bank()
        self.assertEqual(fmt.decrypt_xpr(bank), bank)
        self.assertEqual(fmt.decrypt_xpr(encrypt(bank, 12, len(bank) - 12)), bank)

    def test_a_cat_is_decrypted_up_to_its_last_offset(self):
        for offsets, size in (((20, 32, 48, 16), 16), ((20, 28, 0, 0), 28)):
            cat = struct.pack("<5I", fmt.CAT_MAGIC, *offsets) + bytes(range(44))
            self.assertEqual(fmt.decrypt_cat(encrypt(cat, 20, size)), cat)

    def test_refuses_a_doa3_cat_and_a_size_past_the_file(self):
        with self.assertRaisesRegex(CostumeError, "already a DOA3"):
            fmt.decrypt_cat(build_base()[1])
        with self.assertRaisesRegex(CostumeError, "does not fit"):
            fmt.decrypt_xpr(struct.pack("<3I", 0xDEADBEEF, 0x1000, 0))


class CostumeCase(unittest.TestCase):
    def convert(self, objects, cat, textures=(), base=None):
        return costume.convert_costume(build_doa2u(objects, textures), cat, *(base or build_base()))

    def assertPoints(self, found, expected):
        self.assertEqual(len(found), len(expected))
        for one, other in zip(found, expected):
            for a, b in zip(one, other):
                self.assertAlmostEqual(a, b, places=5)


class ParseTest(CostumeCase):
    def test_doa2u_objects(self):
        first, second = fmt.parse_doa2u(build_doa2u([
            mesh(TRIANGLE), mesh(TRIANGLE, weights=[1.0, 0.5, 0.0])]))
        self.assertEqual((first.index, first.weights, first.vertex_count), (0, 0, 3))
        self.assertEqual((second.index, second.weights, second.vertex_count), (1, 1, 3))
        self.assertEqual(second.position(1), TRIANGLE[1])
        self.assertEqual([costume._parent_weight(second, v) for v in range(3)], [0, 8, 16])

    def test_doa3_objects(self):
        objects = fmt.parse_doa3(a_bank())
        self.assertEqual(len(objects), 2 + len(SKELETON))
        self.assertEqual(objects[0].position(1), TRIANGLE[1])
        self.assertEqual(len(costume._doa3_blocks(objects[0])), 1)

    def test_refuses_the_other_games_model_and_broken_records(self):
        bank = build_doa2u([mesh(TRIANGLE)])
        with self.assertRaisesRegex(CostumeError, "not a DOA3"):
            fmt.parse_doa3(bank)
        broken = bytearray(bank)
        broken[u32(bank, 0x28)] = 0
        with self.assertRaisesRegex(CostumeError, "OBJ"):
            fmt.parse_doa2u(bytes(broken))
        with self.assertRaisesRegex(CostumeError, "past the end"):
            fmt.parse_doa2u(bank[:-0x80])

    def test_reads_a_cat_with_scrambled_offsets(self):
        cat = build_base()[1]
        words = list(struct.unpack_from("<5I", cat))
        words[0] = 0x12345678
        key = words[0] >> 5
        for index in range(1, 5):
            words[index] ^= key
            key = key * 5 // 7
        self.assertEqual(fmt.plain_doa3_cat(struct.pack("<5I", *words) + cat[0x14:]), cat)
        with self.assertRaises(CostumeError):
            fmt.plain_doa3_cat(build_doa2u_cat([(1, 0, 0)])[:0x10] + bytes(0x40))


class ListsTest(CostumeCase):
    def test_every_bone_gets_its_object_and_missing_ones_an_empty_one(self):
        xpr, cat = self.convert(
            [mesh(TRIANGLE), mesh(TRIANGLE), mesh(TRIANGLE), mesh(TRIANGLE)],
            build_doa2u_cat([(1, 1, 0), (1, 5, 1), (1, 17, 2), (1, 0x80, 3)]))
        lists = fmt.doa3_lists(cat)
        self.assertEqual(sorted(lists), [0xFB, 0xFD, 0xFE])
        self.assertEqual(lists[0xFE], [4, 0, 4, 4, 4, 1] + [4] * 9)
        self.assertEqual(lists[0xFD], [2, 4])
        self.assertEqual(lists[0xFB], [3, 4])
        # The empty object draws, but nothing visible.
        self.assertEqual(points_of(xpr, 4), [(0.0, 0.0, 0.0)])

    def test_low_shadow_and_loose_lists(self):
        shadow = list(range(1, 16))
        xpr, cat = self.convert(
            [mesh(TRIANGLE)] * 18,
            build_doa2u_cat([(1, 0, 0)], low=[(0, 16)], shadow=shadow, extra=[17]))
        lists = fmt.doa3_lists(cat)
        self.assertEqual(lists[0xF9][0], 16)
        self.assertEqual(lists[0xF8], shadow)
        # 0xe0 is the script's way to write "none".
        self.assertEqual(lists[0xF7], [17, 0xE0, 0xE0, 0xE0])
        self.assertPoints(points_of(xpr, 5), TRIANGLE)

    def test_objects_on_one_bone_are_joined(self):
        xpr, cat = self.convert(
            [mesh(TRIANGLE), mesh([(1.0, 0.0, 0.0)] * 3, indices=(2, 1, 0))],
            build_doa2u_cat([(1, 2, 0), (1, 2, 1)]))
        self.assertEqual(fmt.doa3_lists(cat)[0xFE][2], 0)
        joined = fmt.parse_doa3(xpr)[0]
        self.assertEqual(joined.vertex_count, 6)
        self.assertEqual(struct.unpack("<6H", joined.indices), (0, 1, 2, 5, 4, 3))
        self.assertEqual(len(costume._doa3_blocks(joined)), 2)

    def test_refuses_what_doa3_cannot_hold(self):
        one = [mesh(TRIANGLE)]
        for cat, reason in (
                (build_doa2u_cat([(1, 0, 3)]), "names object 3"),
                (build_doa2u_cat([(1, 22, 0)]), "skeleton lacks"),
                (build_doa2u_cat([(1, 0, 0), (1, 1, 0)]), "two bones"),
                (build_doa2u_cat([(1, 0, 0)], shadow=[0]), "1 shadow"),
                (build_base()[1], "already a DOA3"),
                (build_doa2u_cat([(1, 0, 0)])[:0x18], "malformed|size")):
            with self.subTest(reason=reason), self.assertRaisesRegex(CostumeError, reason):
                self.convert(one, cat)
        with self.assertRaisesRegex(CostumeError, "128 objects"):
            self.convert([mesh(TRIANGLE)] * 128,
                         build_doa2u_cat([(1, bone, bone) for bone in range(15)]))
        with self.assertRaisesRegex(CostumeError, "does not have"):
            self.convert([mesh(TRIANGLE, indices=(0, 1, 9))], build_doa2u_cat([(1, 0, 0)]))


class PlacementTest(CostumeCase):
    def test_a_limb_turns_into_doa3_axes(self):
        xpr, cat = self.convert([mesh(TRIANGLE), mesh(TRIANGLE)],
                                build_doa2u_cat([(1, 0, 0), (1, 4, 1)]))
        self.assertPoints(points_of(xpr, 0), TRIANGLE)
        # Along the arm is x in DOA2U and -z in DOA3's left forearm.
        self.assertPoints(points_of(xpr, 1), [(0, 0, 0), (0, 0, -0.125), (0, 0.0625, 0)])
        normal = struct.unpack_from("<3f", fmt.parse_doa3(xpr)[1].vertices, 12)
        self.assertPoints([normal], [(1.0, 0.0, 0.0)])

    def test_a_longer_upper_arm_moves_the_elbow_and_keeps_the_wrist(self):
        target = {**SKELETON, 4: (0.3125, 0.0, 0.0)}
        joints = [full_joint(4, SKELETON[4], 2)]
        ends = [(0.0, 0.0, 0.0), (0.25, 0.0, 0.0), (0.125, 0.0, 0.0)]
        xpr, cat = self.convert([mesh(ends), mesh(ends), mesh(TRIANGLE)],
                                build_doa2u_cat([(1, 8, 0), (1, 4, 1)], joints=joints),
                                base=build_base(target))
        upper = [turn(fmt.DOA3_AXES[8], p) for p in points_of(xpr, 0)]
        self.assertPoints(upper, [(0, 0, 0), (0.3125, 0, 0), (0.15625, 0, 0)])
        fore = [turn(fmt.DOA3_AXES[4], p) for p in points_of(xpr, 1)]
        self.assertPoints(fore, [(0, 0, 0), (0.1875, 0, 0), (0.09375, 0, 0)])

    def test_the_two_characters_with_other_eye_bones(self):
        for radius, moved in ((0.0188, True), (0.0125, False)):
            xpr, _ = self.convert([mesh(TRIANGLE)], build_doa2u_cat([(1, 21, 0)]),
                                  base=build_base(eye_radius=radius))
            shift = costume.EYE_SHIFTS[0.0188]
            self.assertPoints(points_of(xpr, 0)[:1],
                              [(-shift[0], shift[1], shift[2]) if moved else (0, 0, 0)])

    def test_soft_body_objects_turn_with_their_bone(self):
        cloth = bytearray(0x60)
        cloth[2], cloth[4] = 8, 1
        physics = struct.pack("<4I", 2, 16, 0xFF, 0) + cloth
        xpr, _ = self.convert([mesh(TRIANGLE), mesh(TRIANGLE)],
                              build_doa2u_cat([(1, 0, 0)], physics=physics))
        self.assertPoints(points_of(xpr, 1),
                          [turn(fmt.TO_DOA3[8], p) for p in TRIANGLE])


class JointTest(CostumeCase):
    def test_a_joint_keeps_its_rows_and_its_vertices(self):
        offset = SKELETON[7]
        runs = [(16, (0.0, -0.5, 0.0), [0]), (4, (0.125, 0.0, 0.0), [1, 2])]
        xpr, cat = self.convert(
            [mesh(TRIANGLE), mesh(TRIANGLE)],
            build_doa2u_cat([(1, 0, 0)], joints=[build_joint(1, 7, 6, runs, offset)]))
        joint, = fmt.read_joints(cat, True)
        self.assertEqual((joint.obj, joint.bone, joint.parent), (1, 7, 6))
        self.assertPoints(joint.pivots, [(0, 0, 0), offset, offset, (0, 0, 0)])
        self.assertEqual([(run[0], run[3]) for run in joint.runs], [(16, [0]), (4, [1, 2])])
        self.assertPoints([run[1] for run in joint.runs], [run[1] for run in runs])
        # The stored mesh has every vertex where the joint puts it in bind pose.
        stored = [turn(fmt.DOA3_AXES[7], p) for p in points_of(xpr, 1)]
        self.assertPoints(stored, [(0, 0, 0), (0.125, 0, 0), (0.125, 0, 0)])
        # The rows' axes map the child's frame to the parent's.
        rows = u32(cat, 16) + u32(cat, u32(cat, 16) + u32(cat, u32(cat, 16)) + 4)
        for axis in range(3):
            child, parent = (struct.unpack_from("<3f", cat, rows + 32 * axis + 16 * side)
                             for side in range(2))
            self.assertPoints([turn(fmt.DOA3_AXES[7], child)],
                              [turn(fmt.DOA3_AXES[6], parent)])

    def test_a_weighted_object_becomes_a_joint(self):
        knee = [(0.0, 0.0, 0.0), (0.0625, 0.0, 0.0), (0.0, -0.125, 0.0)]
        thigh = [(0.0, -0.5, 0.0), (1.0, 1.0, 1.0), (2.0, 3.0, 5.0)]
        cat = build_doa2u_cat([(1, 6, 0), (2, 8, 1)])
        for base in (build_base(), build_base({bone: at for bone, at in SKELETON.items() if bone != 7})):
            # Without the knee in either costume, its offset comes from the seam.
            xpr, out = self.convert([mesh(thigh), mesh(knee, weights=[0.0, 0.5, 1.0])], cat, base=base)
            joint, = fmt.read_joints(out, True)
            self.assertEqual((joint.obj, joint.bone, joint.parent), (1, 7, 6))
            self.assertEqual([(run[0], run[3]) for run in joint.runs], [(16, [0]), (8, [1])])
            self.assertPoints([run[1] for run in joint.runs], [(0, -0.5, 0), (0.0625, 0, 0)])
            obj = fmt.parse_doa3(xpr)[1]
            self.assertEqual((obj.vertex_size, obj.vertex_count), (0x20, 3))
            self.assertPoints([turn(fmt.DOA3_AXES[7], p) for p in points_of(xpr, 1)], knee)

    def test_a_weighted_knee_moves_with_a_longer_thigh(self):
        thigh = [(0.0, -0.5, 0.0), (0.0, -0.25, 0.0), (0.0625, 0.0, 0.0)]
        knee = [(0.0, 0.0, 0.0), (0.0625, 0.0, 0.0), (0.0, -0.125, 0.0)]
        xpr, out = self.convert(
            [mesh(thigh), mesh(knee, weights=[0.0, 0.5, 1.0])], build_doa2u_cat([(1, 6, 0), (2, 8, 1)]),
            base=build_base(SKELETON | {7: (0.0, -0.75, 0.0)}))
        joint, = fmt.read_joints(out, True)
        # The thigh's end and the knee's edge still meet, at DOA3's length.
        self.assertPoints([joint.runs[0][1]], [(0, -0.75, 0)])
        self.assertPoints([turn(fmt.DOA3_AXES[6], p) for p in points_of(xpr, 0)],
                          [(0, -0.75, 0), (0, -0.375, 0), (0.0625, 0, 0)])

    def test_a_joint_may_not_share_its_bone_with_an_object_listed_first(self):
        joint = build_joint(1, 7, 6, [(16, (0.0, -0.5, 0.0), [0])], SKELETON[7])
        cat = build_doa2u_cat([(1, 7, 0), (1, 7, 1)], joints=[joint])
        with self.assertRaisesRegex(CostumeError, "shares its bone"):
            self.convert([mesh(TRIANGLE)] * 2, cat)

    def test_the_wrist_uses_the_forearms_second_half(self):
        joints = [build_joint(1, 5, 24, [(16, (0.25, 0.0, 0.0), [0])], (0.25, 0.0, 0.0))]
        _, cat = self.convert([mesh(TRIANGLE)] * 2, build_doa2u_cat([(1, 5, 0)], joints=joints))
        section_at = u32(cat, 16)
        record = section_at + u32(cat, section_at)
        # Flag 1: DOA3 takes parent 19 as the left side only when it is set.
        self.assertEqual(tuple(cat[record + 8:record + 12]), (1, 5, 19, 1))

    def test_refuses_bad_joints(self):
        joint = build_joint(1, 7, 6, [(16, (0.0, -0.5, 0.0), [7])], SKELETON[7])
        with self.assertRaises(CostumeError):
            self.convert([mesh(TRIANGLE)] * 2, build_doa2u_cat([(1, 0, 0)], joints=[joint]))
        with self.assertRaisesRegex(CostumeError, "17 joints"):
            costume._write_joints([None] * 17)


class MaterialTest(CostumeCase):
    def block(self, xpr, index=0, number=0):
        return costume._doa3_blocks(fmt.parse_doa3(xpr)[index])[number]

    def colour(self, xpr, index=0, number=0):
        return struct.unpack_from("<f", self.block(xpr, index, number), 0x24)[0]

    def test_a_command_becomes_a_block(self):
        xpr, _ = self.convert(
            [mesh(TRIANGLE, [command(1, mode=1, flags=8 | 1, path=1, lighting=1)])],
            build_doa2u_cat([(1, 0, 0)]), textures=[b"a" * 0x80, b"b" * 0x80])
        block = self.block(xpr)
        self.assertEqual(u32(block, 8), 0x20001)
        self.assertEqual(u32(block, 0x20), costume.LIGHTING_MODES[1])
        self.assertEqual(u32(block, 0x68), 1)
        # The stage keeps its texture and mode, and says the alpha is used.
        self.assertEqual(struct.unpack_from("<4I", block, 0x6C), (1, 1, 1, 0x400))
        self.assertEqual(struct.unpack_from("<4I", xpr, 0x18), (2, 2, 1, 2))

    def test_the_textures_come_along(self):
        xpr, _ = self.convert([mesh(TRIANGLE, [command(1)])], build_doa2u_cat([(1, 0, 0)]),
                              textures=[b"a" * 0x80, b"b" * 0x80])
        entries, texels = fmt.bank_textures(xpr)
        self.assertEqual([u32(entry, 4) for entry in entries], [0, 0x80])
        self.assertEqual({u32(entry, 12) & 3 for entry in entries}, {2})
        self.assertEqual(texels, b"a" * 0x80 + b"b" * 0x80)
        with self.assertRaisesRegex(CostumeError, "names texture 1 of 1"):
            self.convert([mesh(TRIANGLE, [command(1)])], build_doa2u_cat([(1, 0, 0)]),
                         textures=[b"a" * 0x80])
        with self.assertRaisesRegex(CostumeError, "257 textures"):
            self.convert([mesh(TRIANGLE)], build_doa2u_cat([(1, 0, 0)]), textures=[b""] * 257)

    def test_files_larger_than_the_port_loads_are_refused(self):
        source = [mesh(TRIANGLE)], build_doa2u_cat([(1, 0, 0)])
        xpr, cat = self.convert(*source)
        for limit, size in (("MAX_XPR", len(xpr)), ("MAX_CAT", len(cat))):
            with mock.patch.object(costume, limit, size):
                self.convert(*source)
            with mock.patch.object(costume, limit, size - 1), \
                    self.assertRaisesRegex(CostumeError, "more than the port loads"):
                self.convert(*source)

    def test_a_texture_blended_over_itself_makes_room_for_the_others(self):
        def layers(*stages):
            single = command(0)
            words = b"".join(struct.pack("<4I", texture, 0, mode, 0x400) for texture, mode in stages)
            return (single[:4] + struct.pack("<I", 0x80 + len(words)) + single[8:0x64]
                    + struct.pack("<I", len(stages)) + single[0x68:0x70] + words + single[0x80:])

        def modes(*stages):
            xpr, _ = self.convert([mesh(TRIANGLE, [layers(*stages)])], build_doa2u_cat([(1, 0, 0)]),
                                  textures=[b"a" * 0x80, b"b" * 0x80])
            block = self.block(xpr)
            return [struct.unpack_from("<3I", block, 0x6C + 16 * n)[::2] for n in range(u32(block, 0x68))]
        none = costume.NO_TEXTURE
        self.assertEqual(modes((0, 3), (0, 4), (1, 4), (none, 5)), [(0, 3), (1, 4), (none, 5)])
        # With room for all of them, nothing changes.
        self.assertEqual(modes((0, 3), (0, 4), (none, 5)), [(0, 3), (0, 4), (none, 5)])
        with self.assertRaisesRegex(CostumeError, "a material has 4 textures"):
            modes((0, 3), (1, 4), (1, 4), (none, 5))

    def test_the_cat_overrides_colours(self):
        parts = [mesh(TRIANGLE, [command(tag=5), command(tag=6), command(tag=6)]),
                 mesh(TRIANGLE, [command(tag=5), command(tag=6)])]
        materials = [(1, 6, 0, 1, 2.0), (2, 6, 0, 1, 3.0), (3, 5, 0, 0, 4.0)]
        xpr, _ = self.convert(parts, build_doa2u_cat([(1, 0, 0), (1, 2, 1)], materials=materials))
        self.assertEqual([self.colour(xpr, 0, n) for n in range(3)], [4.0, 2.0, 3.0])
        self.assertEqual([self.colour(xpr, 1, n) for n in range(2)], [4.0, 0.25])

    def test_skin_takes_the_base_costumes_colours(self):
        parts = [mesh(TRIANGLE, [command(tag=9)]), mesh(TRIANGLE, [command(tag=9), command(tag=8)])]
        entries = [(1, 1, 0), (1, 0, 1)]
        xpr, _ = self.convert(parts, build_doa2u_cat(entries))
        self.assertEqual([self.colour(xpr), self.colour(xpr, 1), self.colour(xpr, 1, 1)],
                         [0.75, 0.75, 0.25])
        xpr, _ = self.convert(parts, build_doa2u_cat(entries, materials=[(3, 9, 0, 0, 0.5)]))
        self.assertEqual(self.colour(xpr), 0.5)


class SectionTest(CostumeCase):
    """What the conversion gives the physics and face modules, and takes from them."""

    OBJECTS = [mesh(TRIANGLE), mesh(TRIANGLE)]
    CAT = build_doa2u_cat([(1, 2, 0), (1, 2, 1)])

    def test_they_get_the_layout_and_supply_the_sections(self):
        with mock.patch.object(costume, "build_physics_section", return_value=(b"PHYSICS!", ["a strand"])) as physics, \
                mock.patch.object(costume, "build_face_section", return_value=(b"FACEFACE", ["a blink"])) as face, \
                self.assertLogs("doa2u_costume", "INFO") as logged:
            _, cat = self.convert(self.OBJECTS, self.CAT)
        self.assertTrue(cat[u32(cat, 8):].startswith(b"PHYSICS!"))
        self.assertTrue(cat[u32(cat, 12):].startswith(b"FACEFACE"))
        self.assertEqual([record.getMessage() for record in logged.records],
                         ["left out: a strand", "left out: a blink"])
        layout = physics.call_args.args[1]
        self.assertIs(layout, face.call_args.args[2])
        # Object 1 was joined to object 0, after its three vertices.
        self.assertEqual(layout.objects[1], fmt.ObjectLayout(0, 3, 3))
        self.assertPoints([layout.move[4](TRIANGLE[1])], [turn(fmt.TURNS[4], TRIANGLE[1])])

    def test_a_strands_link_objects_take_the_turn_it_names(self):
        rows = ((0, -1, 0), (1, 0, 0), (0, 0, 1))
        with mock.patch.object(costume, "link_object_turns", return_value={1: rows}):
            xpr, _ = self.convert(self.OBJECTS, build_doa2u_cat([(1, 2, 0)]))
        self.assertPoints(points_of(xpr, 1), [turn(rows, p) for p in TRIANGLE])

    def test_malformed_physics_is_a_costume_error(self):
        with self.assertRaisesRegex(CostumeError, "malformed costume"):
            self.convert(self.OBJECTS, build_doa2u_cat([(1, 2, 0)], physics=struct.pack("<3I", 1, 0x7000, 0xFF)))


class EntryTest(CostumeCase):
    def test_encrypted_and_plain_input_convert_the_same(self):
        bank, cat = build_doa2u([mesh(TRIANGLE)]), build_doa2u_cat([(1, 0, 0)])
        base = build_base()
        self.assertEqual(
            costume.convert_costume(encrypt(bank, 12, len(bank) - 12), encrypt(cat, 20, u32(cat, 16)), *base),
            costume.convert_costume(bank, cat, *base))

    def test_the_banks_layout(self):
        xpr, cat = self.convert([mesh(TRIANGLE)], build_doa2u_cat([(1, 0, 0)]))
        header = u32(xpr, 8)
        self.assertEqual((u32(xpr, 0), u32(xpr, 4), header % 0x800), (0x30525058, len(xpr), 0))
        record = u32(xpr, 0x28)
        self.assertEqual(u32(xpr, record + 0x14), header)
        x, y, z, radius = struct.unpack_from("<4f", xpr, record + 0x50)
        for point in TRIANGLE:
            self.assertLessEqual(math.dist(point, (x, y, z)), radius + 1e-6)
        self.assertEqual(struct.unpack_from("<2I", cat), (1, 0x14))


class StripCommandTest(unittest.TestCase):
    def triangles(self, strip):
        """Non-degenerate triangles of a strip, wound as the strip draws them."""
        out = []
        for i in range(len(strip) - 2):
            a, b, c = strip[i:i + 3]
            if len({a, b, c}) == 3:
                out.append((a, b, c) if i % 2 == 0 else (b, a, c))
        return out

    def test_commands_cover_the_list_and_keep_every_triangle(self):
        strip = list(range(150))
        words, commands = costume._strip_commands(strip)
        drawn = []
        for number, (_, size, start, count) in enumerate(commands):
            self.assertEqual(size, 0x40 + 0x20 * count)
            length = count + 2 if number == 0 else count + 4
            drawn += self.triangles(words[start:start + length])
        self.assertEqual(commands[-1][2] + commands[-1][3] + 4, len(words))
        self.assertEqual(sorted(drawn), sorted(self.triangles(strip)))

    def test_a_short_strip_is_one_command(self):
        words, commands = costume._strip_commands([0, 1, 2, 3])
        self.assertEqual(words, [0, 1, 2, 3])
        self.assertEqual(commands, [(0, 0x80, 0, 2)])


if __name__ == "__main__":
    unittest.main()
