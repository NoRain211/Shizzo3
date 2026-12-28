#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert the costumes of a player-owned DOA2U or DOA4 disc and install them into DOA3.

    python tools/import_costumes.py --doa2u <ISO or disc folder>
    python tools/import_costumes.py --doa2u <ISO or disc folder> --only kas00 aya03
    python tools/import_costumes.py --doa2u <ISO or disc folder> --version "Japan 3.1" --dry-run
    python tools/import_costumes.py --doa4 <ISO or disc folder> --doa2u <ISO or disc folder>
    python tools/import_costumes.py --remove
    python tools/import_costumes.py --remove --only doa4:kas00

DOA4 costumes become DOA2U ones first (``doa4_costume``), on DOA2U's rigs, so
``--doa4`` needs both discs and numpy.

They go into the title save folder of the DOA3 version last played, or of
``--version``. A record beside them (``imported-costumes.json``) keeps which files are
the importer's: a later run updates those, leaves alone the ones the player edited or
deleted, and ``--remove`` deletes nothing else.
"""
from __future__ import annotations

import argparse
from collections.abc import Callable, Iterable, Iterator
from concurrent.futures import ProcessPoolExecutor, as_completed
import contextlib
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import time

import build_game
from disc_source import Folder
from doa2u_costume import convert_costume
import doa2u_format
from extract_iso import sha256
from run_game import chosen_version
import xbe_info
from xact import afs_files

ROOT = Path(__file__).resolve().parents[1]
RECORD_NAME = "imported-costumes.json"

# The DOA3 builds that list save-folder costumes (Europe 3.2 does not), by name.
TARGETS = {version["name"]: version for version in build_game.VERSIONS.values() if not version["eur"]}

# The DOA3 name of each fighter, by the first letters of the source game's costumes.
HOSTS = {"aya": "aya", "bas": "bas", "bay": "sam", "ein": "kte", "gen": "gen", "hel": "hik", "jan": "jan",
         "kas": "kas", "kor": "kor", "lei": "lei", "leo": "bay", "ryu": "ryu", "tin": "tin", "zac": "zac",
         "bra": "sui", "cri": "gok", "hyt": "nin"}
# The fighters DOA3 does not have.
OTHERS = {"tng": "Tengu", "alp": "Alpha-152", "boy": "Eliot", "hak": "Kokoro", "lis": "La Mariposa",
          "rtm": "a cutscene extra", "spa": "the Spartan"}
# A costume's save-folder number is its own plus this, where that is free and below 100.
FIRST_NUMBER = {"doa2u": 50, "doa4": 70}

# DOA3's select-menu index of each fighter that wears an imported costume (docs/doa3-select.md).
SELECT_INDEX = {"zac": 0, "tin": 1, "jan": 2, "kte": 3, "ryu": 4, "kas": 5, "gen": 6, "hik": 7, "bay": 8, "bas": 9,
                "nin": 11, "lei": 12, "aya": 13, "kor": 14, "sui": 19, "gok": 20, "sam": 24}

_TARGET = re.compile(r"[a-z]{3}[0-9]{2}")


class Report:
    """Each costume's outcome, printed as it happens and counted at the end."""

    def __init__(self) -> None:
        self.outcomes: dict[str, list[str]] = {}

    def add(self, outcome: str, costume: str) -> None:
        self.outcomes.setdefault(outcome, []).append(costume)
        print(f"  {outcome}: {costume}", flush=True)

    def summary(self) -> str:
        counts = ", ".join(f"{len(costumes)} {outcome}" for outcome, costumes in self.outcomes.items())
        return "\n".join([counts or "Nothing to do", *(f"  failed: {each}" for each in self.outcomes.get("failed", ()))])


# ---- DOA3's side ---------------------------------------------------------------

def target_version(name: str | None) -> dict:
    """The named DOA3 version, with or without its number, or the one the launcher would play."""
    if name is None:
        chosen = chosen_version()
        if chosen is None:
            raise ValueError("no DOA3 build was found; build the game first or name one with --version")
        name = chosen["version"]
    for full, version in TARGETS.items():
        if name.lower() in (full.lower(), full.lower().rsplit(" ", 1)[0]):
            return version
    raise ValueError(f"{name} does not take costumes; the versions that do are {', '.join(TARGETS)}")


