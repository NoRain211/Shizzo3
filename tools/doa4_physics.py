# SPDX-License-Identifier: GPL-3.0-or-later
"""DOA4 Section-B physics conversion into DOA2U CAT physics records."""
import struct

import numpy as np

from doa2u_format import u32
from doa2u_physics import effects
from doa4_rig import moved_points
import doa4_x360 as x360

# What DOA2U holds per fighter: kind-1 chains and their links, kind-FA copies,
# and bytes of the work pool the chains and the kind-2 grids share.
MAX_CHAINS = 80
MAX_CHAIN_LINKS = 16
MAX_COPIES = 8
POOL_LIMIT = 0xC800

# DOA2U capsule handlers pair span axis 0 with (z, y), 1 with (x, z), and 2 with (x, y).
CAP_UV = ((2, 1), (0, 2), (0, 1))


def vertex_indices(model, obj, refs):
    """Translate packed source declaration/byte offsets to concatenated XPR indices."""
    which, mesh = model.obj_source[obj]
    x = model.sources[which]
    decls = x360.decls(x.d, x360.Chunk(x.d, x.chunks()["MdlGeo"].offs[mesh]))
    sizes = np.array([d[2] for d in decls])
    strides = np.array([d[4] for d in decls])
    decl = refs >> 24
    idx, rem = np.divmod(refs & 0xFFFFFF, strides[decl])
    if rem.any() or not (idx < sizes[decl]).all():
        raise ValueError(f"invalid vertex reference on OBJ {obj}")
    return (sizes.cumsum() - sizes)[decl] + idx


def records(cat, base):
    """Yield (kind, off, obj, data, tag) for DOA4 Section-B physics entries."""
    start, end = x360.u32s(cat, 8, 2)
    if not start:
        return
    data = cat[start:end or len(cat)]
    mode = None
    for pos in range(0, len(data), 8):
        kind, off = x360.u32s(data, pos, 2)
        kind >>= 24
        if kind == 255:
            break
        if kind != 254:
            mode = kind
        if mode == 3:
            obj, = struct.unpack_from(">H", data, off)
            tag = 3
        elif mode == 1:
            ptr, = x360.u32s(data, off + 76, 1)
            tag, obj = struct.unpack_from(">HH", data, ptr)
            if tag not in (65534, 65535):
                continue
        elif mode == 2:
            obj, = struct.unpack_from(">H", data, off + 4)
            if data[off + 2] == 128:
                continue
            tag = 2
        else:
            continue
        if obj & 0x1000:
            continue
        yield kind, off, obj + base, data, tag


def low_maps(model):
    """Yield (high_obj, low_obj, packed_refs) for DOA4 kind-FA high-to-low vertex copies."""
    for cat, base in reversed(model.cats):
        start, end = x360.u32s(cat, 8, 2)
        if not start:
            continue
        data = cat[start:end or len(cat)]
        for p in range(0, len(data), 8):
            if data[p] == 255:
                break
            if data[p] != 0xFA:
                continue
            at = x360.u32s(data, p + 4, 1)[0]
            tag, high, low, ix = struct.unpack_from(">HHH2xI", data, at)
            if tag != 0xFFFF:
                continue
            high, low = model.obj_map[high + base], model.obj_map[low + base]
            ends = np.flatnonzero(np.frombuffer(data, ">u4", offset=ix) == 0xFFFFFFFF)
            if not len(ends):
                raise ValueError("unterminated kind-FA copy list")
            raw = np.frombuffer(data, ">u4", offset=ix)[:ends[0]]
            source = np.zeros(len(raw), bool)
            pos = 0
            while pos < len(raw):
                source[pos] = True
                pos += 1
                while pos < len(raw) and raw[pos] & 1:
                    pos += 1
                if pos >= len(raw):
                    raise ValueError("trailing copy entry in kind-FA copy list")
                pos += 1
            copy = raw & 1
            for obj, keep in ((high, source), (low, ~source)):
                copy[keep] |= vertex_indices(model, obj, raw[keep] & 0xFFFFFFFE).astype(np.uint32) * 32
            yield high, low, copy.astype("<u4").tobytes()


