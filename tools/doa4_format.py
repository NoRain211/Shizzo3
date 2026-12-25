# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared container, decryption, pose, joint, and physics helpers for DOA4 costume conversion.

Pure Python standard library at import time; geometry helpers import numpy lazily
when converting.
"""
from array import array
from pathlib import Path
import struct
import sys

try:
    import numpy as np
except ImportError:
    np = None

import disc_source

# Stock DOA2U fighters with templates in DOA2/datahdd2.afs.
FIGHTERS = frozenset({
    "aya",
    "bas",
    "bay",
    "ein",
    "gen",
    "hel",
    "jan",
    "kas",
    "kor",
    "lei",
    "leo",
    "ryu",
    "tin",
    "tng",
    "zac",
})

# DOA2U container limits. XPR data is kept at full resolution for DOA3.
CAT_LIMIT = 0xC0000
PHYSICS_POOL_LIMIT = 0xC800
MAX_CHAIN_LINKS = 16
SLOT_OBJECTS = 128


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def f32s(data, offset, count):
    return struct.unpack_from(f"<{count}f", data, offset)


def require_numpy():
    if np is None:
        raise ImportError("numpy is required to convert costumes; install it with: pip install numpy")
    return np


def remap_model_object(model, obj):
    """Map an original combined DOA4 object index to the pruned output index."""
    mapping = getattr(model, "obj_map", None)
    return obj if mapping is None else mapping[obj]


def rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0 + 0.5) << (8 * i) for i, c in enumerate(color))


# ---- AFS archive reader -----------------------------------------------------

class AfsReader:
    """Read entries by index or name from an AFS file or bounded disc view."""

    def __init__(self, stream, base=0, size=None, owns_stream=False):
        self._stream = stream
        self._base = base
        self._owns = owns_stream
        if size is None:
            stream.seek(0, 2)
            size = stream.tell() - base
        self.size = size
        stream.seek(base)
        head = stream.read(8)
        if len(head) != 8 or head[:3] != b"AFS":
            self.close()
            raise ValueError("not an AFS archive")
        count = struct.unpack_from("<I", head, 4)[0]
        if count == 0 or count > 0x100000 or 8 + 8 * (count + 1) > size:
            self.close()
            raise ValueError(f"unsupported AFS entry count {count}")
        raw_table = stream.read(8 * count + 8)
        if len(raw_table) != 8 * count + 8:
            self.close()
            raise ValueError("truncated AFS entry table")
        table = struct.unpack(f"<{2 * count + 2}I", raw_table)
        self.entries = [(table[2 * i], table[2 * i + 1]) for i in range(count)]
        names_off, names_len = table[2 * count], table[2 * count + 1]
        if not names_off and self.entries and self.entries[0][0] >= 8:
            if self.entries[0][0] > size:
                self.close()
                raise ValueError("AFS first entry offset exceeds archive size")
            stream.seek(base + self.entries[0][0] - 8)
            raw_ptr = stream.read(8)
            if len(raw_ptr) != 8:
                self.close()
                raise ValueError("truncated AFS name-table pointer")
            names_off, names_len = struct.unpack("<II", raw_ptr)
        self.names = [None] * count
        if names_off:
            if names_len < 48 * count or names_off + 48 * count > size:
                self.close()
                raise ValueError("invalid or truncated AFS name table")
            stream.seek(base + names_off)
            blob = stream.read(48 * count)
            if len(blob) != 48 * count:
                self.close()
                raise ValueError("truncated AFS name table")
            self.names = [
                blob[48 * i:48 * i + 32].split(b"\0", 1)[0].decode("latin1")
                for i in range(count)
            ]
        self._by_name = {}
        for index, name in enumerate(self.names):
            if name:
                self._by_name.setdefault(name.lower(), index)

    @classmethod
    def open_file(cls, path):
        stream = open(path, "rb")
        try:
            return cls(stream, 0, None, owns_stream=True)
        except BaseException:
            stream.close()
            raise

    @classmethod
    def open_disc(cls, source, rel_path):
        """Open an AFS archive inside a disc_source (Xdvdfs or Folder)."""
        found = source.find(rel_path)
        if not found:
            raise FileNotFoundError(f"{rel_path} not found in disc source")
        sector, size = found
        if hasattr(source, "file"):
            return cls(source.file, source.base + sector * 2048, size, owns_stream=False)
        return cls.open_file(source._resolve(rel_path))

    def close(self):
        if self._owns and self._stream is not None:
            self._stream.close()
            self._stream = None

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()

    def find(self, name):
        """Index of `name` (case-insensitive), or None."""
        return self._by_name.get(name.lower())

    def read(self, index):
        off, length = self.entries[index]
        if off + length > self.size:
            raise ValueError(f"AFS entry {index} extends beyond archive")
        self._stream.seek(self._base + off)
        data = self._stream.read(length)
        if len(data) != length:
            raise ValueError(f"truncated AFS entry {index}")
        return data

    def read_named(self, name):
        index = self.find(name)
        if index is None:
            raise KeyError(name)
        return self.read(index)

    def iter_pairs(self, ext_a, ext_b):
        """Yield sorted (stem, index_a, index_b) for lowercase stems with both extensions."""
        ext_a, ext_b = ext_a.lower(), ext_b.lower()
        suffix_a, suffix_b = f".{ext_a}", f".{ext_b}"
        by_stem = {}
        for idx, name in enumerate(self.names):
            if not name:
                continue
            low = name.lower()
            if low.endswith(suffix_a):
                by_stem.setdefault(low[:-len(suffix_a)], {})[ext_a] = idx
            elif low.endswith(suffix_b):
                by_stem.setdefault(low[:-len(suffix_b)], {})[ext_b] = idx
        for stem, exts in sorted(by_stem.items()):
            if ext_a in exts and ext_b in exts:
                yield stem, exts[ext_a], exts[ext_b]


def open_doa2u_afs(stock_dir, rel_path="DOA2/datahdd2.afs"):
    """Open an AFS inside a DOA2U disc folder or ISO case-insensitively.

    Returns (disc_handle, AfsReader) so callers can close both.
    """
    source = disc_source.open_source(str(stock_dir))
    try:
        candidates = (rel_path,) if "/" not in rel_path else (rel_path, Path(rel_path).name)
        for cand in candidates:
            if source.find(cand) is not None:
                return source, AfsReader.open_disc(source, cand)
        raise FileNotFoundError(f"{Path(stock_dir) / rel_path} not found in DOA2U stock disc")
    except BaseException:
        source.close()
        raise


# ---- DOA2U MT19937 decryption -----------------------------------------------

def _mt_keystream_bytes(seed, word_count, new=True):
    """DOA2U's MT19937 word stream plus 0x31415926, packed little-endian."""
    mt = [0] * 624
    mt[0] = seed & 0xFFFFFFFF
    if new:
        for i in range(1, 624):
            prev = mt[i - 1]
            mt[i] = (1812433253 * (prev ^ (prev >> 30)) + i) & 0xFFFFFFFF
    else:
        for i in range(1, 624):
            mt[i] = (69069 * mt[i - 1]) & 0xFFFFFFFF
    out = array("I")
    produced = 0
    while produced < word_count:
        for i in range(624):
            y = (mt[i] & 0x80000000) | (mt[(i + 1) % 624] & 0x7FFFFFFF)
            mt[i] = mt[(i + 397) % 624] ^ (y >> 1) ^ (0x9908B0DF if (y & 1) else 0)
        take = min(624, word_count - produced)
        block = [0] * take
        for i in range(take):
            v = mt[i]
            v ^= v >> 11
            v ^= (v << 7) & 0x9D2C5680
            v ^= (v << 15) & 0xEFC60000
            v ^= v >> 18
            block[i] = (v + 0x31415926) & 0xFFFFFFFF
        out.extend(block)
        produced += take
    if sys.byteorder != "little":
        out.byteswap()
    return out.tobytes()


