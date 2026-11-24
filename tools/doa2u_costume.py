"""Convert a Dead or Alive Ultimate costume to the Dead or Alive 3 costume format.

This is a prototype.  It reads the player's own DOA2U disc, takes one costume's
geometry, and lays it into a DOA3 costume file that keeps the DOA3 costume's
skeleton, materials and draw plan.  See ``docs/doa2u-costumes.md`` for the field
map and for what does not convert.

Both games keep a costume in two files:

* ``<name>.xpr``: an ``XPR0`` bank holding an ``MDL`` model (objects, vertex and
  index data, materials) and the textures it names.
* ``<name>.cat``: the companion script (bone table, draw plan, cloth data).

The DOA2U versions are the newer generation of both formats, so their XPR is
converted and their CAT is not.
"""

from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

MASK32 = 0xFFFFFFFF
XPR_MAGIC = 0x30525058
CAT_MAGIC = 0x20
MT_ADD = 0x31415926
MDL_OFFSET = 0x14
OBJECT_TAG = b"OBJ\0"
MODEL_TAG = b"MDL\0"
DOA3_VERTEX_STRIDE = 0x20
OBJECT_TABLE = MDL_OFFSET + 24
DOA2U_LAYOUT_BLOCKS = 0x30
DOA3_MATERIALS = 0x20


class CostumeError(Exception):
    """A costume or archive could not be read or converted."""


class MT19937:
    """The standard MT19937 generator, as the two games use it."""

    def __init__(self, seed: int) -> None:
        self.state = [0] * 624
        self.state[0] = seed & MASK32
        for index in range(1, 624):
            previous = self.state[index - 1]
            self.state[index] = (1812433253 * (previous ^ (previous >> 30)) + index) & MASK32
        self.index = 624

    def next_u32(self) -> int:
        if self.index >= 624:
            for slot in range(624):
                current = self.state[slot]
                following = self.state[(slot + 1) % 624]
                mixed = (current & 0x80000000) | (following & 0x7FFFFFFF)
                value = self.state[(slot + 397) % 624] ^ (mixed >> 1)
                if mixed & 1:
                    value ^= 0x9908B0DF
                self.state[slot] = value
            self.index = 0
        value = self.state[self.index]
        self.index += 1
        value ^= value >> 11
        value ^= (value << 7) & 0x9D2C5680
        value ^= (value << 15) & 0xEFC60000
        value ^= value >> 18
        return value & MASK32


def _u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def _xor_stream(data: bytearray, start: int, length: int, seed: int) -> None:
    """XOR whole words of ``data`` from ``start`` with the game's keystream."""
    generator = MT19937(seed)
    end = min(len(data) - 3, start + (length & ~3))
    for offset in range(start, end, 4):
        key = (generator.next_u32() + MT_ADD) & MASK32
        struct.pack_into("<I", data, offset, _u32(data, offset) ^ key)


def decrypt_xpr(data: bytes) -> bytes:
    """Undo the XPR bank encryption (DOA2.xbe 0x289e40)."""
    buffer = bytearray(data)
    magic = _u32(buffer, 0)
    if magic == XPR_MAGIC:
        return bytes(buffer)
    total = _u32(buffer, 4)
    if total < 12 or total > len(buffer):
        raise CostumeError(f"XPR size {total} does not fit in {len(buffer)} bytes")
    struct.pack_into("<I", buffer, 0, XPR_MAGIC)
    _xor_stream(buffer, 12, total - 12, magic ^ XPR_MAGIC)
    return bytes(buffer)


def encrypt_xpr(data: bytes, seed: int = 1) -> bytes:
    """The inverse of :func:`decrypt_xpr`.

    A bank whose first word already equals the magic is read as plaintext, so
    the seed must be nonzero for the result to be encrypted at all.
    """
    if not seed:
        raise CostumeError("a zero seed leaves the magic in place")
    buffer = bytearray(data)
    if _u32(buffer, 0) != XPR_MAGIC:
        raise CostumeError("not an XPR0 bank")
    total = _u32(buffer, 4)
    _xor_stream(buffer, 12, total - 12, seed)
    struct.pack_into("<I", buffer, 0, XPR_MAGIC ^ seed)
    return bytes(buffer)