def mcl_objects(model):
    """The objects DOA4's MULTI_CLOTH layers write."""
    objs = set()
    for cat, base in model.cats:
        mc, = x360.u32s(cat, 20, 1)
        if not mc:
            continue
        if cat[mc:mc + 11] != b"MULTI_CLOTH":
            raise ValueError("unknown cloth section")
        cnt, tbl = x360.u32s(cat, mc + 24, 2)
        if not cnt or not tbl:
            continue
        for off in x360.u32s(cat, mc + tbl, cnt):
            cl = cat[mc + off:]
            wr = x360.u32s(cl, 24 + 6 * 4, 1)[0]
            wpos, seen_w = wr, set()
            while wpos and wpos not in seen_w:
                seen_w.add(wpos)
                obj_rel, _start, _size, used, nxt, _wflag = x360.u32s(cl, wpos + 24, 6)
                if used:
                    objs.add(model.obj_map[base + obj_rel])
                wpos = (wr + nxt) if nxt else 0
    return objs


def anchor_object(model, entry):
    """The object a chain hangs from by a vertex, or None if it hangs from its bone."""
    _kind, off, obj, src, tag = entry
    if tag in (2, 3) or not x360.u32s(src, off + 0x44, 1)[0]:
        return None
    from_head, _mesh = model.obj_source[obj]
    return model.obj_map[src[off + 2] + from_head * model.base]


def physics_objects(model):
    """Every object the soft bodies, their copies and the cloth layers name."""
    found = mcl_objects(model)
    for entry in model.entries:
        found.update((entry[2], anchor_object(model, entry)))
    for high, low, _refs in low_maps(model):
        found.update((high, low))
    return found - {None}


def shorten(nodes, links, step, limit):
    """Resample a hanging chain to `limit` links of the same total length."""
    new_step = step * links / limit
    out, row, separator = [], 1, None
    groups = [[] for _ in range(limit)]
    for node in nodes:
        if node[0] == 999:
            row += 1
            separator = node
            continue
        k = min(max(round(row * limit / links), 1), limit)
        node = node.copy()
        node[1] += k * new_step - row * step
        groups[k - 1].append(node)
    if row != links + 1:
        raise ValueError(f"chain link count mismatch ({row - 1} != {links})")
    for group in groups:
        out.extend(group)
        out.append(separator)
    return np.asarray(out, "<f4"), new_step


def node_rows(src, first, pins, seps):
    """Pinned rows, then nodes up to the given number of 999 separators."""
    rows = pins
    while seps:
        if struct.unpack_from(">f", src, first + 16 * rows)[0] == 999:
            seps -= 1
        rows += 1
    return np.frombuffer(src, ">f4", 4 * rows, first).reshape(-1, 4).astype("<f4")


def _filter_physics_entries(model):
    entries = list(model.entries)
    for i, e in enumerate(entries):
        _kind, off, _obj, src, tag = e
        if tag == 2 and not grid_fits(src[off + 6], src[off + 7], x360.u32s(src, off + 12, 1)[0]):
            entries[i] = None
        elif tag != 2 and tag != 3:
            first = x360.u32s(src, off + 0x50, 1)[0]
            if not (node_rows(src, first, 0, src[off])[:, 0] != 999).any():
                entries[i] = None
    for i in range(1, len(entries)):
        if entries[i - 1] is None and entries[i] and entries[i][0] == 0xFE:
            entries[i] = None
    entries = [e for e in entries if e is not None]

    chains = [i for i, e in enumerate(entries) if e[0] == 1]
    if len(chains) > MAX_CHAINS:
        def points(i):
            _, off, _, src, _ = entries[i]
            first, ix = x360.u32s(src, off + 0x50, 2)
            return (ix - first) // 16

        extra = len(chains) - MAX_CHAINS
        drop = set(sorted(chains, key=points)[:extra])
        for i in sorted(drop):
            j = i + 1
            while j < len(entries) and entries[j][0] == 0xFE:
                drop.add(j)
                j += 1
        entries = [e for i, e in enumerate(entries) if i not in drop]
    return entries


