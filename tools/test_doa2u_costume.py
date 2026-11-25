"""Tests for tools/doa2u_costume.py, on synthetic bytes only."""

import re
import struct
import tempfile
import unittest
from unittest import mock
from pathlib import Path

import doa2u_costume as costume


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def build_afs(files):
    """A minimal AFS archive holding ``{name: bytes}``."""
    names = list(files)
    header = b"AFS\0" + struct.pack("<I", len(names))
    data_start = len(header) + 8 * len(names) + 8
    body = bytearray()
    entries = []
    for name in names:
        data = files[name]
        entries.append((data_start + len(body), len(data)))
        body += data
        body += b"\0" * (-len(data) % 4)
    name_table = b"".join(name.encode("latin-1").ljust(32, b"\0") + b"\0" * 16 for name in names)
    link = struct.pack("<II", data_start + len(body), len(name_table))
    index = [struct.pack("<II", o, s) for o, s in entries]
    return header + b"".join(index) + link + bytes(body) + name_table


COMMAND_SIZE = 0x90


def doa2u_command(texture, first, triangles, lighting=3, flags=0):
    """One DOA2U material command: a white material, one stage, one strip range."""
    command = bytearray(COMMAND_SIZE)
    struct.pack_into("<3I", command, 0, 0x80000000, COMMAND_SIZE, 0)
    struct.pack_into("<I", command, 0x0C, flags)
    struct.pack_into("<4f", command, 0x20, 1.0, 1.0, 1.0, 1.0)
    struct.pack_into("<2I", command, 0x64, 1, lighting)
    struct.pack_into("<4I", command, 0x70, texture, 0, 0, 0x400)
    struct.pack_into("<4I", command, 0x80, 0x20, first, triangles, 2)
    return bytes(command)


def build_doa2u(objects, textures=(), commands=None):
    """A synthetic DOA2U generation XPR.

    ``objects`` is a list of ``(weights, vertex_count, index_count)``; records and
    index lists are interleaved, then all vertex data follows the model, then
    the resource table and the ``textures`` (``(format word, texels)``).  Each
    object draws its whole list with texture ``index`` unless ``commands``
    gives its material commands.
    """
    count = len(objects)
    header_end = 0x140
    table_end = costume.OBJECT_TABLE + 4 * count
    cursor = max(header_end, table_end)
    layout = []
    index_blobs = []
    for number, (weights, vertex_count, index_count) in enumerate(objects):
        record_start = cursor
        own = (commands or {}).get(number) or [doa2u_command(number, 0, max(index_count - 2, 0))]
        index_offset = record_start + costume.DOA2U_COMMANDS + sum(map(len, own)) + 8
        blob = struct.pack(f"<{index_count}H", *[i % max(vertex_count, 1) for i in range(index_count)])
        layout.append({"record": record_start, "index": index_offset, "weights": weights,
                       "vertices": vertex_count, "indices": index_count, "vertex": 0,
                       "commands": b"".join(own)})
        index_blobs.append(blob)
        cursor = index_offset + len(blob)
    cursor += -cursor % 4
    vertex_blobs = []
    for entry in layout:
        stride = costume.DOA3_VERTEX_STRIDE + 4 * entry["weights"]
        data = bytearray()
        for index in range(entry["vertices"]):
            data += struct.pack("<3f", index * 0.5, 1.0, 2.0)
            data += struct.pack(f"<{entry['weights']}f", *([0.5] * entry["weights"]))
            data += struct.pack("<3f", 0.0, 1.0, 0.0)
            data += struct.pack("<2f", index / 10.0, 0.0)
        assert len(data) == entry["vertices"] * stride
        entry["vertex"] = cursor
        vertex_blobs.append(bytes(data))
        cursor += len(data)
    cursor += -cursor % 4
    table = cursor
    header = table + 12 + 20 * len(textures) + 4
    header += -header % costume.TEXTURE_ALIGN
    texture_offsets = []
    cursor = header
    for _, texels in textures:
        texture_offsets.append(cursor - header)
        cursor += len(texels) + -len(texels) % costume.TEXTURE_ALIGN
    out = bytearray(cursor)
    out[0:4] = b"XPR0"
    struct.pack_into("<II", out, 4, cursor, header)
    struct.pack_into("<I", out, 0x0C, 0x80000000)
    struct.pack_into("<I", out, 0x10, table)
    struct.pack_into("<3I", out, table, costume.VERTEX_TABLE_TAG, 0, 0)
    for number, (fmt, texels) in enumerate(textures):
        struct.pack_into("<5I", out, table + 12 + 20 * number,
                         0x00040001, texture_offsets[number], 0, fmt, 0)
        out[header + texture_offsets[number]:header + texture_offsets[number] + len(texels)] = texels
    struct.pack_into("<I", out, table + 12 + 20 * len(textures), 0xFFFFFFFF)
    out[0x14:0x18] = b"MDL\0"
    struct.pack_into("<III", out, 0x18, count, 4, 0)
    struct.pack_into("<II", out, 0x24, count, header_end - 0x14)
    for index, entry in enumerate(layout):
        start = entry["record"]
        struct.pack_into("<I", out, costume.OBJECT_TABLE + 4 * index, start)
        out[start:start + 4] = b"OBJ\0"
        struct.pack_into("<I", out, start + 4, entry["weights"])
        struct.pack_into("<I", out, start + 8, 4)
        struct.pack_into("<I", out, start + 0x0C, entry["indices"])
        struct.pack_into("<f", out, start + 0x14, 1.0)
        struct.pack_into("<I", out, start + 0x20, entry["vertices"])
        struct.pack_into("<I", out, start + 0x24, entry["vertex"])
        struct.pack_into("<I", out, start + 0x28, entry["indices"])
        struct.pack_into("<I", out, start + 0x2C, entry["index"])
        commands_at = start + costume.DOA2U_COMMANDS
        out[commands_at:commands_at + len(entry["commands"])] = entry["commands"]
        out[entry["index"] - 8:entry["index"]] = costume.RECORD_TRAILER
        out[entry["index"]:entry["index"] + len(index_blobs[index])] = index_blobs[index]
        out[entry["vertex"]:entry["vertex"] + len(vertex_blobs[index])] = vertex_blobs[index]
    return bytes(out)