def is_doa3_cat(data: bytes) -> bool:
    """True for a plaintext DOA3-generation cat.

    A DOA2U disc carries both generations: its own costumes are the newer
    ``0x20`` scripts, and ``datadvd.afs`` also holds the DOA3-format ones it
    borrowed (``kasA0.cat`` and friends, opened from ``char_doa3`` paths).  A
    DOA3 cat is version 1 with section A at its header's first offset, and
    section A starts with the 0x100 flags word the DOA3 reader tests.
    """
    if len(data) < 0x18 or _u32(data, 0) != 1:
        return False
    section = _u32(data, 4)
    if section < 0x14 or section + 4 > len(data):
        return False
    return _u32(data, section) == 0x100


def decrypt_cat(data: bytes) -> bytes:
    """Undo the CAT header encryption (DOA2.xbe 0x289de0).

    A plaintext DOA3-generation cat is returned unchanged: its first word is
    the version (1), not this format's magic, and feeding it to the keystream
    would destroy its sections.
    """
    buffer = bytearray(data)
    magic = _u32(buffer, 0)
    if magic == CAT_MAGIC or is_doa3_cat(bytes(buffer)):
        return bytes(buffer)
    size = 0
    for index in (4, 3, 2, 1):
        candidate = _u32(buffer, 4 * index)
        if candidate:
            size = candidate
            break
    struct.pack_into("<I", buffer, 0, CAT_MAGIC)
    _xor_stream(buffer, 20, size, magic ^ CAT_MAGIC)
    return bytes(buffer)


def encrypt_cat(data: bytes, seed: int = 1) -> bytes:
    """The inverse of :func:`decrypt_cat`."""
    if not seed:
        raise CostumeError("a zero seed leaves the magic in place")
    buffer = bytearray(data)
    if _u32(buffer, 0) != CAT_MAGIC:
        raise CostumeError("not a CAT header")
    size = 0
    for index in (4, 3, 2, 1):
        candidate = _u32(buffer, 4 * index)
        if candidate:
            size = candidate
            break
    _xor_stream(buffer, 20, size, seed)
    struct.pack_into("<I", buffer, 0, CAT_MAGIC ^ seed)
    return bytes(buffer)


@dataclass
class Afs:
    """An AFS archive with its name table."""

    path: Path
    data: bytes
    names: list[str]
    entries: list[tuple[int, int]]

    @classmethod
    def open(cls, path: Path) -> "Afs":
        data = Path(path).read_bytes()
        if data[:4] != b"AFS\0":
            raise CostumeError(f"{path} is not an AFS archive")
        count = _u32(data, 4)
        entries = []
        for index in range(count):
            entries.append(struct.unpack_from("<II", data, 8 + index * 8))
        table_offset = _u32(data, 8 + count * 8)
        names = []
        for index in range(count):
            start = table_offset + index * 48
            record = data[start:start + 48]
            if len(record) < 32:
                names.append("")
                continue
            names.append(record[:32].split(b"\0")[0].decode("latin-1"))
        return cls(Path(path), data, names, entries)

    def read(self, name: str) -> bytes:
        if name not in self.names:
            raise CostumeError(f"{name} is not in {self.path}")
        offset, size = self.entries[self.names.index(name)]
        return self.data[offset:offset + size]


@dataclass
class Object:
    """One mesh object, as either game stores it."""

    index: int = 0
    weights: int = 0
    vertex_count: int = 0
    vertex_offset: int = 0
    index_count: int = 0
    index_offset: int = 0
    split: tuple[int, int] = (0, 0)
    record_start: int = 0
    record_end: int = 0
    material: bytes = b""
    vertices: bytes = b""
    indices: bytes = b""


@dataclass
class Model:
    """The MDL part of an XPR bank."""

    object_count: int
    word8: int
    word12: int
    header_end: int
    objects: list[Object] = field(default_factory=list)


