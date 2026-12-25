# SPDX-License-Identifier: GPL-3.0-or-later
"""Stock DOA2U skeleton measurement and DOA4-to-DOA2U limb/eye adaptation."""
try:
    import numpy as np
except ImportError:
    np = None

import doa2u_costume

# Stock DOA2U left-eye bone (bone 17) offsets from head (bone 1) in model units;
# right eye (bone 21) mirrors X. Measured from stock head/eye world matrices.
MEASURED_EYES = {
    "aya": (0.0295, 0.1102, 0.0759),
    "bas": (0.0320, 0.2197, 0.1168),
    "bay": (0.0314, 0.1349, 0.0812),
    "ein": (0.0323, 0.1138, 0.0669),
    "gen": (0.0302, 0.1515, 0.0890),
    "hel": (0.0287, 0.1188, 0.0767),
    "jan": (0.0300, 0.1207, 0.0910),
    "kas": (0.0302, 0.1113, 0.0775),
    "kor": (0.0290, 0.1030, 0.0803),
    "lei": (0.0308, 0.1178, 0.0619),
    "leo": (0.0333, 0.1128, 0.0805),
    "ryu": (0.0305, 0.1170, 0.0960),
    "tin": (0.0291, 0.1195, 0.0718),
    "zac": (0.0305, 0.1342, 0.0860),
}

# Child -> parent in retail joint order. 24/25 are the wrist joints' forearm
# frames; their bind origins coincide with 4/10.
PARENT = {
    1: 0, 0: 2, 3: 7, 8: 0, 4: 8, 7: 6, 6: 2, 5: 4,
    9: 13, 14: 0, 10: 14, 13: 12, 12: 2, 11: 10,
}
WRIST = {5: 24, 11: 25}


def quantize(weights):
    """Quantize DOA4 half-float joint weights into DOA2U's 0..16 parent blend units."""
    w = np.maximum(weights, 0.0)
    total = w.sum(1)
    parent = np.divide(w[:, 1] + 0.5 * w[:, 2:].sum(1), total, out=np.zeros(len(w)), where=total > 0)
    return np.floor(16 * parent + 0.5).astype(int)


def moved_points(model, bone, xyz):
    """Apply `model.shift` to bone-space positions when skeleton adaptation is active."""
    xyz = np.asarray(xyz, float)
    shift = getattr(model, "shift", None)
    if shift is None or bone >= 0x80 or bone not in model.origins:
        return xyz
    return xyz + shift(bone, xyz.reshape(-1, 3)).reshape(xyz.shape)


def measure_stock_offsets(cat, xpr):
    """Yield (bone, xyz) joint offsets measured from one decrypted DOA2U costume."""
    objects = doa2u_costume.parse_doa2u(xpr)
    for joint in doa2u_costume._read_joints(cat, False):
        a = joint.bone
        if a not in PARENT or joint.parent != WRIST.get(a, PARENT[a]):
            continue
        v = np.frombuffer(objects[joint.obj].vertices, "<f4").reshape(-1, 8)
        child, parent = np.asarray(joint.pivots[:2], "<f4")
        full, partial = [], []
        for weight, position, _normal, vertices in joint.runs:
            w = weight / 16
            diff = np.asarray(position, "<f4") - v[vertices[0], :3]
            if w == 1:
                full.append(diff)
            else:
                partial.append((diff + (1 - w) * child + w * parent) / w)
        if full or partial:
            yield a, np.median(full or partial, axis=0).astype(float)


def compare_skeleton(model, target_offsets):
    return {a: target_offsets[a] - (model.origins[a] - model.origins[b]) for a, b in PARENT.items()}


def _head_lift(host, old):
    if 17 not in old or 21 not in old:
        return np.zeros(3), {}
    x, y, z = MEASURED_EYES[host]
    eyes = {17: np.array([x, y, z]), 21: np.array([-x, y, z])}
    lift = (eyes[17] + eyes[21]) / 2 - ((old[17] + old[21]) / 2 - old[1])
    lift[0] = 0
    return lift, eyes


def adapt_skeleton(model, host, target_offsets):
    """Stretch each DOA4 limb onto the host fighter's stock DOA2U joint offsets."""
    errors = compare_skeleton(model, target_offsets)
    model.shift = None
    if max(np.linalg.norm(d) * 1000 for d in errors.values()) < 0.1:
        return
    old = model.origins.copy()
    new = {2: old[2]}

    def origin(a):
        if a not in new:
            new[a] = origin(PARENT[a]) + target_offsets[a]
        return new[a]

    for a in PARENT:
        origin(a)
    lift, eyes = _head_lift(host, old)
    for a, parent in ((17, 1), (21, 1), (24, 4), (25, 10)):
        if a in old:
            new[a] = new[parent] + (eyes[a] if a in eyes else old[a] - old[parent])
    neck = errors[1] + lift
    ends = {4: 5, 8: 4, 10: 11, 14: 10, 6: 7, 7: 3, 12: 13, 13: 9, 24: 5, 25: 11}

    def shift(a, xyz):
        xyz = np.atleast_2d(xyz)
        if a in ends:
            child = ends[a]
            axis = old[child] - old[a]
            t = np.clip(xyz @ axis / (axis @ axis), 0, 1)
            return t[:, None] * errors[child]
        if a == 0:
            y = np.clip(xyz[:, 1] / (old[1] - old[0])[1], 0, 1)
            arm = np.where(xyz[:, 0:1] > 0, errors[8], errors[14])
            f = np.clip(abs(xyz[:, 0]) / abs((old[8] - old[0])[0]), 0, 1)
            return y[:, None] * (neck + f[:, None] * (arm - neck))
        if a == 2:
            thigh = np.where(xyz[:, 0:1] > 0, errors[6], errors[12])
            w = np.clip(xyz[:, 1] / (old[0] - old[2])[1], 0, 1)
            return thigh + w[:, None] * (errors[0] - thigh)
        if a == 1:
            return np.broadcast_to(lift, xyz.shape).copy()
        if a in (17, 21):
            return np.broadcast_to(old[a] - old[1] + lift - (new[a] - new[1]), xyz.shape).copy()
        return np.zeros_like(xyz)

    joints = {i: a for a, i in model.joint.items()}
    for i, a in model.bone.items():
        if i in model.local or a not in new:
            continue
        v = model.vertices[i][:, :3]
        dif = shift(a, v)
        if i in joints:
            b = PARENT[a]
            w = quantize(model.mesh[i].weights)[:, None] / 16
            dif = (1 - w) * dif + w * (shift(b, v + old[a] - old[b]) - errors[a])
        model.vertices[i][:, :3] = v + dif.astype(np.float32)
    model.origins = new
    model.shift = shift
