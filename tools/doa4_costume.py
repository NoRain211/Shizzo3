# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 4 costume to a decrypted DOA2U .xpr/.cat pair.

The first half of the DOA4 -> DOA3 conversion: it reads one costume (big-endian
XPR2 .tpr and CAT) from the player's DOA4 disc, fits it to a stock DOA2U rig from
the player's DOA2U disc, and leaves the rest to ``doa2u_costume``.
See ``docs/doa4-costumes.md``.
"""
from __future__ import annotations

from functools import lru_cache
from pathlib import Path
import re
import struct

try:
    import numpy as np
except ImportError:
    np = None

import disc_source
import doa2u_costume
from doa4_format import (
    CAT_LIMIT,
    MAX_CHAIN_LINKS,
    PHYSICS_POOL_LIMIT,
    SLOT_OBJECTS,
    apa_block,
    apv_sets,
    check_physics_limits,
    nearest,
    pack_apv_section,
    physics_pool_bytes,
    pose_tables,
    remap_model_object,
    rgba8,
    u32,
)
from doa4_physics import low_maps, mcl_objects, physics_section, records, vertex_indices
from doa4_rig import PARENT, WRIST, adapt_skeleton, compare_skeleton, measure_stock_offsets, quantize
import doa4_x360 as x360

DOA4_ARCHIVES = ("chrone.afs", "chrtwo.afs", "chrthree.afs")
COSTUME_STEM = re.compile(r"^[a-z]{3}[0-9]{2}$")

# DOA4 pairs five Helena head CATs (helAA..helAE) with one shared helAA.tpr in
# chrthree.afs; each CAT holds that costume's bow override (tag 0x004d001a).
# DOA4 has no hel04 costume; hel06 embeds its own head and carries the override
# inside hel06.cat.
HELENA_HEAD_CAT = {
    "hel00": "helaa",
    "hel01": "helab",
    "hel02": "helac",
    "hel03": "helad",
    "hel05": "helae",
}

# DOA3 fighters DOA2U lacks, fitted to the DOA2U rig nearest their DOA4 skeleton.
RIG_OF = {"hyt": "ein", "cri": "kor", "bra": "jan"}


def shadow_normals(mesh):
    """The 12-byte declarations have no normals or UVs. Sum face area vectors."""
    pos = mesh.vertices[:, :3].astype(float)
    normal = np.zeros_like(pos)
    for mat in mesh.materials:
        start = 0
        for stop in [*np.flatnonzero(mat.indices < 0), len(mat.indices)]:
            line = mat.indices[start:stop]
            start = stop + 1
            a, b, c = line[:-2], line[1:-1], line[2:]
            face = np.cross(pos[b] - pos[a], pos[c] - pos[a])
            face[1::2] *= -1
            for idx in (a, b, c):
                np.add.at(normal, idx, face)
    normal[~normal.any(axis=1)] = (0, 1, 0)
    return normal


# ---- The stock DOA2U rig ----------------------------------------------------

def stock_shadow_prisms(cat, xpr):
    """The 15 shadow volumes of a stock DOA2U costume, one per bone."""
    objects = doa2u_costume.parse_doa2u(xpr)
    prisms = []
    for number in doa2u_costume._doa2u_lists(cat).shadow:
        obj = objects[number]
        material = x360.Material(
            indices=np.frombuffer(obj.indices, "<u2").astype(np.int32),
            texture=None, colors=(1.0,) * 13, blend=False, cull=False,
        )
        prisms.append(x360.Mesh(np.frombuffer(obj.vertices, "<f4").reshape(-1, 8), None, [material]))
    return prisms


@lru_cache(maxsize=None)
def load_stock_rig(stock, archive, host):
    """(``<host>00.cat``, 14 joint offsets, shadow prisms) from the DOA2U disc at ``stock``.

    A costume with weighted legs has no joints there to measure, so the offsets
    come from as many of the host's costumes as it takes.
    """
    source = disc_source.open_source(str(stock))
    try:
        names, spans = disc_source.read_afs_index(source, archive)
        spans = dict(zip(map(str.lower, names), spans))
        offsets = {}
        for number in range(25):
            pair = [spans.get(f"{host}{number:02d}.{kind}") for kind in ("cat", "xpr")]
            if None in pair:
                if number == 0:
                    raise ValueError(f"{host}00 is not on the DOA2U disc")
                continue
            cat, xpr = (source.read_at(archive, *span) for span in pair)
            cat, xpr = doa2u_costume.decrypt_cat(cat), doa2u_costume.decrypt_xpr(xpr)
            if number == 0:
                template, prisms = cat, stock_shadow_prisms(cat, xpr)
            offsets = {**dict(measure_stock_offsets(cat, xpr)), **offsets}
            if offsets.keys() == PARENT.keys():
                return template, offsets, prisms
    finally:
        source.close()
    raise ValueError(f"no DOA2U costume of {host} has joints for bones {sorted(PARENT.keys() - offsets.keys())}")


def replace_shadow_prisms(model, shadow_prisms):
    """Replace DOA4 3D shadow-map meshes in `model.shadow` with the host's stock tag-5 prisms.

    Reuses dedicated DOA4 shadow object slots in place whenever they are not
    referenced by visible geometry, physics, or morphs; appends new prism objects
    only for bones whose shadow entry fell back to a shared high/low mesh.
    """
    used_non_shadow = (
        set(model.high.values())
        | set(model.low.values())
        | set(model.joint.values())
        | {obj for lst in model.extra.values() for _b, obj in lst}
        | {entry[2] for entry in model.entries}
    )
    for slot in range(5):
        info = mpp_info(model, slot)
        if info is not None:
            used_non_shadow.add(info[2])

    old_shadow = dict(model.shadow)
    spare_slots = [
        oi for oi in dict.fromkeys(old_shadow.values())
        if oi not in used_non_shadow
    ]
    targets = {}
    assigned = set()
    for bone in range(15):
        oi = old_shadow.get(bone)
        if oi is not None and oi not in used_non_shadow and oi not in assigned:
            targets[bone] = oi
            assigned.add(oi)
    for bone in range(15):
        if bone in targets:
            continue
        free = next((s for s in spare_slots if s not in assigned), None)
        if free is not None:
            targets[bone] = free
            assigned.add(free)
        else:
            targets[bone] = len(model.mesh)
            model.mesh.append(None)
            model.vertices.append(None)
            model.world.append(None)
            assigned.add(targets[bone])
    for bone in range(15):
        target = targets[bone]
        model.mesh[target] = shadow_prisms[bone]
        model.vertices[target] = shadow_prisms[bone].vertices.copy()
        model.world[target] = np.eye(4, dtype=np.float32)
        model.bone[target] = bone
        model.shadow[bone] = target


# ---- DOA4 costume assembly --------------------------------------------------

class Costume:
    def __init__(self, body, body_cat, head=None, head_cat=None):
        self.name = body.name
        self.helena_bow_override = None
        if self.name.startswith("hel"):
            for cat in (head_cat, body_cat):
                if cat is None:
                    continue
                ov = x360.material_overrides(cat).get(HELENA_BOW_TAG & 0x00FFFFFF)
                if ov is not None:
                    self.helena_bow_override = ov
                    break
        self.sources = [body] + ([head] if head else [])
        self.mesh = [m for x in self.sources for m in x360.meshes(x)]
        self.body_cat = body_cat
        self.high, self.joint, self.low, self.shadow = x360.lists(body_cat)
        self.extra = {1: [], 9: []}
        bm = x360.world_matrices(body)
        self.base = len(bm)
        self.world = [bm[i] for i in range(self.base)]
        self.cats = [(body_cat, 0)]
        for a, k in ((4, 32), (10, 33)):
            if k in self.joint:
                self.high.setdefault(a, self.joint.pop(k))
        for a in [a for a in self.joint if a not in PARENT]:
            # DOA2U has no joint for these bones (eyes): draw them rigidly.
            self.high.setdefault(a, self.joint.pop(a))
        if head:
            self.cats.insert(0, (head_cat, self.base))
            hh, _hj, hl, hs = x360.lists(head_cat)
            for group, other in ((self.high, hh), (self.low, hl), (self.shadow, hs)):
                group.update({b: self.base + i for b, i in other.items()})
            # Separate heads can be exported in neck, chest or root space.
            hm = x360.world_matrices(head)
            neck = bm[self.joint[1]][3, :3]
            for i in range(len(hm)):
                m = hm[i].copy()
                group = hl if i in hl.values() else hs if i in hs.values() else hh
                root = hm[group[1]][3, :3]
                if np.linalg.norm(root) < 1e-5:
                    m = m @ bm[self.joint[1]]
                elif np.linalg.norm(root - neck) > 1e-5:
                    m[3, :3] += neck - root
                self.world.append(m)
        if not self.low:
            self.low = {b: self.high[b] for b in range(15) if b in self.high}
        # The target draw list needs all 15 slots, even for a partial shadow list.
        fallback = self.high.get(0, 0)
        self.shadow = {b: self.shadow.get(b, self.low.get(b, fallback)) for b in range(15)}
        self.origins = {b: self.world[i][3, :3] for b, i in self.high.items()}
        self.bone = {}
        for group in (self.high, self.joint, self.low, self.shadow):
            for b, i in group.items():
                if b in self.origins:
                    self.bone.setdefault(i, b)
        self.local = set()
        self.entries = []
        for cat, base in self.cats:
            for entry in records(cat, base):
                _kind, off, obj, src, tag = entry
                if obj >= len(self.mesh):
                    raise ValueError(f"unknown physics target {obj}")
                if tag in (3, 65535):
                    b = src[off + (3 if tag == 3 else 1)]
                    self.bone.setdefault(obj, b)
                    self.local.add(obj)
                self.entries.append(entry)
            for detail, variant, op, b, obj in x360.commands(cat):
                if op == 0x90 and variant is None and obj + base not in self.bone and b in self.origins:
                    self.extra[9 if detail else 1].append((b, obj + base))
                    self.bone[obj + base] = b
        nodes = x360.hierarchy(body)
        for _, i, par in nodes:
            if par >= 0 and nodes[par][1] in self.bone and i not in self.bone:
                if self.bone[nodes[par][1]] == 2:
                    self.bone[i] = 2
        for i in range(len(self.mesh)):
            if i in self.bone:
                continue
            b = min(self.origins, key=lambda b: np.linalg.norm(self.world[i][3, :3] - self.origins[b]))
            self.bone[i] = 1 if i >= self.base else b
        self.vertices = []
        self.textures = {}
        for i, m in enumerate(self.mesh):
            matrix = self.world[i]
            v = m.vertices.copy()
            origin = matrix[3, :3] if i in self.local else self.origins[self.bone[i]]
            v[:, :3] = v[:, :3] @ matrix[:3, :3] + matrix[3, :3] - origin
            source = (
                shadow_normals(m)
                if i in self.shadow.values() and not v[:, 3:6].any()
                else v[:, 3:6]
            )
            normal = source @ np.linalg.inv(matrix[:3, :3]).T
            lengths = np.linalg.norm(normal, axis=1, keepdims=True)
            normal[lengths[:, 0] == 0] = (0, 1, 0)
            v[:, 3:6] = normal / np.where(lengths > 0, lengths, 1)
            self.vertices.append(v)
            for mat in m.materials:
                key = (int(i >= self.base), mat.texture)
                if mat.texture is not None and key not in self.textures:
                    self.textures[key] = x360.texture(self.sources[key[0]], key[1])
        if head and self.name.startswith("aya") and self.high.get(1, -1) >= self.base:
            # Blended cards draw in material order with depth writes on. ayaaa lists
            # its fringe before the rear hair, so the fringe's soft edge hid that
            # hair and showed scalp across the crown.
            v = self.vertices[self.high[1]]
            self.mesh[self.high[1]].materials.sort(
                key=lambda mat: mat.blend and v[np.unique(mat.indices[mat.indices >= 0]), 2].mean() >= 0.04
            )


def prune_unused_objects(model):
    """Drop DOA4 meshes no draw list, joint, physics, morph, or cloth layer references."""
    total = len(model.mesh)
    refs = set(model.high.values()) | set(model.low.values()) | set(model.shadow.values()) | set(model.joint.values())
    for items in model.extra.values():
        refs.update(obj for _bone, obj in items)
    orig_base = model.base
    for _kind, off, obj, src, tag in model.entries:
        refs.add(obj)
        if tag not in (2, 3):
            anchor, = x360.u32s(src, off + 0x44, 1)
            if anchor:
                refs.add(src[off + 2] + (orig_base if obj >= orig_base else 0))
    for high, low, _ in low_maps(model):
        refs.update((high, low))
    mcl = mcl_objects(model)
    if mcl is None:
        return 0
    refs.update(mcl)
    for slot in range(5):
        info = mpp_info(model, slot)
        if info:
            refs.add(info[2])
    keep = [i for i in range(total) if i in refs]
    removed = total - len(keep)
    if not removed:
        return 0
    remap = [None] * total
    for new, old in enumerate(keep):
        remap[old] = new
    model.orig_base = orig_base
    model.obj_map = remap
    model.obj_source = [
        (0, old) if old < orig_base else (1, old - orig_base)
        for old in keep
    ]
    model.base = sum(1 for old in keep if old < orig_base)
    model.mesh = [model.mesh[old] for old in keep]
    model.vertices = [model.vertices[old] for old in keep]
    model.world = [model.world[old] for old in keep]
    model.high = {b: remap[obj] for b, obj in model.high.items()}
    model.low = {b: remap[obj] for b, obj in model.low.items()}
    model.shadow = {b: remap[obj] for b, obj in model.shadow.items()}
    model.joint = {b: remap[obj] for b, obj in model.joint.items()}
    model.bone = {remap[obj]: bone for obj, bone in model.bone.items() if remap[obj] is not None}
    model.local = {remap[obj] for obj in model.local}
    model.extra = {
        key: [(bone, remap[obj]) for bone, obj in items]
        for key, items in model.extra.items()
    }
    model.entries = [
        (kind, off, remap[obj], src, tag)
        for kind, off, obj, src, tag in model.entries
    ]
    return removed


def check_object_limit(model):
    if len(model.mesh) > SLOT_OBJECTS:
        raise ValueError(f"costume has {len(model.mesh)} objects, exceeding the {SLOT_OBJECTS}-object fighter slot table")


def sphere(points):
    center = (points.min(0) + points.max(0)) * 0.5
    radius = np.linalg.norm(points.astype(float) - center, axis=1).max()
    return struct.pack("<4f", *center, radius + 1e-6)


def stitch(indices, *, flip=False):
    """Stitch primitive-restart strips into one DOA2U strip, preserving DOA4 winding."""
    out = []
    start = 0
    for stop in [*np.flatnonzero(indices == -1), len(indices)]:
        seq = indices[start:stop].tolist()
        start = stop + 1
        if not seq:
            continue
        if len(seq) < 3:
            raise ValueError(f"degenerate strip length {len(seq)}")
        if out:
            out.extend([out[-1], seq[0]])
            if (len(out) % 2) != int(flip):
                out.append(seq[0])
        elif flip:
            out.append(seq[0])
        out.extend(seq)
    return out


HELENA_BOW_TAG = 0xFF4D001A
# DOA2U's fighter material override table matches standard female skin on
# truncated specular tag 0xFF191926 (0.15, 0.10, 0.10).
_DOA2U_SKIN_SPEC_KEY = 0xFF191926
_DOA2U_SKIN_COLORS = (
    1.0, 1.0, 1.0, 1.0,
    1.0, 1.0, 1.0, 1.0,
    0.15, 0.1, 0.1, 1.0,
    0.0, 0.0, 0.0, 0.0,
    10.0,
)
_DOA2U_SKIN_HOSTS = frozenset({"aya", "hel", "kas", "kor", "lei", "tin"})


def _doa4_skin_spec(model):
    """Return raw specular RGB of bone 1's first untinted opaque skin material."""
    head_obj = getattr(model, "high", {}).get(1)
    if head_obj is None or head_obj >= len(model.mesh):
        return None
    for mat in model.mesh[head_obj].materials:
        if mat.blend or mat.texture is None or not mat.colors[12]:
            continue
        if all(abs(c - 1.0) <= 1e-4 for c in mat.colors[0:3]):
            return tuple(mat.colors[8:11])
        return None
    return None