def read_bases(play: Path, japan: bool, hosts: Iterable[str]) -> dict[str, tuple[bytes, bytes]]:
    """The (xpr, cat) of each fighter's own costume that the imported ones are fitted to."""
    disc = Folder(play)
    xbe = disc.read("default.xbe")
    if xbe is None:
        raise ValueError(f"default.xbe was not found in {play}")
    _base, sections = xbe_info.load(xbe)
    files = afs_files(disc, "loadfile.afs")
    bases = {}
    for host in hosts:
        costume = 1 if host == "kor" else 0  # kor00 has no face data
        # The disc's costume table (docs/doa3-costumes.md): the .cat's file number, then the .xpr's.
        entry = (0x301640 if japan else 0x308770) + 10 * (25 * costume + SELECT_INDEX[host])
        cat, xpr = struct.unpack("<HH", xbe_info.read(xbe, sections, entry, 4))
        bases[host] = tuple(disc.read_at("loadfile.afs", *files[number]) for number in (xpr, cat))
    return bases


# ---- The save folder -----------------------------------------------------------

@contextlib.contextmanager
def only_run(lock: Path) -> Iterator[None]:
    """Refuse to run beside another import or removal for the same DOA3 version.

    Each writes back the whole record it read at its start, and would undo the
    costume that the other is writing. A killed run frees its lock.
    """
    lock.parent.mkdir(exist_ok=True)
    with lock.open("wb") as handle:
        try:
            if os.name == "nt":
                import msvcrt
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                # Not flock, which the worker processes of a killed run would still hold.
                fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise ValueError("another import or removal is running for this DOA3 version; let it finish first") from None
        yield


def load_record(saves: Path) -> dict[str, dict[str, str]]:
    """The installed costumes: ``{"doa2u:kas00": {"target": "kas50", "xpr_sha256": ...}}``."""
    path = saves / RECORD_NAME
    if not path.is_file():
        return {}
    # An unreadable record must stop the run: read as empty, every costume would install twice.
    try:
        entries = json.loads(path.read_text(encoding="utf-8"))["entries"]
        # The target names the files to write and delete, so it must be a costume's name.
        if all(_TARGET.fullmatch(entry["target"]) for entry in entries.values()):
            return entries
    except (ValueError, LookupError, TypeError, AttributeError):
        pass
    raise ValueError(f"{path} is damaged; fix or delete it")


def open_record(saves: Path, dry_run: bool) -> tuple[dict[str, dict[str, str]], set[str]]:
    """The record, after settling the costume that an interrupted run was writing.

    A dry run settles it in the record only. The names it returns too are those
    whose lone new .xpr a real run would have deleted.
    """
    records = load_record(saves)
    leftover = set()
    for key, entry in list(records.items()):
        previous = entry.pop("previous", None)
        if previous is None:
            continue
        target, written = entry["target"], entry["xpr_sha256"]
        still_there = _undo_half_pair(saves, target, written, dry_run) and dry_run
        if player_change(saves, entry) is None:
            continue  # both files were written
        # Never take the hashes of what is there: it can be the player's edit.
        if previous:
            entry.update(previous)
            if still_there:
                entry["xpr_sha256"] = written
        elif still_there or not any((saves / f"{target}.{kind}").is_file() for kind in ("xpr", "cat")):
            del records[key]
            if still_there:
                leftover.add(target)
    return records, leftover


def save_record(saves: Path, entries: dict[str, dict[str, str]]) -> None:
    path = saves / RECORD_NAME
    if not entries:
        path.unlink(missing_ok=True)
        return
    temp = path.with_name(path.name + ".tmp")
    _write_temp(temp, (json.dumps({"version": 1, "entries": entries}, indent=2, sort_keys=True) + "\n").encode())
    _replace(temp, path)


def player_change(saves: Path, entry: dict[str, str]) -> str | None:
    """What the player did to an installed costume: "edited", "deleted" or None."""
    present = {kind: saves / f"{entry['target']}.{kind}" for kind in ("xpr", "cat")}
    present = {kind: path for kind, path in present.items() if path.is_file()}
    if any(sha256(path) != entry[f"{kind}_sha256"] for kind, path in present.items()):
        return "edited"
    return None if len(present) == 2 else "deleted"


def _replace(source: Path, target: Path) -> None:
    """``os.replace``, but wait out an antivirus scan of the fresh file."""
    for _ in range(20):
        try:
            return os.replace(source, target)
        except PermissionError:
            time.sleep(0.1)
    os.replace(source, target)


def _write_temp(path: Path, data: bytes) -> None:
    with path.open("wb") as handle:
        handle.write(data)
        handle.flush()
        os.fsync(handle.fileno())


