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

import numpy as np

import disc_source
from doa2u_face import shape_sets
from doa2u_format import (
    HAND_PARENTS, PARENTS, WEIGHTED_BONES, bank_textures, cat_section, decrypt_cat, decrypt_xpr, doa2u_commands,
    doa2u_lists, list_costumes as list_doa2u_costumes, parse_doa2u, pose_tables, read_costume as read_doa2u_costume,
    read_joints, texture_stages, u32,
)
from doa4_morphs import apa_block, fit_morphs, morph_sets, mpp_info
from doa4_physics import MAX_CHAIN_LINKS, POOL_LIMIT, check_limits, physics_objects, physics_section, pool_bytes, records
from doa4_rig import adapt_skeleton, compare_skeleton, measure_stock_offsets, parent_share, quantize
import doa4_x360 as x360
from xact import afs_index

# What DOA2U holds per fighter. The .xpr keeps its full-resolution textures for DOA3.
CAT_LIMIT = 0xC0000
SLOT_OBJECTS = 128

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


# ---- The stock DOA2U rig ----------------------------------------------------

def stock_shadow_prisms(cat, xpr):
    """The 15 shadow volumes of a stock DOA2U costume, one per bone."""
    objects = parse_doa2u(xpr)
    prisms = []
    for number in doa2u_lists(cat).shadow:
        obj = objects[number]
        material = x360.Material(
            indices=np.frombuffer(obj.indices, "<u2").astype(np.int32),
            texture=None, colors=(1.0,) * 13, blend=False, cull=False,
        )
        prisms.append(x360.Mesh(np.frombuffer(obj.vertices, "<f4").reshape(-1, 8), None, [material]))
    return prisms


@lru_cache(maxsize=None)
def load_stock_rig(stock, host):
    """(``<host>00.cat``, 14 joint offsets, shadow prisms) from the DOA2U disc at ``stock``.

    A costume with weighted legs has no joints there to measure, so the offsets
    come from as many of the host's costumes as it takes.
    """
    template, offsets = None, {}
    for name in list_doa2u_costumes(stock):
        if name[:3] != host:
            continue
        xpr, cat = read_doa2u_costume(stock, name)
        cat, xpr = decrypt_cat(cat), decrypt_xpr(xpr)
        if template is None:
            template, prisms = cat, stock_shadow_prisms(cat, xpr)
        offsets = {**dict(measure_stock_offsets(cat, xpr)), **offsets}
        if offsets.keys() == PARENTS.keys():
            return template, offsets, prisms
    raise ValueError(f"no DOA2U costume of {host} has joints for bones {sorted(PARENTS.keys() - offsets.keys())}")


def replace_shadow_prisms(model, shadow_prisms):
    """Replace DOA4 3D shadow-map meshes in `model.shadow` with the host's stock tag-5 prisms.

    Reuses dedicated DOA4 shadow object slots in place whenever they are not
    referenced by visible geometry, physics, or morphs; appends new prism objects
    only for bones whose shadow entry fell back to a shared high/low mesh.
    """
    taken = used_objects(model)
    targets = {}
    for bone, obj in sorted(model.shadow.items()):
        if obj not in taken:
            targets[bone] = obj
            taken.add(obj)
    for bone, prism in enumerate(shadow_prisms):
        if bone not in targets:
            targets[bone] = len(model.mesh)
            for each in (model.mesh, model.vertices, model.world, model.obj_source):
                each.append(None)
        target = targets[bone]
        model.mesh[target] = prism
        model.vertices[target] = prism.vertices.copy()
        model.world[target] = np.eye(4, dtype=np.float32)
        model.bone[target] = bone
    model.shadow = targets


# ---- DOA4 costume assembly --------------------------------------------------

