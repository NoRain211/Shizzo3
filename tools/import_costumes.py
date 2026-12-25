#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert costumes from a player-owned DOA2U disc and install them into DOA3.

Reads encrypted DOA2U costume pairs from DOA2/datahdd2.afs (ISO or extracted
disc folder), converts each portable costume into a DOA3 save-folder pair using
``doa2u_costume.convert_costume``, and installs them into the target DOA3
version's title save folder (``.recomp-storage/partition1/TDATA/<title>``).

    python tools/import_costumes.py --doa2u <ISO or disc folder>
    python tools/import_costumes.py --doa2u <ISO or disc folder> --only kas00 aya03
    python tools/import_costumes.py --doa2u <ISO or disc folder> --version "Japan 3.1" --dry-run
    python tools/import_costumes.py --doa4 <ISO or disc folder> --doa2u <ISO or disc folder>
    python tools/import_costumes.py --remove --version "USA 3.0"

DOA4 costumes are fitted to DOA2U's rigs first, so --doa4 needs both discs and numpy.
"""
from __future__ import annotations

import argparse
from collections import Counter
from collections.abc import Callable, Iterable, Iterator
from concurrent.futures import ProcessPoolExecutor, as_completed
from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import pickle
import re
import shutil
import struct
import sys

import build_game
from disc_source import open_source
import doa2u_costume
from import_soundtrack import worker_count
import xbe_info

ROOT = Path(__file__).resolve().parents[1]
RECORD_FILENAME = "imported-costumes.json"
RECORD_VERSION = 1

# DOA2U fighter prefix -> DOA3 save-folder prefix (None = not portable).
# Confirmed from DOA3's prefix and select-index tables (USA 0x309a98/0x309cb8,
# Japan 0x302c58/0x2ff868) and docs/doa3-select.md:
#   hel (slot 7, Helena)  -> hik (slot 7, Helena)
#   bay (slot 24, Bayman) -> sam (slot 24, Bayman)
#   leo (slot 8, Leon)    -> bay (slot 8, Leon)
#   ein (slot 3, Ein)     -> kte (slot 3, Ein; Hayate is nin at slot 11)
#   tng (slot 17, Tengu)  -> None (DOA3 slot 17 is unused/skipped)
DOA2U_TO_DOA3: dict[str, str | None] = {
    "aya": "aya",
    "bas": "bas",
    "bay": "sam",
    "ein": "kte",
    "gen": "gen",
    "hel": "hik",
    "jan": "jan",
    "kas": "kas",
    "kor": "kor",
    "lei": "lei",
    "leo": "bay",
    "ryu": "ryu",
    "tin": "tin",
    "tng": None,
    "zac": "zac",
}

# DOA4 fighter prefix -> DOA3 save-folder prefix. gok is Christie and sui Brad Wong
# (DOA3_CODES in import_soundtrack.py). The rest are not in DOA3.
DOA4_TO_DOA3 = {
    **{prefix: host for prefix, host in DOA2U_TO_DOA3.items() if host},
    "hyt": "nin",
    "cri": "gok",
    "bra": "sui",
}
DOA4_ONLY = {
    "alp": "Alpha-152",
    "boy": "Eliot",
    "hak": "Kokoro",
    "lis": "La Mariposa",
    "rtm": "a cutscene extra",
    "spa": "the Spartan",
    "tng": "Tengu",
}

# Target DOA3 versions that read save-folder costumes (Europe 3.2 has none).
TARGET_VERSIONS: dict[str, dict[str, object]] = {
    "USA 3.0": {"name": "USA 3.0", "play_disc": "play-disc", "title": "54430001", "jp": False},
    "Japan 3.1": {"name": "Japan 3.1", "play_disc": "play-disc-jp", "title": "54430001", "jp": True},
    "DOA3++": {"name": "DOA3++", "play_disc": "play-disc-pp", "title": "54430000", "jp": True},
}
VERSION_ALIASES: dict[str, str] = {
    "usa 3.0": "USA 3.0",
    "japan 3.1": "Japan 3.1",
    "doa3++": "DOA3++",
    "doa3++ 1.49": "DOA3++",
}

# XBE addresses for reading DOA3's disc costumes from loadfile.afs (docs/doa3-costumes.md).
_XBE_TABLES = {
    False: {"prefixes": 0x00309A98, "select_to_prefix": 0x00309CB8, "disc_costumes": 0x00308770},
    True: {"prefixes": 0x00302C58, "select_to_prefix": 0x002FF868, "disc_costumes": 0x00301640},
}

# The disc costume each conversion is fitted to, 0 unless listed: kor00 has no face data.
BASE_COSTUME = {"kor": 1}

_SOURCE_STEM = re.compile(r"^[a-z]{3}[0-9a-f]{2}$")
_HEX_COSTUME = re.compile(r"^[a-z]{3}[0-9a-f]{2}$")
_TEMP_FILE = re.compile(r"^[a-z]{3}[0-9a-fA-F]{2}\.(?:xpr|cat|xpr\.bak)\.tmp$")
_AFS_ARCHIVE_CANDIDATES = ("DOA2/datahdd2.afs", "datahdd2.afs")


@dataclass(frozen=True)
class SourceCostume:
    """One costume yielded by a game-specific source iterator (DOA2U now, DOA4 later)."""

    name: str
    fighter: str
    host: str | None
    xpr: bytes = b""
    cat: bytes = b""
    notes: str = ""


@dataclass
class InstallSummary:
    """Outcome of an import or dry-run pass."""

    installed: list[tuple[str, str]] = field(default_factory=list)
    updated: list[tuple[str, str]] = field(default_factory=list)
    skipped_edited: list[tuple[str, str]] = field(default_factory=list)
    skipped_deleted: list[tuple[str, str]] = field(default_factory=list)
    left_out: list[tuple[str, str, str]] = field(default_factory=list)
    not_portable: list[tuple[str, str]] = field(default_factory=list)
    failed: list[tuple[str, str]] = field(default_factory=list)
    room_before: dict[str, int] = field(default_factory=dict)
    room_after: dict[str, int] = field(default_factory=dict)


@dataclass
class RemoveSummary:
    """Outcome of a --remove pass."""

    removed: list[tuple[str, str]] = field(default_factory=list)
    left_edited: list[tuple[str, str]] = field(default_factory=list)
    already_absent: list[tuple[str, str]] = field(default_factory=list)
    failed: list[tuple[str, str]] = field(default_factory=list)


# ---- Fighter mapping and DOA2U source -----------------------------------------

def map_doa2u_fighter(fighter: str) -> tuple[str | None, str]:
    """Map a DOA2U 3-letter fighter code to a DOA3 save prefix, or (None, reason)."""
    code = fighter.lower()
    if code == "tng":
        return None, "Tengu has no DOA3 fighter"
    if code in DOA2U_TO_DOA3:
        return DOA2U_TO_DOA3[code], ""
    return None, f"unknown DOA2U fighter {fighter!r}"


def _read_afs_index(source, afs_path: str) -> tuple[list[str], list[tuple[int, int]]]:
    """Read an AFS archive's entry table and name table without loading entry payloads."""
    head = source.read_at(afs_path, 0, 8)
    if not head or len(head) < 8 or head[:3] != b"AFS":
        raise ValueError(f"{afs_path} is not an AFS archive")
    count = struct.unpack_from("<I", head, 4)[0]
    table_bytes = source.read_at(afs_path, 8, 8 * (count + 1))
    if not table_bytes or len(table_bytes) < 8 * (count + 1):
        raise ValueError(f"{afs_path} has a truncated entry table")
    entries = [struct.unpack_from("<II", table_bytes, 8 * i) for i in range(count)]
    name_offset, name_size = struct.unpack_from("<II", table_bytes, 8 * count)
    if name_size < 48 * count:
        raise ValueError(f"{afs_path} has no name table")
    name_bytes = source.read_at(afs_path, name_offset, 48 * count)
    if not name_bytes or len(name_bytes) < 48 * count:
        raise ValueError(f"{afs_path} has a truncated name table")
    names = [
        name_bytes[48 * i:48 * i + 32].split(b"\0", 1)[0].decode("latin-1")
        for i in range(count)
    ]
    return names, entries