def _trunc_rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0) << (8 * i) for i, c in enumerate(color))


def _is_back_to_back_sheets(vertices, indices):
    """True when >=90% of vertices pair at the same position with opposite normals."""
    uv = np.unique(indices)
    if len(uv) < 6:
        return False
    qpos = np.round(vertices[uv, :3] * 10000.0).astype(np.int64)
    nrm = vertices[uv, 3:6]
    groups = {}
    for local, key in enumerate(map(tuple, qpos)):
        groups.setdefault(key, []).append(local)
    paired = 0
    for group in groups.values():
        if len(group) >= 2:
            gn = nrm[group]
            paired += int((gn @ gn.T < -0.9).any(axis=1).sum())
    return paired >= 0.9 * len(uv)


# DOA2U hardware vertex-blend palette slots: child/parent leg pairs drawn via
# tag-1 op=2 (D3DFVF_XYZB1) instead of section D's 16-tag spline solver.
LEG_BLEND_PALETTE = {6: 6, 12: 7, 7: 8, 13: 9}


def leg_blend_objects(model):
    """Map promoted leg bone -> OBJ index for joints eligible for XYZB1 blending."""
    joints = getattr(model, "joint", None)
    if not joints:
        return {}
    out = {}
    for bone in sorted(LEG_BLEND_PALETTE):
        obj = joints.get(bone)
        if obj is None:
            continue
        weights = getattr(model.mesh[obj], "weights", None)
        if weights is not None and weights.ndim == 2 and weights.shape[1] >= 2:
            out[bone] = obj
    return out


