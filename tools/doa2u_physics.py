"""DOA2U costume soft-body data, ported onto the DOA3 costume format.

Both games keep a costume's swinging parts (hair, cloth, ribbons, props) in
section 1 of the costume ``.cat``.  The section is a table of eight-byte
``(kind, offset)`` entries, a ``kind == -1`` terminator, and then the data the
entries point at.  Every stored pointer in the section is relative to the
section's own start: DOA3 adds the section base to each one while loading.

The descriptor that the table points at is 0x64 bytes; the 0x14 bytes just
before it are a five-word header of the record's second draw pass, so one
record occupies 0x78 bytes.  DOA3's per-kind readers take the same fields out
of that descriptor as DOA2U's do (see ``docs/doa2u-physics.md``), so a DOA2U
section carries over as it is.  The one thing that cannot carry over is a
kind DOA3 has no reader for, and the table is the only part that has to be
rewritten to drop those.

Everything here is stdlib only and works on bytes the caller already holds.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Dict, Mapping, Optional, Tuple

__all__ = [
    "ConvertedPhysics",
    "EffectEntry",
    "PORTABLE_KINDS",
    "decrypt_cat",
    "plain_cat",
    "read_effect_table",
    "section_offsets",
    "convert_physics",
    "effect_kind_counts",
]

#: ``.cat`` version word. DOA2U writes 0x20, DOA3 writes 1.
DOA2U_CAT_VERSION = 0x20

#: ``(kind, offset)`` pairs, one per record.
EFFECT_ENTRY_SIZE = 8
EFFECT_TERMINATOR = -1

#: One record: a 0x14-byte second-pass header and a 0x64-byte descriptor.
RECORD_SIZE = 0x78
DESCRIPTOR_SIZE = 0x64

#: Kinds DOA3 reads with the same descriptor layout DOA2U writes.
#:
#: - 0: an emitter that follows a bone by a state machine (DOA2U 0x4db40 /
#:   DOA3 0x3bb60 read the same bytes at +0x00..+0x30).
#: - 1: a strand (hair, tails, cords); the kind whose stride is 0x68 at run
#:   time in both games.
#: - 2: a cloth sheet (skirt, sleeve, cape).
#: - 3: an attachment node: a translation and Euler rotation on one node.
#: - 5: a simulated point list written into a vertex buffer.
#: - -2: a second draw pass for the entry directly before it.
#: - -5, -6: a vertex-copy attachment.
#:
#: DOA2U's newer kinds have no DOA3 reader and are dropped: 4 (DOA3 reads a
#: different record for it), 7, 9, 0x0c, 0x0e (clothing and long-hair
#: simulations DOA2U added), and 0x0f, 0x10.
PORTABLE_KINDS = frozenset({0, 1, 2, 3, 5, -2, -5, -6})

#: How many records of each kind DOA3's per-fighter arrays hold. DOA3 sizes
#: these below DOA2U's (DOA2U allows 80 strands and 16 attachment nodes), so
#: the surplus is dropped rather than written past the end of an array.
KIND_CAPACITY = {0: 3, 1: 40, 2: 8, 3: 2, 5: 16, -5: 4, -6: 8}

#: A strand record carries at most four second draw passes in DOA3.
SECOND_PASS_LIMIT = 4

#: Bytes each kind's descriptor reader touches, for a bounds check.
DESCRIPTOR_SPAN = {
    0: 0x34,
    1: DESCRIPTOR_SIZE,
    2: 0x5C,
    3: 0x1C,
    5: 0x20,
    -2: 0,
    -5: 0x08,
    -6: 0x0C,
}

#: Descriptor byte that names the bone matrix a strand hangs from.
BONE_SLOT_OFFSET = 0x01
BONE_SLOT_SHARED = 0x80


class PhysicsError(ValueError):
    """The bytes handed in are not a costume ``.cat`` this module reads."""


@dataclass(frozen=True)
class EffectEntry:
    """One ``(kind, offset)`` pair of a costume's effect table."""

    kind: int
    offset: int
    index: int


