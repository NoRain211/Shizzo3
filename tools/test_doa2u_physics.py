"""Tests for tools/doa2u_physics.py. Synthetic bytes only."""

import struct
import unittest

import doa2u_physics as physics

RECORD = physics.RECORD_SIZE
DESCRIPTOR = 0x14


def make_cat(entries, *, version=physics.DOA2U_CAT_VERSION):
    """Build a costume .cat whose section 1 holds ``entries``.

    ``entries`` is a list of ``(kind, bone)`` pairs; ``bone`` is written at
    descriptor +1. A kind of -2 points at the descriptor before it. Each
    positive entry gets its own 0x78-byte record after the table.
    """
    records = [bone for kind, bone in entries if kind != -2]
    table_length = physics.EFFECT_ENTRY_SIZE * (len(entries) + 1)
    body = bytearray(RECORD * len(records))
    descriptor_offsets = []
    for index, bone in enumerate(records):
        descriptor = index * RECORD + DESCRIPTOR
        descriptor_offsets.append(table_length + descriptor)
        body[descriptor] = 8
        body[descriptor + 1] = bone
        body[descriptor + 2] = index & 0xFF

    table = bytearray()
    record_index = 0
    last = 0
    for kind, _bone in entries:
        if kind == -2:
            offset = last
        else:
            offset = descriptor_offsets[record_index]
            record_index += 1
            last = offset
        table += struct.pack("<b3xI", kind, offset)
    table += struct.pack("<b3xI", physics.EFFECT_TERMINATOR, 0)
    assert len(table) == table_length

    section = bytes(table) + bytes(body)
    section_zero = bytes(12)
    first = 20
    second = first + len(section_zero)
    third = second + len(section)
    header = struct.pack("<IIIII", version, first, second, third, third)
    return header + section_zero + section


def section_of(cat):
    offsets = physics.section_offsets(cat)
    return cat[offsets[1]:offsets[2]]


class DecryptTest(unittest.TestCase):
    # A synthetic ciphertext and its plaintext for version word 0xdeadbeef.
    CIPHER = bytes.fromhex(
        "efbeadde14000000200000004000000060000000"
        "1ab8c62ad651feee045d5fd9fd3b884584242c8bf1c8dbd8116e9ff0815ed4"
        "8a2f764e27b2432a9b2379fee6a1f86a1be2b41b5959c3dab04391209b1193"
        "4ea3a2699d63d57cec35e0b4b8b1768c1fd78d416b60463ac2e62ae3de2993"
        "9488a8"
    )
    PLAIN = bytes.fromhex(
        "2000000014000000200000004000000060000000"
        "030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5"
        "dce3eaf1f8ff060d141b222930373e454c535a61686f767d848b9299a0a7ae"
        "b5bcc3cad1d8dfe6edf4fb020910171e252c333a41484f565d646b72798087"
        "8e959c"
    )

    def test_known_keystream(self):
        self.assertEqual(physics.decrypt_cat(self.CIPHER), self.PLAIN)

    def test_plain_cat_is_left_alone(self):
        self.assertIs(physics.plain_cat(self.PLAIN), self.PLAIN)
        self.assertEqual(physics.plain_cat(self.CIPHER), self.PLAIN)


class SectionTest(unittest.TestCase):
    def test_section_offsets(self):
        cat = make_cat([(1, 1)])
        end = 32 + physics.EFFECT_ENTRY_SIZE * 2 + RECORD
        self.assertEqual(physics.section_offsets(cat), (20, 32, end, end))

    def test_offsets_must_ascend(self):
        bad = bytearray(make_cat([(1, 1)]))
        struct.pack_into("<I", bad, 8, 0xFFFF)
        with self.assertRaises(physics.PhysicsError):
            physics.section_offsets(bytes(bad))

    def test_table_needs_a_terminator(self):
        section = struct.pack("<b3xI", 1, 0)
        with self.assertRaises(physics.PhysicsError):
            physics.read_effect_table(section)

    def test_table_reads_kinds_and_offsets(self):
        cat = make_cat([(1, 1), (3, 2), (5, 1)])
        entries = physics.read_effect_table(section_of(cat))
        table_length = physics.EFFECT_ENTRY_SIZE * 4
        self.assertEqual([entry.kind for entry in entries], [1, 3, 5])
        self.assertEqual(
            [entry.offset for entry in entries],
            [table_length + DESCRIPTOR, table_length + RECORD + DESCRIPTOR,
             table_length + RECORD * 2 + DESCRIPTOR],
        )