def build_doa3(objects):
    """A synthetic DOA3 generation XPR with records and index lists interleaved."""
    count = len(objects)
    header_end = 0x140
    table_end = costume.OBJECT_TABLE + 4 * count
    cursor = max(header_end, table_end)
    records = []
    for vertex_count, index_count in objects:
        record_start = cursor
        index_offset = record_start + 0x60
        records.append((record_start, index_offset, vertex_count, index_count))
        cursor = index_offset + 2 * index_count
    cursor += -cursor % 4
    vertex_base = cursor
    cursor += 0x20 * sum(vertex_count for vertex_count, _ in objects)
    total = cursor
    out = bytearray(total)
    out[0:4] = b"XPR0"
    struct.pack_into("<II", out, 4, total, header_end)
    struct.pack_into("<I", out, 0x0C, 0x80000000)
    struct.pack_into("<I", out, 0x10, total - 0x14)
    out[0x14:0x18] = b"MDL\0"
    struct.pack_into("<III", out, 0x18, count, 2, 1)
    struct.pack_into("<II", out, 0x24, count, header_end - 0x14)
    vertex_offset = vertex_base
    for index, (record_start, index_offset, vertex_count, index_count) in enumerate(records):
        struct.pack_into("<I", out, costume.OBJECT_TABLE + 4 * index, record_start)
        out[record_start:record_start + 4] = b"OBJ\0"
        struct.pack_into("<I", out, record_start + 0x0C, vertex_count << 16)
        struct.pack_into("<I", out, record_start + 0x10, vertex_count)
        struct.pack_into("<I", out, record_start + 0x14, vertex_offset)
        struct.pack_into("<I", out, record_start + 0x18, index_count)
        struct.pack_into("<I", out, record_start + 0x1C, index_offset)
        struct.pack_into("<I", out, record_start + 0x28, 0x12345678)
        for position in range(index_count):
            struct.pack_into("<H", out, index_offset + 2 * position, position % max(vertex_count, 1))
        for position in range(vertex_count):
            struct.pack_into("<3f", out, vertex_offset + 0x20 * position, 9.0, 9.0, 9.0)
        vertex_offset += 0x20 * vertex_count
    return bytes(out)


def build_doa3_growable(objects):
    """A synthetic DOA3 XPR laid out like a retail bank.

    Records and index lists are packed inside the header, the resource table
    follows them with one vertex-buffer entry per slot plus a spare, and the
    vertex data sits past the header, which is where growth appends.
    ``objects`` is a list of ``(vertex_count, index_count)``.
    """
    count = len(objects)
    table_end = costume.OBJECT_TABLE + 4 * count
    header_end = max(0x140, table_end)
    cursor = header_end
    # One material block with one texture stage and one strip command, then the
    # record trailer: 0x60 + 4 * (29 + 4 + 4) + 8 bytes.
    record_size = 0x60 + 4 * 37 + 8
    records = []
    for vertex_count, index_count in objects:
        record_start = cursor
        index_offset = record_start + record_size
        records.append((record_start, index_offset, vertex_count, index_count))
        cursor = index_offset + 2 * index_count
        cursor += -cursor % 4
    table = cursor
    cursor += 4 * 5 + 12 * (count + 1)
    header = cursor
    out = bytearray(header + 0x20 * sum(vertex_count for vertex_count, _ in objects))
    out[0:4] = b"XPR0"
    struct.pack_into("<II", out, 4, len(out), header)
    struct.pack_into("<I", out, 0x0C, 0x80000000)
    struct.pack_into("<I", out, 0x10, table)
    # The spare entry, then one vertex-buffer entry per slot.
    struct.pack_into("<III", out, table + 20, costume.VERTEX_TABLE_TAG, 0, 0)
    out[0x14:0x18] = b"MDL\0"
    struct.pack_into("<III", out, 0x18, count, 2, 1)
    struct.pack_into("<II", out, 0x24, count, header_end - 0x14)
    vertex_offset = header
    for index, (record_start, index_offset, vertex_count, index_count) in enumerate(records):
        struct.pack_into("<I", out, costume.OBJECT_TABLE + 4 * index, record_start)
        out[record_start:record_start + 4] = b"OBJ\0"
        struct.pack_into("<I", out, record_start + 0x0C, vertex_count)
        struct.pack_into("<I", out, record_start + 0x10, vertex_count)
        struct.pack_into("<I", out, record_start + 0x14, vertex_offset)
        struct.pack_into("<I", out, record_start + 0x18, index_count)
        struct.pack_into("<I", out, record_start + 0x1C, index_offset)
        block = record_start + 0x60
        triangles = max(index_count - 2, 0)
        struct.pack_into("<II", out, block, 0x80000000, 37)
        struct.pack_into("<I", out, block + 0x68, 1)
        struct.pack_into("<I", out, block + 0x7C, 1)
        struct.pack_into("<4I", out, block + 0x80, 0, 0x40 + 0x20 * triangles, 0, triangles)
        struct.pack_into("<II", out, block + 4 * 37, 0, 0x12345678)
        for position in range(index_count):
            struct.pack_into("<H", out, index_offset + 2 * position, position % max(vertex_count, 1))
        for position in range(vertex_count):
            struct.pack_into("<3f", out, vertex_offset + 0x20 * position, 9.0, 9.0, 9.0)
        struct.pack_into("<III", out, table + 20 + 12 * (index + 1),
                         costume.VERTEX_TABLE_TAG, vertex_offset - header, 0)
        vertex_offset += 0x20 * vertex_count
    return bytes(out)


