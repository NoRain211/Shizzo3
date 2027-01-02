# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/import_costumes.py (synthetic fixtures only)."""
from __future__ import annotations

from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
import contextlib
from functools import partial
import hashlib
import io
import itertools
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import build_game
import doa2u_format
import import_costumes as ic
import run_game


# ---- Synthetic fixture helpers ------------------------------------------------

def make_afs(entries: list[tuple[str, bytes]]) -> bytes:
    """Build a minimal valid AFS archive with a 48-byte-record name table."""
    count = len(entries)
    at = 8 + 8 * (count + 1)
    table = bytearray(struct.pack("<4sI", b"AFS\0", count))
    for _name, payload in entries:
        table += struct.pack("<II", at, len(payload))
        at += len(payload)
    table += struct.pack("<II", at, 48 * count)
    return (bytes(table) + b"".join(payload for _name, payload in entries)
            + b"".join(name.encode().ljust(48, b"\0") for name, _payload in entries))


def make_doa2u_disc(root: Path, costumes: dict[str, tuple[bytes, bytes]]) -> Path:
    """An extracted DOA2U disc folder with those costumes, and half of another."""
    entries = [("dmy.bin", b"dummy"), ("kas99.xpr", b"no cat")]
    for stem, (xpr, cat) in costumes.items():
        entries += [(f"{stem}.XPR", xpr), (f"{stem}.cat", cat)]
    archive = root / "DOA2" / "datahdd2.afs"
    archive.parent.mkdir(parents=True)
    archive.write_bytes(make_afs(entries))
    return root


def base_costumes(hosts):
    return {host: (b"base " + host.encode(), b"base") for host in hosts}


def files_of(name: str) -> tuple[bytes, bytes]:
    """A source costume, which says its own name."""
    return name.encode(), b"cat of " + name.encode()


def converter(version: bytes):
    """A conversion that marks its output, and fails on bas00."""
    def convert(xpr, cat, base_xpr, _base_cat):
        if xpr == b"bas00":
            raise doa2u_format.CostumeError("too many bones")
        return version + b": " + xpr + b" on " + base_xpr, version + b": " + cat
    return convert


def write_pair(folder: Path, stem: str, xpr: bytes = b"px", cat: bytes = b"pc") -> None:
    (folder / f"{stem}.xpr").write_bytes(xpr)
    (folder / f"{stem}.cat").write_bytes(cat)


def contents(folder: Path) -> dict[str, bytes]:
    return {path.name: path.read_bytes() for path in folder.iterdir()}


