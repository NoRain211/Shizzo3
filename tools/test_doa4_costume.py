# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic-data unit tests for the DOA4 costume reader and converter."""
import math
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

import doa4_costume
import doa4_format
import doa4_physics
import doa4_rig
import doa4_x360 as x360


def _build_afs(files):
    """Build a minimal valid AFS archive from {name: bytes}."""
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


class Doa4FormatTests(unittest.TestCase):
    def test_afs_reader_iter_pairs_and_named_reads(self):
        blob = _build_afs({
            "kas06.tpr": b"TPR_DATA",
            "KAS06.CAT": b"CAT_DATA",
            "solo.tpr": b"ONLY_TPR",
            "helAB.cat": b"BOW_CAT",
        })
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "chrone.afs"
            p.write_bytes(blob)
            with doa4_format.AfsReader.open_file(p) as afs:
                pairs = list(afs.iter_pairs("tpr", "cat"))
                self.assertEqual(len(pairs), 1)
                stem, ti, ci = pairs[0]
                self.assertEqual(stem, "kas06")
                self.assertEqual(afs.read(ti), b"TPR_DATA")
                self.assertEqual(afs.read(ci), b"CAT_DATA")
                self.assertEqual(afs.read_named("helab.cat"), b"BOW_CAT")

    def test_doa2u_mt19937_xpr_and_cat_decrypt_roundtrip(self):
        plain_xpr = struct.pack("<3I", 0x30525058, 28, 16) + bytes(range(16))
        seed = 0x13579BDF
        enc_xpr = struct.pack("<I", 0x30525058 ^ seed) + plain_xpr[4:12] + doa4_format.doa2u_xor(plain_xpr[12:], seed)
        self.assertEqual(doa4_format.decrypt_doa2u("kas00.xpr", enc_xpr), plain_xpr)
        self.assertEqual(doa4_format.decrypt_doa2u("kas00.xpr", plain_xpr), plain_xpr)

        plain_cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + b"PAYLOAD_123456789012"
        enc_cat = struct.pack("<I", 0x20 ^ seed) + plain_cat[4:20] + doa4_format.doa2u_xor(plain_cat[20:], seed)
        self.assertEqual(doa4_format.decrypt_doa2u("kas00.cat", enc_cat), plain_cat)
        self.assertEqual(doa4_format.decrypt_doa2u("kas00.cat", plain_cat), plain_cat)

    def test_open_doa2u_afs_resolves_case_insensitively(self):
        blob = _build_afs({"kas00.cat": b"TEST"})
        with tempfile.TemporaryDirectory() as tmp:
            doa2 = Path(tmp) / "doa2"
            doa2.mkdir()
            (doa2 / "DATAHDD2.AFS").write_bytes(blob)
            disc, afs = doa4_format.open_doa2u_afs(tmp, "DOA2/datahdd2.afs")
            try:
                with afs:
                    self.assertEqual(afs.read_named("kas00.cat"), b"TEST")
            finally:
                disc.close()