def _pack_collider(model, src, at):
    bone, shape = src[at], src[at + 1]
    v = np.array(struct.unpack_from(">6f", src, at + 4))
    if shape in (0, 1, 5):
        p0 = moved_points(model, bone, v[0::2])
        p1 = moved_points(model, bone, v[1::2])
        lo, hi = np.minimum(p0, p1), np.maximum(p0, p1)
        v = np.array([lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]])
    elif shape in (2, 6) and v[0] in (0.0, 1.0, 2.0):
        axis = int(v[0])
        u, w = CAP_UV[axis]
        p_lo, p_hi = np.zeros(3), np.zeros(3)
        p_lo[u] = p_hi[u] = v[1]
        p_lo[w] = p_hi[w] = v[2]
        p_lo[axis], p_hi[axis] = v[4], v[5]
        q_lo = moved_points(model, bone, p_lo)
        q_hi = moved_points(model, bone, p_hi)
        q_mid = 0.5 * (q_lo + q_hi)
        r = v[3]
        if r > 1e-6:
            mid = 0.5 * (p_lo + p_hi)
            pts = np.vstack([p_lo, p_lo, p_hi, p_hi, mid, mid])
            pts[0, w] += r
            pts[1, w] -= r
            pts[2, w] += r
            pts[3, w] -= r
            pts[4, u] += r
            pts[5, u] -= r
            qpts = moved_points(model, bone, pts)
            rw = 0.25 * (abs(qpts[0, w] - qpts[1, w]) + abs(qpts[2, w] - qpts[3, w]))
            ru = 0.5 * abs(qpts[4, u] - qpts[5, u])
            r = float(np.clip(min(ru, rw), 0.5 * r, 1.5 * r))
        lo, hi = sorted((float(q_lo[axis]), float(q_hi[axis])))
        v = np.array([float(axis), float(q_mid[u]), float(q_mid[w]), r, lo, hi])
    elif shape in (3, 4):
        v[:3] = moved_points(model, bone, v[:3])
    elif shape == 7:
        p_lo = np.array([v[0], v[1], v[4]])
        p_hi = np.array([v[0], v[1], v[5]])
        q_lo = moved_points(model, bone, p_lo)
        q_hi = moved_points(model, bone, p_hi)
        q_mid = 0.5 * (q_lo + q_hi)
        v[0], v[1] = q_mid[0], q_mid[1]
        v[4], v[5] = sorted((float(q_lo[2]), float(q_hi[2])))
    return src[at:at + 4] + struct.pack("<6f", *v)


def _pack_yaw_limit(model, bone, src, p54, axial_ref):
    """Convert a DOA4 big-endian 0x34-byte kind-2 yaw/tube limit record (+0x58 -> +0x54)."""
    ax, = x360.u32s(src, p54, 1)
    f04 = list(struct.unpack_from(">5f", src, p54 + 4))
    b18 = src[p54 + 0x18:p54 + 0x1C]
    f1c = struct.unpack_from(">6f", src, p54 + 0x1C)
    if ax in (0, 1, 2):
        u, w = CAP_UV[ax]
        c = np.zeros(3)
        c[u], c[w], c[ax] = f04[0], f04[1], axial_ref
        qc = moved_points(model, bone, c)
        f04[0], f04[1] = float(qc[u]), float(qc[w])
    return struct.pack("<I5f", ax, *f04) + b18 + struct.pack("<6f", *f1c)