def _find_doa2u_afs(source) -> str:
    for candidate in _AFS_ARCHIVE_CANDIDATES:
        if source.find(candidate) is not None:
            return candidate
    raise ValueError("DOA2/datahdd2.afs was not found on the DOA2U disc")


def iter_doa2u_costumes(
    source,
    *,
    only: Iterable[str] | None = None,
    load_bytes: bool = True,
) -> Iterator[SourceCostume]:
    """Yield every costume pair in DOA2U's DOA2/datahdd2.afs as a SourceCostume.

    ``source`` is a ``disc_source`` reader (ISO or extracted disc folder). When
    ``load_bytes`` is False (for ``--dry-run``), only the AFS directory is read.
    """
    afs_path = _find_doa2u_afs(source)
    names, entries = _read_afs_index(source, afs_path)
    xpr_entries: dict[str, tuple[int, int]] = {}
    cat_entries: dict[str, tuple[int, int]] = {}
    for name, span in zip(names, entries):
        lower = name.lower()
        if lower.endswith(".xpr"):
            stem = lower[:-4]
            if _SOURCE_STEM.fullmatch(stem):
                xpr_entries[stem] = span
        elif lower.endswith(".cat"):
            stem = lower[:-4]
            if _SOURCE_STEM.fullmatch(stem):
                cat_entries[stem] = span

    wanted = {item.lower() for item in only} if only is not None else None
    pairs = sorted(set(xpr_entries) & set(cat_entries))
    for stem in pairs:
        if wanted is not None and stem not in wanted:
            continue
        fighter = stem[:3]
        host, notes = map_doa2u_fighter(fighter)
        xpr = b""
        cat = b""
        if load_bytes and host is not None:
            xpr_off, xpr_len = xpr_entries[stem]
            cat_off, cat_len = cat_entries[stem]
            xpr = source.read_at(afs_path, xpr_off, xpr_len) or b""
            cat = source.read_at(afs_path, cat_off, cat_len) or b""
        yield SourceCostume(
            name=stem,
            fighter=fighter,
            host=host,
            xpr=xpr,
            cat=cat,
            notes=notes,
        )


def iter_doa4_source(
    disc: Path, stock: Path, *, only: Iterable[str] | None = None, load_bytes: bool = True
) -> Iterator[SourceCostume]:
    """Yield every DOA4 costume as a SourceCostume; those DOA3 has no fighter for carry the reason."""
    import doa4_costume  # needs numpy, which a DOA2U-only import does not

    wanted = {item.lower() for item in only} if only is not None else None
    portable = set()
    for name in doa4_costume.list_doa4_costumes(disc):
        if wanted is not None and name not in wanted:
            continue
        host = DOA4_TO_DOA3.get(name[:3])
        if host is None:
            fighter = DOA4_ONLY.get(name[:3], name[:3])
            yield SourceCostume(name, name[:3], None, notes=f"{fighter} has no DOA3 fighter")
        elif load_bytes:
            portable.add(name)
        else:
            yield SourceCostume(name, name[:3], host)
    if portable:
        for costume in doa4_costume.iter_doa4_costumes(disc, stock, only=portable):
            yield SourceCostume(costume.name, costume.fighter, DOA4_TO_DOA3[costume.fighter],
                                costume.xpr, costume.cat, "; ".join(costume.notes))