class MtStreamTest(unittest.TestCase):
    def test_seed_5489_first_outputs(self):
        generator = costume.MT19937(5489)
        self.assertEqual(generator.next_u32(), 3499211612)
        self.assertEqual(generator.next_u32(), 581869302)
        self.assertEqual(generator.next_u32(), 3890346734)
        self.assertEqual(generator.next_u32(), 3586334585)

    def test_seed_5489_thousandth_output(self):
        generator = costume.MT19937(5489)
        for _ in range(9999):
            generator.next_u32()
        self.assertEqual(generator.next_u32(), 4123659995)


class DecryptTest(unittest.TestCase):
    def test_plaintext_xpr_is_left_alone(self):
        bank = build_doa3([(3, 6)])
        self.assertEqual(costume.decrypt_xpr(bank), bank)

    def test_xpr_round_trip(self):
        bank = build_doa3([(3, 6), (2, 3)])
        sealed = costume.encrypt_xpr(bank, seed=0x1234)
        self.assertNotEqual(u32(sealed, 0), costume.XPR_MAGIC)
        self.assertEqual(u32(sealed, 4), len(bank))
        self.assertEqual(costume.decrypt_xpr(sealed), bank)

    def test_cat_round_trip(self):
        cat = bytearray(0x40)
        struct.pack_into("<I", cat, 0, costume.CAT_MAGIC)
        # Section offsets: the sections start at 20; the decryptor takes the
        # size from the last nonzero word, which is the fourth one here.
        struct.pack_into("<IIII", cat, 4, 20, 32, 48, 16)
        for offset in range(0x14, 0x40, 4):
            struct.pack_into("<I", cat, offset, offset)
        sealed = costume.encrypt_cat(bytes(cat), seed=7)
        self.assertNotEqual(u32(sealed, 0), costume.CAT_MAGIC)
        self.assertEqual(costume.decrypt_cat(sealed), bytes(cat))

    def test_cat_decrypts_from_its_largest_offset(self):
        cat = bytearray(0x40)
        struct.pack_into("<I", cat, 0, costume.CAT_MAGIC)
        struct.pack_into("<IIII", cat, 4, 0x14, 0, 0, 0x10)
        sealed = costume.encrypt_cat(bytes(cat), seed=3)
        recovered = costume.decrypt_cat(sealed)
        self.assertEqual(recovered[20:0x30], bytes(cat)[20:0x30])
        self.assertEqual(recovered[0x30:], bytes(sealed)[0x30:])

    def test_a_doa3_cat_is_left_alone(self):
        # A DOA2U disc also ships DOA3-generation cats (its char_doa3 data):
        # version 1, section A at the first offset, starting with 0x100.
        sections = [0x14 + 8 * step for step in range(4)]
        cat = bytearray(0x40)
        struct.pack_into("<IIIII", cat, 0, 1, *sections)
        struct.pack_into("<I", cat, 0x14, 0x100)
        for offset in range(0x18, 0x40, 4):
            struct.pack_into("<I", cat, offset, offset)
        self.assertTrue(costume.is_doa3_cat(bytes(cat)))
        self.assertEqual(costume.decrypt_cat(bytes(cat)), bytes(cat))
        # A DOA2U cat is not mistaken for one, even before it is decrypted.
        own = bytearray(0x40)
        struct.pack_into("<IIIII", own, 0, 0x5EED1234, *sections)
        self.assertFalse(costume.is_doa3_cat(bytes(own)))

    def test_rejects_a_size_past_the_file(self):
        bogus = bytearray(b"XPR0" + struct.pack("<I", 0x1000))
        bogus[0:4] = struct.pack("<I", 0xDEADBEEF)
        with self.assertRaises(costume.CostumeError):
            costume.decrypt_xpr(bytes(bogus))