def _read_objects(data: bytes, starts: list[int], kind: str) -> list[Object]:
    objects = []
    for index, start in enumerate(starts):
        if not start:
            continue
        if data[start:start + 4] != OBJECT_TAG:
            raise CostumeError(f"object {index} at {start:#x} has no OBJ tag")
        if kind == "doa2u":
            weights = _u32(data, start + 4)
            index_count = _u32(data, start + 0x28)
            index_offset = _u32(data, start + 0x2C)
            stride = DOA3_VERTEX_STRIDE + 4 * weights
            vertex_count = _u32(data, start + 0x20)
            vertex_offset = _u32(data, start + 0x24)
            material = data[start + DOA2U_LAYOUT_BLOCKS:index_offset]
        else:
            weights = 0
            index_count = _u32(data, start + 0x18)
            index_offset = _u32(data, start + 0x1C)
            vertex_count = _u32(data, start + 0x10)
            vertex_offset = _u32(data, start + 0x14)
            stride = DOA3_VERTEX_STRIDE
            material = data[start + DOA3_MATERIALS:index_offset]
        if vertex_count and vertex_offset + vertex_count * stride > len(data):
            raise CostumeError(f"object {index} vertex data runs past the file")
        if index_count and index_offset + 2 * index_count > len(data):
            raise CostumeError(f"object {index} index data runs past the file")
        split_word = _u32(data, start + 0x0C)
        split = (0, 0) if kind == "doa2u" else (split_word >> 16, split_word & 0xFFFF)
        objects.append(
            Object(
                index=index,
                weights=weights,
                vertex_count=vertex_count,
                vertex_offset=vertex_offset,
                index_count=index_count,
                index_offset=index_offset,
                split=split,
                record_start=start,
                record_end=index_offset,
                material=material,
                vertices=data[vertex_offset:vertex_offset + vertex_count * stride],
                indices=data[index_offset:index_offset + 2 * index_count],
            )
        )
    return objects


def _read_model(data: bytes, kind: str) -> Model:
    if len(data) < MDL_OFFSET + 24 or data[MDL_OFFSET:MDL_OFFSET + 4] != MODEL_TAG:
        raise CostumeError("no MDL resource at 0x14")
    model = Model(
        object_count=_u32(data, MDL_OFFSET + 4),
        word8=_u32(data, MDL_OFFSET + 8),
        word12=_u32(data, MDL_OFFSET + 12),
        header_end=MDL_OFFSET + _u32(data, MDL_OFFSET + 20),
    )
    starts = [_u32(data, OBJECT_TABLE + 4 * i) for i in range(model.object_count)]
    model.objects = _read_objects(data, starts, kind)
    return model


def parse_doa2u(data: bytes) -> Model:
    """Read a DOA2U generation model (the newer ``OBJ`` record).

    ====== ========================================================
    0      ``OBJ\\0``
    4      explicit float weight count, zero through three
    8      vertex-layout block count, four here
    0xc    index count
    0x10   unused word
    0x14   bounding box, three floats
    0x20   vertex count
    0x24   vertex data offset
    0x28   index count
    0x2c   index data offset
    0x30   four 32-byte vertex-layout blocks, then materials
    ====== ========================================================

    Vertices are ``32 + 4 * weight_count`` bytes: position, explicit weights,
    normal, UV.  Indices are unsigned 16-bit.  Offsets are file offsets.
    """
    return _read_model(data, "doa2u")


def parse_doa3(data: bytes) -> Model:
    """Read a DOA3 generation model (the older ``OBJ`` record).

    ====== ========================================================
    0      ``OBJ\\0``
    0xc    vertex count split, two unsigned 16-bit halves
    0x10   vertex count, the sum of the halves
    0x14   vertex data offset, 32-byte vertices
    0x18   index count, unsigned 16-bit
    0x1c   index data offset
    0x20   reserved words, then the material blocks
    ====== ========================================================

    Vertices are position, normal and UV with no explicit weights.  The object's
    record and its index list are contiguous; the next object starts where the
    list ends.
    """
    return _read_model(data, "doa3")


def _slot_room(model: Model, length: int, attribute: str) -> dict[int, int]:
    """Bytes free at every data slot, bounded by the next record or slot.

    A slot must not grow into a neighbouring object's record: the base costume
    interleaves records with their index lists, so a slot's end is the nearest
    boundary above its offset, not the next slot of the same kind.
    """
    boundaries = {length}
    for obj in model.objects:
        boundaries.add(obj.record_start)
        if obj.vertex_offset:
            boundaries.add(obj.vertex_offset)
        if obj.index_offset:
            boundaries.add(obj.index_offset)
    ordered = sorted(boundaries)
    room = {}
    for obj in model.objects:
        offset = getattr(obj, attribute)
        if not offset:
            continue
        above = [boundary for boundary in ordered if boundary > offset]
        room[offset] = (above[0] if above else length) - offset
    return room