def leg_blend_own_weight(weights):
    """Continuous own-bone blend weight for DOA2U XYZB1 (1 - parent fraction)."""
    w = np.maximum(np.asarray(weights, dtype=np.float64), 0.0)
    total = w.sum(1)
    parent = np.divide(w[:, 1] + 0.5 * w[:, 2:].sum(1), total, out=np.zeros(len(w)), where=total > 0)
    return np.clip(1.0 - parent, 0.0, 1.0).astype(np.float32)


def object_data(model, i, at, vo, tex_ids, *, nw=0):
    v = model.vertices[i]
    flip = bool(np.linalg.det(model.world[i][:3, :3]) < 0)
    mats, indices = bytearray(), []
    for mat in model.mesh[i].materials:
        seq = stitch(mat.indices, flip=flip)
        tex = b""
        blend = 0
        if mat.texture is not None:
            key = (int(i >= model.base), mat.texture)
            # Both eye maps have an opaque DXT5 alpha plane.
            blend = int(mat.blend and model.bone[i] not in (17, 21))
            tex = struct.pack("<4I", tex_ids[key], 0, blend, 0x400)
        colors = list(mat.colors[:12]) + [0.0, 0.0, 0.0, 0.0, mat.colors[12]]
        colors[3] = colors[7] = colors[11] = 1.0
        # Every stock DOA2U material has ambient 1; DOA4's 0.5 tints shaded skin blue.
        colors[4:7] = [1.0, 1.0, 1.0]
        if tex and not colors[16]:
            colors[8:11] = [0.0, 0.0, 0.0]
        spec_key = _trunc_rgba8(colors[8:11]) | 0xFF000000
        jann_hair = bool(
            tex
            and model.name.startswith("jan")
            and model.bone.get(i) == 1
            and spec_key == 0xFF00004C
        )
        rounded_tag = rgba8(colors[8:11]) | 0xFF000000
        skin_spec = getattr(model, "skin_spec", None)
        skin_match = bool(
            tex
            and not blend
            and skin_spec is not None
            and mat.colors[12]
            and all(abs(c - 1.0) <= 1e-4 for c in mat.colors[0:3])
            and tuple(mat.colors[8:11]) == skin_spec
        )
        helena_bow_ov = getattr(model, "helena_bow_override", None)
        if skin_match:
            colors = list(_DOA2U_SKIN_COLORS)
        elif (
            tex
            and helena_bow_ov is not None
            and model.bone.get(i) == 1
            and rounded_tag == HELENA_BOW_TAG
        ):
            bow_power = 0.0 if helena_bow_ov[12] == 0.0 else float(helena_bow_ov[12])
            bow_spec = (helena_bow_ov[8], helena_bow_ov[9], helena_bow_ov[10]) if bow_power else (0.0, 0.0, 0.0)
            colors = [
                0.0 if c == 0.0 else float(c)
                for c in (
                    helena_bow_ov[0], helena_bow_ov[1], helena_bow_ov[2], 1.0,
                    helena_bow_ov[4], helena_bow_ov[5], helena_bow_ov[6], 1.0,
                    bow_spec[0], bow_spec[1], bow_spec[2], 1.0,
                    0.0, 0.0, 0.0, 0.0,
                    bow_power,
                )
            ]
        cull = int(mat.cull or (jann_hair and _is_back_to_back_sheets(v, seq)))
        render_flags = 3 if tex and (not blend or jann_hair) else 1
        mat_tag = _DOA2U_SKIN_SPEC_KEY if skin_match else (spec_key if jann_hair else rounded_tag)
        mats += struct.pack("<4I", 0x80000000 | blend, 0x80 + len(tex), 0, cull)
        mats += sphere(v[seq, :3])
        mats += struct.pack("<17f3I", *colors, len(tex) // 16, render_flags, mat_tag)
        mats += tex + struct.pack("<4I", 32, len(indices), len(seq) - 2, 2)
        indices.extend(seq)
    if len(v) >= 65536:
        raise ValueError(f"OBJ {i} vertex count {len(v)} exceeds 16-bit index limit")
    head = bytearray(0xA0)
    struct.pack_into("<4s3I", head, 0, b"OBJ\0", nw, 4, len(indices))
    head[16:32] = sphere(v[:, :3])
    struct.pack_into("<4I", head, 32, len(v), vo, len(indices), at + len(head) + len(mats) + 8)
    return head + mats + struct.pack("<II", 0, 0x12345678) + np.asarray(indices, "<u2").tobytes()


def vertex_data(model, i, *, blend):
    """OBJ `i`'s vertices as DOA2U stores them; blended ones carry their own bone's weight."""
    v = model.vertices[i]
    if not blend:
        return v.astype("<f4").tobytes()
    # DOA2U D3DFVF_XYZB1 layout: [pos3, own_weight, norm3, uv2] (36 bytes).
    out = np.empty((len(v), 9), dtype="<f4")
    out[:, :3] = v[:, :3]
    out[:, 3] = leg_blend_own_weight(model.mesh[i].weights)
    out[:, 4:9] = v[:, 3:8]
    return out.tobytes()


def make_xpr(model):
    check_object_limit(model)
    leg_objs = set(leg_blend_objects(model).values())
    n = len(model.mesh)
    tex_ids = {key: k for k, key in enumerate(model.textures)}
    blob = bytearray(0x28 + n * 4)
    struct.pack_into("<4s3I", blob, 0, b"XPR0", 0, 0, 0x80000000)
    struct.pack_into("<4s4I", blob, 20, b"MDL\0", n, len(tex_ids), 0, n)
    directory, data = bytearray(), bytearray()
    fix = []
    for i in range(n):
        struct.pack_into("<I", blob, 0x28 + 4 * i, len(blob))
        fix.append(len(blob) + 0x24)
        blend = i in leg_objs
        blob += object_data(model, i, len(blob), len(data), tex_ids, nw=int(blend))
        directory += struct.pack("<3I", 0x800001, len(data), 0)
        data += vertex_data(model, i, blend=blend)
    blob += bytes(-len(blob) % 4)
    struct.pack_into("<I", blob, 16, len(blob) - 20)
    for fmt, w, h, raw in model.textures.values():
        data += bytes(-len(data) % 128)
        flags = 0x10029 | fmt << 8 | (w.bit_length() - 1) << 20 | (h.bit_length() - 1) << 24
        directory += struct.pack("<5I", 0x40001, len(data), 0, flags, 0)
        data += raw
    blob += directory + b"\xff" * 4
    blob += bytes(-len(blob) % 2048)
    data += bytes(-len(data) % 2048)
    for p in fix:
        struct.pack_into("<I", blob, p, u32(blob, p) + len(blob))
    struct.pack_into("<II", blob, 4, len(blob) + len(data), len(blob))
    return bytes(blob + data)


# ---- DOA4 morphs (MPV/MPP -> DOA2U APV) -------------------------------------

def mpp_info(model, slot):
    for cat, base in model.cats:
        mpv, = x360.u32s(cat, 12, 1)
        if not mpv or cat[mpv:mpv + 4] != b"MPV\0" or slot >= x360.u32s(cat, mpv + 32, 1)[0]:
            continue
        off = mpv + x360.u32s(cat, mpv + 36 + 4 * slot, 1)[0]
        if off == mpv:
            continue
        if cat[off:off + 4] != b"MPP\0":
            raise ValueError(f"expected MPP header in slot {slot}")
        obj, mode, count = x360.u32s(cat, off + 12, 3)
        first, = x360.u32s(cat, off + 24, 1)
        if x360.u32s(cat, off + first, 1)[0] == 0xFFFFFFFF:
            return None
        return cat, off, remap_model_object(model, obj + base), mode, count
    return None


def mpp(model, slot):
    cat, off, obj, mode, count = mpp_info(model, slot)
    offsets = x360.u32s(cat, off + 24, count + 1)
    raw = np.frombuffer(cat, ">u4", (offsets[1] - offsets[0]) // 4, off + offsets[0])
    raw = raw[:np.flatnonzero(raw == 0xFFFFFFFF)[0]]
    group = (raw >> 31).cumsum().astype(int)
    ids = vertex_indices(model, obj, raw & 0x7FFFFFFF)
    n, stride = group[-1] + 1, 6 if mode else 3
    poses = np.stack([np.frombuffer(cat, ">f4", n * stride, off + p).reshape(n, stride)
                      for p in offsets[1:]])
    delta = model.vertices[obj][ids, :3] - poses[0, group, :3]
    if abs(delta).max() > 2e-6:
        poses[:, group, :3] += delta
    vi, first, inverse = np.unique(ids, return_index=True, return_inverse=True)
    if not np.array_equal(group[first][inverse], group):
        raise ValueError(f"inconsistent welded vertex groups in MPP slot {slot}")
    return vi, group[first], poses


def _share_hand_sets(sets):
    """Align APV sets 0 (right) and 1 (left) so mirrored hand positions share storage."""
    if len(sets) < 2:
        return
    m0, vi0, p0 = sets[0]
    m1, vi1, p1 = sets[1]
    if (m0 & 0x80000000) != 0 or (m1 & 0x80000000) == 0:
        return
    if p0.shape[0] != p1.shape[0] or p0.shape[2] != p1.shape[2] or len(vi0) == 0 or len(vi1) == 0:
        return
    if len(np.unique(vi0)) != len(vi0):
        vi0, first0 = np.unique(vi0, return_index=True)
        p0 = p0[:, first0]
    if len(np.unique(vi1)) != len(vi1):
        vi1, first1 = np.unique(vi1, return_index=True)
        p1 = p1[:, first1]
    scale = np.array([1.0, 1.0, 1.0, 0.01, 0.01, 0.01])[:p0.shape[2]]
    u0, i0, inv0 = np.unique(np.round(p0[0], 5), axis=0, return_index=True, return_inverse=True)
    u1, i1, inv1 = np.unique(np.round(p1[0], 5), axis=0, return_index=True, return_inverse=True)
    if len(u0) == len(u1):
        r_feat, l_feat = p0[0, i0] * scale, p1[0, i1] * scale
    else:
        u0, i0, inv0 = np.unique(np.round(p0[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        u1, i1, inv1 = np.unique(np.round(p1[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        if len(u0) != len(u1):
            return
        r_feat, l_feat = p0[0, i0, :3], p1[0, i1, :3]
    dist, match = nearest(r_feat, l_feat)
    if dist.max() >= 1e-4 or len(np.unique(match)) != len(u0):
        return
    inv1_m = match[inv1]
    sizes = np.maximum(np.bincount(inv0, minlength=len(u0)),
                       np.bincount(inv1_m, minlength=len(u0)))
    g0 = np.concatenate([np.resize(np.flatnonzero(inv0 == i), sz) for i, sz in enumerate(sizes)])
    g1 = np.concatenate([np.resize(np.flatnonzero(inv1_m == i), sz) for i, sz in enumerate(sizes)])
    if not np.allclose(p0[:, g0, :3], p1[:, g1, :3], atol=2e-6):
        return
    p0_aligned = p0[:, g0]
    p1_aligned = p1[:, g1].copy()
    p1_aligned[:, :, :3] = p0_aligned[:, :, :3]
    if p0.shape[2] == 6 and np.allclose(p0_aligned[:, :, 3:], p1_aligned[:, :, 3:], atol=2e-6):
        p1_aligned[:, :, 3:] = p0_aligned[:, :, 3:]
    sets[0] = (m0, vi0[g0], p0_aligned)
    sets[1] = (m1, vi1[g1], p1_aligned)


def hand_sets(model, keys):
    right, rg, rposes = mpp(model, 0)
    left, lg, lposes = mpp(model, 1)
    sign = (-1, 1, 1, -1, 1, 1)[:lposes.shape[-1]]
    out = [
        (model.high[11], right, rposes[keys][:, rg]),
        # DOA2U unconditionally X-mirrors APV set 1 (left hand).
        (model.high[5] | 0x80000000, left, lposes[keys][:, lg] * sign + 0.0),
    ]
    _share_hand_sets(out)
    yield from out


def hand_motion(rows, rest, ref=None):
    """Finger-tip and thumb motion from ref (default rest) in five bands across the hand."""
    rest = np.asarray(rest, dtype=np.float64)[:, :3]
    if len(rest) == 0:
        return np.zeros(15, dtype=np.float64)
    base = rest if ref is None else np.asarray(ref, dtype=np.float64)[:, :3]
    x_abs = np.abs(rest[:, 0])
    span = float(x_abs.max() - x_abs.min())
    scale = span if span > 1e-6 else 1.0
    move = (np.asarray(rows, dtype=np.float64)[:, :3] - base) / scale
    tip = x_abs >= np.quantile(x_abs, 0.85)
    z = rest[:, 2]
    order = np.argsort(z[tip])
    if len(order) < 4:
        order = order[np.linspace(0, len(order) - 1, 4).round().astype(int)]
    bands = [move[tip][b].mean(0) for b in np.array_split(order, 4)]
    if span > 1e-6:
        fx = (x_abs - x_abs.min()) / span
        mid = (fx >= 0.30) & (fx <= 0.78)
        thumb = mid & (z >= np.quantile(z[mid], 0.80)) if mid.any() else np.zeros(len(rest), bool)
        bands.append(move[thumb].mean(0) if thumb.any() else np.zeros(3, dtype=np.float64))
    else:
        bands.append(np.zeros(3, dtype=np.float64))
    return np.concatenate(bands)


def _doa4_apa_table(cat, k):
    """Parse DOA4 big-endian 'apa' table `k` -> ([(code, shape)], {dst: [in-betweens]})."""
    at = cat.find(b"\x00apa") + 4
    if at < 4 or at + 4 > len(cat):
        return [], {}
    ntab, = x360.u32s(cat, at, 1)
    if k >= ntab or at + 4 + 4 * (k + 1) > len(cat):
        return [], {}
    ptr, = x360.u32s(cat, at + 4 + 4 * k, 1)
    if ptr + 16 > len(cat):
        return [], {}
    n, start, n2, ptr2 = x360.u32s(cat, ptr, 4)
    if start + n * 2 > len(cat):
        return [], {}
    pairs = list(struct.iter_unpack("BB", cat[start:start + n * 2]))
    chains = {}
    if n2 and ptr2 + 8 * n2 <= len(cat):
        entries = [x360.u32s(cat, ptr2 + 8 * j, 2) for j in range(n2)]
        entries.sort(key=lambda e: e[0] != 0)
        for _src, r in entries:
            while r + 4 <= len(cat) and cat[r] != 0xFF:
                dst, cnt = cat[r], cat[r + 1]
                chains.setdefault(dst, list(cat[r + 2:r + 2 + min(cnt, 2)]))
                r += 4
    return pairs, chains


def _hand_pose_keys(model, template, size, count):
    """Map DOA2U template hand shapes from DOA4's APA[0] pose codes, falling back geometrically."""
    table, chains = pose_tables(template)[0]
    doa4_pairs, doa4_chains = _doa4_apa_table(model.body_cat, 0)
    m2 = {}
    for code, dst in table:
        if dst < size:
            m2.setdefault(code, dst)
    m4 = {}
    for code, src in doa4_pairs:
        if src < count:
            m4.setdefault(code, src)
    keys = [None] * size
    keys[0] = 0

    def assign_chain(dst, src):
        ch2 = chains.get(dst, [])
        ch4 = [s for s in doa4_chains.get(src, []) if s < count]
        for idx, sub in enumerate(ch2):
            if sub < size and keys[sub] is None:
                keys[sub] = ch4[min(idx, len(ch4) - 1)] if ch4 else src

    stock = apv_sets(template)[0][3]
    poses = mpp(model, 0)[2]
    ref_code = 6 if (6 in m2 and 6 in m4) else (1 if (1 in m2 and 1 in m4) else 0)
    sref = stock[m2[ref_code]] if ref_code in m2 else stock[0]
    dref = poses[m4[ref_code]] if ref_code in m4 else poses[0]
    have = [hand_motion(p, poses[0], dref) for p in poses]

    for code, dst in table:
        if dst < size and code in m4 and keys[dst] is None:
            src = m4[code]
            hs = hand_motion(stock[dst], stock[0], sref)
            dists = [float(np.linalg.norm(hs - h)) for h in have]
            best = int(np.argmin(dists))
            # Reject an authored APA code when DOA4 repurposed it to a far different pose
            # (e.g. code 10 is flat/splayed in DOA4 vs relaxed/curled in DOA2U).
            if dists[src] - dists[best] > 0.15 and dists[src] > 1.5 * dists[best]:
                src = best
            keys[dst] = src
            assign_chain(dst, src)

    if any(k is None for k in keys):
        endpoints = sorted({s for _, s in doa4_pairs if s < count}) or list(range(count))
        for _code, dst in table:
            if dst < size and keys[dst] is None:
                hs = hand_motion(stock[dst], stock[0], sref)
                best = min(endpoints, key=lambda i: np.linalg.norm(hs - have[i]))
                keys[dst] = best
                assign_chain(dst, best)
        for dst in range(size):
            if keys[dst] is None:
                hs = hand_motion(stock[dst], stock[0], sref)
                keys[dst] = int(np.argmin([np.linalg.norm(hs - h) for h in have]))
    keys[0] = 0
    return keys


def drop_hand_pose(sets, *, refs=None):
    """Merge the two most alike hand poses on both hands to fit CAT size budget."""
    right, left = sets[0][2], sets[1][2]
    ref_r, ref_l = (right, left) if refs is None else refs
    groups = {}
    for s in range(len(right)):
        groups.setdefault((right[s].tobytes(), left[s].tobytes()), []).append(s)
    groups = sorted(groups.values(), key=lambda g: (0 not in g, -len(g)))
    if len(groups) < 3:
        return False
    motion = [
        np.concatenate([hand_motion(ref_r[g[0]], ref_r[0]), hand_motion(ref_l[g[0]], ref_l[0])])
        for g in groups
    ]
    gone, to = min(((j, i) for j in range(1, len(groups)) for i in range(j)),
                   key=lambda p: np.linalg.norm(motion[p[0]] - motion[p[1]]))
    gone, to = groups[gone], groups[to][0]
    for k in (0, 1):
        v = sets[k][2].copy()
        v[gone] = v[to]
        sets[k] = (*sets[k][:2], v)
        if refs is not None:
            refs[k][gone] = refs[k][to]
    return True


def pose_keys(model, template, slot, size):
    count = mpp_info(model, slot)[4]
    if slot == 4:
        return [0, 2, 1]
    if model.name.startswith("kas") and slot in (2, 3):
        return {2: [0, 1, 1, 1, 3, 2, 1], 3: [0, 1, 4, 6, 2, 6, 7, 5, 3, 1]}[slot]
    if slot == 0:
        return _hand_pose_keys(model, template, size, count)
    k = slot - 1
    doa4_pairs, _ = _doa4_apa_table(model.body_cat, k)
    mapping = {}
    for code, src in doa4_pairs:
        mapping.setdefault(code, src)
    keys = [0] * size
    table, chains = pose_tables(template)[k]
    for key, dst in table:
        if dst >= size:
            continue
        src = mapping.get(key, min(dst, count - 1))
        keys[dst] = min(src, count - 1)
        for j, sub in enumerate(chains.get(dst, []), 1):
            if sub < size:
                keys[sub] = min(src + j, count - 1)
    keys[0] = 0
    return keys


def morph_sets(model, template):
    sizes = [len(s[3]) for s in apv_sets(template)]
    sets = []
    if mpp_info(model, 0) and mpp_info(model, 1):
        sets.extend(hand_sets(model, pose_keys(model, template, 0, sizes[0])))
    for slot in range(len(sets), len(sizes)):
        info = mpp_info(model, slot)
        if not info:
            mesh = model.high[[11, 5, 1, 1, 0][slot]]
            sign = (-1, 1, 1) if slot == 1 else (1, 1, 1)
            sets.append((mesh | (0x80000000 if slot == 1 else 0), np.array([0]),
                         np.repeat(model.vertices[mesh][None, :1, :3] * sign + 0.0, sizes[slot], 0)))
            continue
        mesh = info[2]
        keys = pose_keys(model, template, slot, sizes[slot])
        vi, group, src = mpp(model, slot)
        poses = src[keys][:, group]
        if slot == 1:
            mesh |= 0x80000000
            poses = poses.copy()
            poses[:, :, 0] = -poses[:, :, 0] + 0.0
            if poses.shape[2] == 6:
                poses[:, :, 3] = -poses[:, :, 3] + 0.0
        elif slot == 2 and model.name.startswith("kas"):
            poses[3] += poses[4] - poses[0]
            right = poses[0, :, 0] < 0
            poses[6, right] = poses[0, right]
        sets.append((mesh, vi, poses))
    return sets


def _pack_doa4_apv(sets):
    empty = np.zeros(0, int)
    packed = []
    for mesh, vi, poses in sets:
        if poses.shape[2] == 6:
            packed.append((mesh, vi, poses[:, :, :3], vi, poses[:, :, 3:]))
        else:
            packed.append((mesh, vi, poses, empty, ()))
    return pack_apv_section(packed)


def _prune_morphs(sets, indices, thresholds, room):
    poses = _pack_doa4_apv(sets)
    for threshold in thresholds:
        if len(poses) <= room:
            break
        for k in indices:
            mesh, vi, values = sets[k]
            moving = np.linalg.norm(values[:, :, :3] - values[0, :, :3], axis=2).max(0) >= threshold
            if moving.any():
                sets[k] = (mesh, vi[moving], values[:, moving])
        poses = _pack_doa4_apv(sets)
    return poses


def _protected_morph_objects(model):
    """Objects whose vertex indices are referenced outside a single APV set."""
    mcl_objs = mcl_objects(model)
    if mcl_objs is None:
        return None
    protected = set(model.joint.values()) | mcl_objs
    for entry in model.entries:
        obj = entry[2]
        protected.add(obj)
        if entry[4] not in (2, 3):
            anchor, = x360.u32s(entry[3], entry[1] + 0x44, 1)
            if anchor:
                anchor_obj = entry[3][entry[1] + 2]
                if obj >= model.base:
                    anchor_obj += getattr(model, "orig_base", model.base)
                protected.add(remap_model_object(model, anchor_obj))
    for hi, lo, _ in low_maps(model):
        protected.add(hi)
        protected.add(lo)
    return protected


def _weld_morph_vertices(model, sets):
    """Share identical animated vertices only where draw indices and one APV own them."""
    protected = _protected_morph_objects(model)
    if protected is None:
        return 0
    objects = [mesh & 0x7FFFFFFF for mesh, _, _ in sets]
    removed = 0
    for k, (mesh, vi, poses) in enumerate(sets):
        obj = objects[k]
        if obj in protected or objects.count(obj) != 1 or len(vi) < 2:
            continue
        u_vi, u_first = np.unique(vi, return_index=True)
        if len(u_vi) < 2:
            continue
        vertices = model.vertices[obj]
        u_poses = poses[:, u_first]
        keys = np.column_stack((vertices[u_vi], u_poses.transpose(1, 0, 2).reshape(len(u_vi), -1)))
        _, first, inverse = np.unique(keys, axis=0, return_index=True, return_inverse=True)
        if len(first) == len(u_vi):
            continue
        keep = np.ones(len(vertices), dtype=bool)
        keep[u_vi] = False
        keep[u_vi[first]] = True
        remap = keep.cumsum() - 1
        remap[u_vi] = remap[u_vi[first]][inverse.reshape(-1)]
        for mat in model.mesh[obj].materials:
            drawn = mat.indices >= 0
            mat.indices[drawn] = remap[mat.indices[drawn]]
        model.vertices[obj] = vertices[keep]
        sets[k] = (mesh, remap[u_vi[first]], u_poses[:, first])
        removed += len(u_vi) - len(first)
    if removed:
        _share_hand_sets(sets)
    return removed


# ---- DOA4 joints & CAT assembly ---------------------------------------------

SHOULDER_JOINTS = (8, 14)
# DOA2U section-D rows 8/9 are the 1/5 and 4/5 points between the two
# boundary-centroid pivots (rows 6 and 7) in the opposite bone frames.
SHOULDER_SPAN = 0.2


def _mesh_boundary(vertices, mesh):
    """Mask of open-boundary vertices, welding duplicate triangle corners by rest position."""
    if mesh is None or not getattr(mesh, "materials", None):
        return None
    tris = [
        tri for mat in mesh.materials
        for tri in triangles(np.asarray(mat.indices).tolist())
    ]
    if not tris:
        return None
    tri_idx = np.asarray(tris, dtype=np.int64)
    _, weld = np.unique(np.round(vertices[:, :3], 6), axis=0, return_inverse=True)
    weld = weld.reshape(-1)
    t = weld[tri_idx]
    t = t[(t[:, 0] != t[:, 1]) & (t[:, 1] != t[:, 2]) & (t[:, 0] != t[:, 2])]
    if not len(t):
        return None
    edges = np.concatenate((t[:, [0, 1]], t[:, [1, 2]], t[:, [2, 0]]))
    edges.sort(axis=1)
    unique, counts = np.unique(edges, axis=0, return_counts=True)
    used = np.zeros(len(vertices), dtype=bool)
    used[tri_idx.reshape(-1)] = True
    return used & np.isin(weld, np.unique(unique[counts == 1]))


def _boundary_centroid(vertices, mask):
    points = vertices[mask, :3]
    if not len(points):
        return None
    _, first = np.unique(np.round(points, 6), axis=0, return_index=True)
    return points[first].astype(np.float64).mean(axis=0)


def _shoulder_pivots(vertices, weights, mesh, delta):
    """Stock DOA2U shoulder pivots from the joint mesh's weight-0/16 boundary rings."""
    boundary = _mesh_boundary(vertices, mesh)
    if boundary is None:
        return None
    p0 = _boundary_centroid(vertices, boundary & (weights == 0))
    p1 = _boundary_centroid(vertices, boundary & (weights == 16))
    if p0 is None or p1 is None:
        return None
    span = SHOULDER_SPAN * (p0 - p1)
    return p0, p1 - delta, p1 - delta + span, p0 - span


def joint_section(model, template):
    stock = {(joint.bone, joint.parent): joint.pivots for joint in doa2u_costume._read_joints(template, False)}
    leg_bones = leg_blend_objects(model)
    pairs = [(a, b) for a, b in PARENT.items() if a in model.joint and a not in leg_bones]
    out = bytearray(4 * (len(pairs) + 1))
    for j, (a, parent) in enumerate(pairs):
        i, b = model.joint[a], WRIST.get(a, parent)
        v, weights = model.vertices[i], quantize(model.mesh[i].weights)
        delta = model.origins[parent] - model.origins[a]
        pivots = _shoulder_pivots(v, weights, model.mesh[i], delta) if a in SHOULDER_JOINTS else stock.get((a, b))
        if pivots is None:
            pivots = np.zeros(3), -delta, -delta, np.zeros(3)
        pivot = np.column_stack((pivots, np.ones(4))).astype("<f4")
        r0, r1 = pivot[:2, :3]
        r = len(out)
        struct.pack_into("<I", out, 4 * j, r)
        out += bytes(12)
        out += bytes(-len(out) % 16)
        fb = len(out)
        out += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes() + pivot.tobytes()
        indices = bytearray()
        for w in (16, *range(1, 16)):
            members = np.flatnonzero(weights == w)
            if not len(members):
                continue
            indices += struct.pack("<I", w)
            t = w / 16
            offset = delta if w == 16 else (1 - t) * r0 + t * (r1 + delta)
            groups = {}
            for idx in members:
                row = struct.pack("<8f", *(v[idx, :3] - offset), 1, *v[idx, 3:6], 0)
                groups.setdefault(row, []).append(32 * idx)
            for row, offsets in groups.items():
                out += row
                indices += struct.pack(f"<{len(offsets)}I", *offsets) + b"\xff" * 4
            indices += b"\xff" * 4
        struct.pack_into("<2I4B", out, r, len(out), fb, i, a, b, 1)
        out += indices + bytes(4)
    return out


def make_cat(model, template):
    if u32(template, 0) != 0x20:
        raise ValueError("template is not a plain DOA2U 0x20 CAT")
    check_object_limit(model)
    section = bytearray(0x40)
    pairs = [(2, 0xFFFFFFFF)]

    def add(kind, data):
        pairs.append((len(section), kind))
        section.extend(data)

    leg_bones = leg_blend_objects(model)

    def draws_bytes(objects, key):
        out = b"".join(bytes((1, b, i)) for b, i in sorted(objects.items()) + model.extra[key])
        if key == 1:
            out += b"".join(bytes((2, LEG_BLEND_PALETTE[b], obj)) for b, obj in sorted(leg_bones.items()))
        return out + b"\0"

    add(3, b"\xff" + bytes(79))
    add(6, apa_block(template, len(section)))
    add(5, b"\xf0" + bytes(model.shadow[b] for b in range(15)) + b"\xfe")
    add(1, draws_bytes(model.high, 1))
    add(9, draws_bytes(model.low, 9))
    for j, pair in enumerate(pairs):
        struct.pack_into("<2I", section, 8 * j, *pair)
    section += bytes(-len(section) % 4)
    phy = 20 + len(section)
    for max_links in range(MAX_CHAIN_LINKS, 1, -1):
        phy_bytes = physics_section(model, max_links)
        used = physics_pool_bytes(
            struct.pack("<5I", 0x20, 20, 20, 20 + len(phy_bytes), 20 + len(phy_bytes)) + phy_bytes
        )
        if used <= PHYSICS_POOL_LIMIT:
            break
    else:
        raise ValueError(f"physics pool {used} still exceeds {PHYSICS_POOL_LIMIT}")
    section += phy_bytes
    morph = 20 + len(section)
    rings = joint_section(model, template)
    sets = morph_sets(model, template)
    room = CAT_LIMIT - morph - len(rings)
    poses = _fit_morphs(model, sets, template, room)
    if len(poses) > room:
        raise ValueError(f"APV morph section {len(poses)} exceeds room {room}")
    section += poses
    joints = 20 + len(section)
    return struct.pack("<5I", 0x20, 20, phy, morph, joints) + section + rings


def _fit_morphs(model, sets, template, room):
    poses = _pack_doa4_apv(sets)
    hand_refs = None
    if len(poses) > room:
        if len(sets) >= 2:
            hand_refs = (sets[0][2].copy(), sets[1][2].copy())
        for k, (mesh, vi, values) in enumerate(sets):
            use = np.any(abs(values[:, :, :3] - values[0, :, :3]) > 1e-7, axis=(0, 2))
            if use.any():
                sets[k] = (mesh, vi[use], values[:, use])
        poses = _pack_doa4_apv(sets)
    if len(poses) > room and _weld_morph_vertices(model, sets):
        poses = _pack_doa4_apv(sets)
    if len(poses) > room:
        sets = [(mesh, vi, values[:, :, :3]) for mesh, vi, values in sets]
        poses = _pack_doa4_apv(sets)
    if len(poses) > room:
        chains = pose_tables(template)[0][1]
        for k in (0, 1):
            values = sets[k][2].copy()
            for dst, chain in chains.items():
                values[chain] = values[dst]
                if hand_refs is not None:
                    hand_refs[k][chain] = hand_refs[k][dst]
            sets[k] = (*sets[k][:2], values)
        poses = _pack_doa4_apv(sets)
    poses = _prune_morphs(sets, (0, 1, 2, 3), (0.0001, 0.0005, 0.001, 0.002), room)
    while len(poses) > room and drop_hand_pose(sets, refs=hand_refs):
        poses = _pack_doa4_apv(sets)
    return _prune_morphs(sets, (2, 3), (0.0001, 0.0005, 0.001, 0.002, 0.003, 0.005, 0.008, 0.012), room)


# ---- Structural verification ------------------------------------------------

def texture_bytes(fmt_id, w, h):
    return {6: 4 * w * h, 12: w * h // 2, 15: w * h}[fmt_id]


def triangles(line):
    """Ordered triangle triples from a strip list (-1 restarts parity)."""
    out = []
    start = 0
    for j, i in enumerate(line):
        if i == -1:
            start = j + 1
        elif j >= start + 2:
            a, b = line[j - 2:j]
            if a != b and b != i and i != a:
                out.append((b, a, i) if (j - start) % 2 else (a, b, i))
    return out


def verify_converted(model, template, xpr, cat):
    """Read the pair back and check it against the model and DOA2U's limits.

    Full-resolution textures are preserved (no 2 MiB or 8 MiB XPR size cap).
    """
    if len(cat) > CAT_LIMIT:
        raise ValueError(f"CAT size {len(cat)} exceeds limit {CAT_LIMIT}")
    objects = doa2u_costume.parse_doa2u(xpr)
    if len(objects) != len(model.mesh):
        raise ValueError("object count mismatch")
    textures, texels = doa2u_costume._bank_textures(xpr)
    if len(textures) != len(model.textures):
        raise ValueError("texture count mismatch")
    for entry, (fmt, w, h, raw) in zip(textures, model.textures.values()):
        start = u32(entry, 4)
        if start % 128 or texels[start:start + len(raw)] != raw or len(raw) != texture_bytes(fmt, w, h):
            raise ValueError("texture payload alignment or readback mismatch")
    leg_bones = leg_blend_objects(model)
    for i, obj in enumerate(objects):
        blend = i in leg_bones.values()
        if obj.weights != blend or obj.vertices != vertex_data(model, i, blend=blend):
            raise ValueError(f"vertex readback mismatch on OBJ {i}")
        if not np.isfinite(model.vertices[i]).all():
            raise ValueError(f"OBJ {i} has a vertex that is not finite")
        ix = np.frombuffer(obj.indices, "<u2")
        if ix.size and ix.max() >= obj.vertex_count:
            raise ValueError(f"index out of range on OBJ {i}")
        for (command, start, count), src in zip(
                doa2u_costume._doa2u_commands(obj), model.mesh[i].materials, strict=True):
            if not np.isfinite(np.frombuffer(command, "<f4", 17, 0x20)).all():
                raise ValueError(f"invalid material on OBJ {i}")
            if any(u32(command, stage) >= len(textures) for stage in doa2u_costume._stages(command)):
                raise ValueError(f"texture index out of range on OBJ {i}")
            got = triangles(ix[start:start + count].tolist())
            expected = triangles(src.indices.tolist())
            if len(got) != len(expected) or not all(u == v or u == (v[1], v[0], v[2]) for u, v in zip(got, expected)):
                raise ValueError(f"triangle mismatch on OBJ {i}")
    check_physics_limits(cat)
    lists = doa2u_costume._doa2u_lists(cat)
    if max([*lists.shadow, *(obj for _bone, obj in lists.high + lists.low)]) >= len(objects):
        raise ValueError("draw list references invalid OBJ index")
    expected_legs = [(LEG_BLEND_PALETTE[b], obj) for b, obj in sorted(leg_bones.items())]
    if lists.weighted != expected_legs:
        raise ValueError(f"weighted leg list mismatch: {lists.weighted} != {expected_legs}")
    if pose_tables(cat) != pose_tables(template):
        raise ValueError("pose tables do not match template")
    for k, ((mesh, flip, vi, ps, ni, ns), ref) in enumerate(zip(apv_sets(cat), apv_sets(template), strict=True)):
        if bool(flip) != (k == 1):
            raise ValueError(f"APV set {k} mirror flag {flip} violates DOA2U convention")
        if len(ps) != len(ref[3]) or not np.isfinite(ps).all():
            raise ValueError(f"APV set {k} shape count or finiteness invalid")
        if not np.allclose(ps[0] * ([-1, 1, 1] if flip else 1), model.vertices[mesh][vi, :3], atol=2e-5):
            raise ValueError(f"APV set {k} rest pose mismatch")
        if len(ni) and (max(ni) >= len(model.vertices[mesh]) or not np.isfinite(ns).all()):
            raise ValueError(f"APV set {k} normals invalid")
    for joint in doa2u_costume._read_joints(cat, False):
        a = joint.bone
        if a in leg_bones or model.joint[a] != joint.obj:
            raise ValueError(f"joint bone {a} object mismatch")
        v = model.vertices[joint.obj]
        seen = np.zeros(len(v), int)
        delta = model.origins[PARENT[a]] - model.origins[a]
        child, parent = np.asarray(joint.pivots[:2])
        for weight, position, _normal, vertices in joint.runs:
            t = weight / 16
            xyz = position + t * delta
            if weight < 16:
                xyz += (1 - t) * child + t * parent
            if seen[vertices].any() or abs(xyz - v[vertices, :3]).max() >= 1e-6:
                raise ValueError(f"joint vertex mismatch on bone {a}")
            seen[vertices] = weight
        if not np.array_equal(seen, quantize(model.mesh[joint.obj].weights)):
            raise ValueError(f"joint ring coverage mismatch on bone {a}")


# ---- One costume from the discs ---------------------------------------------

def convert_doa4_costume(name, body_tpr, body_cat, head_tpr, head_cat, host, rig):
    """Convert one DOA4 costume to a verified DOA2U (xpr, cat) at full resolution."""
    template, offsets, shadow_prisms = rig
    head = x360.Xpr2(f"{name[:3]}aa", head_tpr) if head_tpr is not None else None
    model = Costume(x360.Xpr2(name, body_tpr), body_cat, head, head_cat)
    prune_unused_objects(model)
    if host in _DOA2U_SKIN_HOSTS:
        model.skin_spec = _doa4_skin_spec(model)
    adapt_skeleton(model, host, offsets)
    err_after = max(np.linalg.norm(v) for v in compare_skeleton(model, offsets).values())
    if err_after >= 0.000101:
        raise ValueError(f"skeleton adaptation residual {err_after:.6f} exceeds 0.1 mm")
    replace_shadow_prisms(model, shadow_prisms)
    # CAT fitting can weld duplicate vertices and remap the XPR draw indices.
    cat = make_cat(model, template)
    xpr = make_xpr(model)
    verify_converted(model, template, xpr, cat)
    return xpr, cat


def _disc_files(disc):
    """{lower-case name: (archive, offset, size)} of the costume archives' files."""
    if disc_source.detect(disc) != "doa4":
        raise ValueError("Choose a Dead or Alive 4 ISO or extracted disc folder")
    files = {}
    for archive in DOA4_ARCHIVES:
        names, spans = disc_source.read_afs_index(disc, archive)
        files.update((name.lower(), (archive, *span)) for name, span in zip(names, spans))
    return files


def list_doa4_costumes(source: Path) -> list[str]:
    """Every costume stem on a DOA4 disc, including fighters no rig fits."""
    disc = disc_source.open_source(str(source))
    try:
        files = _disc_files(disc)
    finally:
        disc.close()
    return sorted(name[:-4] for name in files
                  if name.endswith(".tpr") and COSTUME_STEM.fullmatch(name[:-4]) and name[:-4] + ".cat" in files)


def read_doa4_costume(source: Path, name: str):
    """(body .tpr, body .cat, head .tpr, head .cat); no head files if the body draws its own head."""
    disc = disc_source.open_source(str(source))
    try:
        files = _disc_files(disc)

        def read(file):
            if file not in files:
                raise ValueError(f"{file} is not on the DOA4 disc")
            data = disc.read_at(*files[file])
            if data is None or len(data) != files[file][2]:
                raise ValueError(f"{file} is cut short on the DOA4 disc")
            return data

        body_tpr, body_cat = read(f"{name}.tpr"), read(f"{name}.cat")
        if 1 in x360.lists(body_cat)[0]:
            return body_tpr, body_cat, None, None
        head = f"{name[:3]}aa"
        return body_tpr, body_cat, read(f"{head}.tpr"), read(f"{HELENA_HEAD_CAT.get(name, head)}.cat")
    finally:
        disc.close()


def load_doa4_costume(source: Path, stock: Path, stock_archive: str, name: str) -> tuple[bytes, bytes]:
    """One costume of the DOA4 disc as a decrypted DOA2U (xpr, cat), on a rig of the DOA2U disc ``stock``."""
    host = RIG_OF.get(name[:3], name[:3])
    try:
        return convert_doa4_costume(
            name, *read_doa4_costume(source, name), host, load_stock_rig(stock, stock_archive, host))
    except (LookupError, struct.error) as error:
        raise ValueError(f"malformed costume: {error!r}") from error
