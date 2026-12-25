# SPDX-License-Identifier: GPL-3.0-or-later
"""Readers for Dead or Alive 4 (Xbox 360) costume files: XPR2 container and CAT."""
from dataclasses import dataclass
import math
from pathlib import Path
import struct

try:
    import numpy as np
except ImportError:
    np = None

from doa4_format import require_numpy


def u32s(data, offset, count):
    return struct.unpack_from(f">{count}I", data, offset)


class Chunk:
    """8-byte tag, version, header size, size, count, count2, 0, offset table."""

    def __init__(self, data, offset):
        self.d, self.o = data, offset
        self.tag = data[offset:offset + 8].split(b"\0", 1)[0].decode("latin1")
        self.ver, self.hsize, self.size, self.count, self.count2 = u32s(data, offset + 8, 5)
        self.tab = u32s(data, offset + 0x20, 4)
        self.offs = [offset + x for x in u32s(data, offset + self.tab[0], self.count)] if self.tab[0] else []


class Xpr2:
    """Xbox 360 big-endian XPR2 container (read from a file path or raw bytes)."""

    def __init__(self, source, *, name=None):
        if isinstance(source, (bytes, bytearray, memoryview)):
            self.name = (name or "").lower()
            data = bytes(source)
        else:
            path = Path(source)
            self.name = (name or path.stem).lower()
            data = path.read_bytes()
        self.d = data
        magic, self.hsize, self.dsize, count = struct.unpack_from(">4sIII", data, 0)
        if magic != b"XPR2":
            raise ValueError(f"not an XPR2 container: {magic!r}")
        self.res = [struct.unpack_from(">4sIII", data, 16 + 16 * k) for k in range(count)]
        self.data = 12 + self.hsize  # resource payload addresses are relative to here

    @classmethod
    def from_bytes(cls, name, data):
        return cls(data, name=name)

    def of(self, tag):
        return [(12 + o, s) for t, o, s, _ in self.res if t == tag]

    def chunks(self):
        return {c.tag: c for c in (Chunk(self.d, o) for o, _s in self.of(b"USER")[1:])}


USAGE = {0: "pos", 1: "weight", 2: "bones", 3: "nrm", 5: "uv", 6: "tan", 7: "bin", 10: "col"}
TYPES = {
    0x2A23B9: "f3", 0x2C23A5: "f2", 0x1A23A6: "f4", 0x182886: "d3dcolor",
    0x1A2286: "ub4", 0x1A2086: "ub4n", 0x2C2359: "s2", 0x1A2358: "s4",
    0x2C235F: "h2", 0x1A2360: "h4", 0x2A2187: "dec3n", 0x2C82A1: "f1",
}


def decls(data, og):
    """Vertex declarations of one ObjGeo: (ibuf, icount, vcount, vbuf, stride, elements)."""
    gd = Chunk(data, og.o + og.tab[2])
    out = []
    for o in gd.offs:
        tail, _one, ibuf, icount, _nel, vcount = u32s(data, o, 6)
        el, p = [], o + 0x30
        while data[p + 1] != 0xFF:
            stream, off, typ, _method, usage, ui = struct.unpack_from(">HHIBBB", data, p)
            el.append((stream, off, TYPES.get(typ, hex(typ)), USAGE.get(usage, usage), ui))
            p += 12
        vbuf, stride = u32s(data, o + tail, 2)
        out.append((ibuf, icount, vcount, vbuf, stride, el))
    return out


def buffers(xpr, tag):
    """(address in file, byte size) of each vertex or index buffer."""
    out = []
    for o, _s in xpr.of(tag):
        a, b = u32s(xpr.d, o + 12, 2)
        out.append((xpr.data + (a & ~3), b & ~3) if tag == b"VBUF" else (xpr.data + a, b))
    return out


def hierarchy(xpr):
    """Per node: (4x4 local matrix as 16 floats, id, parent, children)."""
    h = xpr.chunks()["Hie"]
    out = []
    for o in h.offs:
        s = struct.unpack_from(">3h", xpr.d, o + 0x40)
        out.append((struct.unpack_from(">16f", xpr.d, o), s[0], s[1], struct.unpack_from(f">{s[2]}h", xpr.d, o + 0x46)))
    return out


def world_matrices(xpr):
    """Parents index the Hie table. ObjGeo, ObjInfo and CAT use the node ID."""
    require_numpy()
    nodes = hierarchy(xpr)
    out = {}

    def visit(k):
        m, obj, parent, _ = nodes[k]
        if obj not in out:
            local = np.reshape(m, (4, 4))
            out[obj] = local if parent < 0 else local @ visit(parent)
        return out[obj]

    for k in range(len(nodes)):
        visit(k)
    return out