class AfsTest(unittest.TestCase):
    def test_reads_names_and_entries(self):
        archive = build_afs({"kas00.xpr": b"first-bank", "kas00.cat": b"second"})
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "datahdd2.afs"
            path.write_bytes(archive)
            afs = costume.Afs.open(path)
        self.assertEqual(afs.names[:2], ["kas00.xpr", "kas00.cat"])
        self.assertEqual(afs.read("kas00.xpr"), b"first-bank")
        self.assertEqual(afs.read("kas00.cat"), b"second")

    def test_missing_name_raises(self):
        archive = build_afs({"kas00.xpr": b"bank"})
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "datadvd.afs"
            path.write_bytes(archive)
            afs = costume.Afs.open(path)
        with self.assertRaises(costume.CostumeError):
            afs.read("kas01.xpr")


class ParseTest(unittest.TestCase):
    def test_doa2u_objects(self):
        model = costume.parse_doa2u(build_doa2u([(0, 4, 12), (2, 3, 6)]))
        self.assertEqual(model.object_count, 2)
        self.assertEqual(len(model.objects), 2)
        first, second = model.objects
        self.assertEqual((first.weights, first.vertex_count, first.index_count), (0, 4, 12))
        self.assertEqual(len(first.vertices), 4 * 0x20)
        self.assertEqual(len(first.indices), 24)
        self.assertEqual((second.weights, second.vertex_count), (2, 3))
        self.assertEqual(len(second.vertices), 3 * 0x28)

    def test_doa3_split_and_interleaving(self):
        model = costume.parse_doa3(build_doa3([(4, 12), (2, 6)]))
        first, second = model.objects
        self.assertEqual(first.split, (4, 0))
        self.assertEqual(first.vertex_count, 4)
        self.assertEqual(first.record_end, first.index_offset)
        self.assertGreaterEqual(second.record_start, first.index_offset + 2 * first.index_count)

    def test_rejects_a_record_without_its_tag(self):
        bank = bytearray(build_doa3([(4, 12)]))
        bank[0x140:0x144] = b"XXX\0"
        with self.assertRaises(costume.CostumeError):
            costume.parse_doa3(bytes(bank))


class RepackTest(unittest.TestCase):
    def test_drops_explicit_weights(self):
        vertex = bytearray()
        vertex += struct.pack("<3f", 1.0, 2.0, 3.0)
        vertex += struct.pack("<2f", 0.25, 0.75)
        vertex += struct.pack("<3f", 0.0, 1.0, 0.0)
        vertex += struct.pack("<2f", 0.5, 0.5)
        packed = costume._repack_vertices(bytes(vertex), 2)
        self.assertEqual(len(packed), costume.DOA3_VERTEX_STRIDE)
        self.assertEqual(struct.unpack_from("<3f", packed, 0), (1.0, 2.0, 3.0))
        self.assertEqual(struct.unpack_from("<3f", packed, 12), (0.0, 1.0, 0.0))
        self.assertEqual(struct.unpack_from("<2f", packed, 24), (0.5, 0.5))


class ConvertTest(unittest.TestCase):
    def test_places_geometry_and_updates_records(self):
        source = build_doa2u([(0, 4, 12), (1, 2, 3)])
        base = build_doa3([(10, 30), (6, 18)])
        converted, report = costume.convert(source, base)
        self.assertEqual(report["objects"], 2)
        self.assertEqual(report["placed"], 2)
        model = costume.parse_doa3(converted)
        counts = sorted(obj.vertex_count for obj in model.objects)
        self.assertEqual(counts, [2, 4])
        for obj in model.objects:
            self.assertEqual(obj.split, (obj.vertex_count, 0))
            self.assertEqual(len(obj.vertices), obj.vertex_count * 0x20)
            self.assertEqual(len(obj.indices), 2 * obj.index_count)
            for value in struct.unpack(f"<{obj.index_count}H", obj.indices):
                self.assertLess(value, obj.vertex_count)

    def test_leaves_a_too_large_object_out(self):
        source = build_doa2u([(0, 12, 36)])
        base = build_doa3([(4, 12)])
        converted, report = costume.convert(source, base)
        self.assertEqual(report["placed"], 0)
        self.assertEqual(converted, base)

    def test_does_not_write_into_a_neighbouring_record(self):
        source = build_doa2u([(0, 4, 12), (0, 4, 12)])
        base = build_doa3([(8, 24), (8, 24)])
        converted, _ = costume.convert(source, base)
        model = costume.parse_doa3(converted)
        for obj in model.objects:
            self.assertEqual(obj.index_offset - obj.record_start, 0x60)

    def test_geometry_only_keeps_counts_and_replaces_vertices(self):
        source = build_doa2u([(0, 4, 12), (1, 2, 3)])
        base = build_doa3([(6, 18), (5, 15)])
        before = costume.parse_doa3(base)
        converted, report = costume.convert(source, base, geometry_only=True)
        after = costume.parse_doa3(converted)
        self.assertEqual(report["placed"], 2)
        for old, new in zip(before.objects, after.objects):
            self.assertEqual((old.vertex_count, old.index_count, old.split),
                             (new.vertex_count, new.index_count, new.split))
            self.assertEqual(old.vertex_offset, new.vertex_offset)
        first = costume.parse_doa2u(source).objects[0]
        self.assertEqual(after.objects[0].vertices[:4 * 0x20], first.vertices)
        # The reference object keeps its own vertices past the converted ones.
        self.assertEqual(after.objects[0].vertices[4 * 0x20:],
                         before.objects[0].vertices[4 * 0x20:])