def write_costume_pair(saves: Path, target: str, xpr: bytes, cat: bytes) -> None:
    """Write <target>.xpr and <target>.cat via temp files and rename.

    An error or interruption undoes a half-written pair. Should that fail too,
    the temporary files stay for the next run's ``open_record``.
    """
    xpr_dst = saves / f"{target}.xpr"
    cat_dst = saves / f"{target}.cat"
    xpr_tmp = saves / f"{target}.xpr.tmp"
    cat_tmp = saves / f"{target}.cat.tmp"
    xpr_bak = saves / f"{target}.xpr.bak.tmp"

    try:
        _write_temp(xpr_tmp, xpr)
        _write_temp(cat_tmp, cat)
        if xpr_dst.is_file():
            shutil.copyfile(xpr_dst, xpr_bak)
        _replace(xpr_tmp, xpr_dst)
        _replace(cat_tmp, cat_dst)
    except BaseException:
        _undo_half_pair(saves, target, hashlib.sha256(xpr).hexdigest())
        raise
    xpr_bak.unlink(missing_ok=True)


def _undo_half_pair(saves: Path, target: str, written: str, dry_run: bool = False) -> bool:
    """Undo a pair left half renamed, then delete its temporary files. Returns whether it was.

    ``written`` is the new .xpr's hash: any other .xpr there is the old one or the player's.
    """
    xpr = saves / f"{target}.xpr"
    xpr_tmp, cat_tmp, xpr_bak = (saves / f"{target}.{part}.tmp" for part in ("xpr", "cat", "xpr.bak"))
    half = (cat_tmp.is_file() and not xpr_tmp.exists() and xpr.is_file() and sha256(xpr) == written
            and (xpr_bak.is_file() or not (saves / f"{target}.cat").exists()))
    if dry_run:
        return half
    if half and xpr_bak.is_file():
        _replace(xpr_bak, xpr)
    elif half:
        xpr.unlink()
    # The .cat.tmp goes before the .xpr.tmp: alone it would mean a renamed .xpr.
    for temp in (cat_tmp, xpr_tmp, xpr_bak):
        temp.unlink(missing_ok=True)
    return half


# ---- Install and remove --------------------------------------------------------

def _convert(load: Callable[[str], tuple[bytes, bytes]], name: str, base: tuple[bytes, bytes]) -> tuple[bytes, bytes]:
    return convert_costume(*load(name), *base)


def install(game: str, names: list[str], load: Callable[[str], tuple[bytes, bytes]], saves: Path,
            load_bases: Callable[[Iterable[str]], dict[str, tuple[bytes, bytes]]], *,
            only: Iterable[str] = (), dry_run: bool = False, workers: int | None = None) -> Report:
    """Convert a game's costumes, all or ``only`` some, and put them in the save folder.

    ``load(name)`` reads a costume as a DOA2U (xpr, cat). It runs in the worker
    process, one for each processor unless ``workers`` says how many, so only the
    costumes being converted are in memory.
    """
    report = Report()
    for name in sorted(set(only).difference(names)):
        report.add("failed", f"{name} is not on the disc")
    records, leftover = open_record(saves, dry_run)
    present = {path.stem.lower() for path in saves.glob("*") if path.suffix.lower() in (".xpr", ".cat")} - leftover
    room = {host: slots - sum(re.fullmatch(host + "[0-9a-f]{2}", stem) is not None for stem in present)
            for host, slots in build_game.COSTUME_SLOTS.items()}
    # The name of a costume the player deleted stays taken, so that no other one brings it back.
    taken = present | {entry["target"] for entry in records.values()}

    planned = []
    for name in names:
        if only and name not in only:
            continue
        host = HOSTS.get(name[:3])
        if host is None:
            report.add("not portable", f"{name}: {OTHERS.get(name[:3], name[:3])} is not in DOA3")
            continue
        key = f"{game}:{name}"
        if key in records:
            target = records[key]["target"]
            if change := player_change(saves, records[key]):
                report.add("skipped", f"{name} -> {target}, {change} by the player")
                continue
            outcome = "updated"
        else:
            numbers = (FIRST_NUMBER[game] + int(name[3:]), *range(50, 100), *range(50))
            target = next((f"{host}{number:02d}" for number in numbers
                           if number < 100 and f"{host}{number:02d}" not in taken), None)
            if room[host] <= 0 or target is None:
                report.add("left out", f"{name}: {host} has no free costume slot")
                continue
            room[host] -= 1
            taken.add(target)
            outcome = "installed"
        planned.append((key, name, host, target, outcome))

    if dry_run:
        for _key, name, _host, target, outcome in planned:
            report.add(f"would be {outcome}", f"{name} -> {target}")
        return report
    if not planned:
        return report

    bases = load_bases({host for _key, _name, host, _target, _outcome in planned})
    saves.mkdir(parents=True, exist_ok=True)
    with ProcessPoolExecutor(workers) as pool:
        futures = {pool.submit(_convert, load, job[1], bases[job[2]]): job for job in planned}
        for future in as_completed(futures):
            key, name, _host, target, outcome = futures.pop(future)  # a kept future keeps its result
            try:
                xpr, cat = future.result()
                # The record goes first, so that a killed run leaves no costume that --remove does not know.
                # Until the files are written it also keeps the hashes of the ones they replace.
                previous = {field: value for field, value in records.get(key, {}).items() if field != "target"}
                records[key] = {"target": target, "xpr_sha256": hashlib.sha256(xpr).hexdigest(),
                                "cat_sha256": hashlib.sha256(cat).hexdigest(), "previous": previous}
                save_record(saves, records)
                write_costume_pair(saves, target, xpr, cat)
            except Exception as error:
                report.add("failed", f"{name}: {str(error) or type(error).__name__}")
                continue
            del records[key]["previous"]
            save_record(saves, records)
            report.add(outcome, f"{name} -> {target}")
    return report