# ---- DOA3 target resolution and base costumes ---------------------------------

def canonical_version(name: str) -> dict[str, object]:
    """Resolve a --version flag to its target descriptor."""
    key = VERSION_ALIASES.get(name.strip().lower())
    if key is None:
        supported = ", ".join(TARGET_VERSIONS)
        raise ValueError(f"unsupported version {name!r}; expected one of: {supported}")
    return TARGET_VERSIONS[key]


def resolve_target(
    version: str | None = None,
    *,
    root: Path = ROOT,
    play_dir: Path | None = None,
    saves_dir: Path | None = None,
) -> tuple[dict[str, object], Path, Path]:
    """Return (target_info, play_dir, saves_dir) for the chosen or installed DOA3 version."""
    info: dict[str, object] | None = None
    if version is not None:
        info = dict(canonical_version(version))
    elif play_dir is not None:
        detected = _detect_play_dir_version(play_dir)
        info = detected if detected is not None else dict(TARGET_VERSIONS["Japan 3.1"])
    else:
        info = _default_installed_version(root)

    resolved_play = play_dir if play_dir is not None else root / "private" / str(info["play_disc"])
    if play_dir is not None and version is None:
        detected = _detect_play_dir_version(resolved_play)
        if detected is not None:
            info = detected

    title = str(info["title"])
    resolved_saves = (
        saves_dir
        if saves_dir is not None
        else resolved_play / ".recomp-storage" / "partition1" / "TDATA" / title
    )
    return info, resolved_play, resolved_saves


def _detect_play_dir_version(play_dir: Path) -> dict[str, object] | None:
    if not play_dir.is_dir():
        return None
    try:
        _xbe, version = build_game.disc_version(play_dir)
    except (OSError, ValueError):
        return None
    if version.get("eur"):
        raise ValueError("Europe 3.2 does not support save-folder costumes")
    if version.get("pp"):
        return dict(TARGET_VERSIONS["DOA3++"])
    if version.get("jp"):
        return dict(TARGET_VERSIONS["Japan 3.1"])
    return dict(TARGET_VERSIONS["USA 3.0"])


def _default_installed_version(root: Path) -> dict[str, object]:
    # Prefer the launcher's remembered version, then build.json's latest, then any play-disc.
    launcher_path = root / "private" / "launcher.json"
    try:
        launcher = json.loads(launcher_path.read_text(encoding="utf-8"))
        remembered = launcher.get("version") if isinstance(launcher, dict) else None
        if isinstance(remembered, str):
            mapped = VERSION_ALIASES.get(remembered.strip().lower())
            if mapped and (root / "private" / str(TARGET_VERSIONS[mapped]["play_disc"])).is_dir():
                return dict(TARGET_VERSIONS[mapped])
    except (OSError, ValueError):
        pass

    build_path = root / "private" / "build.json"
    try:
        record = json.loads(build_path.read_text(encoding="utf-8"))
        if isinstance(record, dict) and (record.get("version") or record.get("installed")):
            for entry in reversed(build_game.installed_versions(record)):
                mapped = VERSION_ALIASES.get(str(entry.get("version", "")).strip().lower())
                if mapped and (root / "private" / str(TARGET_VERSIONS[mapped]["play_disc"])).is_dir():
                    return dict(TARGET_VERSIONS[mapped])
    except (OSError, ValueError):
        pass

    for key in ("Japan 3.1", "USA 3.0", "DOA3++"):
        if (root / "private" / str(TARGET_VERSIONS[key]["play_disc"])).is_dir():
            return dict(TARGET_VERSIONS[key])

    raise ValueError(
        "No built DOA3 play folder found under private/; build the game first or pass --version/--play-dir"
    )


def plain_doa3_cat(cat: bytes) -> bytes:
    """Return a DOA3 .cat with a plain version-1 header, unscrambling loadfile.afs XOR headers."""
    if len(cat) < 0x20:
        raise doa2u_costume.CostumeError("DOA3 base .cat is too short")
    if struct.unpack_from("<I", cat, 0)[0] == 1:
        return bytes(cat)
    seed, *raw_offsets = struct.unpack_from("<5I", cat, 0)
    key = seed >> 5
    decoded = []
    for word in raw_offsets:
        decoded.append(word ^ key)
        key = key * 5 // 7
    if (
        decoded[0] == 0x14
        and 0x14 < decoded[1] < decoded[2] < decoded[3] < len(cat)
        and cat[decoded[2]:decoded[2] + 3] == b"LNK"
    ):
        return struct.pack("<5I", 1, *decoded) + bytes(cat[0x14:])
    raise doa2u_costume.CostumeError(f"unrecognized DOA3 base .cat header ({seed:#x})")


def _find_case_insensitive(folder: Path, filename: str) -> Path | None:
    target = filename.lower()
    try:
        for entry in folder.iterdir():
            if entry.is_file() and entry.name.lower() == target:
                return entry
    except OSError:
        return None
    return None