class BonePlacementTest(unittest.TestCase):
    def tables(self):
        return costume.BoneTables(
            doa2u_objects={0: 3, 1: 4},
            doa3_objects={0: 4, 1: 3},
            bones={3: 3, 4: 4},
        )

    def test_places_each_object_in_the_slot_of_its_bone(self):
        source = build_doa2u([(0, 4, 6), (0, 2, 3)])
        base = build_doa3([(8, 8), (8, 8)])
        converted, report = costume.convert(source, base, tables=self.tables())
        self.assertEqual(report["placed"], 2)
        self.assertEqual(report["missing"], [])
        model = costume.parse_doa3(converted)
        # Source object 0 is bone 3, which is reference slot 1.
        self.assertEqual(struct.unpack_from("<3f", model.objects[1].vertices, 0), (0.0, 1.0, 2.0))
        self.assertEqual(struct.unpack_from("<3f", model.objects[1].vertices, 0x20), (0.5, 1.0, 2.0))
        # Source object 1 is bone 4, which is reference slot 0.
        self.assertEqual(struct.unpack_from("<3f", model.objects[0].vertices, 0), (0.0, 1.0, 2.0))
        self.assertEqual(struct.unpack_from("<3f", model.objects[0].vertices, 0x20), (0.5, 1.0, 2.0))
        # Counts stay the reference's.
        for obj in model.objects:
            self.assertEqual(obj.vertex_count, 8)
            self.assertEqual(obj.index_count, 8)

    def test_merges_two_objects_into_one_slot(self):
        tables = costume.BoneTables(doa2u_objects={0: 7, 1: 7},
                                    doa3_objects={0: 7}, bones={7: 7})
        source = build_doa2u([(0, 3, 3), (0, 2, 3)])
        base = build_doa3([(8, 8)])
        converted, report = costume.convert(source, base, tables=tables)
        self.assertEqual(report["placed"], 2)
        model = costume.parse_doa3(converted)
        slot = model.objects[0]
        self.assertEqual(struct.unpack_from("<3f", slot.vertices, 3 * 0x20), (0.0, 1.0, 2.0))
        self.assertEqual(struct.unpack_from("<3f", slot.vertices, 4 * 0x20), (0.5, 1.0, 2.0))
        self.assertEqual(list(struct.unpack_from("<6H", slot.indices)), [0, 1, 2, 3, 4, 3])
        # The rest of the reference index list is padded with degenerate fans.
        self.assertEqual(list(struct.unpack_from("<2H", slot.indices, 12)), [0, 0])

    def test_keeps_an_object_that_does_not_fit_out_of_the_slot(self):
        tables = costume.BoneTables(doa2u_objects={0: 7, 1: 7},
                                    doa3_objects={0: 7}, bones={7: 7})
        source = build_doa2u([(0, 6, 12), (0, 6, 12)])
        base = build_doa3([(8, 16)])
        converted, report = costume.convert(source, base, tables=tables)
        self.assertEqual(report["placed"], 1)
        self.assertEqual(report["missing"], [1])
        model = costume.parse_doa3(converted)
        self.assertEqual(list(struct.unpack_from("<3H", model.objects[0].indices)), [0, 1, 2])

    def test_reports_an_object_with_no_bone(self):
        tables = costume.BoneTables(doa2u_objects={0: 3}, doa3_objects={0: 3}, bones={3: 3})
        source = build_doa2u([(0, 3, 3), (0, 3, 3)])
        base = build_doa3([(8, 8)])
        _, report = costume.convert(source, base, tables=tables)
        self.assertEqual(report["unmapped"], [1])

    def test_knee_caps_ride_their_own_shins(self):
        self.assertEqual(costume.KASUMI.bone_for(6), costume.KASUMI.bone_for(26))
        self.assertEqual(costume.KASUMI.bone_for(9), costume.KASUMI.bone_for(38))

    def test_weld_joints_rewrites_the_slot_item(self):
        # Two vertices: the first weighted to its own bone, the second to the parent.
        doa2u = costume.Object(index=6, weights=1, vertex_count=2, vertices=(
            struct.pack("<3ff3f2f", 0, 0, 0, 1.0, 0, 1, 0, 0, 0)
            + struct.pack("<3ff3f2f", 0, 0, 0, 0.0, 0, 1, 0, 0, 0)))
        slot_vertices = (bytes(32) * 3 + struct.pack("<3f3f2f", 0.1, 0.2, 0.3, 0, 0, 1, 0, 0)
                         + struct.pack("<3f3f2f", 0.4, 0.5, 0.06, 1, 0, 0, 0, 0))
        slot = costume.Object(index=17, vertex_count=5, vertices=slot_vertices)
        section, record, header = 0x20, 0x40, 0x60
        cat = bytearray(header + 160)
        struct.pack_into("<I", cat, 0x10, section)
        struct.pack_into("<2I", cat, section, record - section, 0)
        struct.pack_into("<2I", cat, record, 0, header - section)
        cat[record + 8] = 18
        cat[header:header + 4] = b"HEAD"
        tables = costume.BoneTables({}, {}, {}, welds={17: (6, 0.4)})
        with mock.patch.object(costume, "parse_doa2u", return_value=costume.Model(1, 0, 0, 0, [doa2u])),                 mock.patch.object(costume, "parse_doa3", return_value=costume.Model(1, 0, 0, 0, [slot])):
            out = costume.weld_joints(bytes(cat), b"", b"", tables)
        listing, data = (section + u32(out, record), section + u32(out, record + 4))
        self.assertEqual(out[data:data + 4], b"HEAD")
        self.assertEqual(struct.unpack_from("<5I", out, listing),
                         (0x10, 4 * 32, 0xFFFFFFFF, 0xFFFFFFFF, 0))
        row = struct.unpack_from("<8f", out, data + 160)
        for got, want in zip(row, (-0.4, 0.5, 0.34, 1, -1, 0, 0, 0)):
            self.assertAlmostEqual(got, want, places=6)

    def test_tables_round_trip_through_json(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "bones.json"
            path.write_text('{"doa2u_objects": {"0": 3}, "doa3_objects": {"1": 3}, '
                            '"bones": {"3": 5}}', encoding="utf-8")
            tables = costume.BoneTables.load(path)
        self.assertEqual(tables.doa2u_objects, {0: 3})
        self.assertEqual(tables.doa3_objects, {1: 3})
        self.assertEqual(tables.bones, {3: 5})
        self.assertEqual(tables.bone_for(0), 5)
        self.assertIsNone(tables.bone_for(9))


class PhysicsSectionTest(unittest.TestCase):
    def test_attaching_points_the_section_one_word_at_the_section(self):
        base = bytearray(0x40)
        struct.pack_into("<IIIII", base, 0, 1, 20, 32, 48, 56)
        section = b"\xff\0\0\0\0\0\0\0"
        cat = costume.attach_physics(bytes(base), section)
        # Section 1 (the soft-body table) starts at the header word at 8; the
        # word at 4 is section 0, the part table, and must stay.
        self.assertEqual(struct.unpack_from("<I", cat, 8)[0], 0x40)
        self.assertEqual(cat[:8], bytes(base)[:8])
        self.assertEqual(cat[0x0c:0x40], bytes(base)[0x0c:0x40])
        self.assertEqual(cat[0x40:], section)

    def test_an_empty_section_drops_every_record(self):
        self.assertEqual(costume.empty_physics_section(), b"\xff\0\0\0\0\0\0\0")

    def test_dropping_face_animation_empties_the_callback_table(self):
        cat = bytearray(0x60)
        struct.pack_into("<5I", cat, 0, 1, 0x14, 0x18, 0x20, 0x58)
        cat[0x20:0x24] = b"LNK\0"
        struct.pack_into("<I", cat, 0x30, 0x20)
        struct.pack_into("<3i", cat, 0x40, 2, 0x28, -1)
        dropped = costume.drop_face_animation(bytes(cat))
        self.assertEqual(u32(dropped, 0x40), 0)
        self.assertEqual(dropped[:0x40], bytes(cat)[:0x40])
        self.assertEqual(dropped[0x44:], bytes(cat)[0x44:])

    def test_dropping_joint_welds_disables_item_vertex_lists(self):
        cat = bytearray(0x100)
        struct.pack_into("<5I", cat, 0, 1, 20, 24, 28, 0x20)
        struct.pack_into("<3I", cat, 0x20, 0x40, 0x80, 0)
        for record, flags, weld in ((0x60, 0xF0 | 1, 0xC0), (0xA0, 1 << 5, 0xD0)):
            struct.pack_into("<I", cat, record, weld)
            cat[record + 0x0B] = flags
            struct.pack_into("<I", cat, 0x20 + weld, 0x10)
        dropped = costume.drop_joint_welds(bytes(cat))
        self.assertEqual(u32(dropped, 0xE0), 0)
        self.assertEqual(u32(dropped, 0xF0), 0)
        self.assertEqual(dropped[0x6B], 0xC1)
        self.assertEqual(dropped[0xAB], 0)
        self.assertEqual(u32(dropped, 0x60), 0xC0)
        self.assertEqual(u32(dropped, 0xA0), 0xD0)
        self.assertEqual(u32(dropped, 0x28), 0)

class GrowthTest(unittest.TestCase):
    def tables(self):
        return costume.BoneTables(doa2u_objects={0: 3, 1: 4},
                                  doa3_objects={0: 3, 1: 4}, bones={3: 3, 4: 4})

    def test_rebuilds_the_data_after_the_header(self):
        source = build_doa2u([(0, 6, 12), (0, 5, 9)])
        base = build_doa3_growable([(2, 6), (2, 6)])
        converted, report = costume.convert(source, base, tables=self.tables(), grow=True)
        self.assertEqual(report["placed"], 2)
        self.assertGreater(len(converted), len(base))
        self.assertEqual(u32(converted, 4), len(converted))
        model = costume.parse_doa3(converted)
        self.assertEqual([obj.vertex_count for obj in model.objects], [6, 5])
        self.assertEqual([obj.index_count for obj in model.objects], [12, 9])
        header = u32(converted, 8)
        self.assertEqual(header % costume.HEADER_ALIGN, 0)
        # The vertex buffers are laid in turn from the header; the reference's are gone.
        self.assertEqual(model.objects[0].vertex_offset, header)
        self.assertEqual(model.objects[1].vertex_offset, header + 6 * 0x20)
        for obj in model.objects:
            # The fight reads a part's list from straight after its record.
            self.assertLess(obj.index_offset, header)
            self.assertEqual(converted[obj.index_offset - 8:obj.index_offset],
                             costume.RECORD_TRAILER)
        # The vertex-buffer entries name the same data the records do.
        table = costume.vertex_table(converted)
        for position, obj in enumerate(model.objects):
            self.assertEqual(header + u32(converted, table + 12 * (position + 1) + 4),
                             obj.vertex_offset)
        self.assertEqual(struct.unpack_from("<3f", model.objects[1].vertices, 0), (0.0, 1.0, 2.0))

    def test_a_slot_without_an_object_draws_nothing(self):
        tables = costume.BoneTables(doa2u_objects={0: 3}, doa3_objects={0: 3, 1: 4}, bones={3: 3})
        source = build_doa2u([(0, 4, 6)])
        base = build_doa3_growable([(4, 6), (4, 6)])
        converted, _ = costume.convert(source, base, tables=tables, grow=True)
        model = costume.parse_doa3(converted)
        self.assertEqual(model.objects[1].vertex_count, 1)
        self.assertEqual(list(struct.unpack_from("<4H", model.objects[1].indices)), [0, 0, 0, 0])

    def blocks(self, data, obj):
        """``(texture number, first index, triangles)`` of each block of a record."""
        out = []
        for offset, _ in costume._record_blocks(data, obj.record_start)[0]:
            stages = u32(data, offset + 0x68)
            commands = offset + 0x6C + 16 * stages
            first = struct.unpack_from("<4I", data, commands + 8)
            out.append((u32(data, offset + 0x6C) if stages else None, first[1], first[2]))
        return out

    def test_merged_objects_keep_a_block_each(self):
        tables = costume.BoneTables(doa2u_objects={0: 3, 1: 3}, doa3_objects={0: 3}, bones={3: 3})
        source = build_doa2u([(0, 4, 3), (0, 5, 3)])
        base = build_doa3_growable([(4, 6)])
        converted, report = costume.convert(source, base, tables=tables, grow=True)
        self.assertEqual(report["placed"], 2)
        slot = costume.parse_doa3(converted).objects[0]
        self.assertEqual(slot.vertex_count, 9)
        # The larger piece first; each object's range is renumbered into the
        # slot and drawn by a block of its own, with its own texture.
        self.assertEqual(list(struct.unpack_from("<6H", slot.indices)), [0, 1, 2, 5, 6, 7])
        self.assertEqual(self.blocks(converted, slot), [(1, 0, 1), (0, 3, 1)])

    def test_each_material_command_becomes_a_block(self):
        tables = costume.BoneTables(doa2u_objects={0: 3}, doa3_objects={0: 3}, bones={3: 3})
        # Two ranges of one strip: [0, 6), culled (flag 1), and [6, 10),
        # untextured, unlit and with fog off.
        unlit = bytearray(costume.EMPTY_COMMAND.ljust(0x80, b"\0"))
        struct.pack_into("<I", unlit, 4, 0x80)
        struct.pack_into("<I", unlit, 0x0C, 4)
        struct.pack_into("<4I", unlit, 0x70, 0x20, 6, 2, 0)
        source = build_doa2u([(0, 8, 10)], commands={0: [doa2u_command(7, 0, 4, flags=1), bytes(unlit)]})
        base = build_doa3_growable([(4, 6)])
        converted, _ = costume.convert(source, base, tables=tables, grow=True)
        slot = costume.parse_doa3(converted).objects[0]
        self.assertEqual(self.blocks(converted, slot), [(7, 0, 4), (None, 6, 2)])
        lit, dark = (offset for offset, _ in costume._record_blocks(converted, slot.record_start)[0])
        self.assertEqual(u32(converted, lit), costume.MATERIAL_BLOCK)
        self.assertEqual(u32(converted, lit + 0x20), 0)
        self.assertEqual(struct.unpack_from("<f", converted, lit + 0x24)[0], 1.0)
        self.assertEqual(u32(converted, dark), costume.MATERIAL_BLOCK | 1)
        self.assertEqual(u32(converted, dark + 0x20), 2)
        # Flag 1 culls clockwise, as DOA2U's engine maps it.
        self.assertEqual(u32(converted, lit + 0x0C), 1)
        self.assertEqual(u32(converted, lit + 0x6C + 16 + 8 + 12), 0x900)
        self.assertEqual(u32(converted, dark + 0x6C + 8 + 12), 0)

    def test_the_doa2u_textures_replace_the_reference(self):
        texels = [bytes([n]) * 0x100 for n in (1, 2)]
        # 16x16 DXT1 on DMA channel A, as DOA2U writes it.
        fmt = 0x04410C29
        source = build_doa2u([(0, 4, 6)], textures=[(fmt, texels[0]), (fmt, texels[1])])
        base = build_doa3_growable([(4, 6), (4, 6)])
        converted, report = costume.convert(source, base, tables=self.tables(), grow=True)
        self.assertEqual(report["textures"], 2)
        header = u32(converted, 8)
        entries = costume._resource_entries(converted)[1]
        self.assertEqual(len(entries), 2)
        for entry, data in zip(entries, texels):
            self.assertEqual(u32(converted, entry), 0x00040001)
            self.assertEqual(u32(converted, entry + 12), fmt & ~3 | 2)
            offset = header + u32(converted, entry + 4)
            self.assertEqual(offset % costume.TEXTURE_ALIGN, 0)
            self.assertEqual(converted[offset:offset + len(data)], data)
        self.assertEqual(costume.bank_textures(converted)[1][1][:len(texels[1])], texels[1])

    def test_a_table_that_does_not_match_the_bank_is_refused(self):
        source = build_doa2u([(0, 4, 6)])
        base = bytearray(build_doa3_growable([(4, 6)]))
        struct.pack_into("<I", base, costume.vertex_table(bytes(base)) + 16, 0x40)
        with self.assertRaises(costume.CostumeError):
            costume.convert(source, bytes(base), tables=self.tables(), grow=True)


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


class HeaderRebuildTest(unittest.TestCase):
    def test_lists_follow_their_records_and_the_data_moves(self):
        base = build_doa3_growable([(4, 6), (4, 6)])
        model = costume.parse_doa3(base)
        lists = {model.objects[0].record_start: costume.EMPTY_BLOCKS * 2 + [
            (costume.EMPTY_BLOCKS[0][0], list(range(4)) * 40)]}
        rebuilt, delta = costume._rebuild_header(base, model.header_end, lists)
        self.assertEqual(delta % 0x1000, 0)
        self.assertGreater(delta, 0)
        self.assertEqual(u32(rebuilt, 8), u32(base, 8) + delta)
        self.assertEqual(u32(rebuilt, 4), len(rebuilt))
        after = costume.parse_doa3(rebuilt)
        for old, new in zip(model.objects, after.objects):
            self.assertEqual(new.vertex_offset, old.vertex_offset + delta)
            self.assertEqual(rebuilt[new.index_offset - 8:new.index_offset], costume.RECORD_TRAILER)
            self.assertEqual(rebuilt[new.vertex_offset:new.vertex_offset + 0x20],
                             base[old.vertex_offset:old.vertex_offset + 0x20])
        self.assertEqual(after.objects[1].indices, model.objects[1].indices)
        # The vertex table moves with the header's tail and stays header-relative.
        table = costume.vertex_table(rebuilt)
        header = u32(rebuilt, 8)
        for position, obj in enumerate(after.objects):
            self.assertEqual(header + u32(rebuilt, table + 12 * (position + 1) + 4),
                             obj.vertex_offset)

class SlotFillTest(unittest.TestCase):
    def tables(self):
        return costume.BoneTables(doa2u_objects={0: 3, 1: 4},
                                  doa3_objects={0: 3, 1: 4}, bones={3: 3, 4: 4})

    def test_a_paired_slot_takes_its_object_regardless_of_size(self):
        source = build_doa2u([(0, 3, 3), (0, 4, 6)])
        base = build_doa3_growable([(8, 6), (8, 6)])
        tables = costume.BoneTables(doa2u_objects={0: 3, 1: 3}, doa3_objects={0: 3, 1: 3},
                                    bones={3: 3}, pairs={0: [0]})
        converted, _ = costume.convert(source, base, tables=tables, grow=True)
        # By bone alone slot 0 would take the larger object 1.
        self.assertEqual([obj.vertex_count for obj in costume.parse_doa3(converted).objects],
                         [3, 4])

    def test_rotate_turns_position_and_normal_but_not_uv(self):
        vertex = struct.pack("<8f", 1, 2, 3, 0, 0, 1, 0.25, 0.75)
        rows = [[0, 0, 1], [0, 1, 0], [-1, 0, 0]]
        self.assertEqual(struct.unpack("<8f", costume._rotate(vertex, rows)),
                         (3, 2, -1, 1, 0, 0, 0.25, 0.75))

    def test_a_bone_frame_rotates_the_slots_it_draws(self):
        source = build_doa2u([(0, 4, 6), (0, 3, 3)])
        base = build_doa3_growable([(8, 6), (4, 6)])
        rows = [[0, -1, 0], [1, 0, 0], [0, 0, 1]]
        plain, _ = costume.convert(source, base, tables=self.tables(), grow=True)
        tables = self.tables()
        tables.frames = {3: rows}
        turned, _ = costume.convert(source, base, tables=tables, grow=True)
        a, b = costume.parse_doa3(plain).objects, costume.parse_doa3(turned).objects
        first = lambda data, obj: data[obj.vertex_offset:obj.vertex_offset + 4 * 0x20]
        self.assertEqual(first(turned, b[0]), costume._rotate(first(plain, a[0]), rows))
        self.assertEqual(first(turned, b[1])[:3 * 0x20], first(plain, a[1])[:3 * 0x20])

    def test_a_bank_past_the_costume_select_buffer_is_refused(self):
        source = build_doa2u([(0, 40000, 6), (0, 30000, 6)])
        base = build_doa3_growable([(4, 6), (4, 6)])
        with self.assertRaises(costume.CostumeError) as caught:
            costume.convert(source, base, tables=self.tables(), grow=True)
        message = str(caught.exception)
        self.assertIn(f"{costume.COSTUME_SELECT_LIMIT:#x}", message)
        written = int(re.search(r"is (\d+) bytes", message).group(1))
        self.assertGreater(written, costume.COSTUME_SELECT_LIMIT)


if __name__ == "__main__":
    unittest.main()