def remove(saves: Path, *, only: Iterable[str] = (), dry_run: bool = False) -> Report:
    """Delete the installed costumes except those the player edited.

    ``only`` names some of them, or one game's: ``kas00``, ``doa4:kas00``.
    """
    report = Report()
    records, _leftover = open_record(saves, dry_run)
    for key, entry in sorted(records.items()):
        name = key.partition(":")[2]
        if only and name not in only and key not in only:
            continue
        line = f"{name} -> {entry['target']}"
        change = player_change(saves, entry)
        if change == "edited":
            report.add("left alone", f"{line}, edited by the player")
        elif dry_run:
            report.add("would be removed", line)
        else:
            try:
                for kind in ("xpr", "cat"):
                    (saves / f"{entry['target']}.{kind}").unlink(missing_ok=True)
            except OSError as error:
                report.add("failed", f"{line}: {error}")
                continue
            report.add("removed", line)
        if not dry_run:
            del records[key]
    if not dry_run:
        save_record(saves, records)
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Convert the costumes of a DOA2U or DOA4 disc you own and install them into DOA3.")
    parser.add_argument("--doa2u", type=Path, help="DOA2U ISO image or extracted disc folder")
    parser.add_argument("--doa4", type=Path,
                        help="DOA4 ISO image or extracted disc folder: import its costumes instead, on --doa2u's rigs; "
                             "needs numpy")
    parser.add_argument("--only", nargs="+", type=str.lower, default=(), metavar="COSTUME",
                        help="import or remove only these costumes; to remove one game's kas00 and keep the "
                             "other's, write doa4:kas00 or doa2u:kas00")
    parser.add_argument("--version", help=f"the DOA3 version to change, one of {', '.join(TARGETS)}; "
                                          "without it, the one the launcher plays")
    parser.add_argument("--dry-run", action="store_true", help="show what would change without writing files")
    parser.add_argument("--remove", action="store_true", help="delete the costumes this tool installed")
    args = parser.parse_args(argv)
    if args.remove == bool(args.doa2u or args.doa4) or args.doa4 and not args.doa2u:
        parser.error("give --doa2u, --doa4 with --doa2u, or --remove")

    try:
        version = target_version(args.version)
        play = ROOT / "private" / f"play-disc{version['suffix']}"
        saves = play / ".recomp-storage" / "partition1" / "TDATA" / version.get("title", "54430001")
        print(f"{version['name']}: {saves}", flush=True)
        lock = contextlib.nullcontext() if args.dry_run else only_run(
            ROOT / "private" / f"costume-import{version['suffix']}.lock")
        if args.remove:
            with lock:
                report = remove(saves, only=args.only, dry_run=args.dry_run)
        else:
            # For DOA4 too: it finds out now if the rigs' disc is the wrong one.
            game, names, workers = "doa2u", doa2u_format.list_costumes(args.doa2u), None
            load = partial(doa2u_format.read_costume, args.doa2u)
            if args.doa4:
                import doa4_costume  # needs numpy, which the DOA2U costumes do not
                game, names = "doa4", doa4_costume.list_costumes(args.doa4)
                load = partial(doa4_costume.load_costume, args.doa4, args.doa2u)
                workers = 4  # each holds a whole DOA4 costume, about 300 MB
            with lock:
                report = install(game, names, load, saves, partial(read_bases, play, version["jp"]),
                                 only=args.only, dry_run=args.dry_run, workers=workers)
    except (ImportError, OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    print(report.summary())
    return 1 if "failed" in report.outcomes else 0


if __name__ == "__main__":
    sys.exit(main())