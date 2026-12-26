# SPDX-License-Identifier: GPL-3.0-or-later
"""DOA4 face, chest and hand shapes (MPV/MPP), rebuilt as DOA2U's (apv).

A shape set here is ``(mesh, vertices, poses)``: the object, with the top bit set
for the left hand that DOA2U mirrors, the vertices it moves, and for each shape a
row for each vertex, a position and in some sets a normal after it.
"""
import struct

import numpy as np

from doa2u_face import shape_sets
from doa2u_format import pose_tables, u32
from doa4_physics import physics_objects, vertex_indices
import doa4_x360 as x360

MIRRORED = 0x80000000
#: The DOA2U bone each set's object is on: right hand, left hand, eyes, mouth, chest.
SET_BONES = (11, 5, 1, 1, 0)


# ---- Reading DOA4's shapes --------------------------------------------------

def mpp_info(model, slot):
    """(cat, offset, object, whether it has normals, shape count) of a shape set, or None."""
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
        return cat, off, model.obj_map[obj + base], mode, count
    return None


def mpp(model, slot):
    """(vertices, each one's row, shapes) of a DOA4 shape set."""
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


def _doa4_pose_table(cat, number):
    """What ``pose_tables`` gives for a DOA2U table: DOA4's are big-endian and count from the file's start."""
    block = cat.find(b"\0apa") + 4
    if block < 4:
        raise ValueError("the costume has no pose block")
    table, = x360.u32s(cat, block + 4 + 4 * number, 1)
    count, poses, chain_count, chains = x360.u32s(cat, table, 4)
    between = {}
    lists = [x360.u32s(cat, chains + 8 * i, 2) for i in range(chain_count)]
    for _start, at in sorted(lists, key=lambda item: item[0] != 0):
        while cat[at] != 0xFF:
            between.setdefault(cat[at], list(cat[at + 2:at + 2 + min(cat[at + 1], 2)]))
            at += 4
    return list(struct.iter_unpack("BB", cat[poses:poses + 2 * count])), between


# ---- Matching DOA4's shapes to DOA2U's --------------------------------------

def hand_motion(rows, rest, ref=None):
    """Finger-tip and thumb motion from ref (default rest) in five bands across the hand."""
    rest = np.asarray(rest, dtype=np.float64)[:, :3]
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
    thumb = np.zeros(len(rest), bool)
    if span > 1e-6:
        fx = (x_abs - x_abs.min()) / span
        mid = (fx >= 0.30) & (fx <= 0.78)
        if mid.any():
            thumb = mid & (z >= np.quantile(z[mid], 0.80))
    bands.append(move[thumb].mean(0) if thumb.any() else np.zeros(3))
    return np.concatenate(bands)


def _hand_pose_keys(model, template, size, count):
    """The DOA4 shape for each DOA2U hand shape: by pose code, else the one that moves most alike."""
    table, chains = pose_tables(template)[0]
    doa4_table, doa4_chains = _doa4_pose_table(model.body_cat, 0)
    doa2u_shape, doa4_shape = {}, {}
    for code, dst in table:
        if dst < size:
            doa2u_shape.setdefault(code, dst)
    for code, src in doa4_table:
        if src < count:
            doa4_shape.setdefault(code, src)
    keys = [0] + [None] * (size - 1)

    def assign(dst, src):
        """Take ``src`` for ``dst``, and its in-betweens for the ones on the way to it."""
        keys[dst] = src
        between = [s for s in doa4_chains.get(src, []) if s < count] or [src]
        for step, sub in enumerate(chains.get(dst, [])):
            if sub < size and keys[sub] is None:
                keys[sub] = between[min(step, len(between) - 1)]

    # Both hands' motion is measured from a pose both games have, a fist or a point.
    shared = next((code for code in (6, 1) if code in doa2u_shape and code in doa4_shape), 0)
    stock = shape_sets(template)[0].positions
    stock_ref = stock[doa2u_shape.get(shared, 0)]
    poses = mpp(model, 0)[2]
    motions = [hand_motion(pose, poses[0], poses[doa4_shape.get(shared, 0)]) for pose in poses]

    def distances(dst):
        motion = hand_motion(stock[dst], stock[0], stock_ref)
        return [float(np.linalg.norm(motion - other)) for other in motions]

    for code, dst in table:
        if dst < size and code in doa4_shape and keys[dst] is None:
            src, far = doa4_shape[code], distances(dst)
            best = int(np.argmin(far))
            # Reject an authored code when DOA4 repurposed it to a far different pose
            # (code 10 is flat and splayed in DOA4, relaxed and curled in DOA2U).
            if far[src] - far[best] > 0.15 and far[src] > 1.5 * far[best]:
                src = best
            assign(dst, src)
    endpoints = sorted({src for _code, src in doa4_table if src < count}) or range(count)
    for _code, dst in table:
        if dst < size and keys[dst] is None:
            assign(dst, min(endpoints, key=distances(dst).__getitem__))
    return [int(np.argmin(distances(dst))) if key is None else key for dst, key in enumerate(keys)]