def load_doa3_bases(
    play_dir: Path,
    hosts: Iterable[str],
    *,
    jp: bool | None = None,
) -> dict[str, tuple[bytes, bytes]]:
    """Load each needed DOA3 host fighter's base (xpr, plain_cat) from play_dir/loadfile.afs."""
    needed = sorted({host.lower() for host in hosts if host})
    if not needed:
        return {}
    xbe_path = _find_case_insensitive(play_dir, "default.xbe")
    afs_path = _find_case_insensitive(play_dir, "loadfile.afs")
    if xbe_path is None:
        raise ValueError(f"default.xbe was not found in {play_dir}")
    if afs_path is None:
        raise ValueError(f"loadfile.afs was not found in {play_dir}")

    xbe_bytes = xbe_path.read_bytes()
    if jp is None:
        detected = _detect_play_dir_version(play_dir)
        jp = bool(detected["jp"]) if detected is not None else False
    addrs = _XBE_TABLES[bool(jp)]

    _base, sections = xbe_info.load(xbe_bytes)
    prefixes = []
    for index in range(19):
        ptr, = struct.unpack("<I", xbe_info.read(xbe_bytes, sections, addrs["prefixes"] + 4 * index, 4))
        prefixes.append(xbe_info.text(xbe_bytes, sections, ptr) if ptr else "")
    select_to_prefix = list(xbe_info.read(xbe_bytes, sections, addrs["select_to_prefix"], 25))
    prefix_to_select: dict[str, int] = {}
    for select_index, prefix_index in enumerate(select_to_prefix):
        if prefix_index in (12, 16) or prefix_index >= len(prefixes):
            continue
        code = prefixes[prefix_index].strip().lower()
        if code and code not in prefix_to_select:
            prefix_to_select[code] = select_index

    bases: dict[str, tuple[bytes, bytes]] = {}
    with afs_path.open("rb") as afs_file:
        head = afs_file.read(8)
        if len(head) < 8 or head[:3] != b"AFS":
            raise ValueError(f"{afs_path} is not an AFS archive")
        count, = struct.unpack_from("<I", head, 4)
        table_raw = afs_file.read(8 * count)
        if len(table_raw) < 8 * count:
            raise ValueError(f"{afs_path} has a truncated entry table")
        table = [struct.unpack_from("<II", table_raw, 8 * i) for i in range(count)]

        for host in needed:
            select_index = prefix_to_select.get(host)
            if select_index is None:
                raise ValueError(f"DOA3 fighter {host!r} was not found in {xbe_path.name}")
            entry = BASE_COSTUME.get(host, 0) * 25 + select_index
            cat_id, xpr_id = struct.unpack(
                "<HH",
                xbe_info.read(xbe_bytes, sections, addrs["disc_costumes"] + entry * 10, 4),
            )
            if cat_id >= len(table) or xpr_id >= len(table):
                raise ValueError(f"DOA3 base costume index out of range for {host!r}")
            cat_off, cat_len = table[cat_id]
            xpr_off, xpr_len = table[xpr_id]
            afs_file.seek(xpr_off)
            base_xpr = afs_file.read(xpr_len)
            afs_file.seek(cat_off)
            base_cat = plain_doa3_cat(afs_file.read(cat_len))
            bases[host] = (base_xpr, base_cat)
    return bases


# ---- Record file, slot accounting and atomic pair writes ----------------------

def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_record(path: Path) -> dict[str, dict[str, str]]:
    """Read the importer's record file, returning {key: entry_dict}."""
    if not path.is_file():
        return {}
    # An unreadable record must stop the run: read as empty, every costume would install twice.
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except ValueError as error:
        raise ValueError(f"{path} is damaged ({error}); fix or delete it") from error
    entries = data.get("entries") if isinstance(data, dict) else None
    if not isinstance(entries, dict):
        raise ValueError(f"{path} is damaged (no entries); fix or delete it")
    return {
        str(key): dict(value)
        for key, value in entries.items()
        if isinstance(value, dict) and isinstance(value.get("target"), str)
    }


def save_record(path: Path, entries: dict[str, dict[str, str]]) -> None:
    """Atomically write the importer's record file, or delete it when empty."""
    if not entries:
        path.unlink(missing_ok=True)
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps({"version": RECORD_VERSION, "entries": dict(sorted(entries.items()))}, indent=2) + "\n"
    temp = path.with_name(path.name + ".tmp")
    try:
        with temp.open("w", encoding="utf-8", newline="\n") as handle:
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def _write_temp(path: Path, data: bytes) -> None:
    with path.open("wb") as handle:
        handle.write(data)
        handle.flush()
        os.fsync(handle.fileno())


def write_costume_pair(saves: Path, target: str, xpr: bytes, cat: bytes) -> None:
    """Write <target>.xpr and <target>.cat via temp files and rename.

    Any error or interruption cleans up temporary files and rolls back the
    first rename if the second fails, so half a costume is never left behind.
    """
    saves.mkdir(parents=True, exist_ok=True)
    xpr_dst = saves / f"{target}.xpr"
    cat_dst = saves / f"{target}.cat"
    xpr_tmp = saves / f"{target}.xpr.tmp"
    cat_tmp = saves / f"{target}.cat.tmp"
    xpr_bak = saves / f"{target}.xpr.bak.tmp"

    had_existing_xpr = xpr_dst.is_file()
    replaced_xpr = False
    try:
        _write_temp(xpr_tmp, xpr)
        _write_temp(cat_tmp, cat)
        if had_existing_xpr:
            shutil.copyfile(xpr_dst, xpr_bak)
        os.replace(xpr_tmp, xpr_dst)
        replaced_xpr = True
        os.replace(cat_tmp, cat_dst)
    except BaseException:
        if replaced_xpr:
            if had_existing_xpr and xpr_bak.is_file():
                try:
                    os.replace(xpr_bak, xpr_dst)
                except OSError:
                    pass
            elif not had_existing_xpr:
                xpr_dst.unlink(missing_ok=True)
        raise
    finally:
        for temp in (xpr_tmp, cat_tmp, xpr_bak):
            temp.unlink(missing_ok=True)