def doa2u_xor(buf, key, new=True):
    """XOR a buffer's leading 32-bit words with DOA2U's MT19937 keystream."""
    word_count = len(buf) // 4
    if word_count == 0:
        return bytes(buf)
    body_len = 4 * word_count
    stream = _mt_keystream_bytes(key, word_count, new=new)
    xored = int.from_bytes(buf[:body_len], "little") ^ int.from_bytes(stream, "little")
    return xored.to_bytes(body_len, "little") + bytes(buf[body_len:])


def decrypt_doa2u_xpr(data):
    """Return a plain (unscrambled) copy of a DOA2U .xpr file."""
    if len(data) < 12:
        raise ValueError(f"truncated DOA2U XPR header ({len(data)} bytes)")
    magic, total = struct.unpack_from("<II", data, 0)
    if magic == 0x30525058:
        return bytes(data)
    return b"XPR0" + data[4:12] + doa2u_xor(data[12:total], magic ^ 0x30525058) + data[total:]


def decrypt_doa2u_cat(data):
    """Return a plain (unscrambled) copy of a DOA2U .cat file."""
    if len(data) < 20:
        raise ValueError(f"truncated DOA2U CAT header ({len(data)} bytes)")
    h = struct.unpack_from("<5I", data, 0)
    if h[0] == 0x20:
        return bytes(data)
    length = h[4] or h[3] or h[2] or h[1]
    return struct.pack("<I", 0x20) + data[4:0x14] + doa2u_xor(data[0x14:0x14 + length], h[0] ^ 0x20) + data[0x14 + length:]