class Doa4ReaderTests(unittest.TestCase):
    def test_xpr2_from_bytes_parses_header_and_resources(self):
        hsize = 16 + 16 * 2 - 12
        blob = bytearray(12 + hsize + 32)
        struct.pack_into(">4sIII", blob, 0, b"XPR2", hsize, 32, 2)
        struct.pack_into(">4sIII", blob, 16, b"TX2D", 0, 16, 0)
        struct.pack_into(">4sIII", blob, 32, b"USER", 16, 16, 0)
        xpr = x360.Xpr2.from_bytes("kas06", bytes(blob))
        self.assertEqual(xpr.name, "kas06")
        self.assertEqual(xpr.of(b"TX2D"), [(12, 16)])
        self.assertEqual(xpr.of(b"USER"), [(28, 16)])
        with self.assertRaises(ValueError):
            x360.Xpr2.from_bytes("bad", b"XPR0" + bytes(32))

    def test_doa4_cat_commands_and_lists(self):
        stream = bytes([
            0x90, 0, 1,
            0x90, 1, 2,
            0x91, 1, 3,
            2,
            0x90, 0, 4,
            4,
            0x90, 0, 5,
            0, 0,
        ])
        cat = b"CAT\0" + bytes(20) + stream
        high, joints, low, shadow = x360.lists(cat)
        self.assertEqual(high, {0: 1, 1: 2})
        self.assertEqual(joints, {1: 3})
        self.assertEqual(low, {0: 4})
        self.assertEqual(shadow, {0: 5})

    def test_triangles_and_texture_bytes(self):
        self.assertEqual(
            doa4_costume.triangles([0, 1, 2, 3, -1, 4, 5, 6]),
            [(0, 1, 2), (2, 1, 3), (4, 5, 6)],
        )
        self.assertEqual(doa4_costume.texture_bytes(6, 16, 16), 1024)
        self.assertEqual(doa4_costume.texture_bytes(12, 16, 16), 128)
        self.assertEqual(doa4_costume.texture_bytes(15, 16, 16), 256)

    def test_measured_eyes_cover_every_host_fighter(self):
        self.assertEqual(set(doa4_costume.MEASURED_EYES), set(doa4_format.FIGHTERS))
        self.assertTrue(callable(doa4_rig.adapt_skeleton))
        self.assertTrue(callable(doa4_physics.physics_section))

    def test_host_of_doa4_mapping(self):
        self.assertEqual(doa4_costume.host_of_doa4("hyt01"), "ein")
        self.assertEqual(doa4_costume.host_of_doa4("kas06"), "kas")
        self.assertEqual(doa4_costume.host_of_doa4("cri00"), "kor")
        self.assertEqual(doa4_costume.host_of_doa4("bra01"), "jan")
        self.assertIsNone(doa4_costume.host_of_doa4("hak00"))
        self.assertIsNone(doa4_costume.host_of_doa4("boy00"))
        self.assertIsNone(doa4_costume.host_of_doa4("lis00"))
        self.assertIsNone(doa4_costume.host_of_doa4("spa00"))
        self.assertIsNone(doa4_costume.host_of_doa4("alp01"))
        self.assertIsNone(doa4_costume.host_of_doa4("rtm00"))

    def test_texture_rejects_truncated_payload_before_tiled_addresses(self):
        hsize = 4 + 16 + 32
        blob = bytearray(12 + hsize + 64)
        struct.pack_into(">4sIII", blob, 0, b"XPR2", hsize, 64, 1)
        struct.pack_into(">4sIII", blob, 16, b"TX2D", 20, 32, 0)
        flags = (1 << 31) | ((8192 // 32) << 22)
        loc = 20 | 0x40
        dims = 8191 | (8191 << 13)
        swizzle = 0xD10
        struct.pack_into(">4I", blob, 12 + 20 + 16, flags, loc, dims, swizzle)
        xpr = x360.Xpr2.from_bytes("big", bytes(blob))
        with mock.patch.object(x360, "require_numpy"), \
             mock.patch.object(x360, "tiled_addresses", side_effect=AssertionError("should not allocate")):
            with self.assertRaisesRegex(ValueError, "truncated TX2D"):
                x360.texture(xpr, 0)

    def _make_mat_override_cat(self, records, *, include_apa=True, terminator=0xFFFF, prefix=b""):
        sec_a = bytearray(24)
        if include_apa:
            sec_a += b"\x00apa\x00\x00\x00\x03" + bytes(12)
        sec_a += prefix
        for tag, floats in records:
            sec_a += struct.pack(">HHIHH13f", 3, 3, tag, 0xFFFF, 15, *floats)
        sec_a += struct.pack(">H", terminator) + bytes(62)
        cat = bytearray(sec_a)
        struct.pack_into(">4sIIIII", cat, 0, b"CAT\0", len(sec_a), len(sec_a), 0, 0, 0)
        return bytes(cat)

    def test_material_overrides_parses_and_handles_false_markers(self):
        first = (0.1, 0.2, 0.3, 0.0, 0.4, 0.5, 0.6, 0.0, 0.7, 0.8, 0.9, 0.0, 2.0)
        second = (0.8, 0.2, 0.1, 0.0, 1.0, 1.0, 1.0, 0.0, 2.1, 0.0, 0.3, 0.0, 3.0)
        cat = self._make_mat_override_cat(
            [(0xFF4D001A, first), (0x0033334D, first), (0x004D001A, second)],
            prefix=b"\x00\x03\x00\x03" + bytes(8),
        )
        parsed = x360.material_overrides(cat)
        self.assertEqual(set(parsed), {0x004D001A, 0x0033334D})
        for got, exp in zip(parsed[0x004D001A], second, strict=True):
            self.assertAlmostEqual(got, exp, places=6)

        # Shifted false marker 4 bytes before real table recovers cleanly.
        shifted = self._make_mat_override_cat([(0x004D001A, second)], prefix=b"\x00\x03\x00\x03")
        self.assertEqual(set(x360.material_overrides(shifted)), {0x004D001A})

        # Unterminated or NaN record returns {}.
        self.assertEqual(x360.material_overrides(self._make_mat_override_cat([(0x004D001A, first)], terminator=0)), {})
        bad = (float("nan"), *first[1:])
        self.assertEqual(x360.material_overrides(self._make_mat_override_cat([(0x004D001A, bad)])), {})
        self.assertEqual(x360.material_overrides(b"NOTC" + bytes(128)), {})


@unittest.skipIf(doa4_format.np is None, "numpy not installed")
class Doa4ConversionTests(unittest.TestCase):
    def test_stitch_preserves_authored_winding(self):
        np = doa4_format.np
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0],
            [0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        ], dtype=np.float32)
        indices = np.array([0, 1, 2, -1, 0, 1, 2], dtype=np.int32)
        self.assertEqual(doa4_costume.triangles(doa4_costume.stitch(verts, indices)), [(0, 1, 2), (0, 1, 2)])
        self.assertEqual(doa4_costume.triangles(doa4_costume.stitch(verts, indices, flip=True)), [(1, 0, 2), (1, 0, 2)])

    def test_quantize_handles_zero_and_midpoint_weights(self):
        np = doa4_format.np
        q = doa4_rig.quantize(np.array([
            [0.0, 0.0, 0.0],
            [0.25, 0.75, 0.0],
            [0.5, 0.0, 0.5],
        ], dtype=np.float32))
        self.assertEqual(q.tolist(), [0, 12, 4])

    def test_adapt_skeleton_matches_target_offsets(self):
        np = doa4_format.np
        # Build a synthetic 15-bone skeleton with eyes and slightly shorter limbs.
        origins = {2: np.array([0.0, 0.9, 0.0])}
        base_offs = {
            0: np.array([0.0, 0.20, 0.0]),
            1: np.array([0.0, 0.30, 0.0]),
            8: np.array([0.15, 0.25, 0.0]),
            4: np.array([0.25, 0.0, 0.0]),
            5: np.array([0.22, 0.0, 0.0]),
            14: np.array([-0.15, 0.25, 0.0]),
            10: np.array([-0.25, 0.0, 0.0]),
            11: np.array([-0.22, 0.0, 0.0]),
            6: np.array([0.10, -0.05, 0.0]),
            7: np.array([0.0, -0.40, 0.0]),
            3: np.array([0.0, -0.38, 0.0]),
            12: np.array([-0.10, -0.05, 0.0]),
            13: np.array([0.0, -0.40, 0.0]),
            9: np.array([0.0, -0.38, 0.0]),
        }
        def fill(b):
            if b not in origins:
                origins[b] = fill(doa4_rig.PARENT[b]) + base_offs[b]
            return origins[b]
        for b in doa4_rig.PARENT:
            fill(b)
        origins[17] = origins[1] + np.array([0.030, 0.105, 0.075])
        origins[21] = origins[1] + np.array([-0.030, 0.105, 0.075])

        target = {b: off * 1.05 for b, off in base_offs.items()}
        verts = [np.zeros((2, 8), dtype=np.float32) for _ in range(len(origins))]
        bones = sorted(origins)
        model = SimpleNamespace(
            origins=origins,
            bone={i: b for i, b in enumerate(bones)},
            joint={},
            local=set(),
            vertices=verts,
            mesh=[SimpleNamespace(weights=None) for _ in bones],
        )
        doa4_rig.adapt_skeleton(model, "kas", target)
        residuals = doa4_rig.compare_skeleton(model, target)
        self.assertLess(max(np.linalg.norm(v) for v in residuals.values()), 1e-6)

    def test_pack_collider_and_kind2_yaw_limit(self):
        np = doa4_format.np
        def shift(bone, xyz):
            out = np.zeros_like(xyz)
            if bone == 0:
                out[:, 1] = -0.15 * np.maximum(xyz[:, 1], 0.0)
            return out

        model = SimpleNamespace(shift=shift, origins={0: np.zeros(3)})
        raw = bytes([0, 2, 0, 0]) + struct.pack(">6f", 0.0, -0.024, 0.26, 0.14, -0.15, 0.15)
        packed = doa4_physics._pack_collider(model, raw, 0)
        ax, cz, cy, rad, lo, hi = struct.unpack_from("<6f", packed, 4)
        self.assertEqual(ax, 0.0)
        self.assertAlmostEqual(cz, -0.024, places=5)
        self.assertAlmostEqual(cy, 0.26 * 0.85, places=5)
        self.assertAlmostEqual(rad, 0.14 * 0.85, places=5)
        self.assertAlmostEqual(lo, -0.15, places=5)
        self.assertAlmostEqual(hi, 0.15, places=5)

        # Kind-2 grid with yaw limit (+0x58 -> +0x54) and rows > cols angle table.
        rows, cols = 6, 2
        rec_off = 32
        len_off = 160
        wid_off = len_off + cols * 4
        ang_off = wid_off + rows * 4
        pts_off = ang_off + rows * 4 + 16
        ref_off = pts_off + (rows + 2 * rows * cols) * 16
        p54_off = ref_off + rows * cols * 4 + 8
        sec = bytearray(p54_off + 0x34 + 16)
        struct.pack_into(">II", sec, 0, 2 << 24, rec_off)
        struct.pack_into(">II", sec, 8, 0xFF << 24, 0)
        struct.pack_into(">4BHBB", sec, rec_off, 0, 1, 7, 0, 12, rows, cols)
        struct.pack_into(">I", sec, rec_off + 12, 0x180)
        struct.pack_into(">6I", sec, rec_off + 56, len_off, wid_off, ang_off, pts_off, ref_off, 0)
        struct.pack_into(">I", sec, rec_off + 0x58, p54_off)
        for i in range(cols):
            struct.pack_into(">f", sec, len_off + i * 4, 0.04)
        for i in range(rows):
            struct.pack_into(">f", sec, wid_off + i * 4, 0.03)
            struct.pack_into(">I", sec, ang_off + i * 4, 0x1000 * (i + 1))
        for k in range(rows * cols):
            struct.pack_into(">f", sec, pts_off + (rows + 2 * k + 1) * 16, 999.0)
            struct.pack_into(">I", sec, ref_off + k * 4, 0)
        struct.pack_into(">I5f", sec, p54_off, 1, 0.0, 0.0, 0.0, 0.04, 0.125)
        sec[p54_off + 0x18:p54_off + 0x1C] = bytes([3, 18, 0, 0])
        struct.pack_into(">6f", sec, p54_off + 0x1C, 0.5, 1.0, 1.0, -0.029, 0.0, 0.0)
        cat = b"CAT\0" + struct.pack(">5I", 0, 24, 24 + len(sec), 0, 0) + bytes(sec)
        recs = list(doa4_physics.records(cat, 0))
        model2 = SimpleNamespace(entries=recs, notes=[], cats=[(cat, 0)], shortened=[], shift=None, local=set())
        with mock.patch.object(doa4_physics, "vertex_indices", side_effect=lambda _m, _o, arr: arr):
            out = doa4_physics.physics_section(model2)
        rec_out = struct.unpack_from("<II", out, 0)[1]
        lt_out, wt_out, at_out = struct.unpack_from("<3I", out, rec_out + 52)
        p54_out = struct.unpack_from("<I", out, rec_out + 0x54)[0]
        self.assertGreater(lt_out, 0)
        self.assertEqual(at_out - wt_out, rows * 4)
        self.assertEqual(list(struct.unpack_from(f"<{rows}I", out, at_out)), [0x1000 * (i + 1) for i in range(rows)])
        self.assertGreater(p54_out, 0)
        self.assertAlmostEqual(struct.unpack_from("<5f", out, p54_out + 4)[4], 0.125, places=5)

    def test_shoulder_boundary_pivots_and_collapsed_triangles(self):
        np = doa4_format.np
        def make_template_cat(pivots):
            sec = bytearray(4 * (len(pivots) + 1))
            for idx, (a, b, rows6_9) in enumerate(pivots):
                rec = len(sec)
                struct.pack_into("<I", sec, 4 * idx, rec)
                sec += bytes(12) + bytes(-len(sec) % 16)
                fb = len(sec)
                sec += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes()
                sec += struct.pack("<16f", *rows6_9)
                ib = len(sec)
                sec += bytes(4)
                struct.pack_into("<2I4B", sec, rec, ib, fb, idx, a, b, 1)
            return struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(sec)

        neck_piv = (0.0, 0.014, 0.012, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.28, -0.02, 1.0, 0.0, 0.014, 0.012, 1.0)
        rsh_piv = (0.056, 0.0, 0.0, 1.0, 0.13, 0.22, -0.04, 1.0, 0.14, 0.22, -0.04, 1.0, 0.05, 0.0, 0.0, 1.0)
        tmpl = make_template_cat([(1, 0, neck_piv), (8, 0, rsh_piv)])

        # Open cylinder sleeve: ring 0 (weight 0) at x=+0.05, ring 1 (weight 16) at x=-0.05,
        # plus one unused vertex and one duplicate vertex forming a collapsed triangle.
        verts = np.array([
            [0.05,  0.02, 0.0,  0.0, 1.0, 0.0, 0.0, 0.0],
            [0.05, -0.02, 0.0,  0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.05, 0.02, 0.0,  0.0, 1.0, 0.0, 0.0, 0.0],
            [-0.05, -0.02, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0],
            [0.05,  0.02, 0.0,  0.0, 1.0, 0.0, 0.0, 0.0],  # duplicate of v0
            [9.0,   9.0,  9.0,  0.0, 1.0, 0.0, 0.0, 0.0],  # unused vertex
        ], dtype=np.float32)
        weights = np.array([
            [1.0, 0.0], [1.0, 0.0], [0.0, 1.0], [0.0, 1.0], [1.0, 0.0], [1.0, 0.0],
        ], dtype=np.float32)
        mat = x360.Material(
            indices=np.array([0, 1, 2, 3, -1, 0, 4, 1], dtype=np.int32),
            texture=None, colors=(1.0,) * 12 + (0.0,), blend=False, cull=False,
        )
        origins = {
            0: np.array([0.0, 0.0, 0.0]),
            1: np.array([0.0, 0.30, 0.0]),
            8: np.array([0.15, 0.24, -0.04]),
        }
        model = SimpleNamespace(
            joint={1: 0, 8: 1},
            origins=origins,
            vertices=[verts[:4].copy(), verts.copy()],
            mesh=[SimpleNamespace(weights=weights[:4], materials=[mat]),
                  SimpleNamespace(weights=weights, materials=[mat])],
        )
        sec = doa4_costume.joint_section(model, tmpl)
        cat = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(sec)
        joints = {a: (fb, ib) for _r, fb, ib, _obj, a, _b in doa4_format.read_joints(cat)}
        # Neck keeps template pivot.
        self.assertTrue(np.allclose(np.frombuffer(cat, "<f4", 16, joints[1][0] + 96), neck_piv, atol=1e-6))
        # Shoulder uses boundary centroids p0=(0.05,0,0), p1=(-0.05,0,0) ignoring unused v5.
        piv = np.frombuffer(cat, "<f4", 16, joints[8][0] + 96).reshape(4, 4)
        delta = origins[0] - origins[8]
        p0 = np.array([0.05, 0.0, 0.0])
        p1 = np.array([-0.05, 0.0, 0.0])
        span = 0.2 * (p0 - p1)
        self.assertTrue(np.allclose(piv[0, :3], p0, atol=1e-6))
        self.assertTrue(np.allclose(piv[1, :3], p1 - delta, atol=1e-6))
        self.assertTrue(np.allclose(piv[2, :3], (p1 - delta) + span, atol=1e-6))
        self.assertTrue(np.allclose(piv[3, :3], p0 - span, atol=1e-6))

    def test_leg_blend_xyzb1_promotes_leg_joints_out_of_section_d(self):
        np = doa4_format.np
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0],
        ], dtype=np.float32)
        mat = x360.Material(np.array([0, 1, 2], dtype=np.int32), 0, (1.0,) * 12 + (0.0,), False, False)
        leg_w = np.array([[0.75, 0.25], [0.5, 0.5], [0.1, 0.9]], dtype=np.float32)
        neck_w = np.array([[1.0, 0.0], [0.5, 0.5], [0.0, 1.0]], dtype=np.float32)
        model = SimpleNamespace(
            name="kas06",
            base=2,
            mesh=[SimpleNamespace(materials=[mat], weights=neck_w),
                  SimpleNamespace(materials=[mat], weights=leg_w)],
            vertices=[verts.copy(), verts.copy()],
            world=[np.eye(4), np.eye(4)],
            bone={0: 1, 1: 6},
            joint={1: 0, 6: 1},
            high={0: 0, 1: 0},
            low={0: 0},
            shadow={b: 0 for b in range(15)},
            extra={1: [], 9: []},
            origins={0: np.zeros(3), 1: np.array([0.0, 0.3, 0.0]), 2: np.array([0.0, -0.2, 0.0]), 6: np.array([0.1, -0.25, 0.0])},
            textures={(0, 0): (15, 4, 4, bytes(16))},
            notes=[],
            shortened=[],
            reduced=[],
        )
        xpr = doa4_costume.make_xpr(model)
        _res, _mdl, _sz, objs = doa4_format.parse_xpr(xpr)
        self.assertEqual(objs[0].nw, 0)
        self.assertEqual(objs[1].nw, 1)
        v9 = np.frombuffer(xpr, "<f4", 3 * 9, objs[1].slots[0][1]).reshape(3, 9)
        self.assertTrue(np.allclose(v9[:, 3], [0.75, 0.5, 0.1], atol=1e-6))

        tmpl = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(4)
        with mock.patch.object(doa4_costume, "apa_block", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_physics, "physics_section", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_costume, "physics_section", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_costume, "physics_pool_bytes", return_value=0), \
             mock.patch.object(doa4_costume, "morph_sets", return_value=[]), \
             mock.patch.object(doa4_costume, "_fit_morphs", return_value=b""):
            cat = doa4_costume.make_cat(model, tmpl)
        dlists = doa4_costume.draws(cat)
        self.assertIn((2, doa4_costume.LEG_BLEND_PALETTE[6], 1), dlists[1])
        sec_d_bones = [a for _r, _fb, _ib, _obj, a, _b in doa4_format.read_joints(cat)]
        self.assertEqual(sec_d_bones, [1])

    def test_female_skin_shading_jann_hair_and_helena_bow_materials(self):
        np = doa4_format.np
        verts = np.array([
            [0.0, 0.0, 0.0,  0.0, 0.0,  1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0,  0.0, 0.0,  1.0, 1.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0,  1.0, 0.0, 1.0],
            [0.0, 0.0, 0.0,  0.0, 0.0, -1.0, 0.0, 0.0],
            [0.0, 0.1, 0.0,  0.0, 0.0, -1.0, 0.0, 1.0],
            [0.1, 0.0, 0.0,  0.0, 0.0, -1.0, 1.0, 0.0],
        ], dtype=np.float32)
        skin_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.2, 0.2, 0.0, 15.0)
        bow_colors = (1.0, 1.0, 1.0, 0.0, 0.35, 0.35, 0.35, 0.0, 0.1, 0.0, 0.3, 0.0, 10.0)
        hair_colors = (1.0, 1.0, 1.0, 0.0, 0.5, 0.5, 0.5, 0.0, 0.3, 0.0, 0.0, 0.0, 20.0)

        # Female skin override + Helena bow override.
        mats = [
            x360.Material(np.array([0, 1, 2], dtype=np.int32), 0, skin_colors, False, True),
            x360.Material(np.array([0, 1, 2], dtype=np.int32), 1, bow_colors, False, True),
        ]
        bow_ov = (1.25, 0.65, 0.15, 0.0, 0.9, 0.9, -0.0, 0.0, 0.9, 1.1, 4.8, 0.0, 3.0)
        model = SimpleNamespace(
            name="hel06", base=10, bone={0: 1}, high={1: 0},
            vertices=[verts], mesh=[SimpleNamespace(materials=mats)], world=[np.eye(4)],
            helena_bow_override=bow_ov, skin_spec=skin_colors[8:11],
        )
        blob = doa4_costume.object_data(model, 0, 0, 0, {(0, 0): 0, (0, 1): 1})
        out_mats = doa4_format.regular_mats(blob, 0xA0, len(blob))
        self.assertEqual(out_mats[0].w6c, doa4_costume._DOA2U_SKIN_SPEC_KEY)
        self.assertAlmostEqual(out_mats[0].colors[16], 10.0, places=5)
        self.assertEqual(out_mats[1].w6c, doa4_costume.HELENA_BOW_TAG)
        self.assertAlmostEqual(out_mats[1].colors[0], 1.25, places=5)
        self.assertEqual(math.copysign(1.0, out_mats[1].colors[6]), 1.0)

        # Jann Lee back-to-back hair sheets get 0xFF00004C, specular (w68=3), cull=1.
        jmat = x360.Material(np.array([0, 1, 2, -1, 3, 4, 5], dtype=np.int32), 0, hair_colors, True, False)
        jmodel = SimpleNamespace(
            name="jan00", base=10, bone={0: 1},
            vertices=[verts], mesh=[SimpleNamespace(materials=[jmat])], world=[np.eye(4)],
        )
        jblob = doa4_costume.object_data(jmodel, 0, 0, 0, {(0, 0): 0})
        jmats = doa4_format.regular_mats(jblob, 0xA0, len(jblob))
        self.assertEqual((jmats[0].wc, jmats[0].w68, jmats[0].w6c), (1, 3, 0xFF00004C))

    def test_ayane_head_sorts_blended_front_fringe_after_rear_hair(self):
        np = doa4_format.np
        body_mesh = SimpleNamespace(vertices=np.zeros((3, 8), dtype=np.float32), weights=None, palette=(), materials=[])
        # Front fringe at z=0.08 listed BEFORE rear hair at z=-0.05 on ayaaa head (obj 1).
        head_verts = np.array([
            [0.0, 0.1,  0.08, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, 0.1,  0.08, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 0.2,  0.08, 0.0, 0.0, 1.0, 0.0, 1.0],
            [0.0, 0.1, -0.05, 0.0, 0.0, -1.0, 0.0, 0.0],
            [0.1, 0.1, -0.05, 0.0, 0.0, -1.0, 1.0, 0.0],
            [0.0, 0.2, -0.05, 0.0, 0.0, -1.0, 0.0, 1.0],
        ], dtype=np.float32)
        front_fringe = x360.Material(np.array([0, 1, 2], dtype=np.int32), None, (1.0,) * 12 + (0.0,), True, False)
        rear_hair = x360.Material(np.array([3, 4, 5], dtype=np.int32), None, (1.0,) * 12 + (0.0,), True, False)
        head_mesh = SimpleNamespace(vertices=head_verts, weights=None, palette=(), materials=[front_fringe, rear_hair])

        with mock.patch.object(x360, "meshes", side_effect=[[body_mesh], [head_mesh]]), \
             mock.patch.object(x360, "world_matrices", side_effect=[{0: np.eye(4)}, {0: np.eye(4)}]), \
             mock.patch.object(x360, "lists", side_effect=[({0: 0}, {1: 0}, {}, {}), ({1: 0}, {}, {}, {})]), \
             mock.patch.object(x360, "commands", return_value=[]), \
             mock.patch.object(x360, "hierarchy", return_value=[]), \
             mock.patch.object(doa4_costume, "records", return_value=[]):
            model = doa4_costume.Costume(SimpleNamespace(name="aya00"), b"", SimpleNamespace(name="ayaaa"), b"")
        self.assertIs(model.mesh[model.high[1]].materials[0], rear_hair)
        self.assertIs(model.mesh[model.high[1]].materials[1], front_fringe)

    def test_hand_pose_keys_rejects_repurposed_splayed_apa_code(self):
        np = doa4_format.np
        # 5 hand vertices (4 fingertips across z + 1 thumb in mid-x).
        rest = np.array([
            [0.10, 0.0, -0.03],
            [0.10, 0.0, -0.01],
            [0.10, 0.0,  0.01],
            [0.10, 0.0,  0.03],
            [0.05, 0.0,  0.05],
        ], dtype=np.float32)
        curled = rest.copy()
        curled[:4, 1] -= 0.04  # curled fingers
        splayed = rest.copy()
        splayed[:4, 1] += 0.05  # splayed flat/upward fingers

        # Template wants pose 1 = curled for code 10; DOA4 maps code 10 -> pose 2 (splayed),
        # while DOA4 pose 1 is curled.
        stock_poses = [rest, curled]
        doa4_poses = np.stack([rest, curled, splayed])
        model = SimpleNamespace(body_cat=b"")
        with mock.patch.object(doa4_costume, "pose_tables", return_value=[([(10, 1)], {})]), \
             mock.patch.object(doa4_costume, "_doa4_apa_table", return_value=([(10, 2)], {})), \
             mock.patch.object(doa4_costume, "apv_sets", return_value=[(0, 0, np.arange(5), stock_poses, np.zeros(0, int), [])]), \
             mock.patch.object(doa4_costume, "mpp", return_value=(np.arange(5), np.arange(5), doa4_poses)):
            keys = doa4_costume._hand_pose_keys(model, b"", 2, 3)
        self.assertEqual(keys, [0, 1])

    def test_prune_unused_objects_preserves_mpp_and_enforces_128_cap(self):
        np = doa4_format.np
        # 4 meshes: 0 (high), 1 (unreferenced), 2 (MPP target), 3 (unreferenced).
        # Build a tiny big-endian CAT with MPV slot 0 targeting OBJ 2.
        mpv_off = 32
        mpp_rel = 48
        mpp_off = mpv_off + mpp_rel
        cat = bytearray(mpp_off + 36)
        struct.pack_into(">4s5I", cat, 0, b"CAT\0", mpv_off, 0, mpv_off, 0, 0)
        struct.pack_into(">4s28xII", cat, mpv_off, b"MPV\0", 1, mpp_rel)
        struct.pack_into(">4s8x4I", cat, mpp_off, b"MPP\0", 2, 0, 1, 28)
        struct.pack_into(">I", cat, mpp_off + 28, 0)  # non-0xFFFFFFFF vertex ref
        verts = np.zeros((3, 8), dtype=np.float32)
        model = SimpleNamespace(
            base=4,
            cats=[(bytes(cat), 0)],
            mesh=[SimpleNamespace(materials=[]) for _ in range(4)],
            vertices=[verts.copy() for _ in range(4)],
            world=[np.eye(4) for _ in range(4)],
            high={0: 0},
            low={0: 0},
            shadow={b: 0 for b in range(15)},
            joint={},
            bone={0: 0, 1: 0, 2: 0, 3: 0},
            local=set(),
            extra={1: [], 9: []},
            entries=[],
            notes=[],
        )
        removed = doa4_costume.prune_unused_objects(model)
        self.assertEqual(removed, 2)
        self.assertEqual(len(model.mesh), 2)
        self.assertEqual(doa4_costume.mpp_info(model, 0)[2], 1)

        # >128 objects raises ValueError in check_object_limit.
        big = SimpleNamespace(mesh=[None] * 129, effect_pack=None)
        with self.assertRaisesRegex(ValueError, "128-object"):
            doa4_costume.check_object_limit(big)

    def test_full_resolution_textures_exceeding_8mib_are_not_downscaled(self):
        np = doa4_format.np
        # Create a 4096x2048 DXT5 texture (8,388,608 bytes) + a second 2048x2048 DXT5
        # texture (4,194,304 bytes) -> > 12 MiB XPR data block, verified without shrinking.
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0],
            [0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0],
        ], dtype=np.float32)
        mat0 = x360.Material(np.array([0, 1, 2], dtype=np.int32), 0, (1.0,) * 12 + (0.0,), False, False)
        mat1 = x360.Material(np.array([0, 1, 2], dtype=np.int32), 1, (1.0,) * 12 + (0.0,), False, False)
        tex0 = bytes(4096 * 2048)
        tex1 = bytes(2048 * 2048)
        model = SimpleNamespace(
            name="kas06",
            base=1,
            mesh=[SimpleNamespace(materials=[mat0, mat1], weights=None)],
            vertices=[verts],
            world=[np.eye(4)],
            bone={0: 0},
            joint={},
            high={0: 0},
            low={0: 0},
            shadow={b: 0 for b in range(15)},
            extra={1: [], 9: []},
            textures={(0, 0): (15, 4096, 2048, tex0), (0, 1): (15, 2048, 2048, tex1)},
            notes=[],
            shortened=[],
            reduced=[],
        )
        xpr = doa4_costume.make_xpr(model)
        self.assertGreater(len(xpr), 12 * 1024 * 1024)

        # Build a minimal valid CAT matching `model` so verify_converted runs end-to-end.
        tmpl = bytearray(0x60)
        struct.pack_into("<5I", tmpl, 0, 0x20, 20, 0x60, 0x60, 0x60)
        # Minimal valid APA block at section A offset 0x20.
        struct.pack_into("<2I", tmpl, 0x14, 2, 0xFFFFFFFF)
        struct.pack_into("<2I", tmpl, 0x1C, 0x20, 6)
        struct.pack_into("<4sI", tmpl, 0x34, b"apa\0", 0)
        tmpl_bytes = bytes(tmpl) + struct.pack("<I", 0xFF) + struct.pack("<4sI", b"apv\0", 0) + struct.pack("<I", 0)
        phy_off = 0x60
        morph_off = phy_off + 4
        joints_off = morph_off + 8
        tmpl_cat = bytearray(tmpl_bytes)
        struct.pack_into("<5I", tmpl_cat, 0, 0x20, 20, phy_off, morph_off, joints_off)
        tmpl_cat = bytes(tmpl_cat)

        with mock.patch.object(doa4_costume, "apa_block", return_value=struct.pack("<4sI", b"apa\0", 0)), \
             mock.patch.object(doa4_costume, "physics_section", return_value=struct.pack("<II", 0xFF, 0)), \
             mock.patch.object(doa4_costume, "morph_sets", return_value=[]):
            cat = doa4_costume.make_cat(model, tmpl_cat)
        doa4_costume.verify_converted(model, tmpl_cat, xpr, cat)
        # Dimensions preserved at full resolution.
        self.assertEqual(model.textures[(0, 0)][:3], (15, 4096, 2048))
        self.assertEqual(model.textures[(0, 1)][:3], (15, 2048, 2048))

    def test_shadow_prisms_extract_and_replace(self):
        np = doa4_format.np
        # Build a synthetic stock template CAT (with tag 5) and XPR0 with 15 simple prisms.
        verts = np.array([
            [0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.1, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
            [0.0, 0.1, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0],
        ], dtype=np.float32)
        mat = x360.Material(np.array([0, 1, 2], dtype=np.int32), None, (1.0,) * 12 + (1.0,), False, False)
        tmpl_model = SimpleNamespace(
            name="kas00", base=15,
            mesh=[SimpleNamespace(materials=[mat]) for _ in range(15)],
            vertices=[verts.copy() for _ in range(15)],
            world=[np.eye(4) for _ in range(15)],
            bone={i: i for i in range(15)},
            textures={},
        )
        tmpl_xpr = doa4_costume.make_xpr(tmpl_model)
        sec_a = bytearray(0x40)
        struct.pack_into("<2I", sec_a, 0, 2, 0xFFFFFFFF)
        struct.pack_into("<2I", sec_a, 8, 0x40, 5)
        sec_a.extend(b"\xf0" + bytes(range(15)) + b"\xfe")
        sec_a += bytes(-len(sec_a) % 4)
        tmpl_cat = struct.pack("<5I", 0x20, 20, 20 + len(sec_a), 20 + len(sec_a), 20 + len(sec_a)) + bytes(sec_a)

        prisms = doa4_costume.stock_shadow_prisms(tmpl_cat, tmpl_xpr)
        self.assertEqual(set(prisms), set(range(15)))

        # Model where shadow bones share obj 0 (also in high): replacement must append 15 slots.
        dst = SimpleNamespace(
            mesh=[SimpleNamespace(materials=[mat])],
            vertices=[verts.copy()],
            world=[np.eye(4)],
            high={0: 0}, low={0: 0}, joint={}, extra={1: [], 9: []}, entries=[], cats=[],
            bone={0: 0},
            shadow={b: 0 for b in range(15)},
        )
        doa4_costume.replace_shadow_prisms(dst, prisms)
        self.assertEqual(len(dst.mesh), 16)
        self.assertEqual([dst.shadow[b] for b in range(15)], list(range(1, 16)))

    def test_iter_doa4_costumes_interface_filtering_and_helena_head_routing(self):
        body_cat_no_head = b"CAT\0" + bytes(20) + bytes([0x90, 0, 0, 0, 0])
        body_cat_with_head = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "doa4"
            src.mkdir()
            (src / "kas06.tpr").write_bytes(b"KAS_T")
            (src / "kas06.cat").write_bytes(body_cat_with_head)
            (src / "hel01.tpr").write_bytes(b"HEL_T")
            (src / "hel01.cat").write_bytes(body_cat_no_head)
            (src / "helAA.tpr").write_bytes(b"HELAA_T")
            (src / "helAA.cat").write_bytes(b"HELAA_C")
            (src / "helAB.cat").write_bytes(b"HELAB_C")
            (src / "hyt00.tpr").write_bytes(b"HYT_T")
            (src / "hyt00.cat").write_bytes(body_cat_with_head)
            (src / "hak00.tpr").write_bytes(b"UNHOSTED_T")
            (src / "hak00.cat").write_bytes(body_cat_with_head)
            stock = root / "play-disc"
            stock.mkdir()

            seen_calls = []
            def fake_convert(name, bt, bc, ht, hc, host, *_a, head_bow_override=True, **_kw):
                seen_calls.append((name, host, ht, hc, head_bow_override))
                return b"XPR_" + name.encode(), b"CAT_" + name.encode(), ["ok"]

            with mock.patch.object(
                doa4_costume,
                "load_stock_host_data",
                return_value=({"kas": b"tk", "hel": b"th", "ein": b"te"}, {"kas": {}, "hel": {}, "ein": {}}),
            ), \
                 mock.patch.object(doa4_costume, "load_stock_shadow_prisms", return_value={}), \
                 mock.patch.object(doa4_costume, "load_stock_effect_packs", return_value={}), \
                 mock.patch.object(doa4_costume, "convert_doa4_costume", side_effect=fake_convert):
                results = list(doa4_costume.iter_doa4_costumes(src, stock))
                filtered = list(doa4_costume.iter_doa4_costumes(src, stock, only={"HYT00"}))
                empty = list(doa4_costume.iter_doa4_costumes(src, stock, only=set()))

        self.assertEqual([c.name for c in results], ["hel01", "hyt00", "kas06"])
        self.assertEqual([(c.fighter, c.host) for c in results], [("hel", "hel"), ("hyt", "ein"), ("kas", "kas")])
        self.assertTrue(all(isinstance(c, doa4_costume.Doa4Costume) for c in results))
        self.assertEqual(results[0].xpr, b"XPR_hel01")
        self.assertEqual(results[0].cat, b"CAT_hel01")
        self.assertEqual(results[0].notes, ["ok"])
        self.assertEqual(seen_calls[0], ("hel01", "hel", b"HELAA_T", b"HELAB_C", True))
        self.assertEqual([c.name for c in filtered], ["hyt00"])
        self.assertEqual(empty, [])


if __name__ == "__main__":
    unittest.main()