def _cleanup_stale_temps(saves: Path) -> None:
    if not saves.is_dir():
        return
    for entry in saves.iterdir():
        if entry.is_file() and _TEMP_FILE.fullmatch(entry.name):
            entry.unlink(missing_ok=True)


def _scan_present_stems(saves: Path) -> tuple[set[str], set[str], Counter[str]]:
    """Return (present_for_pick_costumes, all_occupied_lower, extra_hex_counts).

    ``present_for_pick_costumes`` canonicalizes Booster-style lowercase ``a``
    (e.g. ``kasa0`` -> ``kasA0``) so ``build_game.pick_costumes`` counts it.
    ``extra_hex_counts`` counts any other hex-keyed costumes (e.g. ``kasB0``)
    that DOA3's scan counts against the 64-slot limit outside ``COSTUME_NAME``.
    """
    present: set[str] = set()
    occupied_lower: set[str] = set()
    extra_hex: dict[str, set[str]] = {}
    if not saves.is_dir():
        return present, occupied_lower, Counter()
    for entry in saves.iterdir():
        if not entry.is_file() or entry.suffix.lower() not in (".xpr", ".cat"):
            continue
        stem = entry.stem
        lower = stem.lower()
        occupied_lower.add(lower)
        # Canonicalize <pfx>a<0-9> to <pfx>A<0-9> so build_game.COSTUME_NAME matches it.
        canonical = lower[:3] + lower[3:].upper() if len(lower) == 5 and lower[3] == "a" and lower[4].isdigit() else stem
        if build_game.COSTUME_NAME.fullmatch(canonical):
            present.add(canonical)
        elif _HEX_COSTUME.fullmatch(lower) and lower[:3] in build_game.COSTUME_SLOTS:
            extra_hex.setdefault(lower[:3], set()).add(lower)
        else:
            present.add(stem)
    return present, occupied_lower, Counter({pfx: len(stems) for pfx, stems in extra_hex.items()})


def _room_by_fighter(present: set[str], extra_hex_counts: Counter[str]) -> dict[str, int]:
    room: dict[str, int] = {}
    for prefix, slots in build_game.COSTUME_SLOTS.items():
        counted = len({name for name in present if name[:3] == prefix and build_game.COSTUME_NAME.fullmatch(name)})
        room[prefix] = max(0, slots - counted - extra_hex_counts.get(prefix, 0))
    return room


def _preferred_slot_number(source_tag: str, source_name: str) -> int | None:
    suffix = source_name[3:]
    if not suffix.isdigit():
        return None
    number = int(suffix)
    if source_tag == "doa2u" and 0 <= number <= 49:
        return 50 + number
    if source_tag == "doa4" and 0 <= number <= 29:
        return 70 + number
    return None


def _allocate_target(
    host: str,
    source_tag: str,
    source_name: str,
    occupied_lower: set[str],
) -> str | None:
    """Pick an unused <host><00..99> slot matching build_game.COSTUME_NAME."""
    candidates: list[int] = []
    preferred = _preferred_slot_number(source_tag, source_name)
    if preferred is not None:
        candidates.append(preferred)
    candidates.extend(range(50, 100))
    candidates.extend(range(0, 50))
    seen: set[int] = set()
    for number in candidates:
        if number in seen:
            continue
        seen.add(number)
        stem = f"{host}{number:02d}"
        if stem not in occupied_lower and build_game.COSTUME_NAME.fullmatch(stem):
            occupied_lower.add(stem)
            return stem
    return None


def _entry_state(saves: Path, entry: dict[str, str]) -> str:
    """Classify a recorded costume on disk: 'owned', 'edited', or 'deleted'."""
    if entry.get("status") == "deleted":
        return "deleted"
    target = entry["target"]
    xpr_path = saves / f"{target}.xpr"
    cat_path = saves / f"{target}.cat"
    xpr_exists = xpr_path.is_file()
    cat_exists = cat_path.is_file()
    if not xpr_exists or not cat_exists:
        return "deleted"
    if (
        _sha256_file(xpr_path) != entry.get("xpr_sha256")
        or _sha256_file(cat_path) != entry.get("cat_sha256")
    ):
        return "edited"
    return "owned"


# ---- Parallel conversion worker -----------------------------------------------

_WORKER_BASES: dict[str, tuple[bytes, bytes]] = {}
_WORKER_CONVERTER: Callable[[bytes, bytes, bytes, bytes], tuple[bytes, bytes]] | None = None


