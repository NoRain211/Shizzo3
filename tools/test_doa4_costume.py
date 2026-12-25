# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic-data unit tests for the DOA4 costume reader and converter."""
import math
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

import doa2u_costume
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


def _build_doa4_disc(root, files):
    """An extracted DOA4 disc folder; `files` ({name: bytes}) go in chrthree.afs."""
    (root / "SOUND").mkdir(parents=True)
    (root / "SOUND" / "bgm_stream.xwb").write_bytes(b"")
    (root / "snd.afs").write_bytes(b"")
    for archive in doa4_costume.DOA4_ARCHIVES:
        (root / archive).write_bytes(_build_afs(files if archive == "chrthree.afs" else {"dmy.bin": b""}))
    return root


def _material(blob, number):
    """(cull, colors, flags, tag) of an OBJ record's material command."""
    at = 0xA0
    for _ in range(number):
        at += doa4_format.u32(blob, at + 4)
    colors = struct.unpack_from("<17f", blob, at + 0x20)
    return doa4_format.u32(blob, at + 12), colors, *struct.unpack_from("<2I", blob, at + 0x68)


class Doa4ReaderTests(unittest.TestCase):
    def _xpr2(self, tag=b"TX2D", *, address=0, size=32):
        """One resource whose record names `size` bytes at `address` of a 32-byte payload."""
        hsize = 4 + 16 + 32
        blob = bytearray(12 + hsize + 32)
        struct.pack_into(">4sIII", blob, 0, b"XPR2", hsize, 32, 1)
        struct.pack_into(">4sIII", blob, 16, tag, 20, 32, 0)
        struct.pack_into(">2I", blob, 32 + 12, address, size)
        return blob

    def test_xpr2_reads_resources_and_refuses_truncated_files(self):
        blob = self._xpr2()
        self.assertEqual(x360.Xpr2("kas06", bytes(blob)).of(b"TX2D"), [32])
        for bad in (b"XPR0" + blob[4:], blob[:12], blob[:40]):
            with self.assertRaises(ValueError):
                x360.Xpr2("kas06", bytes(bad))
        struct.pack_into(">I", blob, 12, 0xFFFFFFFF)  # resource count
        with self.assertRaisesRegex(ValueError, "truncated"):
            x360.Xpr2("kas06", bytes(blob))

    def test_buffers_refuse_a_size_past_the_file(self):
        self.assertEqual(x360.buffers(x360.Xpr2("kas06", bytes(self._xpr2(b"IBUF"))), b"IBUF"), [(64, 32)])
        for address, size in ((4, 32), (0, 36)):
            with self.assertRaisesRegex(ValueError, "truncated"):
                x360.buffers(x360.Xpr2("kas06", bytes(self._xpr2(b"IBUF", address=address, size=size))), b"IBUF")

    def test_lists_costumes_and_reads_them_with_their_heads(self):
        own_head = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
        no_head = b"CAT\0" + bytes(20) + bytes([0x90, 0, 0, 0, 0])
        with tempfile.TemporaryDirectory() as tmp:
            disc = _build_doa4_disc(Path(tmp) / "doa4", {
                "kas06.tpr": b"KAS_T", "KAS06.CAT": own_head,
                "hel01.tpr": b"HEL_T", "hel01.cat": no_head,
                "helAA.tpr": b"HELAA_T", "helAA.cat": b"HELAA_C", "helAB.cat": b"HELAB_C",
                "aya00.tpr": b"AYA_T", "aya00.cat": no_head,
                "hak00.tpr": b"HAK_T", "hak00.cat": no_head,
                "kas07.tpr": b"ORPHAN",
            })
            self.assertEqual(doa4_costume.list_doa4_costumes(disc), ["aya00", "hak00", "hel01", "kas06"])
            self.assertEqual(doa4_costume.read_doa4_costume(disc, "kas06"), (b"KAS_T", own_head, None, None))
            # Helena's heads share one mesh; each costume has its own bow.
            self.assertEqual(doa4_costume.read_doa4_costume(disc, "hel01"), (b"HEL_T", no_head, b"HELAA_T", b"HELAB_C"))
            with self.assertRaisesRegex(ValueError, "ayaaa.tpr is not on the DOA4 disc"):
                doa4_costume.read_doa4_costume(disc, "aya00")
            (disc / "snd.afs").unlink()
            with self.assertRaisesRegex(ValueError, "Choose a Dead or Alive 4"):
                doa4_costume.list_doa4_costumes(disc)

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
        xpr = x360.Xpr2("big", bytes(blob))
        with mock.patch.object(x360, "tiled_addresses", side_effect=AssertionError("should not allocate")):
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
        indices = np.array([0, 1, 2, -1, 0, 1, 2], dtype=np.int32)
        self.assertEqual(doa4_costume.triangles(doa4_costume.stitch(indices)), [(0, 1, 2), (0, 1, 2)])
        self.assertEqual(doa4_costume.triangles(doa4_costume.stitch(indices, flip=True)), [(1, 0, 2), (1, 0, 2)])

    def test_quantize_handles_zero_and_midpoint_weights(self):
        np = doa4_format.np
        q = doa4_rig.quantize(np.array([
            [0.0, 0.0, 0.0],
            [0.25, 0.75, 0.0],
            [0.5, 0.0, 0.5],
        ], dtype=np.float32))
        self.assertEqual(q.tolist(), [0, 12, 4])

    def test_parent_cycle_is_refused(self):
        node = tuple(doa4_format.np.eye(4).ravel())
        with mock.patch.object(x360, "hierarchy", return_value=[(node, 0, -1), (node, 1, 2), (node, 2, 1)]):
            with self.assertRaisesRegex(ValueError, "own ancestor"):
                x360.world_matrices(None)

    def test_head_objects_are_numbered_after_the_bodys(self):
        np = doa4_format.np
        head = SimpleNamespace(d=b"", chunks=lambda: {"MdlGeo": SimpleNamespace(offs=[0, 1, 2, 3])})
        model = SimpleNamespace(base=2, sources=[None, head])
        with mock.patch.object(x360, "Chunk", side_effect=lambda _data, offset: offset), \
             mock.patch.object(x360, "decls", return_value=[(0, 0, 10, 0, 32, [])]) as decls:
            self.assertEqual(doa4_physics.vertex_indices(model, 5, np.array([64], np.uint32)).tolist(), [2])
        decls.assert_called_once_with(b"", 3)

    def test_low_maps_read_a_section_that_ends_with_the_file(self):
        copies = struct.pack(">3I", 32, 64, 0xFFFFFFFF)
        section = struct.pack(">4I", 0xFA << 24, 16, 0xFF << 24, 0) + struct.pack(">HHH2xI", 0xFFFF, 3, 4, 28) + copies
        cat = b"CAT\0" + struct.pack(">5I", 24, 24, 0, 0, 0) + section
        model = SimpleNamespace(cats=[(cat, 0)])
        with mock.patch.object(doa4_physics, "vertex_indices", side_effect=lambda _m, _o, refs: refs // 32):
            self.assertEqual(list(doa4_physics.low_maps(model)), [(3, 4, struct.pack("<2I", 32, 64))])

    def test_adapt_skeleton_matches_target_offsets(self):
        np = doa4_format.np
        # Build a synthetic 15-bone skeleton with eyes and slightly shorter limbs.
        origins = {2: np.array([0.5, 0.9, 0.0])}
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
        bones = sorted(origins)
        verts = [np.zeros((1, 8), dtype=np.float32) for _ in bones]
        # A vertex at a joint moves with it: the waist on the hips, the elbow on the upper arm,
        # and above the shoulder, level with the neck, the torso.
        shoulder = base_offs[8] * (1, 0, 1) + base_offs[1] * (0, 1, 0)
        moves = {2: (base_offs[0], target[0]), 8: (base_offs[4], target[4]),
                 0: (shoulder, shoulder + target[8] - base_offs[8])}
        for bone, (before, _after) in moves.items():
            verts[bones.index(bone)][0, :3] = before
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
        for bone, (_before, after) in moves.items():
            np.testing.assert_allclose(model.vertices[bones.index(bone)][0, :3], after, atol=1e-6, err_msg=f"bone {bone}")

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
        model2 = SimpleNamespace(entries=recs, cats=[(cat, 0)], shift=None, local=set())
        with mock.patch.object(doa4_physics, "vertex_indices", side_effect=lambda _m, _o, arr: arr):
            out = doa4_physics.physics_section(model2, doa4_format.MAX_CHAIN_LINKS)
        rec_out = struct.unpack_from("<II", out, 0)[1]
        lt_out, wt_out, at_out = struct.unpack_from("<3I", out, rec_out + 52)
        p54_out = struct.unpack_from("<I", out, rec_out + 0x54)[0]
        self.assertGreater(lt_out, 0)
        self.assertEqual(at_out - wt_out, rows * 4)
        self.assertEqual(list(struct.unpack_from(f"<{rows}I", out, at_out)), [0x1000 * (i + 1) for i in range(rows)])
        self.assertGreater(p54_out, 0)
        self.assertAlmostEqual(struct.unpack_from("<5f", out, p54_out + 4)[4], 0.125, places=5)

        # A grid of separators alone has no free nodes, so it moves no vertices.
        for k in range(rows * cols):
            struct.pack_into(">f", sec, pts_off + (rows + k) * 16, 999.0)
        cat = cat[:24] + bytes(sec)
        model2.entries, model2.cats = list(doa4_physics.records(cat, 0)), [(cat, 0)]
        with mock.patch.object(doa4_physics, "vertex_indices", side_effect=lambda _m, _o, arr: arr):
            out = doa4_physics.physics_section(model2, doa4_format.MAX_CHAIN_LINKS)
        lengths_at, _widths, _angles, _points, refs_at = struct.unpack_from(
            "<5I", out, struct.unpack_from("<II", out, 0)[1] + 52)
        self.assertEqual(refs_at, lengths_at, "the vertex list before the length table is empty")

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
        pivots = {joint.bone: np.array(joint.pivots) for joint in doa2u_costume._read_joints(cat, False)}
        # Neck keeps template pivot.
        self.assertTrue(np.allclose(pivots[1], np.reshape(neck_piv, (4, 4))[:, :3], atol=1e-6))
        # Shoulder uses boundary centroids p0=(0.05,0,0), p1=(-0.05,0,0) ignoring unused v5.
        piv = pivots[8]
        delta = origins[0] - origins[8]
        p0 = np.array([0.05, 0.0, 0.0])
        p1 = np.array([-0.05, 0.0, 0.0])
        span = 0.2 * (p0 - p1)
        self.assertTrue(np.allclose(piv[0], p0, atol=1e-6))
        self.assertTrue(np.allclose(piv[1], p1 - delta, atol=1e-6))
        self.assertTrue(np.allclose(piv[2], (p1 - delta) + span, atol=1e-6))
        self.assertTrue(np.allclose(piv[3], p0 - span, atol=1e-6))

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
        )
        xpr = doa4_costume.make_xpr(model)
        objs = doa2u_costume.parse_doa2u(xpr)
        self.assertEqual([obj.weights for obj in objs], [0, 1])
        v9 = np.frombuffer(objs[1].vertices, "<f4").reshape(3, 9)
        self.assertTrue(np.allclose(v9[:, 3], [0.75, 0.5, 0.1], atol=1e-6))

        tmpl = struct.pack("<5I", 0x20, 20, 20, 20, 20) + bytes(4)
        with mock.patch.object(doa4_costume, "apa_block", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_physics, "physics_section", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_costume, "physics_section", return_value=b"\x00" * 16), \
             mock.patch.object(doa4_costume, "physics_pool_bytes", return_value=0), \
             mock.patch.object(doa4_costume, "morph_sets", return_value=[]), \
             mock.patch.object(doa4_costume, "_fit_morphs", return_value=b""):
            cat = doa4_costume.make_cat(model, tmpl)
        self.assertEqual(doa2u_costume._doa2u_lists(cat).weighted, [(doa4_costume.LEG_BLEND_PALETTE[6], 1)])
        self.assertEqual([joint.bone for joint in doa2u_costume._read_joints(cat, False)], [1])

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
        _cull, colors, _flags, tag = _material(blob, 0)
        self.assertEqual(tag, doa4_costume._DOA2U_SKIN_SPEC_KEY)
        self.assertAlmostEqual(colors[16], 10.0, places=5)
        _cull, colors, _flags, tag = _material(blob, 1)
        self.assertEqual(tag, doa4_costume.HELENA_BOW_TAG)
        self.assertAlmostEqual(colors[0], 1.25, places=5)
        self.assertEqual(math.copysign(1.0, colors[6]), 1.0)

        # Jann Lee back-to-back hair sheets get 0xFF00004C, specular (flags 3), cull=1.
        jmat = x360.Material(np.array([0, 1, 2, -1, 3, 4, 5], dtype=np.int32), 0, hair_colors, True, False)
        jmodel = SimpleNamespace(
            name="jan00", base=10, bone={0: 1},
            vertices=[verts], mesh=[SimpleNamespace(materials=[jmat])], world=[np.eye(4)],
        )
        jblob = doa4_costume.object_data(jmodel, 0, 0, 0, {(0, 0): 0})
        cull, _colors, flags, tag = _material(jblob, 0)
        self.assertEqual((cull, flags, tag), (1, 3, 0xFF00004C))

    def test_ayane_head_sorts_blended_front_fringe_after_rear_hair(self):
        np = doa4_format.np
        body_mesh = SimpleNamespace(vertices=np.zeros((3, 8), dtype=np.float32), weights=None, materials=[])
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
        head_mesh = SimpleNamespace(vertices=head_verts, weights=None, materials=[front_fringe, rear_hair])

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
        )
        removed = doa4_costume.prune_unused_objects(model)
        self.assertEqual(removed, 2)
        self.assertEqual(len(model.mesh), 2)
        self.assertEqual(doa4_costume.mpp_info(model, 0)[2], 1)

        # >128 objects raises ValueError in check_object_limit.
        big = SimpleNamespace(mesh=[None] * 129)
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
        self.assertEqual(len(prisms), 15)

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

        # Nor may a prism take the place of an object that only the last morph, the chest, moves.
        dst.shadow, dst.high, dst.low = {b: 0 for b in range(15)}, {}, {}
        with mock.patch.object(doa4_costume, "mpp_info", side_effect=lambda _m, slot: (b"", 0, 0, 0, 0) if slot == 4 else None):
            doa4_costume.replace_shadow_prisms(dst, prisms)
        self.assertNotIn(0, dst.shadow.values())


if __name__ == "__main__":
    unittest.main()