class Costume:
    def __init__(self, body, body_cat, head=None, head_cat=None):
        self.name = body.name
        self.skin_spec = None  # the skin's specular colour, on a fighter DOA2U shades itself
        self.shift = None  # how far a point of a bone moved with adapt_skeleton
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
        # The cats and the soft bodies name an object by its number in its own file, the
        # head's after the body's. prune_unused_objects renumbers them.
        self.obj_map = list(range(len(self.mesh)))
        self.body_cat = body_cat
        self.high, self.joint, self.low, self.shadow = x360.lists(body_cat)
        self.extra = {1: [], 9: []}
        bm = x360.world_matrices(body)
        self.base = len(bm)
        self.obj_source = [(0, i) if i < self.base else (1, i - self.base) for i in self.obj_map]
        self.world = [bm[i] for i in range(self.base)]
        self.cats = [(body_cat, 0)]
        for a, k in ((4, 32), (10, 33)):
            if k in self.joint:
                self.high.setdefault(a, self.joint.pop(k))
        for a in [a for a in self.joint if a not in PARENTS]:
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
            normal = v[:, 3:6] @ np.linalg.inv(matrix[:3, :3]).T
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


def used_objects(model):
    """The objects that something other than the shadow list names."""
    used = {*model.high.values(), *model.low.values(), *model.joint.values()} | physics_objects(model)
    used.update(obj for items in model.extra.values() for _bone, obj in items)
    used.update(info[2] for slot in range(5) if (info := mpp_info(model, slot)))
    return used


def prune_unused_objects(model):
    """Drop DOA4 meshes no draw list, joint, physics, morph, or cloth layer references."""
    keep = sorted(used_objects(model) | set(model.shadow.values()))
    remap = {old: new for new, old in enumerate(keep)}
    model.obj_map = [remap.get(old) for old in model.obj_map]
    for name in ("obj_source", "mesh", "vertices", "world"):
        values = getattr(model, name)
        setattr(model, name, [values[old] for old in keep])
    for name in ("high", "low", "shadow", "joint"):
        setattr(model, name, {bone: remap[obj] for bone, obj in getattr(model, name).items()})
    model.bone = {remap[obj]: bone for obj, bone in model.bone.items() if obj in remap}
    model.local = {remap[obj] for obj in model.local}
    model.extra = {key: [(bone, remap[obj]) for bone, obj in items] for key, items in model.extra.items()}
    model.entries = [(kind, off, remap[obj], src, tag) for kind, off, obj, src, tag in model.entries]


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
# DOA2U's executable recolours the skin of its women, by the tag of (0.15, 0.10, 0.10).
_DOA2U_SKIN_TAG = 0xFF191926
_DOA2U_SKIN_HOSTS = frozenset({"aya", "hel", "kas", "kor", "lei", "tin"})
_JANN_HAIR_TAG = 0xFF00004C


def _doa4_skin_spec(model):
    """Return raw specular RGB of bone 1's first untinted opaque skin material."""
    for mat in model.mesh[model.high[1]].materials:
        if mat.blend or mat.texture is None or not mat.colors[12]:
            continue
        if all(abs(c - 1.0) <= 1e-4 for c in mat.colors[0:3]):
            return tuple(mat.colors[8:11])
        return None
    return None


def _specular_tag(color, rounding=0.5):
    """The number DOA2U knows a material by, its specular colour as bytes."""
    return 0xFF000000 | sum(int(max(0.0, min(1.0, c)) * 255.0 + rounding) << (8 * i) for i, c in enumerate(color))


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


# DOA2U blends a leg joint in the vertex shader (D3DFVF_XYZB1), listed by a number
# for its pair of bones, instead of with section 3's rows.
LEG_NUMBERS = {bone: number for number, (bone, _parent) in WEIGHTED_BONES.items()}


def leg_blend_objects(model):
    """Leg bone -> the joint object DOA2U can blend for it."""
    return {bone: model.joint[bone] for bone in sorted(LEG_NUMBERS)
            if bone in model.joint and model.mesh[model.joint[bone]].weights is not None}