def _repack_vertices(vertices: bytes, weight_count: int) -> bytes:
    """Drop explicit weights: a DOA3 vertex is position, normal and UV."""
    stride = DOA3_VERTEX_STRIDE + 4 * weight_count
    if weight_count == 0:
        return vertices
    if len(vertices) % stride:
        raise CostumeError("vertex data is not a whole number of vertices")
    packed = bytearray()
    for start in range(0, len(vertices), stride):
        packed += vertices[start:start + 12]
        packed += vertices[start + 12 + 4 * weight_count:start + stride]
    return bytes(packed)


def _convert_geometry_only(source: Model, base: Model, base_xpr: bytes) -> tuple[bytes, dict]:
    """Write DOA2U vertices over the reference objects of the same index."""
    by_index = {obj.index: obj for obj in source.objects}
    buffer = bytearray(base_xpr)
    written = 0
    used = set()
    for slot in base.objects:
        origin = by_index.get(slot.index)
        if origin is None or not slot.vertex_count or not slot.vertex_offset:
            continue
        vertices = _repack_vertices(origin.vertices, origin.weights)
        available = slot.vertex_count * DOA3_VERTEX_STRIDE
        take = min(len(vertices), available) // DOA3_VERTEX_STRIDE * DOA3_VERTEX_STRIDE
        if not take:
            continue
        buffer[slot.vertex_offset:slot.vertex_offset + take] = vertices[:take]
        written += take // DOA3_VERTEX_STRIDE
        used.add(slot.index)
    report = {
        "objects": len(source.objects),
        "placed": len(used),
        "slots": len(base.objects),
        "vertices": written,
        "missing": [obj.index for obj in source.objects if obj.vertex_count and obj.index not in used],
    }
    return bytes(buffer), report


