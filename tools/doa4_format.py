# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared constants and the DOA2U .cat pose, morph and physics helpers of the DOA4 converter."""
import struct

try:
    import numpy as np
except ImportError:
    np = None

# DOA2U container limits. XPR data is kept at full resolution for DOA3.
CAT_LIMIT = 0xC0000
PHYSICS_POOL_LIMIT = 0xC800
MAX_CHAIN_LINKS = 16
SLOT_OBJECTS = 128


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def require_numpy():
    if np is None:
        raise ImportError("numpy is required to convert costumes; install it with: pip install numpy")


def remap_model_object(model, obj):
    """Map an original combined DOA4 object index to the pruned output index."""
    mapping = getattr(model, "obj_map", None)
    return obj if mapping is None else mapping[obj]


def rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0 + 0.5) << (8 * i) for i, c in enumerate(color))


# ---- DOA2U pose, morph and physics helpers ----------------------------------

def nearest(ref, pts):
    """Distance to, and index of, the closest ref point for each of pts (row-blocked)."""
    ref = np.asarray(ref, dtype=np.float64)
    pts = np.asarray(pts, dtype=np.float64)
    n = len(pts)
    if n == 0:
        return np.empty(0, dtype=np.float64), np.empty(0, dtype=np.intp)
    dists = np.empty(n, dtype=np.float64)
    indices = np.empty(n, dtype=np.intp)
    block = 256
    for start in range(0, n, block):
        chunk = pts[start:start + block]
        d = np.linalg.norm(chunk[:, None, :] - ref[None, :, :], axis=2)
        idx = d.argmin(axis=1)
        indices[start:start + len(chunk)] = idx
        dists[start:start + len(chunk)] = d[np.arange(len(chunk)), idx]
    return dists, indices


def apa_block(template, at):
    """The template's pose-to-shape block ('apa') rebased to sit `at` bytes into section A."""
    p = 0x14
    old = None
    while u32(template, p):
        if u32(template, p + 4) == 6:
            old = u32(template, p)
        p += 8
    if old is None:
        raise ValueError("template has no pose block")
    start = 0x14 + old
    pointers = list(range(8, 8 + 4 * u32(template, start + 4), 4))
    tables = [u32(template, start + k) - old for k in pointers]
    block = bytearray(template[start:start + max(tables) + 20])
    if block[:4] != b"apa\0":
        raise ValueError("unexpected pose block")
    for t in tables:
        pointers.append(t + 4)
        count, chains = struct.unpack_from("<II", block, t + 8)
        if count:
            pointers.append(t + 12)
            pointers.extend(chains - old + i * 8 + 4 for i in range(count))
    for k in pointers:
        if not old <= u32(block, k) < old + len(block):
            raise ValueError("pose pointer outside block")
        struct.pack_into("<I", block, k, u32(block, k) - old + at)
    return bytes(block)


def apv_sets(cat):
    """DOA2U shape sets: [(mesh, mirrored, pos_idx, [pos...], nrm_idx, [nrm...])]."""
    m = u32(cat, 12)
    if cat[m:m + 3] != b"apv":
        return []
    out = []
    for k in range(u32(cat, m + 4)):
        s = m + u32(cat, m + 8 + 4 * k)
        nshapes, mesh, npos, nnrm, table, plist, nlist = struct.unpack_from("<7I", cat, s)
        pidx = np.frombuffer(cat, "<u4", npos, m + plist) // 32
        nidx = (np.frombuffer(cat, "<u4", nnrm, m + nlist) - 12) // 32 if nnrm else np.zeros(0, int)
        pos, nrm = [], []
        for j in range(nshapes):
            po, no = struct.unpack_from("<II", cat, m + table + 8 * j)
            pos.append(np.frombuffer(cat, "<f4", npos * 3, m + po).reshape(-1, 3))
            nrm.append(np.frombuffer(cat, "<f4", nnrm * 3, m + no).reshape(-1, 3) if nnrm else None)
        out.append((mesh & 0x7FFFFFFF, mesh >> 31, pidx, pos, nidx, nrm))
    return out