@dataclass(frozen=True)
class ConvertedPhysics:
    """The DOA3 physics section and what went into it."""

    section: bytes
    kept: Tuple[EffectEntry, ...]
    dropped: Tuple[EffectEntry, ...]
    bone_map: Dict[int, int]

    @property
    def kind_counts(self) -> Dict[int, int]:
        counts: Dict[int, int] = {}
        for entry in self.kept:
            counts[entry.kind] = counts.get(entry.kind, 0) + 1
        return counts

    @property
    def dropped_kinds(self) -> Tuple[int, ...]:
        return tuple(sorted({entry.kind for entry in self.dropped}))


def _mt19937(seed: int):
    """Standard MT19937 (init_genrand seeding, standard tempering)."""
    state = [0] * 624
    state[0] = seed & 0xFFFFFFFF
    for i in range(1, 624):
        previous = state[i - 1]
        state[i] = (1812433253 * (previous ^ (previous >> 30)) + i) & 0xFFFFFFFF
    index = 624
    while True:
        if index >= 624:
            for i in range(624):
                y = (state[i] & 0x80000000) | (state[(i + 1) % 624] & 0x7FFFFFFF)
                state[i] = state[(i + 397) % 624] ^ (y >> 1)
                if y & 1:
                    state[i] ^= 0x9908B0DF
            index = 0
        y = state[index]
        index += 1
        y ^= y >> 11
        y ^= (y << 7) & 0x9D2C5680
        y ^= (y << 15) & 0xEFC60000
        y ^= y >> 18
        yield y & 0xFFFFFFFF


