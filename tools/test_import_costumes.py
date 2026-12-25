# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/import_costumes.py (synthetic fixtures only)."""
from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import pickle
import struct
import sys
import tempfile
import unittest
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import build_game
import disc_source
import doa2u_costume
import doa4_costume
import doa4_format
import doa4_rig
import import_costumes as ic


# ---- Synthetic fixture helpers ------------------------------------------------

def make_afs(entries: list[tuple[str, bytes]]) -> bytes:
    """Build a minimal valid AFS archive with a 48-byte-record name table."""
    count = len(entries)
    header_size = 8 + 8 * (count + 1)
    offset = (header_size + 0x7FF) & ~0x7FF
    spans: list[tuple[int, int]] = []
    chunks = bytearray(b"\0" * offset)
    for _name, payload in entries:
        start = len(chunks)
        chunks += payload
        pad = (-len(chunks)) & 0x7FF
        chunks += b"\0" * pad
        spans.append((start, len(payload)))
    name_offset = len(chunks)
    name_table = bytearray()
    for name, _payload in entries:
        encoded = name.encode("latin-1")[:32]
        name_table += encoded + b"\0" * (48 - len(encoded))
    chunks += name_table

    struct.pack_into("<4sI", chunks, 0, b"AFS\0", count)
    for index, (start, size) in enumerate(spans):
        struct.pack_into("<II", chunks, 8 + 8 * index, start, size)
    struct.pack_into("<II", chunks, 8 + 8 * count, name_offset, len(name_table))
    return bytes(chunks)


def make_doa2u_disc(root: Path, costumes: dict[str, tuple[bytes, bytes]]) -> Path:
    """Create a synthetic extracted DOA2U disc folder with DOA2/datahdd2.afs."""
    entries: list[tuple[str, bytes]] = [("dmy.bin", b"dummy")]
    for stem, (xpr, cat) in sorted(costumes.items()):
        entries.append((f"{stem}.xpr", xpr))
        entries.append((f"{stem}.cat", cat))
    # Include one unpaired .xpr to verify only complete pairs are yielded.
    entries.append(("kas99.xpr", b"orphan-xpr"))
    afs = root / "DOA2" / "datahdd2.afs"
    afs.parent.mkdir(parents=True, exist_ok=True)
    afs.write_bytes(make_afs(entries))
    return root


def make_doa4_disc(root: Path, stems: list[str]) -> Path:
    """Create a synthetic extracted DOA4 disc folder; every body draws its own head."""
    (root / "SOUND").mkdir(parents=True)
    (root / "SOUND" / "bgm_stream.xwb").write_bytes(b"")
    (root / "snd.afs").write_bytes(b"")
    cat = b"CAT\0" + bytes(20) + bytes([0x90, 1, 0, 0, 0])
    pairs = [(f"{stem}.{kind}", data) for stem in stems for kind, data in (("tpr", stem.encode()), ("cat", cat))]
    for archive in doa4_costume.DOA4_ARCHIVES:
        (root / archive).write_bytes(make_afs(pairs if archive == "chrone.afs" else [("dmy.bin", b"dummy")]))
    return root


def fake_base_loader(hosts):
    return {host: (f"base-xpr-{host}".encode(), f"base-cat-{host}".encode()) for host in hosts}