def decrypt_doa2u(name, data):
    """Decrypt a DOA2U .xpr or .cat entry by filename extension."""
    low = name.lower()
    if low.endswith(".xpr"):
        return decrypt_doa2u_xpr(data)
    if low.endswith(".cat"):
        return decrypt_doa2u_cat(data)
    raise ValueError(f"unsupported DOA2U costume extension: {name}")


# ---- XPR0 container parser --------------------------------------------------

class Mat:
    pass


class Obj:
    pass


def xpr_resources(data):
    """(kind, offset, size) of each resource record, and the MDL block (offset, size)."""
    hdr = u32(data, 8)
    p = 12
    out = []
    mdl = None
    record_sizes = {0: 12, 1: 12, 2: 20, 3: 12, 4: 20, 5: 20}
    while p + 4 <= hdr:
        t = u32(data, p)
        if t == 0xFFFFFFFF:
            out.append(("end", p, 4))
            break
        if t & 0x80000000:
            size = u32(data, p + 4)
            if data[p + 8:p + 12] == b"MDL\0":
                mdl = (p + 8, size)
            out.append(("user", p, 8 + size))
            p += 8 + size
            continue
        kind = (t >> 16) & 7
        size = record_sizes[kind]
        out.append((kind, p, size))
        p += size
    return out, mdl


def regular_mats(data, q, end):
    out = []
    while q + 0x80 <= end:
        mid, ms = u32(data, q), u32(data, q + 4)
        if not (mid & 0x80000000) or ms != 0x80 + 16 * u32(data, q + 0x64) or q + ms > end:
            break
        m = Mat()
        m.off, m.size, m.id = q, ms, mid
        m.w8, m.wc = u32(data, q + 8), u32(data, q + 12)
        m.bound = f32s(data, q + 16, 4)
        m.colors = f32s(data, q + 32, 17)
        m.ntex = u32(data, q + 0x64)
        m.w68, m.w6c = u32(data, q + 0x68), u32(data, q + 0x6C)
        m.tex = [struct.unpack_from("<4I", data, q + 0x70 + 16 * t) for t in range(m.ntex)]
        m.tail = struct.unpack_from("<4I", data, q + ms - 16)
        out.append(m)
        q += ms
    return out