def decrypt_cat(data: bytes) -> bytes:
    """Return the plaintext of a DOA2U costume ``.cat``.

    The game decrypts the file from offset 20 in place (DOA2.xbe ``0x289de0``):
    the MT19937 stream is seeded with the version word XOR 0x20, the version
    word becomes 0x20, and each following 32-bit word is XORed with a key word
    plus 0x31415926.  The byte count is the first nonzero of the four section
    offsets, read from the last one backwards.
    """
    if len(data) < 20:
        raise PhysicsError("costume .cat shorter than its header")
    plain = bytearray(data)
    version = struct.unpack_from("<I", plain, 0)[0]
    stream = _mt19937(version ^ 0x20)
    size = 0
    for position in (16, 12, 8, 4):
        value = struct.unpack_from("<I", plain, position)[0]
        if value:
            size = value
            break
    struct.pack_into("<I", plain, 0, DOA2U_CAT_VERSION)
    words = min(size // 4, (len(plain) - 20) // 4)
    for word in range(words):
        position = 20 + word * 4
        key = (next(stream) + 0x31415926) & 0xFFFFFFFF
        value = struct.unpack_from("<I", plain, position)[0]
        struct.pack_into("<I", plain, position, value ^ key)
    return bytes(plain)


def plain_cat(cat: bytes) -> bytes:
    """Return ``cat`` decrypted if it is still a DOA2U ciphertext."""
    if len(cat) < 4:
        raise PhysicsError("costume .cat shorter than its version word")
    if struct.unpack_from("<I", cat, 0)[0] == DOA2U_CAT_VERSION:
        return cat
    return decrypt_cat(cat)


def section_offsets(cat: bytes) -> Tuple[int, int, int, int]:
    """Return the four section offsets of a plaintext costume ``.cat``."""
    if len(cat) < 20:
        raise PhysicsError("costume .cat shorter than its header")
    offsets = struct.unpack_from("<IIII", cat, 4)
    for offset in offsets:
        if offset < 20 or offset > len(cat):
            raise PhysicsError("section offset %#x outside the file" % offset)
    if list(offsets) != sorted(offsets):
        raise PhysicsError("section offsets are not in order")
    return offsets


def read_effect_table(section: bytes) -> Tuple[EffectEntry, ...]:
    """Read the ``(kind, offset)`` table at the start of section 1."""
    entries = []
    position = 0
    while True:
        if position + EFFECT_ENTRY_SIZE > len(section):
            raise PhysicsError("effect table runs past the section")
        kind = struct.unpack_from("<b", section, position)[0]
        if kind == EFFECT_TERMINATOR:
            return tuple(entries)
        offset = struct.unpack_from("<I", section, position + 4)[0]
        entries.append(EffectEntry(kind=kind, offset=offset, index=len(entries)))
        position += EFFECT_ENTRY_SIZE


def effect_kind_counts(cat: bytes) -> Dict[int, int]:
    """Count the effect kinds of a costume ``.cat`` (encrypted or not)."""
    plain = plain_cat(cat)
    offsets = section_offsets(plain)
    counts: Dict[int, int] = {}
    for entry in read_effect_table(plain[offsets[1]:offsets[2]]):
        counts[entry.kind] = counts.get(entry.kind, 0) + 1
    return counts


def _validate(entries, section_length: int) -> None:
    for entry in entries:
        if entry.kind not in PORTABLE_KINDS:
            continue
        # A -2 entry with no pointer is legal; the loader stores -1 as is.
        if entry.offset == 0xFFFFFFFF:
            continue
        if entry.offset + DESCRIPTOR_SPAN[entry.kind] > section_length:
            raise PhysicsError(
                "kind %d record at %#x runs past the section" % (entry.kind, entry.offset)
            )


def convert_physics(
    cat: bytes,
    *,
    bone_map: Optional[Mapping[int, int]] = None,
) -> ConvertedPhysics:
    """Turn a DOA2U costume ``.cat`` into DOA3 physics section bytes.

    ``cat`` is the decrypted (or still encrypted) DOA2U file. ``bone_map``
    renumbers strand bone slots, for a model conversion that moves them; slots
    from 0x80 up name the shared matrix table and are left alone.

    The returned section keeps the source layout byte for byte; only the table
    in front of the data is rewritten, and it is padded back to its original
    length so that every record keeps its section-relative offset. The caller
    places it in the new ``.cat`` and points header word 1 at it.
    """
    plain = plain_cat(cat)
    if struct.unpack_from("<I", plain, 0)[0] != DOA2U_CAT_VERSION:
        raise PhysicsError("not a DOA2U costume .cat")

    offsets = section_offsets(plain)
    section = plain[offsets[1]:offsets[2]]
    if not section:
        raise PhysicsError("costume .cat has no effect section")

    entries = read_effect_table(section)
    _validate(entries, len(section))

    # The data starts right after the terminator, which ends the table.
    data_start = EFFECT_ENTRY_SIZE * (len(entries) + 1)

    kept = []
    dropped = []
    counts: Dict[int, int] = {}
    anchored = False  # the entry a -2 pass could belong to was kept
    passes = 0
    for entry in entries:
        if entry.kind == -2:
            # A second draw pass belongs to the entry directly before it.
            keep = anchored and passes < SECOND_PASS_LIMIT
            if keep:
                passes += 1
        else:
            limit = KIND_CAPACITY.get(entry.kind)
            keep = entry.kind in PORTABLE_KINDS and (
                limit is None or counts.get(entry.kind, 0) < limit
            )
            passes = 0
            anchored = keep
            if keep:
                counts[entry.kind] = counts.get(entry.kind, 0) + 1
        (kept if keep else dropped).append(entry)

    rewritten = bytearray(section)
    rewritten[:data_start] = bytes(data_start)
    for slot, entry in enumerate(kept):
        struct.pack_into("<b3xI", rewritten, slot * EFFECT_ENTRY_SIZE, entry.kind, entry.offset)
    position = len(kept) * EFFECT_ENTRY_SIZE
    struct.pack_into("<b3xI", rewritten, position, EFFECT_TERMINATOR, 0)

    mapping = {int(source): int(target) for source, target in (bone_map or {}).items()}
    for source, target in mapping.items():
        if not (0 <= source < BONE_SLOT_SHARED and 0 <= target < BONE_SLOT_SHARED):
            raise PhysicsError(
                "bone map %d -> %d is outside the bone matrix slots" % (source, target)
            )
    if mapping:
        seen = set()
        for entry in kept:
            if entry.kind != 1 or entry.offset == 0xFFFFFFFF or entry.offset in seen:
                continue
            seen.add(entry.offset)
            position = entry.offset + BONE_SLOT_OFFSET
            slot = rewritten[position]
            if slot in mapping:
                rewritten[position] = mapping[slot]

    return ConvertedPhysics(
        section=bytes(rewritten),
        kept=tuple(kept),
        dropped=tuple(dropped),
        bone_map=mapping,
    )