def fake_converter_v1(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    return b"V1-XPR:" + xpr + b"|" + base_xpr, b"V1-CAT:" + cat + b"|" + base_cat


def fake_converter_v2(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    return b"V2-XPR:" + xpr + b"|" + base_xpr, b"V2-CAT:" + cat + b"|" + base_cat


def fake_converter_one_fails(xpr: bytes, cat: bytes, base_xpr: bytes, base_cat: bytes) -> tuple[bytes, bytes]:
    if b"FAIL-ME" in xpr:
        raise doa2u_costume.CostumeError("synthetic mesh limit exceeded")
    return b"OK-XPR:" + xpr, b"OK-CAT:" + cat


def write_pair(folder: Path, stem: str, xpr: bytes = b"px", cat: bytes = b"pc") -> None:
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"{stem}.xpr").write_bytes(xpr)
    (folder / f"{stem}.cat").write_bytes(cat)


# ---- Tests --------------------------------------------------------------------

class MappingAndSourceTests(unittest.TestCase):
    def test_fighter_mapping_covers_all_doa2u_fighters_and_rejects_tengu(self):
        expected = {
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
            "zac": "zac",
        }
        for source_prefix, doa3_prefix in expected.items():
            host, reason = ic.map_doa2u_fighter(source_prefix)
            self.assertEqual(host, doa3_prefix)
            self.assertEqual(reason, "")
            self.assertIn(doa3_prefix, build_game.COSTUME_SLOTS)

        host, reason = ic.map_doa2u_fighter("tng")
        self.assertIsNone(host)
        self.assertIn("Tengu", reason)

        host, reason = ic.map_doa2u_fighter("xyz")
        self.assertIsNone(host)
        self.assertIn("xyz", reason)

    def test_doa4_source_maps_fighters_and_names_the_ones_doa3_lacks(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(doa4_format, "require_numpy"):
            doa4 = make_doa4_disc(Path(tmp) / "doa4", ["bra01", "cri00", "hak00", "hyt01", "kas06", "tng00"])
            doa2u = make_doa2u_disc(Path(tmp) / "doa2u", {})
            items = list(ic.iter_doa4_source(doa4, doa2u))
            some = list(ic.iter_doa4_source(doa4, doa2u, only=["HYT01", "hak00"]))
            with self.assertRaisesRegex(ValueError, "not found on the DOA2U disc"):
                list(ic.iter_doa4_source(doa4, doa4))
        self.assertEqual({item.name: item.host for item in items},
                         {"bra01": "sui", "cri00": "gok", "hak00": None, "hyt01": "nin", "kas06": "kas", "tng00": None})
        self.assertEqual([(item.name, item.notes) for item in some],
                         [("hak00", "Kokoro has no DOA3 fighter"), ("hyt01", "")])
        # The worker processes get the costume pickled.
        self.assertEqual(pickle.loads(pickle.dumps(some[1])).load.args, (doa4, doa2u, "DOA2/datahdd2.afs", "hyt01"))

    def test_every_portable_doa4_fighter_has_a_rig(self):
        for prefix in ic.DOA4_TO_DOA3:
            self.assertIn(doa4_costume.RIG_OF.get(prefix, prefix), doa4_rig.MEASURED_EYES)

    def test_iter_doa2u_costumes_reads_pairs_and_skips_orphans(self):
        with tempfile.TemporaryDirectory() as tmp:
            disc = make_doa2u_disc(
                Path(tmp),
                {
                    "hel00": (b"hel-xpr", b"hel-cat"),
                    "bay01": (b"bay-xpr", b"bay-cat"),
                    "leo02": (b"leo-xpr", b"leo-cat"),
                    "ein03": (b"ein-xpr", b"ein-cat"),
                    "tng00": (b"tng-xpr", b"tng-cat"),
                },
            )
            src = disc_source.open_source(str(disc))
            try:
                items = list(ic.iter_doa2u_costumes(src, load_bytes=True))
            finally:
                src.close()

        by_name = {item.name: item for item in items}
        self.assertEqual(set(by_name), {"hel00", "bay01", "leo02", "ein03", "tng00"})
        self.assertEqual(by_name["hel00"].host, "hik")
        self.assertEqual(by_name["bay01"].host, "sam")
        self.assertEqual(by_name["leo02"].host, "bay")
        self.assertEqual(by_name["ein03"].host, "kte")
        self.assertIsNone(by_name["tng00"].host)
        self.assertEqual(by_name["tng00"].xpr, b"")
        self.assertIn("Tengu", by_name["tng00"].notes)

    def test_source_iterator_separation_accepts_non_doa2u_source(self):
        """A future DOA4 source only needs to yield SourceCostume objects."""
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            doa4_like = iter([
                ic.SourceCostume(name="hyt00", fighter="hyt", host="nin", xpr=b"h0", cat=b"c0"),
                ic.SourceCostume(name="bra01", fighter="bra", host="sui", xpr=b"b1", cat=b"c1"),
                ic.SourceCostume(name="alp00", fighter="alp", host=None, notes="Alpha-152 has no DOA3 fighter"),
            ])
            summary = ic.install_costume_source(
                doa4_like,
                saves,
                source_tag="doa4",
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertEqual(summary.installed, [("hyt00", "nin70"), ("bra01", "sui71")])
            self.assertEqual(summary.not_portable, [("alp00", "Alpha-152 has no DOA3 fighter")])
            self.assertTrue((saves / "nin70.xpr").is_file())
            self.assertTrue((saves / "sui71.cat").is_file())


class FullCharacterAndSlotTests(unittest.TestCase):
    def test_full_character_list_respects_64_slot_limit_and_reports_left_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            # Fill 62 of Kasumi's 64 slots: 2 Booster + 60 mod costumes (including kas50).
            write_pair(saves, "kasA0")
            write_pair(saves, "kasA1")
            for n in range(60):
                write_pair(saves, f"kas{n:02d}", xpr=f"player-{n}".encode(), cat=b"pc")

            offered = [
                ic.SourceCostume(name=f"kas{i:02d}", fighter="kas", host="kas", xpr=f"x{i}".encode(), cat=b"c")
                for i in range(5)
            ]
            summary = ic.install_costume_source(
                offered,
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )

            self.assertEqual(len(summary.installed), 2)
            self.assertEqual(len(summary.left_out), 3)
            self.assertEqual([item[0] for item in summary.left_out], ["kas02", "kas03", "kas04"])
            self.assertEqual(summary.room_before["kas"], 2)
            self.assertEqual(summary.room_after["kas"], 0)
            # Existing player file at kas50 must never be overwritten.
            self.assertEqual((saves / "kas50.xpr").read_bytes(), b"player-50")
            # Total distinct costumes for kas must stay capped at 64.
            total_xprs = [p for p in saves.glob("kas*.xpr")]
            self.assertEqual(len(total_xprs), 64)

    def test_completely_full_character_installs_none_and_reports_all_left_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            for n in range(64):
                write_pair(saves, f"aya{n:02d}")
            offered = [
                ic.SourceCostume(name="aya00", fighter="aya", host="aya", xpr=b"x", cat=b"c"),
                ic.SourceCostume(name="aya01", fighter="aya", host="aya", xpr=b"x", cat=b"c"),
            ]
            summary = ic.install_costume_source(
                offered,
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertEqual(summary.installed, [])
            self.assertEqual([item[0] for item in summary.left_out], ["aya00", "aya01"])
            self.assertEqual(len(list(saves.glob("aya*.xpr"))), 64)

    def test_rerun_when_at_64_updates_owned_costumes_in_place(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            for n in range(62):
                write_pair(saves, f"kas{n:02d}")
            offered = [
                ic.SourceCostume(name="kas00", fighter="kas", host="kas", xpr=b"k0", cat=b"c0"),
                ic.SourceCostume(name="kas01", fighter="kas", host="kas", xpr=b"k1", cat=b"c1"),
            ]
            first = ic.install_costume_source(
                offered, saves, base_loader=fake_base_loader, converter=fake_converter_v1,
                jobs=1, emit=lambda _line: None,
            )
            self.assertEqual(len(first.installed), 2)
            self.assertEqual(len(list(saves.glob("kas*.xpr"))), 64)

            second = ic.install_costume_source(
                offered, saves, base_loader=fake_base_loader, converter=fake_converter_v2,
                jobs=1, emit=lambda _line: None,
            )
            self.assertEqual(len(second.updated), 2)
            self.assertEqual(second.left_out, [])
            self.assertEqual(len(list(saves.glob("kas*.xpr"))), 64)


class RecordLifecycleTests(unittest.TestCase):
    def _sample_costumes(self) -> list[ic.SourceCostume]:
        return [
            ic.SourceCostume(name="kas00", fighter="kas", host="kas", xpr=b"k0", cat=b"kc0"),
            ic.SourceCostume(name="hel01", fighter="hel", host="hik", xpr=b"h1", cat=b"hc1"),
            ic.SourceCostume(name="tng00", fighter="tng", host=None, notes="Tengu has no DOA3 fighter"),
        ]

    def test_damaged_record_stops_instead_of_installing_twice(self):
        for damaged in ("{", "[]"):
            with self.subTest(damaged), tempfile.TemporaryDirectory() as tmp:
                saves = Path(tmp)
                (saves / ic.RECORD_FILENAME).write_text(damaged, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "damaged"):
                    ic.install_costume_source(
                        self._sample_costumes(), saves, base_loader=fake_base_loader,
                        converter=fake_converter_v1, jobs=1, emit=lambda _line: None,
                    )
                self.assertEqual([path.name for path in saves.iterdir()], [ic.RECORD_FILENAME])

    def test_a_record_that_names_a_file_elsewhere_stops_the_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            record = Path(tmp) / ic.RECORD_FILENAME
            for target in ("../../kas50", "C:kas50", "DOA3SAVE", None):
                record.write_text(json.dumps({"entries": {"doa2u:kas00": {"target": target}}}), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "no costume name"):
                    ic.remove_installed_costumes(Path(tmp), emit=lambda _line: None)

    def test_rerun_updates_only_importer_owned_files_in_place(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            write_pair(saves, "kasA0", xpr=b"booster-xpr", cat=b"booster-cat")
            write_pair(saves, "kas17", xpr=b"mod-xpr", cat=b"mod-cat")

            first = ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertEqual(first.installed, [("kas00", "kas50"), ("hel01", "hik51")])
            self.assertTrue((saves / "kas50.xpr").read_bytes().startswith(b"V1-XPR:"))

            second = ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v2,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertEqual(second.installed, [])
            self.assertEqual(second.updated, [("kas00", "kas50"), ("hel01", "hik51")])
            self.assertTrue((saves / "kas50.xpr").read_bytes().startswith(b"V2-XPR:"))
            self.assertTrue((saves / "hik51.cat").read_bytes().startswith(b"V2-CAT:"))
            # Player's own Booster and mod files stay untouched.
            self.assertEqual((saves / "kasA0.xpr").read_bytes(), b"booster-xpr")
            self.assertEqual((saves / "kas17.xpr").read_bytes(), b"mod-xpr")

    def test_remove_deletes_only_recorded_files_and_keeps_player_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            write_pair(saves, "kasA0", xpr=b"booster-xpr", cat=b"booster-cat")
            (saves / "DOA3SAVE.DAT").write_bytes(b"save-data")

            ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertTrue((saves / ic.RECORD_FILENAME).is_file())

            removed = ic.remove_installed_costumes(saves, emit=lambda _line: None)
            self.assertEqual(sorted(removed.removed), [("hel01", "hik51"), ("kas00", "kas50")])
            self.assertFalse((saves / "kas50.xpr").exists())
            self.assertFalse((saves / "kas50.cat").exists())
            self.assertFalse((saves / "hik51.xpr").exists())
            self.assertFalse((saves / "hik51.cat").exists())
            self.assertFalse((saves / ic.RECORD_FILENAME).exists())
            # Player files remain intact.
            self.assertEqual((saves / "kasA0.xpr").read_bytes(), b"booster-xpr")
            self.assertEqual((saves / "DOA3SAVE.DAT").read_bytes(), b"save-data")

    def test_remove_after_a_killed_update_removes_the_costume(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp)
            ic.install_costume_source(self._sample_costumes(), saves, base_loader=fake_base_loader,
                                      converter=fake_converter_v1, jobs=1, emit=lambda _line: None)
            # The update had renamed its .xpr and not its .cat.
            os.replace(saves / "kas50.xpr", saves / "kas50.xpr.bak.tmp")
            (saves / "kas50.xpr").write_bytes(b"new")
            (saves / "kas50.cat.tmp").write_bytes(b"new cat")
            removed = ic.remove_installed_costumes(saves, emit=lambda _line: None)
            self.assertEqual(removed.left_edited, [])
            self.assertEqual(list(saves.iterdir()), [])

    def test_player_edited_file_is_left_alone_on_rerun_and_remove(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            # Player edits kas50.xpr.
            (saves / "kas50.xpr").write_bytes(b"my-custom-edit")

            rerun = ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v2,
                jobs=1,
                emit=lambda _line: None,
            )
            self.assertEqual(rerun.skipped_edited, [("kas00", "kas50")])
            self.assertEqual(rerun.updated, [("hel01", "hik51")])
            self.assertEqual((saves / "kas50.xpr").read_bytes(), b"my-custom-edit")
            self.assertTrue((saves / "hik51.xpr").read_bytes().startswith(b"V2-XPR:"))

            removed = ic.remove_installed_costumes(saves, emit=lambda _line: None)
            self.assertEqual(removed.left_edited, [("kas00", "kas50")])
            self.assertEqual(removed.removed, [("hel01", "hik51")])
            self.assertEqual((saves / "kas50.xpr").read_bytes(), b"my-custom-edit")
            self.assertTrue((saves / "kas50.cat").is_file())
            self.assertFalse((saves / "hik51.xpr").exists())

    def test_deleted_costume_stays_deleted_on_rerun(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            ic.install_costume_source(
                self._sample_costumes(),
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )
            # Player deletes kas50.
            (saves / "kas50.xpr").unlink()
            (saves / "kas50.cat").unlink()

            for _attempt in range(2):
                rerun = ic.install_costume_source(
                    self._sample_costumes(),
                    saves,
                    base_loader=fake_base_loader,
                    converter=fake_converter_v2,
                    jobs=1,
                    emit=lambda _line: None,
                )
                self.assertEqual(rerun.skipped_deleted, [("kas00", "kas50")])
                self.assertEqual(rerun.updated, [("hel01", "hik51")])
                self.assertFalse((saves / "kas50.xpr").exists())
                self.assertFalse((saves / "kas50.cat").exists())


class AtomicityAndFailureTests(unittest.TestCase):
    def test_interrupted_write_during_second_temp_leaves_no_half_costume(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            real_write_temp = ic._write_temp
            calls = 0

            def fail_second_write(path: Path, data: bytes) -> None:
                nonlocal calls
                calls += 1
                if calls == 2:
                    raise OSError("simulated disk full during .cat write")
                real_write_temp(path, data)

            with mock.patch.object(ic, "_write_temp", side_effect=fail_second_write):
                with self.assertRaises(OSError):
                    ic.write_costume_pair(saves, "kas50", b"xpr-data", b"cat-data")

            self.assertEqual(list(saves.iterdir()), [])

    def test_interrupted_write_during_second_rename_rolls_back_new_and_update(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            real_replace = os.replace

            # New costume: fail on the second os.replace (cat rename).
            calls = 0
            def fail_second_replace(src, dst):
                nonlocal calls
                calls += 1
                if calls == 2:
                    raise OSError("simulated interruption between renames")
                return real_replace(src, dst)

            with mock.patch.object(ic.os, "replace", side_effect=fail_second_replace):
                with self.assertRaises(OSError):
                    ic.write_costume_pair(saves, "kas50", b"new-xpr", b"new-cat")
            self.assertEqual(list(saves.iterdir()), [], "new costume must roll back completely")

            # Existing costume update: fail on the second os.replace, restoring original pair.
            write_pair(saves, "kas50", xpr=b"old-xpr", cat=b"old-cat")
            calls = 0
            with mock.patch.object(ic.os, "replace", side_effect=fail_second_replace):
                with self.assertRaises(OSError):
                    ic.write_costume_pair(saves, "kas50", b"new-xpr", b"new-cat")
            self.assertEqual((saves / "kas50.xpr").read_bytes(), b"old-xpr")
            self.assertEqual((saves / "kas50.cat").read_bytes(), b"old-cat")
            self.assertEqual(sorted(p.name for p in saves.iterdir()), ["kas50.cat", "kas50.xpr"])

            # The undo fails as well: the next run finds what it needs to finish it.
            calls = 0
            def fail_from_second_replace(src, dst):
                nonlocal calls
                calls += 1
                if calls >= 2:
                    raise OSError("the .xpr is locked")
                return real_replace(src, dst)

            with mock.patch.object(ic.os, "replace", side_effect=fail_from_second_replace):
                with self.assertRaises(OSError):
                    ic.write_costume_pair(saves, "kas50", b"new-xpr", b"new-cat")
            ic._cleanup_stale_temps(saves)
            self.assertEqual({path.name: path.read_bytes() for path in saves.iterdir()},
                             {"kas50.xpr": b"old-xpr", "kas50.cat": b"old-cat"})

    def test_a_brief_lock_does_not_stop_an_install(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp)
            real_replace, locks = os.replace, iter([PermissionError("scanned"), None, None])
            def locked_once(src, dst):
                if (error := next(locks)) is not None:
                    raise error
                return real_replace(src, dst)

            with mock.patch.object(ic.os, "replace", side_effect=locked_once), mock.patch.object(ic.time, "sleep"):
                ic.write_costume_pair(saves, "kas50", b"xpr", b"cat")
            self.assertEqual(sorted(path.name for path in saves.iterdir()), ["kas50.cat", "kas50.xpr"])

    def test_a_run_killed_between_the_renames_is_undone(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp)
            # An update: the new .xpr is in place, the new .cat is not.
            write_pair(saves, "kas50", xpr=b"new", cat=b"old cat")
            (saves / "kas50.xpr.bak.tmp").write_bytes(b"old")
            (saves / "kas50.cat.tmp").write_bytes(b"new cat")
            # An install at the same point, and one that had renamed nothing.
            (saves / "kas51.xpr").write_bytes(b"new")
            (saves / "kas51.cat.tmp").write_bytes(b"new cat")
            write_pair(saves, "kas52", xpr=b"old", cat=b"old cat")
            for part in ("xpr", "xpr.bak", "cat"):
                (saves / f"kas52.{part}.tmp").write_bytes(b"half")
            ic._cleanup_stale_temps(saves)
            self.assertEqual({path.name: path.read_bytes() for path in saves.iterdir()}, {
                "kas50.xpr": b"old", "kas50.cat": b"old cat", "kas52.xpr": b"old", "kas52.cat": b"old cat"})

    def test_the_record_knows_each_costume_as_soon_as_it_is_installed(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp)
            known = []

            def emit(line):
                if "(installed)" in line:
                    known.append(len(ic.load_record(saves / ic.RECORD_FILENAME)))
            ic.install_costume_source(
                [ic.SourceCostume(name=f"kas0{n}", fighter="kas", host="kas", xpr=b"x", cat=b"c") for n in range(3)],
                saves, base_loader=fake_base_loader, converter=fake_converter_v1, jobs=1, emit=emit)
            self.assertEqual(known, [1, 2, 3])

    def test_one_failing_costume_does_not_stop_the_rest_and_reports_reason(self):
        with tempfile.TemporaryDirectory() as tmp:
            saves = Path(tmp) / "saves"
            costumes = [
                ic.SourceCostume(name="kas00", fighter="kas", host="kas", xpr=b"ok0", cat=b"c0"),
                ic.SourceCostume(name="aya01", fighter="aya", host="aya", xpr=b"FAIL-ME", cat=b"c1"),
                ic.SourceCostume(name="ein02", fighter="ein", host="kte", xpr=b"ok2", cat=b"c2"),
                ic.SourceCostume(name="tng00", fighter="tng", host=None, notes="Tengu has no DOA3 fighter"),
            ]
            # Run with jobs=2 to exercise ProcessPoolExecutor with a picklable converter.
            summary = ic.install_costume_source(
                costumes,
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_one_fails,
                jobs=2,
                emit=lambda _line: None,
            )
            self.assertEqual(sorted(summary.installed), [("ein02", "kte52"), ("kas00", "kas50")])
            self.assertEqual(summary.failed, [("aya01", "synthetic mesh limit exceeded")])
            self.assertEqual(summary.not_portable, [("tng00", "Tengu has no DOA3 fighter")])
            self.assertTrue((saves / "kas50.xpr").is_file())
            self.assertTrue((saves / "kte52.cat").is_file())
            self.assertFalse((saves / "aya51.xpr").exists())
            self.assertFalse((saves / "aya51.cat").exists())
            # Record lists only the two installed costumes.
            saved_records = ic.load_record(saves / ic.RECORD_FILENAME)
            self.assertEqual(sorted(saved_records), ["doa2u:ein02", "doa2u:kas00"])


class CliTests(unittest.TestCase):
    def test_cli_dry_run_and_nonzero_exit_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            disc = make_doa2u_disc(
                root / "doa2u",
                {
                    "kas00": (b"k0", b"kc0"),
                    "hel01": (b"h1", b"hc1"),
                    "tng00": (b"t0", b"tc0"),
                },
            )
            saves = root / "saves"
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = ic.main([
                    "--doa2u", str(disc),
                    "--version", "USA 3.0",
                    "--saves-dir", str(saves),
                    "--dry-run",
                ])
            text = out.getvalue()
            self.assertEqual(code, 0)
            self.assertFalse(saves.exists(), "--dry-run must not create files")
            self.assertIn("kas00 -> kas50", text)
            self.assertIn("hel01 -> hik51", text)
            self.assertIn("tng00 -> not portable", text)
            self.assertIn("Would install: 2", text)
            self.assertIn("Not portable: 1", text)

            # A failing costume in CLI returns non-zero exit code.
            out2 = io.StringIO()
            with mock.patch.object(ic, "load_doa3_bases", side_effect=lambda _d, hosts, jp=None: fake_base_loader(hosts)), \
                    mock.patch.object(ic, "convert_doa2u_pair", side_effect=doa2u_costume.CostumeError("boom")), \
                    contextlib.redirect_stdout(out2):
                code2 = ic.main([
                    "--doa2u", str(disc),
                    "--only", "kas00",
                    "--version", "USA 3.0",
                    "--saves-dir", str(saves),
                    "--jobs", "1",
                ])
            self.assertEqual(code2, 1)
            self.assertIn("boom", out2.getvalue())

    def test_cli_remove_only_and_unknown_only_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            disc = make_doa2u_disc(
                root / "doa2u",
                {
                    "kas00": (b"k0", b"kc0"),
                    "hel01": (b"h1", b"hc1"),
                },
            )
            saves = root / "saves"
            ic.install_costume_source(
                [
                    ic.SourceCostume(name="kas00", fighter="kas", host="kas", xpr=b"k0", cat=b"kc0"),
                    ic.SourceCostume(name="hel01", fighter="hel", host="hik", xpr=b"h1", cat=b"hc1"),
                ],
                saves,
                base_loader=fake_base_loader,
                converter=fake_converter_v1,
                jobs=1,
                emit=lambda _line: None,
            )

            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = ic.main([
                    "--remove",
                    "--only", "kas00",
                    "--version", "USA 3.0",
                    "--saves-dir", str(saves),
                ])
            self.assertEqual(code, 0)
            self.assertFalse((saves / "kas50.xpr").exists())
            self.assertTrue((saves / "hik51.xpr").is_file())
            self.assertEqual(list(ic.load_record(saves / ic.RECORD_FILENAME)), ["doa2u:hel01"])

            out_missing = io.StringIO()
            with contextlib.redirect_stdout(out_missing):
                code_missing = ic.main([
                    "--doa2u", str(disc),
                    "--only", "kas99",
                    "--version", "USA 3.0",
                    "--saves-dir", str(saves),
                    "--dry-run",
                ])
            self.assertEqual(code_missing, 1)
            self.assertIn("not found on source disc", out_missing.getvalue())

    def _run(self, *arguments) -> tuple[int, str]:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = ic.main([str(argument) for argument in arguments])
        return code, out.getvalue()

    def test_cli_doa4_beside_doa2u_and_a_players_costume(self):
        broken = {"aya00": KeyError("Hie"), "bas00": IndexError("index out of range"), "hel00": struct.error("short"),
                  "ein00": RecursionError("too deep"), "gen00": ValueError("bad mesh")}
        converted = []

        def convert(name, *_files_and_rig):
            converted.append(name)
            if name in broken:
                raise broken[name]
            return b"DOA4:" + name.encode(), b"cat"

        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(doa4_format, "require_numpy"), \
                mock.patch.object(ic, "load_doa3_bases", side_effect=lambda _d, hosts, jp=None: fake_base_loader(hosts)), \
                mock.patch.object(ic, "convert_doa2u_pair", side_effect=fake_converter_v1), \
                mock.patch.object(doa4_costume, "load_stock_rig", return_value=None), \
                mock.patch.object(doa4_costume, "convert_doa4_costume", side_effect=convert):
            root = Path(tmp)
            saves = root / "saves"
            target = ("--version", "USA 3.0", "--saves-dir", saves)
            doa2u = ("--doa2u", make_doa2u_disc(root / "doa2u", {"kas00": (b"k0", b"kc0")}))
            doa4 = (*doa2u, "--doa4", make_doa4_disc(root / "doa4", ["kas00", "kas01", "tng00", *broken]))

            code, text = self._run(*doa4, *target, "--dry-run")
            self.assertEqual(code, 0)
            self.assertIn("kas00 -> kas70 (install)", text)
            self.assertIn("Tengu has no DOA3 fighter", text)
            self.assertFalse(saves.exists())
            self.assertEqual(converted, [], "--dry-run must not convert")

            write_pair(saves, "kas05", xpr=b"player", cat=b"player")
            self.assertEqual(self._run(*doa2u, *target, "--jobs", "1")[0], 0)
            code, text = self._run(*doa4, *target, "--jobs", "1")
            self.assertEqual(code, 1)
            self.assertIn("Installed: 2", text)
            self.assertIn("Failed: 5", text)
            for line in ("- aya00: malformed costume: KeyError('Hie')", "- bas00: malformed costume: IndexError(",
                         "- hel00: malformed costume: ", "- ein00: too deep", "- gen00: bad mesh"):
                self.assertIn(line, text)
            self.assertTrue((saves / "kas70.xpr").read_bytes().startswith(b"V1-XPR:DOA4:kas00"))

            # What the player deleted is not converted again.
            for kind in ("xpr", "cat"):
                (saves / f"kas71.{kind}").unlink()
            converted.clear()
            self._run(*doa4, *target, "--jobs", "1", "--only", "kas00", "kas01")
            self.assertEqual(converted, ["kas00"])

            code, _text = self._run("--remove", "--only", "doa4:kas00", *target)
            self.assertEqual(code, 0)
            self.assertEqual(sorted(path.name for path in saves.glob("*.xpr")), ["kas05.xpr", "kas50.xpr"])
            self.assertIn("doa2u:kas00", ic.load_record(saves / ic.RECORD_FILENAME))
            self._run("--remove", "--only", "KAS00", *target)
            self.assertEqual(sorted(path.name for path in saves.glob("*.xpr")), ["kas05.xpr"])

            for disc in (doa2u, doa4[2:]):
                with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                    self._run("--remove", *disc, *target)

    def test_resolve_target_versions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "private" / "play-disc-jp").mkdir(parents=True)
            (root / "private" / "play-disc-pp").mkdir(parents=True)
            (root / "private" / "launcher.json").write_text(
                json.dumps({"version": "DOA3++ 1.49"}), encoding="utf-8"
            )
            info, play_dir, saves_dir = ic.resolve_target(root=root)
            self.assertEqual(info["name"], "DOA3++")
            self.assertEqual(play_dir, root / "private" / "play-disc-pp")
            self.assertEqual(saves_dir.name, "54430000")

            info_jp, play_jp, saves_jp = ic.resolve_target("Japan 3.1", root=root)
            self.assertEqual(info_jp["name"], "Japan 3.1")
            self.assertEqual(play_jp, root / "private" / "play-disc-jp")
            self.assertEqual(saves_jp.name, "54430001")

            with self.assertRaises(ValueError):
                ic.resolve_target("Europe 3.2", root=root)


if __name__ == "__main__":
    unittest.main()