def pack_apv_section(sets):
    """Serialize DOA2U 'apv' shape sets [(mesh, vi, pos_list, ni, nrm_list)], deduplicating blocks."""
    out = bytearray(8 + 32 * len(sets))
    struct.pack_into("<4sI", out, 0, b"apv\0", len(sets))
    written = {}

    def store(values):
        data = np.asarray(values, "<f4").tobytes()
        if data not in written:
            written[data] = len(out)
            out.extend(data)
        return written[data]

    for k, (mesh, vi, pos, ni, nrm) in enumerate(sets):
        has_nrm = len(ni) > 0
        table = len(out)
        out += bytes(8 * len(pos))
        for s in range(len(pos)):
            struct.pack_into(
                "<II", out, table + 8 * s,
                store(pos[s]),
                store(nrm[s]) if has_nrm else 0,
            )
        plist = len(out)
        out += (np.asarray(vi) * 32).astype("<u4").tobytes()
        nlist = len(out) if has_nrm else 0
        if has_nrm:
            out += (np.asarray(ni) * 32 + 12).astype("<u4").tobytes()
        at = 8 + 4 * len(sets) + 28 * k
        struct.pack_into("<I", out, 8 + 4 * k, at)
        struct.pack_into("<7I", out, at, len(pos), mesh, len(vi), len(ni), table, plist, nlist)
    return bytes(out)


def pose_tables(cat):
    """DOA2U pose block ('apa'): per table ([(key, shape)], {shape: [in-betweens]})."""
    p = 0x14
    while u32(cat, p) and u32(cat, p + 4) != 6:
        p += 8
    b = 0x14 + u32(cat, p)
    if not u32(cat, p) or cat[b:b + 3] != b"apa":
        raise ValueError("no pose block")
    out = []
    for t in range(u32(cat, b + 4)):
        n, ptr, n2, ptr2, _last = struct.unpack_from("<5I", cat, 0x14 + u32(cat, b + 8 + 4 * t))
        keys = [(cat[0x14 + ptr + 2 * i], cat[0x14 + ptr + 2 * i + 1]) for i in range(n)]
        chains = {}
        entries = [struct.unpack_from("<II", cat, 0x14 + ptr2 + 8 * j) for j in range(n2)]
        entries.sort(key=lambda e: e[0] != 0)
        for _src, r in entries:
            r += 0x14
            while r + 4 <= len(cat) and cat[r] != 0xFF:
                dst, count = cat[r], cat[r + 1]
                chains.setdefault(dst, list(cat[r + 2:r + 2 + min(count, 2)]))
                r += 4
        out.append((keys, chains))
    return out


def grid_fits(rows, columns, flags):
    """Whether a DOA2U kind-2 cloth grid fits DOA2U's 28x24 node table."""
    if rows <= 0 or columns <= 0 or rows > 28 or columns > 24:
        return False
    return rows * (columns + 1) <= 700 or (flags & 0xFFFF) == 0


def physics_pool_bytes(cat):
    """Per-fighter physics work pool use (bytes) of a DOA2U CAT (limit 0xc800)."""
    base = u32(cat, 8)
    total, q = 0, base
    while u32(cat, q) != 0xFF:
        kind, off = u32(cat, q), u32(cat, q + 4)
        q += 8
        rec = base + off
        if kind == 1:
            total += cat[rec] * 0x40
        elif kind == 2:
            rows = cat[rec + 5] if cat[rec + 5] <= 0x1C else 0x1B
            cols = cat[rec + 6] if cat[rec + 6] <= 0x18 else 0x17
            total += rows * 0x1C + cols * 4 + rows * (cols + 1) * 0x40
        elif kind in (9, 0xC):
            total += 0x300
    return total


def check_physics_limits(cat):
    """Verify per-fighter physics capacities enforced by DOA2U."""
    base = u32(cat, 8)
    q, kinds, groups, last = base, [], 0, None
    while u32(cat, q) != 0xFF:
        kind, off = u32(cat, q), u32(cat, q + 4)
        rec = base + off
        if kind == 1 and cat[rec] > MAX_CHAIN_LINKS:
            raise ValueError(f"physics chain has {cat[rec]} links (limit {MAX_CHAIN_LINKS})")
        if kind == 2 and not grid_fits(cat[rec + 5], cat[rec + 6], u32(cat, rec + 8)):
            raise ValueError(f"physics grid {cat[rec + 5]}x{cat[rec + 6]} exceeds table")
        if kind == 0xFE and last != 0xFE:
            groups += 1
        kinds.append(kind)
        last = kind
        q += 8
    checks = (
        (kinds.count(1), 80, "kind-1 chains"),
        (kinds.count(2), 8, "kind-2 grids"),
        (kinds.count(3), 16, "kind-3 accessories"),
        (kinds.count(0), 3, "kind-0 groups"),
        (kinds.count(0xFA), 8, "0xFA low-detail copies"),
        (kinds.count(0xFB), 4, "0xFB records"),
        (groups, 16, "0xFE groups"),
    )
    for got, limit, label in checks:
        if got > limit:
            raise ValueError(f"{label} count {got} exceeds limit {limit}")
    used = physics_pool_bytes(cat)
    if used > PHYSICS_POOL_LIMIT:
        raise ValueError(f"physics pool {used} exceeds limit {PHYSICS_POOL_LIMIT}")
    return used