def physics_section(model, max_links):
    """Build DOA2U Section-B physics bytes, chains cut to `max_links`, from a DOA4 Costume's entries."""
    entries = _filter_physics_entries(model)
    maps = list(low_maps(model))
    if len(maps) > MAX_COPIES:
        keep = sorted(sorted(range(len(maps)), key=lambda k: -len(maps[k][2]))[:MAX_COPIES])
        maps = [maps[k] for k in keep]

    count = len(entries) + len(maps)
    out = bytearray(8 * (count + 1))
    struct.pack_into("<I", out, count * 8, 0xFF)

    def append(data):
        at = len(out)
        out.extend(data)
        return at

    def words(src, at, n):
        return struct.pack(f"<{n}I", *x360.u32s(src, at, n))

    def colliders(src, at):
        if not at:
            return 0
        first = len(out)
        while True:
            append(_pack_collider(model, src, at))
            if src[at + 1] == 0xFF:
                return first
            at += 28

    for i, (kind, off, obj, src, tag) in enumerate(entries):
        if tag == 3:
            record = bytearray(struct.pack("<H", obj) + src[off + 2:off + 4] + words(src, off + 4, 6))
            struct.pack_into("<3f", record, 4, *moved_points(model, src[off + 3], struct.unpack_from("<3f", record, 4)))
            struct.pack_into("<II", out, 8 * i, kind, append(bytes(record)))
            continue
        if tag != 2:
            collision, _, first, ix, _tail = x360.u32s(src, off + 0x48, 5)
            pins, seps = 0, src[off]
        else:
            lengths, widths, angles, first, ix, collision = x360.u32s(src, off + 0x38, 6)
            p54, = x360.u32s(src, off + 0x58, 1)
            pins = src[off + 6]
            seps = pins * src[off + 7]
        nodes = node_rows(src, first, pins, 0 if tag == 2 and ix == first + 16 * pins else seps)
        if tag == 2 and len(nodes) == pins:
            point = np.array([[0, 0, 0, 0], [999, 0, 0, 0]], "<f4")
            nodes = np.vstack([nodes, np.tile(point, (seps, 1))])
        pt_count = np.count_nonzero(nodes[pins:, 0] != 999)
        words_left = np.frombuffer(src, ">u4", offset=ix)
        size = np.flatnonzero((words_left & 1) == 0)[pt_count - 1] + 1 if pt_count else 0
        raw = words_left[:size]
        indices = vertex_indices(model, obj, raw & 0xFFFFFFFE)
        offsets = (indices * 32 + (raw & 1)).astype("<u4").tobytes()
        groups = iter(indices[(raw & 1) == 0])
        row = 1
        for node in nodes[pins:]:
            if node[0] == 999:
                row += 1
                continue
            index = next(groups)
            if obj in model.local and not np.isclose(model.world[obj][1, 1], 1):
                step, = struct.unpack_from(">f", src, off + 4)
                node[1] = model.vertices[obj][index, 1] + row * step
        if next(groups, None) is not None:
            raise ValueError(f"unconsumed physics vertex group on OBJ {obj}")
        header = bytearray(src[off:off + 4] + words(src, off + 4, 17))
        if tag != 2:
            anchor, = struct.unpack_from("<I", header, 0x44)
            if anchor:
                header[2] = anchor_object(model, entries[i])
                index, = vertex_indices(model, header[2], np.array([anchor], dtype=np.uint32))
                if index == 0:
                    raise ValueError(f"chain anchor on OBJ {header[2]} maps to reserved offset zero")
                struct.pack_into("<I", header, 0x44, int(index) * 32)
            struct.pack_into("<3f", header, 0x14, *moved_points(model, header[1], struct.unpack_from("<3f", header, 0x14)))
            # DOA4 criAA hair chains ship with damp=0.35, |rest|~0.09, rdec=0.7-0.9,
            # maxd=0.008, which snaps her bob rigid in DOA2U's kind-1 solver.
            if header[1] == 1:
                vel, damp = struct.unpack_from("<2f", header, 0x0C)
                maxd, = struct.unpack_from("<f", header, 0x40)
                if damp < 0.45 and maxd < 0.010:
                    rx, ry, rz = struct.unpack_from("<3f", header, 0x24)
                    rdec, = struct.unpack_from("<f", header, 0x34)
                    struct.pack_into("<2f", header, 0x0C, min(vel * 1.35, 0.65), 0.62)
                    struct.pack_into("<3f", header, 0x24, rx * 0.65, ry * 0.65, rz * 0.65)
                    struct.pack_into("<f", header, 0x34, min(rdec, 0.76))
                    struct.pack_into("<f", header, 0x40, 0.014)
        elif pins:
            raw_root_mean = nodes[:pins, :3].mean(0)
            nodes[:pins, :3] = moved_points(model, src[off + 2], nodes[:pins, :3])
        if tag != 2 and src[off] > max_links:
            if row != src[off] + 1:
                raise ValueError(f"chain row count mismatch on OBJ {obj}")
            step, = struct.unpack_from("<f", header, 4)
            nodes, step = shorten(nodes, src[off], step, max_links)
            header[0] = max_links
            struct.pack_into("<f", header, 4, step)
            row = max_links + 1
        points = append(nodes.tobytes())
        refs = append(offsets)
        if tag != 2:
            if row != header[0] + 1:
                raise ValueError(f"chain link count mismatch on OBJ {obj}")
            stop = append(struct.pack("<3I", 0xFFFFFFFF, 0, 0))
            binding = append(struct.pack("<HH", tag, obj))
            record = bytes(header) + struct.pack("<7I", colliders(src, collision), binding, points, refs, stop, 0, 0)
        else:
            record = bytearray(src[off:off + 4] + bytes([obj]) + src[off + 6:off + 9] + words(src, off + 12, 11))
            if ix != first + 16 * pins and not record[8] & 0x80 and not record[9] & 1:
                record[8] |= 0x80
            height = src[off + 7]
            length_table = append(words(src, lengths, height)) if lengths else 0
            width_table = append(words(src, widths, pins)) if widths else 0
            angle_table = append(words(src, angles, pins)) if angles else 0
            yaw_limit = 0
            if p54:
                ax, = x360.u32s(src, p54, 1)
                axial_ref = float(raw_root_mean[ax]) if pins and ax in (0, 1, 2) else 0.0
                yaw_limit = append(_pack_yaw_limit(model, src[off + 2], src, p54, axial_ref))
            record = bytes(record) + struct.pack(
                "<14I", length_table, width_table, angle_table, points, refs,
                colliders(src, collision), 0, 0, yaw_limit, points + 16 * pins, 0, 0, 0, 0,
            )
        struct.pack_into("<II", out, 8 * i, kind, append(record))

    for i, (high, low, refs) in enumerate(maps, len(entries)):
        start = append(refs + b"\xff" * 4)
        at = append(struct.pack("<HHII", 0xFFFF, high, low, start))
        struct.pack_into("<II", out, 8 * i, 0xFA, at)
    return out