def commands(cat):
    """Each draw triple belongs to the current detail list. 0x47/0x60 select variants."""
    if cat[:4] != b"CAT\0":
        raise ValueError("not a DOA4 CAT file")
    pos, group, variant = 24, 0, None
    while cat[pos] or cat[pos + 1] == 4:
        if not cat[pos]:
            pos += 1
        op = cat[pos]
        if op == 7:
            variant = None
            pos += 1
        elif op in (2, 4):
            group, variant = op, None
            pos += 1
        elif op in (0x47, 0x60):
            variant = cat[pos + 1]
            pos += 2
        else:
            if op not in (144, 145, 147, 160, 161, 162, 212):
                raise ValueError(f"unexpected DOA4 CAT opcode {op:#x} at {pos}")
            yield group, variant, op, cat[pos + 1], cat[pos + 2]
            pos += 3


def lists(cat):
    high, joints, shadow, low = {}, {}, {}, {}
    for detail, variant, op, bone, obj in commands(cat):
        if op == 0x90 and variant is None:
            {0: high, 2: low, 4: shadow}[detail].setdefault(bone, obj)
        elif op == 0x91:
            joints[bone] = obj
    return high, joints, low, shadow


def material_overrides(cat):
    """Parse section-A tag-3 (0x00030003) material overrides: {tag24: 13 floats}.

    Each 0x40-byte big-endian record stores diffuse[4], ambient[4], specular[4],
    and specular power, ending at a 0xffff sentinel. Last matching tag wins.
    """
    if not cat or len(cat) < 24 or cat[:4] != b"CAT\0":
        return {}
    _, sec_a_end, sec_b_start = u32s(cat, 0, 3)
    limit = min(sec_a_end, sec_b_start) if sec_b_start else sec_a_end
    if limit < 24 or limit > len(cat):
        return {}
    apa = cat.find(b"\x00apa", 24, limit)
    search = apa + 4 if apa >= 0 else 24
    rejected = set()
    while search < limit:
        pos = cat.find(b"\x00\x03\x00\x03", search, limit)
        if pos < 0:
            return {}
        if pos & 3:
            search = pos + 1
            continue
        if pos in rejected:
            search = pos + 4
            continue
        out = {}
        q = pos
        valid = True
        while q + 0x40 <= limit and struct.unpack_from(">HH", cat, q) == (3, 3):
            rejected.add(q)
            tag = u32s(cat, q + 4, 1)[0] & 0x00FFFFFF
            floats = struct.unpack_from(">13f", cat, q + 12)
            if not all(math.isfinite(x) for x in floats):
                valid = False
                break
            out[tag] = floats
            q += 0x40
        if valid and out and q + 2 <= limit and struct.unpack_from(">H", cat, q)[0] == 0xFFFF:
            return out
        search = pos + 4
    return {}


@dataclass
class Material:
    indices: object
    texture: int | None
    colors: tuple
    blend: bool
    cull: bool


@dataclass
class Mesh:
    vertices: object
    weights: object | None
    palette: tuple
    materials: list


def meshes(xpr):
    """Preserve declaration order, including vertices unused by any draw."""
    require_numpy()
    d, chunks = xpr.d, xpr.chunks()
    vb, ib = buffers(xpr, b"VBUF"), buffers(xpr, b"IBUF")
    for obj, pos in enumerate(chunks["MdlGeo"].offs):
        og = Chunk(d, pos)
        info = chunks["MdlInfo"].offs[obj]
        ident, _, n = u32s(d, info + 0x34, 3)
        if ident != obj:
            raise ValueError(f"MdlInfo id mismatch {ident} != {obj}")
        palette = struct.unpack_from(f">{n}h", d, info + 0x90)
        verts, weights, indices, starts = [], [], [], []
        base = 0
        for ii, ni, nv, b, stride, elements in decls(d, og):
            if nv * stride > vb[b][1] or ni * 2 > ib[ii][1]:
                raise ValueError(f"buffer overflow on OBJ {obj}")
            v = np.zeros((nv, 8), dtype=np.float32)
            for stream, off, typ, usage, ui in elements:
                if ui or usage not in ("pos", "nrm", "uv", "weight"):
                    continue
                if stream != 0 or typ not in ("f3", "f2", "h4"):
                    raise ValueError(f"unsupported element stream={stream} type={typ}")
                size = 2 if typ == "h4" else 4
                data = np.ndarray((nv, int(typ[1])), f">f{size}", d, vb[b][0] + off, (stride, size))
                if usage == "weight":
                    weights.append(data.astype(float))
                else:
                    start = {"pos": 0, "nrm": 3, "uv": 6}[usage]
                    v[:, start:start + data.shape[1]] = data
            verts.append(v)
            idx = np.frombuffer(d, ">u2", ni, ib[ii][0]).astype(np.int32)
            idx[idx == 0xFFFF] = -1
            if idx.size and idx.max() >= nv:
                raise ValueError(f"index {idx.max()} out of range ({nv}) on OBJ {obj}")
            indices.append(np.where(idx < 0, -1, idx + base))
            starts.append(0)
            base += nv
        mats = []
        for o in og.offs:
            _, _, decl, _, start, count, nt, to, mo = u32s(d, o, 9)
            if start != starts[decl] or nt <= 0:
                raise ValueError(f"unexpected material range on OBJ {obj}")
            starts[decl] += count
            slot, kind, tex = u32s(d, o + to, 3)
            if slot != 0 or kind not in (0, 1, 2, 3):
                raise ValueError(f"unexpected texture stage slot={slot} kind={kind}")
            colors = struct.unpack_from(">13f", d, o + mo)
            blend, = u32s(d, o + 0x50, 1)
            cull, = u32s(d, o + 0x70, 1)
            if blend not in (0, 1) or cull not in (0, 2):
                raise ValueError(f"unexpected blend/cull ({blend}, {cull})")
            mats.append(Material(
                indices[decl][start:start + count],
                None if tex == 0xFFFFFFFF else tex,
                colors,
                bool(blend),
                bool(cull),
            ))
        if starts != list(map(len, indices)):
            raise ValueError(f"unconsumed indices on OBJ {obj}")
        w = np.vstack(weights) if weights else None
        if not ((not n and w is None) or (n and len(w) == base)):
            raise ValueError(f"weight count mismatch on OBJ {obj}")
        yield Mesh(np.vstack(verts), w, palette, mats)