def convert_doa2u_pair(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    """Decrypt a DOA2U pair (idempotently) and convert it via doa2u_costume.convert_costume."""
    convert_fn = getattr(doa2u_costume, "convert_costume", None)
    if convert_fn is None:
        raise doa2u_costume.CostumeError("doa2u_costume.convert_costume is not available")
    plain_xpr = doa2u_costume.decrypt_xpr(xpr)
    plain_cat = doa2u_costume.decrypt_cat(cat)
    return convert_fn(plain_xpr, plain_cat, base_xpr, base_cat)


def _init_worker(
    bases: dict[str, tuple[bytes, bytes]],
    converter: Callable[[bytes, bytes, bytes, bytes], tuple[bytes, bytes]] | None,
) -> None:
    global _WORKER_BASES, _WORKER_CONVERTER
    _WORKER_BASES = bases
    _WORKER_CONVERTER = converter


def _convert_worker(
    job: tuple[str, str, str, bytes, bytes],
) -> tuple[str, str, bytes | None, bytes | None, str | None]:
    source_name, target_name, host, xpr, cat = job
    fn = _WORKER_CONVERTER if _WORKER_CONVERTER is not None else convert_doa2u_pair
    try:
        base_xpr, base_cat = _WORKER_BASES[host]
        out_xpr, out_cat = fn(xpr, cat, base_xpr, base_cat)
        return source_name, target_name, out_xpr, out_cat, None
    except Exception as error:
        return source_name, target_name, None, None, str(error) or type(error).__name__


def _can_pickle(obj: object) -> bool:
    if obj is None:
        return True
    try:
        pickle.dumps(obj)
        return True
    except Exception:
        return False


def _run_conversions(
    jobs: list[tuple[str, str, str, bytes, bytes]],
    bases: dict[str, tuple[bytes, bytes]],
    *,
    converter: Callable[[bytes, bytes, bytes, bytes], tuple[bytes, bytes]] | None = None,
    jobs_count: int | None = None,
) -> Iterator[tuple[str, str, bytes | None, bytes | None, str | None]]:
    """Run costume conversions across worker processes, yielding each result as it finishes."""
    if not jobs:
        return
    workers = worker_count() if jobs_count is None else max(1, jobs_count)
    if workers <= 1 or len(jobs) <= 1 or not _can_pickle(converter):
        fn = converter if converter is not None else convert_doa2u_pair
        for source_name, target_name, host, xpr, cat in jobs:
            try:
                base_xpr, base_cat = bases[host]
                out_xpr, out_cat = fn(xpr, cat, base_xpr, base_cat)
                yield source_name, target_name, out_xpr, out_cat, None
            except Exception as error:
                yield source_name, target_name, None, None, str(error) or type(error).__name__
        return

    with ProcessPoolExecutor(
        max_workers=min(workers, len(jobs)),
        initializer=_init_worker,
        initargs=(bases, converter),
    ) as pool:
        futures = {pool.submit(_convert_worker, job): (job[0], job[1]) for job in jobs}
        for future in as_completed(futures):
            source_name, target_name = futures[future]
            try:
                yield future.result()
            except Exception as error:
                yield source_name, target_name, None, None, str(error) or type(error).__name__


# ---- Installer and remover ----------------------------------------------------

def install_costume_source(
    costumes: Iterable[SourceCostume],
    saves: Path,
    *,
    source_tag: str = "doa2u",
    base_loader: Callable[[Iterable[str]], dict[str, tuple[bytes, bytes]]] | None = None,
    converter: Callable[[bytes, bytes, bytes, bytes], tuple[bytes, bytes]] | None = None,
    record_path: Path | None = None,
    dry_run: bool = False,
    jobs: int | None = None,
    only: Iterable[str] | None = None,
    emit: Callable[[str], None] = print,
) -> InstallSummary:
    """Plan, convert and install costumes from a source iterator into ``saves``.

    Reuses ``build_game.COSTUME_SLOTS``, ``build_game.COSTUME_NAME`` and
    ``build_game.pick_costumes`` for slot limits and existing-file protection.
    """
    summary = InstallSummary()
    rec_path = record_path if record_path is not None else saves / RECORD_FILENAME
    if not dry_run:
        _cleanup_stale_temps(saves)

    records = load_record(rec_path)
    present, occupied_lower, extra_hex = _scan_present_stems(saves)
    # Keep previously recorded targets reserved (including deleted tombstones).
    for entry in records.values():
        occupied_lower.add(entry["target"].lower())

    summary.room_before = _room_by_fighter(present, extra_hex)
    summary.room_after = dict(summary.room_before)

    materialized = list(costumes)
    if only is not None:
        wanted = {name.lower() for name in only}
        found = {item.name.lower() for item in materialized}
        for missing in sorted(wanted - found):
            reason = "not found on source disc"
            summary.failed.append((missing, reason))
            emit(f"  {missing} -> failed ({reason})")

    updates: list[tuple[SourceCostume, str, str]] = []
    offered: list[tuple[str, SourceCostume]] = []
    unallocatable: list[tuple[SourceCostume, str]] = []
    records_dirty = False

    for costume in materialized:
        if costume.host is None or costume.host not in build_game.COSTUME_SLOTS:
            reason = costume.notes or f"no DOA3 fighter for {costume.fighter}"
            summary.not_portable.append((costume.name, reason))
            emit(f"  {costume.name} -> not portable ({reason})")
            continue

        key = f"{source_tag}:{costume.name.lower()}"
        existing = records.get(key)
        if existing is not None:
            target = existing["target"]
            state = _entry_state(saves, existing)
            if state == "deleted":
                if existing.get("status") != "deleted":
                    existing["status"] = "deleted"
                    records_dirty = True
                summary.skipped_deleted.append((costume.name, target))
                emit(f"  {costume.name} -> {target} (skipped: deleted by player)")
                continue
            if state == "edited":
                summary.skipped_edited.append((costume.name, target))
                emit(f"  {costume.name} -> {target} (skipped: edited by player)")
                continue
            updates.append((costume, target, key))
            continue

        target = _allocate_target(costume.host, source_tag, costume.name, occupied_lower)
        if target is None:
            unallocatable.append((costume, f"no free slot name for {costume.host}"))
        else:
            offered.append((target, costume))

    # Reuse build_game.pick_costumes to enforce COSTUME_SLOTS (64) without replacing present files.
    picked_raw = build_game.pick_costumes(offered, present)
    # Also respect any extra hex-keyed costumes outside build_game.COSTUME_NAME.
    remaining_room = dict(summary.room_before)
    picked: list[tuple[str, SourceCostume]] = []
    picked_names: set[str] = set()
    for target, costume in picked_raw:
        host = costume.host
        assert host is not None
        if remaining_room.get(host, 0) > 0:
            remaining_room[host] -= 1
            picked.append((target, costume))
            picked_names.add(target)

    for target, costume in offered:
        if target not in picked_names:
            host = costume.host or costume.fighter
            reason = f"no room in {host}'s {build_game.COSTUME_SLOTS[host]}-costume limit"
            summary.left_out.append((costume.name, host, reason))
            emit(f"  {costume.name} -> {host} (left out: {reason})")
    for costume, reason in unallocatable:
        host = costume.host or costume.fighter
        summary.left_out.append((costume.name, host, reason))
        emit(f"  {costume.name} -> {host} (left out: {reason})")

    if dry_run:
        for costume, target, _key in updates:
            summary.updated.append((costume.name, target))
            emit(f"  {costume.name} -> {target} (update)")
        for target, costume in picked:
            summary.installed.append((costume.name, target))
            assert costume.host is not None
            summary.room_after[costume.host] = max(0, summary.room_after[costume.host] - 1)
            emit(f"  {costume.name} -> {target} (install)")
        return summary

    # Prepare conversion jobs (updates + newly picked installs).
    planned: dict[tuple[str, str], tuple[SourceCostume, str, bool]] = {}
    work_jobs: list[tuple[str, str, str, bytes, bytes]] = []
    needed_hosts: set[str] = set()
    for costume, target, key in updates:
        assert costume.host is not None
        planned[(costume.name, target)] = (costume, key, True)
        work_jobs.append((costume.name, target, costume.host, costume.xpr, costume.cat))
        needed_hosts.add(costume.host)
    for target, costume in picked:
        assert costume.host is not None
        key = f"{source_tag}:{costume.name.lower()}"
        planned[(costume.name, target)] = (costume, key, False)
        work_jobs.append((costume.name, target, costume.host, costume.xpr, costume.cat))
        needed_hosts.add(costume.host)

    bases: dict[str, tuple[bytes, bytes]] = {}
    if work_jobs:
        if base_loader is None:
            raise ValueError("base_loader is required when converting costumes")
        bases = base_loader(needed_hosts)

    try:
        for source_name, target, out_xpr, out_cat, error in _run_conversions(
            work_jobs, bases, converter=converter, jobs_count=jobs
        ):
            costume, key, is_update = planned[(source_name, target)]
            if error is not None or out_xpr is None or out_cat is None:
                reason = error or "converter returned empty output"
                summary.failed.append((source_name, reason))
                emit(f"  {source_name} -> {target} (failed: {reason})")
                continue
            try:
                write_costume_pair(saves, target, out_xpr, out_cat)
            except OSError as write_error:
                reason = str(write_error)
                summary.failed.append((source_name, reason))
                emit(f"  {source_name} -> {target} (failed: {reason})")
                continue

            records[key] = {
                "source": source_tag,
                "name": costume.name,
                "fighter": costume.fighter,
                "host": costume.host or "",
                "target": target,
                "xpr_sha256": _sha256_bytes(out_xpr),
                "cat_sha256": _sha256_bytes(out_cat),
                "status": "installed",
            }
            records_dirty = True
            if is_update:
                summary.updated.append((source_name, target))
                emit(f"  {source_name} -> {target} (updated)")
            else:
                summary.installed.append((source_name, target))
                assert costume.host is not None
                summary.room_after[costume.host] = max(0, summary.room_after[costume.host] - 1)
                emit(f"  {source_name} -> {target} (installed)")
    finally:
        if records_dirty:
            save_record(rec_path, records)

    return summary


def remove_installed_costumes(
    saves: Path,
    *,
    record_path: Path | None = None,
    only: Iterable[str] | None = None,
    dry_run: bool = False,
    emit: Callable[[str], None] = print,
) -> RemoveSummary:
    """Remove costumes recorded by this importer, leaving player-edited files untouched."""
    summary = RemoveSummary()
    rec_path = record_path if record_path is not None else saves / RECORD_FILENAME
    records = load_record(rec_path)
    wanted = {name.lower() for name in only} if only is not None else None
    remaining = dict(records)

    for key, entry in sorted(records.items()):
        source_name = entry.get("name", key)
        if wanted is not None and source_name.lower() not in wanted:
            continue
        target = entry["target"]
        xpr_path = saves / f"{target}.xpr"
        cat_path = saves / f"{target}.cat"
        xpr_exists = xpr_path.is_file()
        cat_exists = cat_path.is_file()

        if not xpr_exists and not cat_exists:
            summary.already_absent.append((source_name, target))
            emit(f"  {source_name} -> {target} (already absent)")
            remaining.pop(key, None)
            continue

        xpr_edited = xpr_exists and _sha256_file(xpr_path) != entry.get("xpr_sha256")
        cat_edited = cat_exists and _sha256_file(cat_path) != entry.get("cat_sha256")
        if xpr_edited or cat_edited:
            summary.left_edited.append((source_name, target))
            emit(f"  {source_name} -> {target} (left alone: edited by player)")
            remaining.pop(key, None)
            continue

        if dry_run:
            summary.removed.append((source_name, target))
            emit(f"  {source_name} -> {target} (would remove)")
            continue

        try:
            xpr_path.unlink(missing_ok=True)
            cat_path.unlink(missing_ok=True)
        except OSError as error:
            summary.failed.append((source_name, str(error)))
            emit(f"  {source_name} -> {target} (failed: {error})")
            continue

        summary.removed.append((source_name, target))
        emit(f"  {source_name} -> {target} (removed)")
        remaining.pop(key, None)

    if not dry_run and remaining != records:
        save_record(rec_path, remaining)
    return summary


# ---- Summary formatting and CLI -----------------------------------------------

def format_install_summary(summary: InstallSummary, *, dry_run: bool = False) -> str:
    verb = "Would install" if dry_run else "Installed"
    lines = [
        f"Summary ({'dry-run' if dry_run else 'applied'}):",
        f"  {verb}: {len(summary.installed)}"
        + (f", updated: {len(summary.updated)}" if summary.updated else ""),
    ]
    if summary.skipped_edited or summary.skipped_deleted:
        lines.append(
            f"  Skipped: {len(summary.skipped_edited)} edited by player, "
            f"{len(summary.skipped_deleted)} deleted by player"
        )
    if summary.left_out:
        lines.append(f"  Left out (no room): {len(summary.left_out)}")
        for name, host, reason in summary.left_out:
            lines.append(f"    - {name} ({host}): {reason}")
    lines.append(f"  Failed: {len(summary.failed)}")
    for name, reason in summary.failed:
        lines.append(f"    - {name}: {reason}")
    lines.append(f"  Not portable: {len(summary.not_portable)}")
    for name, reason in summary.not_portable:
        lines.append(f"    - {name}: {reason}")
    per_host: Counter[str] = Counter()
    for _name, target in summary.installed:
        per_host[target[:3]] += 1
    for _name, target in summary.updated:
        per_host[target[:3]] += 1
    if per_host:
        lines.append("  Per fighter:")
        for host in sorted(per_host):
            left = summary.room_after.get(host, 0)
            limit = build_game.COSTUME_SLOTS.get(host, 64)
            lines.append(f"    {host}: {per_host[host]} costume(s), {left}/{limit} slots left")
    return "\n".join(lines)


def format_remove_summary(summary: RemoveSummary, *, dry_run: bool = False) -> str:
    verb = "Would remove" if dry_run else "Removed"
    lines = [
        f"Remove summary ({'dry-run' if dry_run else 'applied'}):",
        f"  {verb}: {len(summary.removed)}",
        f"  Left alone (edited by player): {len(summary.left_edited)}",
        f"  Already absent: {len(summary.already_absent)}",
        f"  Failed: {len(summary.failed)}",
    ]
    for name, reason in summary.failed:
        lines.append(f"    - {name}: {reason}")
    return "\n".join(lines)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Convert costumes from a player-owned DOA2U or DOA4 disc and install them into DOA3."
    )
    parser.add_argument("--doa2u", type=Path, help="DOA2U ISO image or extracted disc folder")
    parser.add_argument("--doa4", type=Path,
                        help="DOA4 ISO image or extracted disc folder: import its costumes instead, on --doa2u's rigs")
    parser.add_argument("--only", nargs="+", metavar="COSTUME", help="import or remove only these costume names")
    parser.add_argument(
        "--version",
        metavar='"USA 3.0"|"Japan 3.1"|"DOA3++"',
        help='target DOA3 version ("USA 3.0", "Japan 3.1", or "DOA3++")',
    )
    parser.add_argument("--dry-run", action="store_true", help="show what would change without writing files")
    parser.add_argument("--remove", action="store_true", help="delete only costumes installed by this tool")
    parser.add_argument("--play-dir", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--saves-dir", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--jobs", type=int, help=argparse.SUPPRESS)
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    try:
        target_info, play_dir, saves_dir = resolve_target(
            args.version, play_dir=args.play_dir, saves_dir=args.saves_dir
        )
    except ValueError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    print(f"Target: {target_info['name']} ({saves_dir})", flush=True)

    if args.remove:
        try:
            summary = remove_installed_costumes(
                saves_dir, only=args.only, dry_run=args.dry_run
            )
        except (OSError, ValueError) as error:
            print(f"error: {error}", file=sys.stderr)
            return 1
        print(format_remove_summary(summary, dry_run=args.dry_run))
        return 1 if summary.failed else 0

    if args.doa2u is None:
        parser.error("--doa2u is required unless --remove is given")

    try:
        if args.doa4 is not None:
            costumes = list(iter_doa4_source(args.doa4, args.doa2u, only=args.only, load_bytes=not args.dry_run))
        else:
            source = open_source(str(args.doa2u))
            try:
                costumes = list(iter_doa2u_costumes(source, only=args.only, load_bytes=not args.dry_run))
            finally:
                source.close()
    except (ImportError, OSError, KeyError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    def _load_bases(hosts: Iterable[str]) -> dict[str, tuple[bytes, bytes]]:
        return load_doa3_bases(play_dir, hosts, jp=bool(target_info["jp"]))

    try:
        summary = install_costume_source(
            costumes,
            saves_dir,
            source_tag="doa4" if args.doa4 is not None else "doa2u",
            base_loader=_load_bases,
            dry_run=args.dry_run,
            jobs=args.jobs,
            only=args.only,
        )
    except (OSError, ValueError, doa2u_costume.CostumeError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    print(format_install_summary(summary, dry_run=args.dry_run))
    return 1 if summary.failed else 0


if __name__ == "__main__":
    sys.exit(main())