class ImporterTest(unittest.TestCase):
    """A save folder, and an importer that converts in threads: they see a patched converter,
    which worker processes would not."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.saves = self.root / "saves"
        self.saves.mkdir()
        self.enterContext(mock.patch.object(ic, "ProcessPoolExecutor", ThreadPoolExecutor))
        self.output = self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def install(self, *names: str, version: bytes = b"v1", **options) -> dict[str, list[str]]:
        with mock.patch.object(ic, "convert_costume", converter(version)):
            report = ic.install("doa2u", list(names), files_of, self.saves, base_costumes, **options)
        return {outcome: sorted(costumes) for outcome, costumes in report.outcomes.items()}

    def remove(self, **options) -> dict[str, list[str]]:
        return ic.remove(self.saves, **options).outcomes


# ---- Tests --------------------------------------------------------------------

class SourceTests(ImporterTest):
    def test_every_host_is_a_doa3_fighter(self):
        self.assertLessEqual(set(ic.HOSTS.values()), set(build_game.COSTUME_SLOTS))
        self.assertEqual(set(ic.HOSTS.values()), set(ic.SELECT_INDEX))

    def test_the_disc_lists_whole_costumes(self):
        disc = make_doa2u_disc(self.root / "disc", {"hel00": (b"hel-xpr", b"hel-cat"), "tng00": (b"x", b"c")})
        self.assertEqual(doa2u_format.list_costumes(disc), ["hel00", "tng00"])
        self.assertEqual(doa2u_format.read_costume(disc, "hel00"), (b"hel-xpr", b"hel-cat"))
        with self.assertRaisesRegex(ValueError, "datahdd2.afs is missing"):
            doa2u_format.list_costumes(self.saves)

    def test_the_base_is_the_fighters_own_disc_costume(self):
        files = [f"file {number}".encode() for number in range(8)]
        (self.root / "Default.xbe").write_bytes(b"xbe")
        (self.root / "loadfile.afs").write_bytes(make_afs([("", data) for data in files]))
        # The table's entries for Kasumi's first costume and Hitomi's second one.
        table = {0x308770 + 10 * 5: struct.pack("<HH", 2, 3), 0x308770 + 10 * (25 + 14): struct.pack("<HH", 6, 7)}
        with mock.patch.object(ic.xbe_info, "load", return_value=(0, [])), \
                mock.patch.object(ic.xbe_info, "read", side_effect=lambda _xbe, _sections, at, _size: table[at]):
            self.assertEqual(ic.read_bases(self.root, False, ["kas", "kor"]),
                             {"kas": (b"file 3", b"file 2"), "kor": (b"file 7", b"file 6")})


class SlotTests(ImporterTest):
    def test_costumes_past_the_64_a_fighter_lists_are_left_out(self):
        # 62 of Kasumi's slots: 2 Booster Disc costumes, one of them in lower case, and 60 others.
        for name in ("kasA0", "kasa1", *(f"kas{number:02d}" for number in range(60))):
            write_pair(self.saves, name)
        self.assertEqual(self.install("kas00", "kas01", "kas02", "aya00"), {
            "installed": ["aya00 -> aya50", "kas00 -> kas60", "kas01 -> kas61"],
            "left out": ["kas02: kas has no free costume slot"]})
        self.assertEqual((self.saves / "kas50.xpr").read_bytes(), b"px")
        # A full list does not stop an update.
        self.assertEqual(self.install("kas00", "kas01", version=b"v2"),
                         {"updated": ["kas00 -> kas60", "kas01 -> kas61"]})

    def test_fighters_doa3_lacks_are_reported(self):
        self.assertEqual(self.install("tng00", "xyz00"),
                         {"not portable": ["tng00: Tengu is not in DOA3", "xyz00: xyz is not in DOA3"]})


class RecordTests(ImporterTest):
    def test_a_damaged_record_stops_instead_of_installing_twice(self):
        record = self.saves / ic.RECORD_NAME
        elsewhere = [json.dumps({"entries": {"doa2u:kas00": {"target": target}}})
                     for target in ("../../kas50", "C:kas50", "DOA3SAVE", None)]
        for damaged in ("{", "[]", '{"entries": []}', *elsewhere):
            with self.subTest(damaged):
                record.write_text(damaged, encoding="utf-8")
                for run in (lambda: self.install("kas00"), self.remove):
                    with self.assertRaisesRegex(ValueError, "is damaged"):
                        run()
                self.assertEqual(list(contents(self.saves)), [ic.RECORD_NAME])

    def test_a_rerun_updates_and_remove_deletes_only_the_importers_files(self):
        write_pair(self.saves, "kasA0", xpr=b"booster")
        (self.saves / "DOA3SAVE.DAT").write_bytes(b"save data")
        players = contents(self.saves)
        self.assertEqual(self.install("kas00", "hel01"), {"installed": ["hel01 -> hik51", "kas00 -> kas50"]})
        self.assertEqual(self.install("kas00", "hel01", version=b"v2"),
                         {"updated": ["hel01 -> hik51", "kas00 -> kas50"]})
        self.assertEqual((self.saves / "kas50.xpr").read_bytes(), b"v2: kas00 on base kas")
        self.assertEqual((self.saves / "hik51.cat").read_bytes(), b"v2: cat of hel01")

        self.assertEqual(self.remove(dry_run=True), {"would be removed": ["hel01 -> hik51", "kas00 -> kas50"]})
        self.assertEqual(self.remove(only=["hel01"]), {"removed": ["hel01 -> hik51"]})
        self.assertIn("kas50.xpr", contents(self.saves))
        self.assertEqual(self.remove(), {"removed": ["kas00 -> kas50"]})
        self.assertEqual(contents(self.saves), players)

    def test_a_costume_the_player_edited_is_left_alone(self):
        self.install("kas00", "hel01")
        (self.saves / "kas50.xpr").write_bytes(b"my edit")
        self.assertEqual(self.install("kas00", "hel01", version=b"v2"),
                         {"skipped": ["kas00 -> kas50, edited by the player"], "updated": ["hel01 -> hik51"]})
        self.assertEqual(self.remove(), {"removed": ["hel01 -> hik51"],
                                         "left alone": ["kas00 -> kas50, edited by the player"]})
        self.assertEqual(contents(self.saves), {"kas50.xpr": b"my edit", "kas50.cat": b"v1: cat of kas00"})

    def test_a_costume_the_player_deleted_stays_deleted(self):
        self.install("kas00", "hel01")
        for kind in ("xpr", "cat"):
            (self.saves / f"kas50.{kind}").unlink()
        for _attempt in range(2):
            self.assertEqual(self.install("kas00", "hel01"),
                             {"skipped": ["kas00 -> kas50, deleted by the player"], "updated": ["hel01 -> hik51"]})
            self.assertNotIn("kas50.xpr", contents(self.saves))


class FailureTests(ImporterTest):
    def test_a_failed_write_leaves_no_half_costume(self):
        write = mock.Mock(side_effect=[mock.DEFAULT, OSError("disk full")], wraps=ic._write_temp)
        with mock.patch.object(ic, "_write_temp", write), self.assertRaises(OSError):
            ic.write_costume_pair(self.saves, "kas50", b"xpr", b"cat")
        self.assertEqual(contents(self.saves), {})

    def _fail_replace(self, failing: list[bool]):
        """``os.replace`` that raises at the calls marked; the last mark covers the ones after."""
        real, calls = os.replace, iter(failing)

        def replace(source, target):
            if next(calls, failing[-1]):
                raise OSError("locked")
            return real(source, target)
        return mock.patch.object(ic.os, "replace", replace)

    def test_a_failed_second_rename_restores_what_was_there(self):
        with self._fail_replace([False, True, False]), self.assertRaises(OSError):
            ic.write_costume_pair(self.saves, "kas50", b"new", b"new cat")
        self.assertEqual(contents(self.saves), {})

        write_pair(self.saves, "kas50", xpr=b"old", cat=b"old cat")
        old = contents(self.saves)
        with self._fail_replace([False, True, False]), self.assertRaises(OSError):
            ic.write_costume_pair(self.saves, "kas50", b"new", b"new cat")
        self.assertEqual(contents(self.saves), old)

        # The undo fails as well: the next run finds what it needs to finish it.
        with self._fail_replace([False, True]), self.assertRaises(OSError):
            ic.write_costume_pair(self.saves, "kas50", b"new", b"new cat")
        ic._undo_half_pair(self.saves, "kas50", hashlib.sha256(b"new").hexdigest())
        self.assertEqual(contents(self.saves), old)

    def test_a_brief_lock_does_not_stop_an_install(self):
        replace = mock.Mock(side_effect=[PermissionError("scanned"), mock.DEFAULT, mock.DEFAULT], wraps=os.replace)
        with mock.patch.object(ic.os, "replace", replace), mock.patch.object(ic.time, "sleep"):
            ic.write_costume_pair(self.saves, "kas50", b"xpr", b"cat")
        self.assertEqual(contents(self.saves), {"kas50.xpr": b"xpr", "kas50.cat": b"cat"})

    def killed_install(self, rename: int) -> None:
        """An install that ends just before one of its renames: the record, the .xpr, the .cat, the record."""
        real, calls = os.replace, itertools.count(1)

        def replace(source, target):
            if next(calls) == rename:
                raise KeyboardInterrupt
            return real(source, target)
        with mock.patch.object(ic.os, "replace", replace), mock.patch.object(ic, "_undo_half_pair"), \
                self.assertRaises(KeyboardInterrupt):
            self.install("kas00", version=b"v2")

    def test_the_next_run_settles_a_killed_one_and_keeps_the_players_edit(self):
        xpr, cat = self.saves / "kas50.xpr", self.saves / "kas50.cat"
        for update, rename in itertools.product((False, True), range(1, 5)):
            for edit, run in itertools.product((None, xpr, cat), ("install", "remove")):
                with self.subTest(update=update, rename=rename, edit=edit and edit.suffix, run=run):
                    for path in self.saves.iterdir():
                        path.unlink()
                    if update:
                        self.install("kas00")
                    self.killed_install(rename)
                    if edit:
                        edit.write_bytes(b"my edit")
                    act = partial(self.install, "kas00", version=b"v2") if run == "install" else self.remove
                    found = contents(self.saves)
                    preview = act(dry_run=True)
                    self.assertEqual(contents(self.saves), found)
                    outcomes = act()
                    self.assertEqual({outcome.removeprefix("would be "): each for outcome, each in preview.items()},
                                     outcomes)
                    if edit:
                        self.assertEqual(edit.read_bytes(), b"my edit")
                    if edit and not update and rename == 1:  # no record yet: the file is only the player's
                        self.assertEqual(outcomes, {"installed": ["kas00 -> kas51"]} if run == "install" else {})
                    elif edit:
                        self.assertEqual(outcomes, {"skipped" if run == "install" else "left alone":
                                                    ["kas00 -> kas50, edited by the player"]})
                    elif run == "install":
                        written = update or rename == 4
                        self.assertEqual(outcomes, {"updated" if written else "installed": ["kas00 -> kas50"]})
                        self.assertEqual((xpr.read_bytes(), cat.read_bytes()),
                                         (b"v2: kas00 on base kas", b"v2: cat of kas00"))
                    else:
                        self.assertFalse(xpr.exists() or cat.exists())
                    self.assertEqual(list(self.saves.glob("kas50.*.tmp")), [])

    def test_one_failing_costume_does_not_stop_the_rest(self):
        self.assertEqual(self.install("bas00", "kas00"),
                         {"failed": ["bas00: too many bones"], "installed": ["kas00 -> kas50"]})
        self.assertEqual(list(ic.load_record(self.saves)), ["doa2u:kas00"])

    def test_a_worker_process_reports_why_a_costume_does_not_convert(self):
        with mock.patch.object(ic, "ProcessPoolExecutor", ProcessPoolExecutor):
            report = ic.install("doa2u", ["kas00"], files_of, self.saves, base_costumes)
        self.assertEqual(list(report.outcomes), ["failed"])
        self.assertRegex(report.outcomes["failed"][0], "kas00: malformed costume: ")


class CliTests(ImporterTest):
    def setUp(self):
        super().setUp()
        for module in (ic, run_game):
            self.enterContext(mock.patch.object(module, "ROOT", self.root))
        self.saves = self.root / "private/play-disc/.recomp-storage/partition1/TDATA/54430001"

    def run_tool(self, *arguments) -> int:
        with mock.patch.object(ic, "read_bases", lambda _play, _japan, hosts: base_costumes(hosts)), \
                mock.patch.object(ic, "convert_costume", converter(b"v1")):
            return ic.main([str(argument) for argument in arguments])

    def test_dry_run_install_and_remove(self):
        disc = make_doa2u_disc(self.root / "disc", {name: files_of(name) for name in ("bas00", "kas00", "tng00")})
        doa2u = ("--doa2u", disc, "--version", "usa")
        self.assertEqual(self.run_tool(*doa2u, "--dry-run"), 0)
        self.assertIn("2 would be installed", self.output.getvalue())
        self.assertFalse(self.saves.exists(), "--dry-run must not create files")

        self.assertEqual(self.run_tool(*doa2u), 1, "bas00 fails")
        self.assertIn("1 not portable", self.output.getvalue())
        self.assertIn("kas50.xpr", contents(self.saves))
        self.assertEqual(self.run_tool(*doa2u, "--only", "KAS00"), 0)
        self.assertEqual(self.run_tool(*doa2u, "--only", "kas42"), 1)
        self.assertIn("kas42 is not on the disc", self.output.getvalue())

        self.assertEqual(self.run_tool("--remove", "--version", "USA 3.0"), 0)
        self.assertEqual(contents(self.saves), {})
        for arguments in ((), ("--remove", *doa2u), ("--doa4", disc)):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                self.run_tool(*arguments)

    def test_doa4_costumes_go_beside_doa2us(self):
        disc = make_doa2u_disc(self.root / "disc", {"kas00": files_of("kas00")})
        doa2u = ("--doa2u", disc, "--version", "usa")
        converter_of = SimpleNamespace(
            list_costumes=lambda _disc: ["cri00", "hak00", "kas00"],
            load_costume=lambda _disc, _stock, name: (b"doa4 " + name.encode(), b"cat"))
        with mock.patch.dict(sys.modules, doa4_costume=converter_of):
            self.assertEqual(self.run_tool(*doa2u), 0)
            self.assertEqual(self.run_tool("--doa4", self.root, *doa2u), 0)
            self.assertIn("hak00: Kokoro is not in DOA3", self.output.getvalue())
            self.assertEqual((self.saves / "gok70.xpr").read_bytes(), b"v1: doa4 cri00 on base gok")
            with contextlib.redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(self.run_tool("--doa4", disc, "--doa2u", self.root, "--version", "usa"), 1)
            self.assertIn("datahdd2.afs is missing", errors.getvalue(), "the rigs' disc is the wrong one")
        self.assertEqual(self.run_tool("--remove", "--version", "usa", "--only", "doa4:kas00"), 0)
        self.assertEqual(sorted(ic.load_record(self.saves)), ["doa2u:kas00", "doa4:cri00"])

    def test_a_second_run_waits_for_the_first_to_end(self):
        disc = make_doa2u_disc(self.root / "disc", {"kas00": files_of("kas00")})
        doa2u = ("--doa2u", disc, "--version", "usa")
        hold = ("import sys, pathlib, import_costumes as ic\n"
                "with ic.only_run(pathlib.Path(sys.argv[1])):\n"
                "    print('held', flush=True)\n"
                "    sys.stdin.read()\n")
        with subprocess.Popen([sys.executable, "-c", hold, self.root / "private/costume-import.lock"], cwd=TOOLS_DIR,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as first:
            try:
                self.assertEqual(first.stdout.readline().strip(), b"held")
                for arguments in (doa2u, ("--remove", "--version", "usa")):
                    with contextlib.redirect_stderr(io.StringIO()) as errors:
                        self.assertEqual(self.run_tool(*arguments), 1)
                    self.assertIn("another import or removal is running", errors.getvalue())
                self.assertFalse(self.saves.exists())
                self.assertEqual(self.run_tool(*doa2u, "--dry-run"), 0, "a preview writes nothing")
            finally:
                first.kill()
        self.assertEqual(self.run_tool(*doa2u), 0, "a killed run frees its lock")

    def test_the_target_is_the_version_named_or_the_one_played(self):
        for name, suffix in (("Japan 3.1", "-jp"), ("usa 3.0", ""), ("doa3++", "-pp"), ("DOA3++ 1.49", "-pp")):
            self.assertEqual(ic.target_version(name)["suffix"], suffix)
        with self.assertRaisesRegex(ValueError, "Europe 3.2 does not take costumes"):
            ic.target_version("Europe 3.2")
        with self.assertRaisesRegex(ValueError, "build the game first"):
            ic.target_version(None)
        with mock.patch.object(ic, "chosen_version", return_value={"version": "DOA3++ 1.49"}):
            self.assertEqual(ic.target_version(None)["title"], "54430000")

    def test_xor_stream_matches_reference_cipher_with_and_without_numpy(self):
        import doa2u_format as fmt

        def reference_xor(buf, start, length, seed):
            out = bytearray(buf)
            mt = [seed & 0xFFFFFFFF]
            for i in range(1, 624):
                prev = mt[-1]
                mt.append((1812433253 * (prev ^ (prev >> 30)) + i) & 0xFFFFFFFF)
            idx = 624
            for offset in range(start, min(len(out) - 3, start + (length & ~3)), 4):
                if idx == 624:
                    for k in range(624):
                        y = (mt[k] & 0x80000000) | (mt[(k + 1) % 624] & 0x7FFFFFFF)
                        mt[k] = mt[(k + 397) % 624] ^ (y >> 1) ^ (0x9908B0DF if y & 1 else 0)
                    idx = 0
                v = mt[idx]
                idx += 1
                v ^= v >> 11
                v ^= (v << 7) & 0x9D2C5680
                v ^= (v << 15) & 0xEFC60000
                v ^= v >> 18
                word = int.from_bytes(out[offset:offset + 4], "little")
                out[offset:offset + 4] = (word ^ ((v + 0x31415926) & 0xFFFFFFFF)).to_bytes(4, "little")
            return out

        backends = [None] if fmt.np is None else [fmt.np, None]
        for seed in (0, 1, 0x12345678, 0xFFFFFFFF):
            for start, length, total in ((12, 0, 16), (12, 3, 20), (12, 4, 16), (12, 4, 15),
                                         (12, 2500, 2515), (20, 5003, 5030)):
                plain = bytes(i * 7 & 0xFF for i in range(total))
                expected = reference_xor(plain, start, length, seed)
                for backend in backends:
                    with self.subTest(seed=seed, start=start, length=length, total=total, numpy=backend is not None), \
                            mock.patch.object(fmt, "np", backend):
                        buf = bytearray(plain)
                        fmt._xor_stream(buf, start, length, seed)
                        self.assertEqual(buf, expected)


if __name__ == "__main__":
    unittest.main()