def _pose_keys(model, template, slot, size):
    """The DOA4 shape for each of a DOA2U set's ``size`` shapes."""
    count = mpp_info(model, slot)[4]
    if slot == 4:
        return [0, 2, 1]
    if model.name.startswith("kas") and slot in (2, 3):
        return {2: [0, 1, 1, 1, 3, 2, 1], 3: [0, 1, 4, 6, 2, 6, 7, 5, 3, 1]}[slot]
    if slot == 0:
        return _hand_pose_keys(model, template, size, count)
    doa4_shape = {}
    for code, src in _doa4_pose_table(model.body_cat, slot - 1)[0]:
        doa4_shape.setdefault(code, src)
    keys = [0] * size
    table, chains = pose_tables(template)[slot - 1]
    for code, dst in table:
        if dst >= size:
            continue
        src = doa4_shape.get(code, min(dst, count - 1))
        keys[dst] = min(src, count - 1)
        for step, sub in enumerate(chains.get(dst, []), 1):
            if sub < size:
                keys[sub] = min(src + step, count - 1)
    keys[0] = 0
    return keys


def _share_hand_sets(sets):
    """Align the right and the left hand so that mirrored positions are stored once."""
    (m0, vi0, p0), (m1, vi1, p1) = sets[:2]
    if p0.shape[2] != p1.shape[2]:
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
        right, left = p0[0, i0] * scale, p1[0, i1] * scale
    else:
        u0, i0, inv0 = np.unique(np.round(p0[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        u1, i1, inv1 = np.unique(np.round(p1[0, :, :3], 5), axis=0, return_index=True, return_inverse=True)
        if len(u0) != len(u1):
            return
        right, left = p0[0, i0, :3], p1[0, i1, :3]
    dist, match = _nearest(right, left)
    if dist.max() >= 1e-4 or len(np.unique(match)) != len(u0):
        return
    inv1 = match[inv1]
    sizes = np.maximum(np.bincount(inv0, minlength=len(u0)), np.bincount(inv1, minlength=len(u0)))
    g0 = np.concatenate([np.resize(np.flatnonzero(inv0 == i), size) for i, size in enumerate(sizes)])
    g1 = np.concatenate([np.resize(np.flatnonzero(inv1 == i), size) for i, size in enumerate(sizes)])
    if not np.allclose(p0[:, g0, :3], p1[:, g1, :3], atol=2e-6):
        return
    p0, p1 = p0[:, g0], p1[:, g1].copy()
    p1[:, :, :3] = p0[:, :, :3]
    if p0.shape[2] == 6 and np.allclose(p0[:, :, 3:], p1[:, :, 3:], atol=2e-6):
        p1[:, :, 3:] = p0[:, :, 3:]
    sets[:2] = (m0, vi0[g0], p0), (m1, vi1[g1], p1)


def _nearest(ref, points):
    """Distance to, and index of, the closest ``ref`` point for each of ``points``, 256 at a time."""
    ref, points = np.asarray(ref, dtype=np.float64), np.asarray(points, dtype=np.float64)
    distances, indices = [], []
    for start in range(0, len(points), 256):
        gaps = np.linalg.norm(points[start:start + 256, None, :] - ref[None, :, :], axis=2)
        distances.append(gaps.min(axis=1))
        indices.append(gaps.argmin(axis=1))
    return np.concatenate(distances), np.concatenate(indices)


def morph_sets(model, template):
    """The costume's shape sets, with the shapes the DOA2U template has, in its order."""
    sizes = [len(shapes.positions) for shapes in shape_sets(template)]
    hands = _pose_keys(model, template, 0, sizes[0]) if mpp_info(model, 0) and mpp_info(model, 1) else None
    sets = []
    for slot, size in enumerate(sizes):
        flag = MIRRORED if slot == 1 else 0
        info = mpp_info(model, slot)
        if info is None or slot < 2 and hands is None:
            # DOA2U wants every set, so one vertex that stays where it is.
            mesh = model.high[SET_BONES[slot]]
            vi, poses = np.array([0]), np.repeat(model.vertices[mesh][None, :1, :3], size, 0)
        else:
            vi, group, shapes = mpp(model, slot)
            poses = shapes[hands if slot < 2 else _pose_keys(model, template, slot, size)][:, group]
            mesh = info[2] if slot > 1 else model.high[SET_BONES[slot]]
        if slot == 1:
            poses = poses * (-1, 1, 1, -1, 1, 1)[:poses.shape[2]] + 0.0
        elif slot == 2 and info is not None and model.name.startswith("kas"):
            poses[3] += poses[4] - poses[0]
            right = poses[0, :, 0] < 0
            poses[6, right] = poses[0, right]
        sets.append((mesh | flag, vi, poses))
    if hands is not None:
        _share_hand_sets(sets)
    return sets


# ---- Writing DOA2U's section ------------------------------------------------

def _pack(sets):
    """The ``apv`` section, with equal blocks written once."""
    out = bytearray(8 + 32 * len(sets))
    struct.pack_into("<4sI", out, 0, b"apv\0", len(sets))
    written = {}

    def store(values):
        data = values.astype("<f4").tobytes()
        if data not in written:
            written[data] = len(out)
            out.extend(data)
        return written[data]

    for k, (mesh, vi, poses) in enumerate(sets):
        normals = poses.shape[2] == 6
        table = len(out)
        out += bytes(8 * len(poses))
        for s, pose in enumerate(poses):
            struct.pack_into("<II", out, table + 8 * s, store(pose[:, :3]), store(pose[:, 3:]) if normals else 0)
        places = len(out)
        out += (vi * 32).astype("<u4").tobytes()
        normal_places = len(out) if normals else 0
        if normals:
            out += (vi * 32 + 12).astype("<u4").tobytes()
        at = 8 + 4 * len(sets) + 28 * k
        struct.pack_into("<I", out, 8 + 4 * k, at)
        struct.pack_into("<7I", out, at, len(poses), mesh, len(vi), len(vi) if normals else 0,
                         table, places, normal_places)
    return bytes(out)


def fit_morphs(model, sets, template, room):
    """The ``apv`` section in at most ``room`` bytes, giving up what shows least first."""
    poses = _pack(sets)
    if len(poses) <= room:
        return poses
    hands = [sets[0][2].copy(), sets[1][2].copy()]
    # The vertices no shape moves.
    for k, (mesh, vi, values) in enumerate(sets):
        use = np.any(abs(values[:, :, :3] - values[0, :, :3]) > 1e-7, axis=(0, 2))
        if use.any():
            sets[k] = (mesh, vi[use], values[:, use])
    poses = _pack(sets)
    if len(poses) > room and _weld_morph_vertices(model, sets):
        poses = _pack(sets)
    if len(poses) > room:  # the normals
        sets[:] = [(mesh, vi, values[:, :, :3]) for mesh, vi, values in sets]
        poses = _pack(sets)
    if len(poses) > room:  # the hands' in-between shapes
        for k in (0, 1):
            values = sets[k][2].copy()
            for dst, chain in pose_tables(template)[0][1].items():
                values[chain] = values[dst]
                hands[k][chain] = hands[k][dst]
            sets[k] = (*sets[k][:2], values)
        poses = _pack(sets)
    poses = _drop_still_vertices(sets, (0, 1, 2, 3), (0.0001, 0.0005, 0.001, 0.002), room)
    while len(poses) > room and _drop_hand_pose(sets, hands):
        poses = _pack(sets)
    poses = _drop_still_vertices(sets, (2, 3), (0.0001, 0.0005, 0.001, 0.002, 0.003, 0.005, 0.008, 0.012), room)
    if len(poses) > room:
        raise ValueError(f"the shapes take {len(poses)} bytes and have room for {room}")
    return poses


def _drop_still_vertices(sets, indices, thresholds, room):
    """Give up the vertices that move less than each threshold, until the rest fits."""
    poses = _pack(sets)
    for threshold in thresholds:
        if len(poses) <= room:
            break
        for k in indices:
            mesh, vi, values = sets[k]
            moving = np.linalg.norm(values[:, :, :3] - values[0, :, :3], axis=2).max(0) >= threshold
            if moving.any():
                sets[k] = (mesh, vi[moving], values[:, moving])
        poses = _pack(sets)
    return poses


def _drop_hand_pose(sets, refs):
    """Merge the two most alike hand poses on both hands; False when only two are left.

    ``refs`` holds the hands with all their vertices, which the motion is judged by.
    """
    right, left = sets[0][2], sets[1][2]
    groups = {}
    for s in range(len(right)):
        groups.setdefault((right[s].tobytes(), left[s].tobytes()), []).append(s)
    groups = sorted(groups.values(), key=lambda g: (0 not in g, -len(g)))
    if len(groups) < 3:
        return False
    motion = [np.concatenate([hand_motion(ref[g[0]], ref[0]) for ref in refs]) for g in groups]
    gone, to = min(((j, i) for j in range(1, len(groups)) for i in range(j)),
                   key=lambda p: np.linalg.norm(motion[p[0]] - motion[p[1]]))
    gone, to = groups[gone], groups[to][0]
    for k in (0, 1):
        values = sets[k][2].copy()
        values[gone] = values[to]
        sets[k] = (*sets[k][:2], values)
        refs[k][gone] = refs[k][to]
    return True


def _weld_morph_vertices(model, sets):
    """Join vertices that look and move alike, in objects whose vertices only one set names."""
    protected = set(model.joint.values()) | physics_objects(model)
    objects = [mesh & ~MIRRORED for mesh, _, _ in sets]
    welded = False
    for k, (mesh, vi, poses) in enumerate(sets):
        obj = objects[k]
        if obj in protected or objects.count(obj) != 1:
            continue
        u_vi, u_first = np.unique(vi, return_index=True)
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
        welded = True
    if welded:
        _share_hand_sets(sets)
    return welded


def apa_block(template, at):
    """The template's pose-to-shape block (``apa``), moved to ``at`` bytes into section 0."""
    entry = 0x14
    while u32(template, entry + 4) != 6:
        if not u32(template, entry):
            raise ValueError("template has no pose block")
        entry += 8
    old = u32(template, entry)
    start = 0x14 + old
    pointers = list(range(8, 8 + 4 * u32(template, start + 4), 4))
    tables = [u32(template, start + k) - old for k in pointers]
    block = bytearray(template[start:start + max(tables) + 20])
    if block[:4] != b"apa\0":
        raise ValueError("unexpected pose block")
    for table in tables:
        pointers.append(table + 4)
        count, chains = struct.unpack_from("<II", block, table + 8)
        if count:
            pointers.append(table + 12)
            pointers.extend(chains - old + i * 8 + 4 for i in range(count))
    for k in pointers:
        if not old <= u32(block, k) < old + len(block):
            raise ValueError("pose pointer outside block")
        struct.pack_into("<I", block, k, u32(block, k) - old + at)
    return bytes(block)
