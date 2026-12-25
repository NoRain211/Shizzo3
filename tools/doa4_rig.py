# SPDX-License-Identifier: GPL-3.0-or-later
"""Stock DOA2U skeleton measurement and DOA4-to-DOA2U limb/eye adaptation."""
try:
    import numpy as np
except ImportError:
    np = None

from doa4_format import (
    decrypt_doa2u,
    joint_rotation,
    open_doa2u_afs,
    parse_xpr,
    read_joints,
    require_numpy,
    u32,
)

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
    "tng": (0.0360, 0.1885, 0.0992),
    "zac": (0.0305, 0.1342, 0.0860),
}
EYE_RESIDUAL = 0.003

# Child -> parent in retail joint order. 24/25 are the wrist joints' forearm
# frames; their bind origins coincide with 4/10.
PARENT = {
    1: 0, 0: 2, 3: 7, 8: 0, 4: 8, 7: 6, 6: 2, 5: 4,
    9: 13, 14: 0, 10: 14, 13: 12, 12: 2, 11: 10,
}
WRIST = {5: 24, 11: 25}


def quantize(weights):
    """Quantize DOA4 half-float joint weights into DOA2U's 0..16 parent blend units."""
    require_numpy()
    w = np.maximum(weights, 0.0)
    total = w.sum(1)
    parent = np.divide(w[:, 1] + 0.5 * w[:, 2:].sum(1), total, out=np.zeros(len(w)), where=total > 0)
    return np.floor(16 * parent + 0.5).astype(int)


def moved_points(model, bone, xyz):
    """Apply `model.shift` to bone-space positions when skeleton adaptation is active."""
    require_numpy()
    xyz = np.asarray(xyz, float)
    shift = getattr(model, "shift", None)
    if shift is None or bone >= 0x80 or bone not in model.origins:
        return xyz
    return xyz + shift(bone, xyz.reshape(-1, 3)).reshape(xyz.shape)


def stock_eyes(host):
    """bone -> (offset from head in model units, residual) for stock `host`."""
    require_numpy()
    x, y, z = MEASURED_EYES[host]
    return {17: (np.array([x, y, z]), 0.0), 21: (np.array([-x, y, z]), 0.0)}


def measure_stock_offsets(cat, xpr):
    """Yield (bone, xyz) joint offsets measured from one decrypted DOA2U costume."""
    require_numpy()
    objects = parse_xpr(xpr)[3]
    for r, fb, ib, mesh, a, b in read_joints(cat):
        if r == u32(cat, 16) + 1 or a not in PARENT:
            continue
        if b != WRIST.get(a, PARENT[a]):
            continue
        if not np.allclose(joint_rotation(cat, fb), np.eye(3)):
            raise ValueError(f"non-identity stock joint rotation on ({a}, {b})")
        vn, vo = objects[mesh].slots[0][:2]
        v = np.frombuffer(xpr, "<f4", vn * 8, vo).reshape(-1, 8)
        rows = np.frombuffer(cat, "<f4", (ib - fb) // 4, fb).reshape(-1, 4)
        row, full, partial = 10, [], []
        p = ib
        while 0 < u32(cat, p) <= 16:
            w = u32(cat, p) / 16
            p += 4
            while u32(cat, p) != 0xFFFFFFFF:
                idx = u32(cat, p) // 32
                while u32(cat, p) != 0xFFFFFFFF:
                    p += 4
                p += 4
                diff = rows[row, :3] - v[idx, :3]
                if w == 1:
                    full.append(diff)
                else:
                    partial.append((diff + (1 - w) * rows[6, :3] + w * rows[7, :3]) / w)
                row += 2
            p += 4
        if full or partial:
            yield a, np.median(full or partial, axis=0).astype(float)


def load_stock_host_data(disc_dir, hosts):
    """Read stock `<host>00.cat` templates and full 14-joint offsets from DOA2/datahdd2.afs."""
    require_numpy()
    templates = {}
    offsets = {}
    disc, afs = open_doa2u_afs(disc_dir, "DOA2/datahdd2.afs")
    try:
        with afs:
            for host in sorted(set(hosts)):
                host_offsets = {}
                for num in range(25):
                    cat_name = f"{host}{num:02d}.cat"
                    xpr_name = f"{host}{num:02d}.xpr"
                    if afs.find(cat_name) is None or afs.find(xpr_name) is None:
                        continue
                    cat_bytes = decrypt_doa2u(cat_name, afs.read_named(cat_name))
                    xpr_bytes = decrypt_doa2u(xpr_name, afs.read_named(xpr_name))
                    if num == 0:
                        templates[host] = cat_bytes
                    for bone, xyz in measure_stock_offsets(cat_bytes, xpr_bytes):
                        host_offsets.setdefault(bone, xyz)
                    if host in templates and host_offsets.keys() == PARENT.keys():
                        break
                if host not in templates:
                    raise KeyError(f"{host}00.cat not found in DOA2/datahdd2.afs")
                if host_offsets.keys() != PARENT.keys():
                    missing = sorted(set(PARENT) - set(host_offsets))
                    raise ValueError(f"stock {host} missing joint offsets for bones {missing}")
                offsets[host] = host_offsets
    finally:
        disc.close()
    return templates, offsets


def compare_skeleton(model, target_offsets):
    return {a: target_offsets[a] - (model.origins[a] - model.origins[b]) for a, b in PARENT.items()}


def _head_lift(host, old):
    eyes = stock_eyes(host)
    if any(b not in old or eyes.get(b) is None or eyes[b][1] > EYE_RESIDUAL for b in (17, 21)):
        return np.zeros(3), {}
    stock_mid = (eyes[17][0] + eyes[21][0]) / 2
    doa4_mid = (old[17] + old[21]) / 2 - old[1]
    lift = stock_mid - doa4_mid
    lift[0] = 0
    return lift, {b: eyes[b][0] for b in (17, 21)}


def adapt_skeleton(model, host, target_offsets):
    """Stretch each DOA4 limb onto the host fighter's stock DOA2U joint offsets."""
    require_numpy()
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
            f = np.clip(abs(xyz[:, 0]) / abs(old[8][0]), 0, 1)
            return y[:, None] * (neck + f[:, None] * (arm - neck))
        if a == 2:
            thigh = np.where(xyz[:, 0:1] > 0, errors[6], errors[12])
            w = np.clip(xyz[:, 1] / old[0][1], 0, 1)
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