class ConvertTest(unittest.TestCase):
    def test_portable_kinds_survive(self):
        cat = make_cat([(0, 1), (1, 1), (2, 1), (3, 1), (5, 1), (-5, 1), (-6, 1)])
        result = physics.convert_physics(cat)
        self.assertEqual([entry.kind for entry in result.kept], [0, 1, 2, 3, 5, -5, -6])
        self.assertEqual(result.dropped, ())
        self.assertEqual(result.section, section_of(cat))

    def test_unknown_kinds_are_dropped_with_their_passes(self):
        cat = make_cat([(1, 1), (7, 1), (-2, 0), (9, 1), (2, 1)])
        result = physics.convert_physics(cat)
        self.assertEqual([entry.kind for entry in result.kept], [1, 2])
        self.assertEqual([entry.kind for entry in result.dropped], [7, -2, 9])

    def test_second_pass_limits(self):
        cat = make_cat([(1, 1)] + [(-2, 0)] * 6)
        result = physics.convert_physics(cat)
        self.assertEqual([entry.kind for entry in result.kept], [1] + [-2] * 4)
        self.assertEqual([entry.kind for entry in result.dropped], [-2, -2])

    def test_per_kind_capacity(self):
        cat = make_cat([(3, 1), (3, 1), (3, 1)])
        result = physics.convert_physics(cat)
        kept = sum(1 for entry in result.kept if entry.kind == 3)
        self.assertEqual(kept, physics.KIND_CAPACITY[3])
        self.assertEqual(len(result.dropped), 1)

    def test_layout_is_preserved(self):
        entries = [(1, 1), (7, 1), (2, 1)]
        cat = make_cat(entries)
        source = section_of(cat)
        result = physics.convert_physics(cat)
        table_length = physics.EFFECT_ENTRY_SIZE * (len(entries) + 1)
        self.assertEqual(len(result.section), len(source))
        self.assertEqual(result.section[table_length:], source[table_length:])
        # Records keep their section-relative offsets.
        self.assertEqual(
            [entry.offset for entry in result.kept],
            [entry.offset for entry in physics.read_effect_table(source) if entry.kind != 7],
        )

    def test_bone_map_renumbers_strands_once(self):
        cat = make_cat([(1, 2), (-2, 0), (3, 1), (1, 0x80)])
        result = physics.convert_physics(cat, bone_map={2: 9, 1: 7})
        section = result.section
        entries = physics.read_effect_table(section)
        self.assertEqual(section[entries[0].offset + 1], 9)
        self.assertEqual(section[entries[2].offset + 1], 1)  # kind 3 keeps its bytes
        self.assertEqual(section[entries[3].offset + 1], 0x80)  # shared matrix table
        self.assertEqual(result.bone_map, {2: 9, 1: 7})

    def test_bone_map_rejects_shared_slots(self):
        cat = make_cat([(1, 1)])
        with self.assertRaises(physics.PhysicsError):
            physics.convert_physics(cat, bone_map={1: physics.BONE_SLOT_SHARED})

    def test_encrypted_input(self):
        plain = make_cat([(1, 1)])
        cipher = bytearray(plain)
        version = 0x11223344
        struct.pack_into("<I", cipher, 0, version)
        offsets = physics.section_offsets(plain)
        size = offsets[3]
        stream = physics._mt19937(version ^ 0x20)
        words = min(size // 4, (len(cipher) - 20) // 4)
        for word in range(words):
            position = 20 + word * 4
            key = (next(stream) + 0x31415926) & 0xFFFFFFFF
            value = struct.unpack_from("<I", cipher, position)[0]
            struct.pack_into("<I", cipher, position, value ^ key)
        self.assertEqual(
            physics.convert_physics(bytes(cipher)).section,
            physics.convert_physics(plain).section,
        )

    def test_rejects_other_versions(self):
        cat = make_cat([(1, 1)], version=1)
        with self.assertRaises(physics.PhysicsError):
            physics.convert_physics(cat)

    def test_rejects_record_past_the_section(self):
        cat = bytearray(make_cat([(1, 1)]))
        offsets = physics.section_offsets(bytes(cat))
        struct.pack_into("<I", cat, offsets[1] + 4, 0xFFFF)
        with self.assertRaises(physics.PhysicsError):
            physics.convert_physics(bytes(cat))


class CountTest(unittest.TestCase):
    def test_effect_kind_counts(self):
        cat = make_cat([(1, 1), (1, 2), (-2, 0), (3, 1)])
        self.assertEqual(physics.effect_kind_counts(cat), {1: 2, -2: 1, 3: 1})


if __name__ == "__main__":
    unittest.main()