def _material_look(model, i, mat, blend, indices):
    """(17 colours, cull, whether it shines, specular tag) of a DOA4 material in DOA2U."""
    diffuse, specular, power = mat.colors[:3], mat.colors[8:11], mat.colors[12]
    cull, on_head = int(mat.cull), model.bone[i] == 1
    if mat.texture is None:
        return _colours(diffuse, specular, power), cull, False, _specular_tag(specular)
    if not power:
        specular = (0.0, 0.0, 0.0)
    elif not blend and specular == model.skin_spec and all(abs(c - 1.0) <= 1e-4 for c in diffuse):
        return _colours((1.0, 1.0, 1.0), (0.15, 0.1, 0.1), 10.0), cull, True, _DOA2U_SKIN_TAG
    tag = _specular_tag(specular, 0.0)
    if on_head and model.name.startswith("jan") and tag == _JANN_HAIR_TAG:
        sheets = _is_back_to_back_sheets(model.vertices[i], indices)
        return _colours(diffuse, specular, power), int(cull or sheets), True, tag
    tag = _specular_tag(specular)
    bow = model.helena_bow_override
    if on_head and bow is not None and tag == HELENA_BOW_TAG:
        return _colours(bow[:3], bow[8:11] if bow[12] else (0.0, 0.0, 0.0), bow[12], bow[4:7]), cull, not blend, tag
    return _colours(diffuse, specular, power), cull, not blend, tag


def _colours(diffuse, specular, power, ambient=(1.0, 1.0, 1.0)):
    """A D3DMATERIAL8. Every stock DOA2U material has ambient 1; DOA4's 0.5 tints shaded skin blue."""
    return [value + 0.0 for value in (*diffuse, 1.0, *ambient, 1.0, *specular, 1.0, 0.0, 0.0, 0.0, 0.0, power)]