def compact_mats(data, q, end):
    out = []
    while q + 0x74 <= end:
        mid, size = u32(data, q), 4 * u32(data, q + 4)
        ntex = u32(data, q + 0x68)
        if mid not in (0x80000000, 0x80000001) or ntex > 16 or size < 0x74 or q + size > end:
            break
        r = q + 0x6C + 16 * ntex
        if r + 8 > q + size:
            raise ValueError(f"compact material at {q:#x} overflows declared size {size:#x}")
        nrec, slot = u32(data, r), u32(data, r + 4)
        if r + 8 + 16 * nrec > q + size:
            raise ValueError(f"compact material strips at {q:#x} overflow declared size {size:#x}")
        m = Mat()
        m.off, m.size, m.id = q, size, mid
        m.w8, m.wc = u32(data, q + 8), u32(data, q + 12)
        m.bound = f32s(data, q + 0x10, 4)
        m.w20 = u32(data, q + 0x20)
        m.colors = f32s(data, q + 0x24, 17)
        m.ntex = ntex
        m.tex = [struct.unpack_from("<4I", data, q + 0x6C + 16 * t) for t in range(ntex)]
        m.slot = slot
        m.strips = [struct.unpack_from("<4I", data, r + 8 + 16 * k) for k in range(nrec)]
        out.append(m)
        q += size
    return out


def parse_xpr(data):
    """Parse an Xbox XPR0 costume container (DOA3 compact or DOA2U regular MDL)."""
    res, mdl_info = xpr_resources(data)
    if mdl_info is None:
        raise ValueError("XPR0 has no MDL block")
    mdl, mdlsize = mdl_info
    nobj = u32(data, mdl + 4)
    offs = [u32(data, 0x28 + 4 * i) for i in range(nobj)]
    objs = []
    for i, o in enumerate(offs):
        if data[o:o + 4] != b"OBJ\0":
            raise ValueError(f"expected OBJ header at {o:#x}")
        end = offs[i + 1] if i + 1 < nobj else mdl + mdlsize
        ob = Obj()
        ob.index, ob.off, ob.end = i, o, end
        ob.compact = u32(data, o + 8) != 4
        ob.head = struct.unpack_from("<4I", data, o)
        if ob.compact:
            ob.nw = 0
            ob.slots = [struct.unpack_from("<4I", data, o + 0x10 + 16 * s) for s in range(4)]
            ob.bound = f32s(data, o + 0x50, 4)
            ob.mats = compact_mats(data, o + 0x60, end)
        else:
            ob.nw = u32(data, o + 4)
            ob.slots = [struct.unpack_from("<4I", data, o + 0x20 + 16 * s) for s in range(4)]
            ob.bound = f32s(data, o + 0x10, 4)
            ob.mats = regular_mats(data, o + 0xA0, end)
        objs.append(ob)
    return res, mdl, mdlsize, objs


# ---- DOA2U pose, morph, joint & physics helpers -----------------------------

def read_joints(cat):
    """[(record offset, float block offset, index block offset, obj, a, b)] of section D."""
    d = u32(cat, 16)
    out, q = [], d
    while u32(cat, q):
        r = d + u32(cat, q)
        q += 4
        out.append((r, d + u32(cat, r + 4), d + u32(cat, r), cat[r + 8], cat[r + 9], cat[r + 10]))
    return out


def joint_rotation(cat, fb):
    require_numpy()
    rows = np.frombuffer(cat, "<f4", 24, fb).reshape(6, 4)[:, :3].astype(np.float64)
    return rows[1::2]


def nearest(ref, pts):
    """Distance to, and index of, the closest ref point for each of pts (row-blocked)."""
    require_numpy()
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
    require_numpy()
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
    require_numpy()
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