# ---- DOA2U's limits ---------------------------------------------------------

def grid_fits(rows, columns, flags):
    """Whether a DOA2U kind-2 cloth grid fits DOA2U's 28x24 node table."""
    if rows <= 0 or columns <= 0 or rows > 28 or columns > 24:
        return False
    return rows * (columns + 1) <= 700 or (flags & 0xFFFF) == 0


def pool_bytes(section):
    """How much of the work pool a DOA2U soft-body section takes."""
    total = 0
    for kind, at in effects(section):
        if kind == 1:
            total += section[at] * 0x40
        elif kind == 2:
            rows, columns = section[at + 5], section[at + 6]
            total += rows * 0x1C + columns * 4 + rows * (columns + 1) * 0x40
    return total


def check_limits(section):
    """Refuse a soft-body section that DOA2U has no room for."""
    records = effects(section)
    for kind, at in records:
        if kind == 1 and section[at] > MAX_CHAIN_LINKS:
            raise ValueError(f"physics chain has {section[at]} links (limit {MAX_CHAIN_LINKS})")
        if kind == 2 and not grid_fits(section[at + 5], section[at + 6], u32(section, at + 8)):
            raise ValueError(f"physics grid {section[at + 5]}x{section[at + 6]} exceeds table")
    kinds = [kind for kind, _at in records]
    groups = sum(kind == -2 and before != -2 for before, kind in zip([None, *kinds], kinds))
    for count, limit, label in (
        (kinds.count(1), MAX_CHAINS, "kind-1 chains"),
        (kinds.count(2), 8, "kind-2 grids"),
        (kinds.count(3), 16, "kind-3 accessories"),
        (kinds.count(-6), MAX_COPIES, "0xFA low-detail copies"),
        (groups, 16, "0xFE groups"),
    ):
        if count > limit:
            raise ValueError(f"{label} count {count} exceeds limit {limit}")
    if pool_bytes(section) > POOL_LIMIT:
        raise ValueError(f"physics pool {pool_bytes(section)} exceeds limit {POOL_LIMIT}")