def object_data(model, i, at, vo, tex_ids, *, nw=0):
    v = model.vertices[i]
    flip = bool(np.linalg.det(model.world[i][:3, :3]) < 0)
    mats, indices = bytearray(), []
    for mat in model.mesh[i].materials:
        seq = stitch(mat.indices, flip=flip)
        tex = b""
        blend = 0
        if mat.texture is not None:
            # Both eye maps have an opaque DXT5 alpha plane.
            blend = int(mat.blend and model.bone[i] not in (17, 21))
            tex = struct.pack("<4I", tex_ids[model.obj_source[i][0], mat.texture], 0, blend, 0x400)
        colors, cull, shines, tag = _material_look(model, i, mat, blend, seq)
        mats += struct.pack("<4I", 0x80000000 | blend, 0x80 + len(tex), 0, cull)
        mats += sphere(v[seq, :3])
        mats += struct.pack("<17f3I", *colors, len(tex) // 16, 3 if shines else 1, tag)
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
    out[:, 3] = 1.0 - parent_share(model.mesh[i].weights)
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


# ---- DOA4 joints & CAT assembly ---------------------------------------------

SHOULDER_JOINTS = (8, 14)
# DOA2U section-D rows 8/9 are the 1/5 and 4/5 points between the two
# boundary-centroid pivots (rows 6 and 7) in the opposite bone frames.
SHOULDER_SPAN = 0.2


def _mesh_boundary(vertices, mesh):
    """Mask of open-boundary vertices, welding duplicate triangle corners by rest position."""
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
    stock = {(joint.bone, joint.parent): joint.pivots for joint in read_joints(template, False)}
    leg_bones = leg_blend_objects(model)
    pairs = [(a, b) for a, b in PARENTS.items() if a in model.joint and a not in leg_bones]
    out = bytearray(4 * (len(pairs) + 1))
    for j, (a, parent) in enumerate(pairs):
        i, b = model.joint[a], HAND_PARENTS.get(a, parent)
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
            out += b"".join(bytes((2, LEG_NUMBERS[b], obj)) for b, obj in sorted(leg_bones.items()))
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
        physics = physics_section(model, max_links)
        if pool_bytes(physics) <= POOL_LIMIT:
            break
    section += physics
    morph = 20 + len(section)
    rings = joint_section(model, template)
    section += fit_morphs(model, morph_sets(model, template), template, CAT_LIMIT - morph - len(rings))
    joints = 20 + len(section)
    return struct.pack("<5I", 0x20, 20, phy, morph, joints) + section + rings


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
    objects = parse_doa2u(xpr)
    if len(objects) != len(model.mesh):
        raise ValueError("object count mismatch")
    textures, texels = bank_textures(xpr)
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
                doa2u_commands(obj), model.mesh[i].materials, strict=True):
            if not np.isfinite(np.frombuffer(command, "<f4", 17, 0x20)).all():
                raise ValueError(f"invalid material on OBJ {i}")
            if any(u32(command, stage) >= len(textures) for stage in texture_stages(command)):
                raise ValueError(f"texture index out of range on OBJ {i}")
            got = triangles(ix[start:start + count].tolist())
            expected = triangles(src.indices.tolist())
            if len(got) != len(expected) or not all(u == v or u == (v[1], v[0], v[2]) for u, v in zip(got, expected)):
                raise ValueError(f"triangle mismatch on OBJ {i}")
    check_limits(cat_section(cat, 2))
    lists = doa2u_lists(cat)
    if max([*lists.shadow, *(obj for _bone, obj in lists.high + lists.low)]) >= len(objects):
        raise ValueError("draw list references invalid OBJ index")
    expected_legs = [(LEG_NUMBERS[b], obj) for b, obj in sorted(leg_bones.items())]
    if lists.weighted != expected_legs:
        raise ValueError(f"weighted leg list mismatch: {lists.weighted} != {expected_legs}")
    if pose_tables(cat) != pose_tables(template):
        raise ValueError("pose tables do not match template")
    for k, (shapes, stock) in enumerate(zip(shape_sets(cat), shape_sets(template), strict=True)):
        vertices = model.vertices[shapes.mesh]
        if len(shapes.positions) != len(stock.positions) or not np.isfinite(shapes.positions).all():
            raise ValueError(f"APV set {k} shape count or finiteness invalid")
        if not np.allclose(shapes.positions[0], vertices[shapes.vertices, :3], atol=2e-5):
            raise ValueError(f"APV set {k} rest pose mismatch")
        if shapes.normal_vertices and (
                max(shapes.normal_vertices) >= len(vertices) or not np.isfinite(shapes.normals).all()):
            raise ValueError(f"APV set {k} normals invalid")
    for joint in read_joints(cat, False):
        a = joint.bone
        if a in leg_bones or model.joint[a] != joint.obj:
            raise ValueError(f"joint bone {a} object mismatch")
        v = model.vertices[joint.obj]
        seen = np.zeros(len(v), int)
        delta = model.origins[PARENTS[a]] - model.origins[a]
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

def convert_costume(name, body_tpr, body_cat, head_tpr, head_cat, host, rig):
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
        files.update((name, (archive, *span)) for name, span in afs_index(disc, archive).items())
    return files


def list_costumes(source: Path) -> list[str]:
    """Every costume stem on a DOA4 disc, including fighters no rig fits."""
    disc = disc_source.open_source(str(source))
    try:
        files = _disc_files(disc)
    finally:
        disc.close()
    return sorted(name[:-4] for name in files
                  if name.endswith(".tpr") and COSTUME_STEM.fullmatch(name[:-4]) and name[:-4] + ".cat" in files)


def read_costume(source: Path, name: str):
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


def load_costume(source: Path, stock: Path, name: str) -> tuple[bytes, bytes]:
    """One costume of the DOA4 disc as a decrypted DOA2U (xpr, cat), on a rig of the DOA2U disc ``stock``."""
    host = RIG_OF.get(name[:3], name[:3])
    try:
        return convert_costume(
            name, *read_costume(source, name), host, load_stock_rig(stock, host))
    except (LookupError, struct.error) as error:
        raise ValueError(f"malformed costume: {error!r}") from error