def convert(doa2u_xpr: bytes, base_xpr: bytes, geometry_only: bool = False) -> tuple[bytes, dict]:
    """Lay DOA2U geometry into the DOA3 reference costume.

    The reference costume keeps what DOA2U cannot supply in DOA3's format: the
    material blocks, the vertex-buffer table and the textures.  Each DOA2U
    object's vertices and indices go into a free reference slot large enough to
    hold them; the largest objects are placed first.

    With ``geometry_only`` no object is reslotted and no count changes: each
    DOA2U object's vertices are written over the reference object of the same
    index, and the reference keeps its own counts and index lists.  That isolates
    the vertex data from every other difference between the two formats.
    """
    source = parse_doa2u(doa2u_xpr)
    base = parse_doa3(base_xpr)
    if geometry_only:
        return _convert_geometry_only(source, base, base_xpr)
    vertex_room = _slot_room(base, len(base_xpr), "vertex_offset")
    index_room = _slot_room(base, len(base_xpr), "index_offset")
    slots = [obj for obj in base.objects if obj.vertex_offset and obj.index_offset]

    taken: set[int] = set()
    placement: list[tuple[Object, Object, bytes]] = []
    for source_object in sorted(source.objects, key=lambda o: o.vertex_count, reverse=True):
        vertices = _repack_vertices(source_object.vertices, source_object.weights)
        if not vertices:
            continue
        best = None
        for slot in slots:
            if slot.index in taken:
                continue
            room = vertex_room[slot.vertex_offset]
            if room < len(vertices) or index_room[slot.index_offset] < 6:
                continue
            if best is None or room < vertex_room[best.vertex_offset]:
                best = slot
        if best is None:
            continue
        taken.add(best.index)
        placement.append((source_object, best, vertices))

    buffer = bytearray(base_xpr)
    placed: list[tuple[Object, Object, int]] = []
    for source_object, slot, vertices in placement:
        count = len(vertices) // DOA3_VERTEX_STRIDE
        index_room_here = index_room[slot.index_offset]
        indices = [value for value in struct.unpack_from(
            f"<{len(source_object.indices) // 2}H", source_object.indices) if value < count]
        index_data = struct.pack(f"<{len(indices)}H", *indices)[:index_room_here & ~3]
        if len(index_data) < 6:
            continue
        buffer[slot.vertex_offset:slot.vertex_offset + len(vertices)] = vertices
        buffer[slot.index_offset:slot.index_offset + len(index_data)] = index_data
        struct.pack_into("<I", buffer, slot.record_start + 0x0C, count << 16)
        struct.pack_into("<I", buffer, slot.record_start + 0x10, count)
        struct.pack_into("<I", buffer, slot.record_start + 0x14, slot.vertex_offset)
        struct.pack_into("<I", buffer, slot.record_start + 0x18, len(index_data) // 2)
        struct.pack_into("<I", buffer, slot.record_start + 0x1C, slot.index_offset)
        placed.append((source_object, slot, count))

    used = {source.index for source, _, _ in placed}
    report = {
        "objects": len(source.objects),
        "placed": len(placed),
        "slots": len(slots),
        "vertices": sum(count for _, _, count in placed),
        "missing": [obj.index for obj in source.objects if obj.vertex_count and obj.index not in used],
    }
    return bytes(buffer), report


def find_costume(disc: Path, name: str) -> tuple[bytes, bytes]:
    """Read and decrypt one costume from a DOA2U disc folder."""
    archives = [
        "datahdd2.afs", "datadvd.afs", "datahdd.afs",
        "DOA2/datahdd2.afs", "DOA2/datadvd.afs", "DOA2/datahdd.afs",
    ]
    xpr = None
    cat = None
    for relative in archives:
        path = Path(disc) / relative
        if not path.is_file():
            continue
        archive = Afs.open(path)
        if xpr is None and f"{name}.xpr" in archive.names:
            xpr = decrypt_xpr(archive.read(f"{name}.xpr"))
        if cat is None and f"{name}.cat" in archive.names:
            cat = decrypt_cat(archive.read(f"{name}.cat"))
        if xpr is not None and cat is not None:
            break
    if xpr is None:
        raise CostumeError(f"{name}.xpr is not on the disc at {disc}")
    if cat is None:
        raise CostumeError(f"{name}.cat is not on the disc at {disc}")
    return xpr, cat


def describe(model: Model) -> str:
    lines = [f"{model.object_count} objects, word8 {model.word8}, word12 {model.word12}"]
    for obj in model.objects[:8]:
        lines.append(
            f"  {obj.index:2d} @{obj.record_start:#07x}..{obj.record_end:#07x} "
            f"v {obj.vertex_count:5d} @{obj.vertex_offset:#07x} "
            f"i {obj.index_count:5d} @{obj.index_offset:#07x} w {obj.weights}"
        )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--disc", type=Path, required=True, help="DOA2U disc folder")
    parser.add_argument("--name", required=True, help="costume name, e.g. kas00")
    parser.add_argument("--base", type=Path, required=True, help="DOA3 costume .xpr to lay into")
    parser.add_argument("--base-cat", type=Path, help="DOA3 costume .cat (copied unchanged)")
    parser.add_argument("--out", type=Path, help="output folder; required unless --report")
    parser.add_argument("--as", dest="as_name", help="output costume name (default: --name)")
    parser.add_argument("--geometry-only", action="store_true",
                        help="write vertices over the reference objects and change nothing else")
    parser.add_argument("--report", action="store_true", help="print both structures only")
    args = parser.parse_args(argv)

    xpr, cat = find_costume(args.disc, args.name)
    base_xpr = args.base.read_bytes()
    if args.report:
        print("DOA2U source")
        print(describe(parse_doa2u(xpr)))
        print("DOA3 reference")
        print(describe(parse_doa3(base_xpr)))
        print(f"DOA2U .cat: {len(cat)} bytes")
        return 0

    if not args.out:
        parser.error("--out is required unless --report")
    converted, report = convert(xpr, base_xpr, geometry_only=args.geometry_only)
    args.out.mkdir(parents=True, exist_ok=True)
    name = args.as_name or args.name
    (args.out / f"{name}.xpr").write_bytes(converted)
    if args.base_cat:
        (args.out / f"{name}.cat").write_bytes(args.base_cat.read_bytes())
    print(
        f"{name}: {report['placed']} of {report['objects']} objects placed in "
        f"{report['slots']} slots, {report['vertices']} vertices; "
        f"unplaced {report['missing']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