def tiled_addresses(width, height, pitch, size):
    """Byte addresses for a raster of Xenos blocks (texels for ARGB)."""
    require_numpy()
    y, x = np.indices((height, width))
    macro = ((x >> 5) + (y >> 5) * ((pitch + 31) >> 5)) * (128 * size)
    micro = ((x & 7) + ((y & 14) << 2)) * size
    t = macro + ((micro & ~15) << 1) + (micro & 15) + ((y & 1) << 4)
    bank = (((y & 8) >> 2) + (x >> 3)) & 3
    return ((t & ~511) << 3) + ((t & 448) << 2) + (t & 63) + ((y & 16) << 7) + (bank << 6)


def texture(xpr, number):
    """Base image in Xbox order. BC blocks stay linear; ARGB uses Morton order."""
    require_numpy()
    o, _ = xpr.of(b"TX2D")[number]
    flags, loc, dims, swizzle = u32s(xpr.d, o + 16, 4)
    if flags >> 31 != 1:
        raise ValueError(f"unexpected TX2D flags {flags:#x}")
    width, height = (dims & 8191) + 1, ((dims >> 13) & 8191) + 1
    pitch = ((flags >> 22) & 511) * 32
    fmt, size, scale, swap = {
        18: (12, 8, 4, 2),
        20: (15, 16, 4, 2),
        6: (6, 4, 1, 4),
    }[loc & 63]
    if (loc & 0xC0) != (0x80 if fmt == 6 else 0x40):
        raise ValueError(f"unexpected TX2D tiling {loc:#x}")
    if swizzle != (0xC14 if fmt == 6 else 0xD10):
        raise ValueError(f"unexpected TX2D swizzle {swizzle:#x}")
    if (width & (width - 1)) or (height & (height - 1)):
        raise ValueError(f"non-power-of-two TX2D {width}x{height}")
    bw, bh, bp = width // scale, height // scale, pitch // scale
    if bw <= 0 or bh <= 0 or bp < bw:
        raise ValueError(f"invalid TX2D block geometry {width}x{height} pitch={pitch}")
    data_off = xpr.data + (loc & ~4095)
    min_bytes = bw * bh * size
    if data_off > len(xpr.d) or len(xpr.d) - data_off < min_bytes:
        raise ValueError(f"truncated TX2D {width}x{height}: need at least {min_bytes} bytes at {data_off:#x}")
    addr = tiled_addresses(bw, bh, bp, size)
    if np.unique(addr).size != addr.size or (addr % size).any():
        raise ValueError("invalid Xenos tile map")
    need_bytes = int(addr.max()) + size
    if len(xpr.d) - data_off < need_bytes:
        raise ValueError(f"truncated TX2D {width}x{height}: need {need_bytes} bytes at {data_off:#x}")
    data = np.frombuffer(xpr.d, np.uint8, need_bytes, data_off)
    pixels = data.reshape(-1, size)[addr // size]
    if fmt == 6:
        y, xx = np.indices((height, width))
        z = np.zeros_like(xx)
        bit = 0
        for i in range(max(width, height).bit_length() - 1):
            for axis, length in ((xx, width), (y, height)):
                if (1 << i) < length:
                    z |= ((axis >> i) & 1) << bit
                    bit += 1
        pixels = pixels.reshape(-1, size)[z.ravel().argsort()]
    return fmt, width, height, pixels.reshape(-1, swap)[:, ::-1].tobytes()
