# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the DOA3 runner from a user-owned ISO or extracted disc folder."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import filecmp
import gzip
import hashlib
import http.client
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import uuid
import zipfile

from build_prerequisites import (ensure_windows_sdl3_cache, find_windows_sdl3_cache,
                                 prefetch_cmake_downloads)
from disc_source import Xdvdfs
from extract_iso import check_path, extract, run_logged, sha256

ROOT = Path(__file__).resolve().parents[1]
LIFTER = ROOT / "tools" / "xboxrecomp"
CAPSTONE = "5.0.7"
# Windows builds with llvm-mingw's Clang and mingw32-make, pinned the same as
# doaxbv-re and doa2u-re, and Kitware's CMake; each is fetched on first use.
WINDOWS_TOOLS = [
    ("llvm-mingw-20261006", "clang.exe",
     "https://github.com/mstorsjo/llvm-mingw/releases/download/20261006/llvm-mingw-20261006-ucrt-x86_64.zip",
     "317492c456aa27ee607a5919f1d2d38dcdc1112516a24d0bf4b00d078f52d17a"),
    ("cmake-4.4.5", "cmake.exe",
     "https://github.com/Kitware/CMake/releases/download/v4.4.5/cmake-4.4.5-windows-x86_64.zip",
     "326c826486d46a23cf9d5a1c9ee3a567d427bdd02c4a34071937a2a675cff004"),
]
# The discs the build accepts, by default.xbe SHA-256: Japan 3.1 is the main
# build, USA 3.0 is still accepted, Europe 3.2 is in bring-up. "program" is
# the generated program the runtime was validated against; changing the
# lifter pin, the recipe's JSON or its forwards file changes it, so regenerate
# locally and update it with them.
# Each version keeps its own extraction and play folder (saves), by suffix.
VERSIONS = {
    "469cb086048020d04fbc45b05fd5c470b479f06013d77d736c0ea11df5de85df": dict(
        name="Japan 3.1", recipe="doa3-jp", forwards="program_forwards_jp.c", jp=True, eur=False, suffix="-jp",
        movies=19,
        program="c000937f1517b460065762ab801555f4ea912dac2da6170d598c60188db66d9a", ebp=0),
    "e523dd15d0765899a43a1824c023e0219d129e9a8b41e8213e4e645755d2bfa3": dict(
        name="USA 3.0", recipe="doa3", forwards="program_forwards.c", jp=False, eur=False, suffix="",
        movies=18,
        program="a97e8149c45c0e94991c3b16278b0a00f1adc3ecc4403cd7a828f1ed2ad9eaba", ebp=0),
    "2d1b63b072fdefcd97174afeb28a111ce9443633f3f2a12122a8dea3fca037ab": dict(
        name="Europe 3.2", recipe="doa3-eur", forwards="program_forwards_eur.c", jp=True, eur=True,
        suffix="-eur", movies=19,
        program="969dabb195e839e1c908e73dd00fa459ea93202149b264fe37e16ef243a2b32d", ebp=0),
    # DOA3++ is a mod of the Japan XBE with the same layout, saving under its own title ID.
    "18684a439c6ced33f9e84b3647f7d7d5321595b209381b8080c6f228e4f89b60": dict(
        name="DOA3++ 1.49", recipe="doa3-jp", forwards="program_forwards_jp.c", jp=True, eur=False, pp=True,
        suffix="-pp", title="54430000", movies=19,
        program="abc4d2b5a83c02796d2a595edaa686afd5852f3296a675605e37193730dee3d2", ebp=0),
}
# Core files every full DOA3 disc holds beside its .sfd movies and .aix audio.
REQUIRED_DISC_FILES = ("loadfile.afs", "bgm.afs", "voice.afs", "dsstdfx.bin")
# A movie cut to this size holds no picture. The runtime ends the stream there
# (kernel_file.c), so the game skips it. A missing movie file stalls the game instead.
MOVIE_STUB = 0x2000
# Mod costume packs, fetched from their authors' MediaFire links at build time;
# the repository ships none, since each costume is the game's own model edited.
# Gultigargar allowed the port to bundle theirs. Name, MediaFire page, SHA-256.
COSTUME_PACKS = [
    ("Gultigargar's", "https://www.mediafire.com/file/67i91pv9b5pp1m2/",
     "801935aa629912fcf8d344a763dad7bb0671fe56ce462d2809f074ebec2da045"),
    ("usagiZ's", "https://www.mediafire.com/file/edr7w004jghne10/",
     "e5a771fb06b801b25c31ca645341d632e19b6edf37280456639af87e157428b4"),
]
# Save-folder costumes each character's select menu shows. The port's scan keeps
# a character's first 64 names in folder order (costume IDs 0x40 to 0x7f), and the
# menu pages through them 9 rows at a time (recomp-runtime/costume_pages_adapter.c).
# Folder order puts the packs' kas17 before the Booster Disc's kasA0, so filling
# past this room would hide Booster costumes.
COSTUME_SLOTS = dict.fromkeys(("zac", "kte", "kas", "tin", "jan", "ryu", "gen", "hik", "bay", "bas",
                               "lei", "aya", "sam", "nin", "kor", "sui", "gok"), 64)
# Booster Disc names (kasA0) and the packs' (kas17); variants like aya07-nobow are not loaded.
COSTUME_NAME = re.compile(r"[a-z]{3}(?:[0-9]{2}|A[0-9])")


def use_windows_newlines(generated):
    """PROGRAM_SHA256 authenticates the lifter's Windows output, which Python
    writes with CRLF line endings; other hosts write LF, so match those bytes."""
    if sys.platform == "win32":
        return
    for path in generated.iterdir():
        if path.is_file():
            data = path.read_bytes()
            converted = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            # A later build may reuse this program folder, so an unchanged file keeps its time.
            if converted != data:
                path.write_bytes(converted)


def rename_retrying(source, target):
    """Antivirus scans of freshly written files can briefly lock a folder against renaming."""
    for attempt in range(31):  # 30 one-second waits
        try:
            return source.rename(target)
        except PermissionError:
            if attempt == 30:
                raise
            time.sleep(1)


_STUB_DEF_RE = re.compile(r"void[ \t\r\n]+(sub_[0-9A-Fa-f]+)[ \t\r\n]*\([ \t\r\n]*void[ \t\r\n]*\)")
_STUB_REF_RE = re.compile(r"(sub_[0-9A-Fa-f]+)[ \t\r\n]*[(),]")
_STUB_HAND_REF_RE = re.compile(r"(sub_[0-9A-Fa-f]+)[ \t\r\n]*\(")
_STUB_HAND_EXCLUDE_RE = re.compile(r"_test\.(c|cpp)$|runtime_public_fixture\.c$")


def _program_stub_scan_key(manifest_sha256, forwards_name, rules, hand_sources):
    text = f"{manifest_sha256.lower()}\n{forwards_name}\n{sha256(rules)}\n"
    text += "".join(f"{path.name}:{sha256(path)}\n" for path in hand_sources)
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def prepare_program_stubs(generated, build_dir, manifest_sha256, forwards_name="program_forwards.c"):
    """Pre-compute <build_dir>/recomp_program_missing.c + its CMake stamp in Python.

    CMake's regex engine is slow over large generated C chunks on a cold configure;
    matching its exact stamp format lets CMake reuse the verified stubs immediately.
    """
    runtime_dir = ROOT / "recomp-runtime"
    rules = runtime_dir / "CMakeLists.txt"
    if not rules.is_file():
        return
    chunks = sorted(generated.glob("recomp_[0-9][0-9][0-9][0-9].c"))
    dispatch = generated / "recomp_dispatch.c"
    if not chunks or not dispatch.is_file():
        return
    hand_sources = sorted(
        (path for path in (*runtime_dir.glob("*.c"), *runtime_dir.glob("*.cpp"))
         if not _STUB_HAND_EXCLUDE_RE.search(path.name)),
        key=lambda path: path.name,
    )
    build_dir = Path(build_dir)
    missing_source = build_dir / "recomp_program_missing.c"
    stamp_path = build_dir / "recomp_program_missing.c.stamp"
    scan_key = _program_stub_scan_key(manifest_sha256, forwards_name, rules, hand_sources)
    if stamp_path.is_file() and missing_source.is_file():
        try:
            if stamp_path.read_text(encoding="utf-8").strip() == f"{scan_key} {sha256(missing_source)}":
                return
        except OSError:
            pass

    def scan_generated(path):
        text = path.read_text(encoding="utf-8", errors="replace")
        return set(_STUB_DEF_RE.findall(text)), set(_STUB_REF_RE.findall(text))

    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as pool:
        scanned = list(pool.map(scan_generated, [*chunks, dispatch]))
    defined = set()
    referenced = set()
    for defs, refs in scanned:
        defined.update(defs)
        referenced.update(refs)
    for adapter in ("program_adapters.c", forwards_name):
        adapter_path = runtime_dir / adapter
        if adapter_path.is_file():
            defined.update(_STUB_DEF_RE.findall(adapter_path.read_text(encoding="utf-8", errors="replace")))
    for hand_path in hand_sources:
        referenced.update(_STUB_HAND_REF_RE.findall(hand_path.read_text(encoding="utf-8", errors="replace")))

    missing = sorted(referenced - defined)
    build_dir.mkdir(parents=True, exist_ok=True)
    lines = [
        "#include <stdint.h>\n",
        "void recomp_program_missing(uint32_t);\n",
        *(f"void {sym}(void) {{ recomp_program_missing(0x{sym[4:12]}u); }}\n" for sym in missing),
    ]
    missing_source.write_text("".join(lines), encoding="utf-8", newline="\n")
    stamp_path.write_text(f"{scan_key} {sha256(missing_source)}", encoding="utf-8", newline="\n")


def stage_xbe_from_iso(iso):
    """Extract and authenticate only default.xbe from an Xbox ISO via Xdvdfs.

    Writes a fixed filename into a private temp directory so image-provided names
    are never touched before extract-xiso listing validation. Returns
    (xbe_path, version, temp_dir) or (None, None, None).
    """
    if not iso.is_file():
        return None, None, None
    try:
        xdvdfs = Xdvdfs(str(iso))
    except (OSError, ValueError, struct.error):
        return None, None, None
    stage_dir = None
    try:
        name = next((n for n in xdvdfs.list("") if n.casefold() == "default.xbe"), None)
        if name is None:
            return None, None, None
        data = xdvdfs.read(name)
        if not data:
            return None, None, None
        version = VERSIONS.get(hashlib.sha256(data).hexdigest())
        if version is None:
            return None, None, None
        private = ROOT / "private"
        if any(p.is_symlink() or getattr(p, "is_junction", lambda: False)()
               for p in (private, *private.parents)):
            return None, None, None
        private.mkdir(parents=True, exist_ok=True)
        stage_dir = tempfile.TemporaryDirectory(prefix="xbe-stage-", dir=private, ignore_cleanup_errors=True)
        staged_xbe = Path(stage_dir.name) / "default.xbe"
        staged_xbe.write_bytes(data)
        return staged_xbe.resolve(), version, stage_dir
    except (OSError, ValueError, struct.error):
        if stage_dir is not None:
            stage_dir.cleanup()
        return None, None, None
    finally:
        xdvdfs.close()


def _costume_pack_cache_dir():
    return ROOT / "private" / "costume-pack-cache"


def _prefetch_costume_packs(play):
    """Download missing mod costume packs concurrently in the background during build()."""
    try:
        record = ROOT / "private" / play / ".recomp-storage" / "costume-packs.txt"
        done = set(record.read_text(encoding="utf-8").splitlines()) if record.is_file() else set()
        cache = _costume_pack_cache_dir()
        pending = []
        for index, (_name, page, expected) in enumerate(COSTUME_PACKS):
            if page in done:
                continue
            cached = cache / f"{index}.download"
            if cached.is_file() and sha256(cached) == expected:
                continue
            pending.append((index, page, expected))
        if not pending:
            return
        cache.mkdir(parents=True, exist_ok=True)

        def fetch_one(item):
            index, page, expected = item
            dest = cache / f"{index}.download"
            partial = dest.with_name(f"{dest.name}.part-{os.getpid()}")
            partial.unlink(missing_ok=True)
            try:
                download_mediafire(page, partial)
                if sha256(partial) != expected:
                    return
                os.replace(partial, dest)
            except (OSError, ValueError, http.client.HTTPException):
                pass  # install_costumes() retries and prints the skip notice
            finally:
                partial.unlink(missing_ok=True)

        with ThreadPoolExecutor(max_workers=len(pending)) as pool:
            list(pool.map(fetch_one, pending))
    except Exception:
        pass  # best-effort prefetch must never fail or mask a build error


def program_manifest(generated):
    chunks = sorted(generated.glob("recomp_[0-9][0-9][0-9][0-9].c"))
    members = chunks + [generated / "recomp_dispatch.c", generated / "recomp_funcs.h"]
    manifest = "".join(f"{p.name}\t{p.stat().st_size}\t{sha256(p)}\n" for p in members)
    ebp = sum(p.read_text(encoding="utf-8").count("\n    uint32_t ebp;\n")
              for p in members if p.suffix == ".c")
    return hashlib.sha256(manifest.encode("utf-8")).hexdigest(), ebp


def lifter_revision():
    """The pinned lifter's commit: its checkout's, or the pin a release ZIP records.
    A checkout with changes is marked, so an edited lifter is not reused."""
    if not (LIFTER / ".git").exists():
        # A release ZIP ships the pinned lifter as plain files, without Git.
        manifest = json.loads((ROOT / "public-export.json").read_text(encoding="utf-8"))
        return next(link["commit"] for link in manifest["gitlinks"] if link["path"] == "tools/xboxrecomp")
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=LIFTER, text=True).strip()
    if subprocess.check_output(["git", "status", "--porcelain"], cwd=LIFTER, text=True).strip():
        digest = hashlib.sha256(subprocess.check_output(["git", "diff", "HEAD"], cwd=LIFTER))
        # git diff leaves out new files, so hash their names and contents too.
        untracked = subprocess.check_output(["git", "ls-files", "--others", "--exclude-standard", "-z"],
                                            cwd=LIFTER)
        for name in sorted(filter(None, untracked.split(b"\0"))):
            digest.update(name + b"\0" + (LIFTER / name.decode()).read_bytes())
        revision += "+" + digest.hexdigest()[:12]
    return revision


def program_recipe(xbe, functions_bytes, recipe_dir, forwards):
    """What the generated program comes from: the disc's executable, the lifter
    and Capstone that lift it, the recipe's function list and manual functions,
    and the forwards file the lift leaves out."""
    return dict(xbe_sha256=sha256(xbe), lifter_commit=lifter_revision(), capstone=CAPSTONE,
                functions_sha256=hashlib.sha256(functions_bytes).hexdigest(),
                manual_functions_sha256=sha256(recipe_dir / "manual_functions.json"),
                forwards_sha256=sha256(forwards))


def reusable_program(folders, recipe, validated):
    """The existing program folder whose receipt says its generated program came
    from this exact recipe, is unchanged, and is the validated one: lifting again
    would write the same files and takes minutes. None when no folder matches."""
    for folder in sorted(folders, key=lambda path: path.stat().st_mtime, reverse=True):
        try:
            receipt = json.loads((folder / "receipt.json").read_text(encoding="utf-8"))
            manifest = program_manifest(folder / "generated")
        except (OSError, ValueError):
            continue
        if (isinstance(receipt, dict) and receipt.get("recipe") == recipe
                and manifest == (receipt.get("manifest_sha256"), receipt.get("ebp_count"))
                and manifest == tuple(validated)):
            return folder
    return None


def movies_cut(disc):
    return any(movie.stat().st_size == MOVIE_STUB for movie in disc.glob("*.sfd"))


def disc_version(disc):
    """The disc's default.xbe (any case) and its entry in VERSIONS."""
    xbe = next((p for p in disc.iterdir() if p.name.casefold() == "default.xbe"), None)
    version = VERSIONS.get(sha256(xbe)) if xbe else None
    if version is None:
        raise ValueError("This build supports Dead or Alive 3 (Xbox) Japan 3.1, USA 3.0, Europe 3.2 "
                         "and DOA3++ 1.49 only: default.xbe is not one of them")
    return xbe, version


def extractions():
    """The build's own extractions, one per version, Japan first."""
    return [ROOT / "private" / ("imported-disc" + v["suffix"]) for v in VERSIONS.values()]


def runner_dir(version):
    """The version's own runner folder, so another version's build never replaces
    it. USA's suffix is empty, so it keeps build/recomp-program."""
    return ROOT / "build" / ("recomp-program" + version["suffix"])


def installed_versions(record):
    """A build record's installed versions, most recently built last. A record
    older than that list holds the one version its top-level keys describe,
    built into build/recomp-program."""
    installed = record.get("installed")
    if isinstance(installed, list):
        return [entry for entry in installed if isinstance(entry, dict)]
    return [{"version": record.get("version", "USA 3.0"), "play_disc": record.get("play_disc", "play-disc"),
             "xbe": record.get("xbe", "default.xbe"), "build_dir": "build/recomp-program"}]


def installed_release(root=ROOT):
    """The release ZIP's VERSION, or None in a source checkout."""
    version = root / "VERSION"
    return version.read_text(encoding="utf-8").strip() if version.is_file() else None


def record_install(version, play, xbe, build_dir):
    """Add this build to private/build.json's installed list, keeping every other
    version, so the launchers can offer all of them. The top-level keys stay the
    ones the last build wrote. An entry whose runner folder this build replaced
    goes: a record older than the list kept Japan 3.1 in USA's build/recomp-program.
    The release ZIP's VERSION is recorded too, so a later start can tell when an
    update has made the runner older than the sources."""
    path = ROOT / "private" / "build.json"
    try:
        previous = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        previous = {}
    installed = (installed_versions(previous) if isinstance(previous, dict)
                 and (previous.get("version") or previous.get("installed")) else [])
    release = installed_release(ROOT)
    entry = {"version": version, "play_disc": play, "xbe": xbe,
             "build_dir": Path(build_dir).relative_to(ROOT).as_posix()}
    record = {"version": version, "play_disc": play, "xbe": xbe}
    if release is not None:  # a source checkout has no release to record
        entry["release"] = record["release"] = release
    record["installed"] = [each for each in installed if each.get("version") != version
                           and each.get("build_dir") != entry["build_dir"]] + [entry]
    path.write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")


def extracted_disc(imported):
    """An extraction's disc: its own folder until a build succeeds, then the
    play folder that hard-links every file of it."""
    disc = imported / "disc"
    return disc if disc.is_dir() else imported.with_name(imported.name.replace("imported-disc", "play-disc", 1))


def rebuild_disc():
    """Without a source: the disc the last build used, else an extraction."""
    path_file = ROOT / "private" / "disc-path.txt"
    if path_file.is_file():
        last = Path(path_file.read_text(encoding="utf-8").splitlines()[0].strip())
        if last.is_dir():
            return last
    return next((extracted_disc(i) for i in extractions()
                 if (i / "receipt.json").is_file() and extracted_disc(i).is_dir()), None)


def find_disc(source, movies=True, extractor=None):
    if source is not None and not source.is_file():
        return source.resolve(strict=True)
    if source is None:
        disc = rebuild_disc()
        if disc is None:
            raise ValueError("Choose your Dead or Alive 3 ISO or extracted disc folder to build from")
        if movies and movies_cut(disc):
            raise ValueError("This build removed the movies; build again from your ISO to restore them")
        print(f"Using the disc in {disc}", flush=True)
        return disc
    print("Checking ISO hash...", flush=True)
    iso_sha256 = sha256(source)
    for imported in extractions():
        receipt, disc = imported / "receipt.json", extracted_disc(imported)
        if (receipt.is_file() and json.loads(receipt.read_text(encoding="utf-8")).get("iso_sha256") == iso_sha256
                and disc.is_dir() and not (movies and movies_cut(disc))):
            print(f"Using the disc already extracted to {disc}", flush=True)
            return disc
    # Extract beside the others, then take the version's place, so another
    # version's extraction (and its play folder's saves) is never touched.
    staging = ROOT / "private" / "imported-disc.new"
    if staging.exists():
        shutil.rmtree(staging)
    bundled = ROOT / "tools" / "artifacts" / "extract-xiso.exe"
    try:
        extract(source, staging, extractor or (bundled if bundled.is_file() else "extract-xiso"), iso_sha256)
        imported = ROOT / "private" / ("imported-disc" + disc_version(staging / "disc")[1]["suffix"])
        # Set the old import aside until the new one is in place, so a failed
        # rename never loses both copies.
        previous = imported.with_name(imported.name + ".old")
        if previous.exists():
            if imported.exists():
                shutil.rmtree(previous)
            else:  # a run that died between the renames left the only copy aside
                rename_retrying(previous, imported)
        if imported.exists():
            # The same version from another ISO, an unfinished extraction, or one whose movies were cut.
            if (imported / "disc" / ".recomp-storage").exists():
                raise ValueError(f"{imported} holds game saves; move them out before using another ISO")
            print(f"Replacing {imported}", flush=True)
            rename_retrying(imported, previous)
        try:
            rename_retrying(staging, imported)
        except BaseException:
            if previous.exists():
                rename_retrying(previous, imported)
            raise
        shutil.rmtree(previous, ignore_errors=True)
    finally:
        # A failed extraction or unsupported disc must not leave staging behind.
        # The next run removes a leftover, so a locked folder must not hide the real error.
        shutil.rmtree(staging, ignore_errors=True)
    return imported / "disc"


def disc_files(folder):
    """Map casefolded relative paths to (relative, Path), skipping .recomp-storage."""
    found = {}
    for file in sorted(folder.rglob("*")):
        relative = file.relative_to(folder)
        if file.is_file() and relative.parts[0].casefold() != ".recomp-storage":
            found[relative.as_posix().casefold()] = (relative, file)
    return found


def japan_base_disc():
    """An installed or extracted Japan 3.1 disc folder to fill missing DOA3++ files."""
    for path in (ROOT / "private" / "play-disc-jp", ROOT / "private" / "imported-disc-jp" / "disc"):
        if path.is_dir():
            return path
    return None


def check_disc_files(disc, version, movies=True, base=None):
    """Verify required disc files exist, filling missing DOA3++ files from base.

    Returns the list of (relative, Path) files taken from base. Raises ValueError
    when required files are missing or base only holds stubbed movies.
    """
    primary = disc_files(disc)
    filled = {}
    if base is not None and base.resolve() != disc.resolve():
        for key, entry in disc_files(base).items():
            if key not in primary:
                filled[key] = entry
    if movies:
        cut = sorted(rel.as_posix() for rel, path in filled.values()
                     if path.suffix.casefold() == ".sfd" and path.stat().st_size == MOVIE_STUB)
        if cut:
            raise ValueError(
                f"private/{base.relative_to(ROOT / 'private').as_posix()} has movies cut; "
                "build DOA3++ with --no-movies or apply the mod over a full Japan 3.1 disc folder")
    combined = {**filled, **primary}
    missing = [name for name in REQUIRED_DISC_FILES if name not in combined]
    need_movies = version.get("movies", 0)
    have_movies = sum(1 for key in combined if key.endswith(".sfd"))
    if have_movies < need_movies:
        missing.append(f"{need_movies - have_movies} .sfd movie file(s) (have {have_movies}, need {need_movies})")
    if not any(key.endswith(".aix") for key in combined):
        missing.append("an .aix audio file")
    if missing:
        detail = ", ".join(missing)
        if version.get("pp"):
            raise ValueError(
                f"{version['name']} is missing files from the Japan 3.1 disc ({detail}). "
                "Apply the mod over a full Japan 3.1 disc folder, or build Japan 3.1 first "
                "so the build can fill missing files from private/play-disc-jp.")
        raise ValueError(
            f"This {version['name']} disc folder is missing required files ({detail}). "
            "Use a full ISO or extracted disc folder.")
    return list(filled.values())


def prepare_play_disc(disc, movies, name="play-disc", base=None, verify=False):
    """Hard-link the disc into private/<name>, which keeps the game's cache and
    saves (.recomp-storage) out of the source. Without movies each .sfd becomes a
    stub copied from the source, which is left whole. When base is given, files
    missing from disc (case-insensitively) are linked from base first. verify
    replaces a file an earlier build filled from base, even at the same size."""
    play = ROOT / "private" / name
    # Fill a staging folder so an interrupted first fill is never taken as complete.
    folder = play if play.is_dir() else play.with_name(name + ".tmp")
    primary = disc_files(disc)
    items = []
    if base is not None and base.resolve() != disc.resolve():
        items.extend(entry for key, entry in disc_files(base).items() if key not in primary)
    items.extend(primary.values())
    existing = disc_files(folder)
    for relative, file in items:
        size = file.stat().st_size
        cut = not movies and file.suffix.casefold() == ".sfd" and size > MOVIE_STUB
        target = folder / relative
        # Linux would keep an earlier build's spelling beside this one, and the game could open it.
        spelled, old = existing.get(relative.as_posix().casefold(), (relative, None))
        if spelled != relative:
            old.unlink()
        if (target.is_file() and target.stat().st_size == (MOVIE_STUB if cut else size)
                and (cut or not verify or os.path.samefile(target, file)
                     or filecmp.cmp(target, file, shallow=False))):
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        partial = target.with_name(target.name + ".tmp")
        partial.unlink(missing_ok=True)
        if cut:
            with file.open("rb") as movie:
                partial.write_bytes(movie.read(MOVIE_STUB))
        else:
            try:
                os.link(file, partial)
            except OSError:  # another drive
                shutil.copyfile(file, partial)
        os.replace(partial, target)
    if folder != play:
        rename_retrying(folder, play)


def drop_owned_extraction(disc, play):
    """The play folder now holds every file of the extraction this build made,
    as hard links (which Explorer counts twice) or movie stubs. Drop the
    extraction's disc, keep its receipt, and use the play folder as the disc
    from now on. A user's own folder, or one holding saves, is never changed."""
    if (disc.resolve() not in [(i / "disc").resolve() for i in extractions()]
            or (disc / ".recomp-storage").exists()):
        return disc
    # Renamed first, so a file a scan holds open never leaves a partial disc behind.
    aside = disc.with_name("disc.old")
    try:
        shutil.rmtree(aside, ignore_errors=True)
        rename_retrying(disc, aside)  # also fails on a disc.old the rmtree could not clear
    except OSError as error:  # the play folder is complete; dropping only frees space
        print(f"Kept {disc}: {error}", flush=True)
        return disc
    shutil.rmtree(aside, ignore_errors=True)
    return play


def ask_movies(source):
    last = rebuild_disc() if source is None else None
    if last is not None and movies_cut(last):
        print("Rebuilding without movies; build again from your ISO to restore them.", flush=True)
        return False
    if not sys.stdin.isatty():
        return True
    try:
        answer = input("Install the movies? They take 3.4 GB; without them the game skips "
                       "every movie. [Y/n] ")
    except EOFError:
        return True
    return not answer.strip().casefold().startswith("n")


def on_steamos():
    """Whether this host is SteamOS, which has no compiler or pip. Inside
    build_steamdeck.sh's container os-release names Ubuntu, so this is false there."""
    try:
        return "ID=steamos" in Path("/etc/os-release").read_text().splitlines()
    except OSError:
        return False


def check_tools():
    """Refuse a build this host cannot run before the long disc import, and
    install Capstone now when it is missing."""
    if sys.platform.startswith("linux") and on_steamos():
        raise ValueError("SteamOS cannot build the game itself. Run ./build_steamdeck.sh with your ISO,"
                         " or choose BUILD in ./launcher.sh; see docs/building.md")
    if sys.platform != "win32":
        if shutil.which("cmake") is None:
            raise ValueError("Install CMake 3.20 or newer and add it to PATH")
        if shutil.which("ninja") is None:
            raise ValueError("Install Ninja and add it to PATH")
    try:
        import capstone
        ready = capstone.__version__ == CAPSTONE
    except ImportError:
        ready = False
    if not ready:
        if importlib.util.find_spec("pip") is None:
            raise ValueError(f"{sys.executable} has no pip to install Capstone {CAPSTONE}."
                             " Run ./build_game.sh, which sets up private/venv, or install pip")
        subprocess.check_call([sys.executable, "-m", "pip", "install", f"capstone=={CAPSTONE}"])


def physical_memory():
    """Installed memory in bytes, or 0 when it cannot be read."""
    try:
        if sys.platform == "win32":
            import ctypes
            class MemoryStatus(ctypes.Structure):
                _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [
                    (name, ctypes.c_uint64) for name in ("total", "available", "page_file", "page_file_available",
                                                         "virtual", "virtual_available", "extended")]
            status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
            return status.total if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else 0
        return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
    except (AttributeError, OSError, ValueError):
        return 0


def linux_compilers():
    """Clang for the generated program, as on Windows and macOS: on the largest chunk
    it took under half GCC 13's memory (0.78 GB, not 1.74 GB) and a sixth less time.
    CC or CXX in the environment, or no clang on PATH, keeps CMake's own choice."""
    if os.environ.get("CC") or os.environ.get("CXX"):
        return None
    c, cxx = shutil.which("clang"), shutil.which("clang++")
    return (c, cxx) if c and cxx else None


def available_memory():
    """Bytes the build can take: MemAvailable on Linux, within a container's cgroup
    limit, and half the RAM elsewhere."""
    memory = None
    try:
        with open("/proc/meminfo", encoding="ascii") as meminfo:
            memory = next(int(line.split()[1]) * 1024 for line in meminfo if line.startswith("MemAvailable:"))
    except (OSError, ValueError, IndexError, StopIteration):
        pass
    if memory is None:
        try:
            return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE") // 2
        except (AttributeError, OSError, ValueError):
            return None
    # cgroup v2, then v1; "max" or a missing file means no limit. Usage counts the
    # page cache, so take out the inactive part, as Docker does.
    for folder, limit, usage, cache in (("/sys/fs/cgroup", "memory.max", "memory.current", "inactive_file"),
                                        ("/sys/fs/cgroup/memory", "memory.limit_in_bytes",
                                         "memory.usage_in_bytes", "total_inactive_file")):
        try:
            with open(f"{folder}/{limit}", encoding="ascii") as limit_file, \
                    open(f"{folder}/{usage}", encoding="ascii") as usage_file:
                cap, used = int(limit_file.read()), int(usage_file.read())
        except (OSError, ValueError):
            continue
        try:
            with open(f"{folder}/memory.stat", encoding="ascii") as stat:
                used -= next(int(line.split()[1]) for line in stat if line.split()[0] == cache)
        except (OSError, ValueError, IndexError, StopIteration):
            pass
        memory = min(memory, max(0, cap - used))
    return memory


def cache_moved(build_dir, source_dir=None):
    """True when build_dir's cache, or a FetchContent subbuild's under _deps, was made in another
    folder, or the cache's source folder is not source_dir; CMake refuses such a cache, as after an
    older release's build folder is copied into a new one or the checkout is renamed."""
    def recorded(cache, var):
        match = re.search(rf"^{var}:\w+=(.+)$", cache.read_text(encoding="utf-8", errors="replace"), re.M)
        return match and os.path.normcase(os.path.realpath(match.group(1).strip()))

    def elsewhere(path, value):
        return value is not None and value != os.path.normcase(os.path.realpath(path))

    root = build_dir / "CMakeCache.txt"
    for cache in [root, *(build_dir / "_deps").glob("*/CMakeCache.txt")]:
        if cache.is_file() and elsewhere(cache.parent, recorded(cache, "CMAKE_CACHEFILE_DIR")):
            return True
    return bool(source_dir) and root.is_file() and elsewhere(source_dir, recorded(root, "CMAKE_HOME_DIRECTORY"))


def drop_stale_cache(build_dir, compiler):
    """CMake keeps a cache's first compiler and ignores CC afterwards, so drop a
    cache that names another one."""
    cache = build_dir / "CMakeCache.txt"
    if compiler and cache.is_file() and not re.search(
            rf"^CMAKE_C_COMPILER:\w+={re.escape(compiler)}$",
            cache.read_text(encoding="utf-8", errors="replace"), re.M):
        cache.unlink()


def windows_jobs():
    """Compile jobs on Windows: a generated chunk takes up to about 1 GB to compile, so
    one job per 4 GB of memory, and at least 4."""
    return min(os.cpu_count() or 1, max(4, physical_memory() >> 32))


def build_jobs(clang, cpus=None, memory=None):
    """Compile jobs outside Windows: as many as the CPUs, while every generated chunk
    compiling at once (1 GiB each with clang, 2 GiB with GCC) still fits in memory."""
    cpus = cpus or os.cpu_count() or 1
    if memory is None:
        return min(4, cpus)
    return max(1, min(cpus, memory // ((1 if clang else 2) << 30)))


def windows_tools():
    """The pinned Windows tools' bin folders, each downloaded into private/ on first use."""
    bins = []
    for name, probe, url, expected in WINDOWS_TOOLS:
        home = ROOT / "private" / name
        bins.append(home / "bin")
        if (home / "bin" / probe).exists():
            continue
        print(f"Downloading {name} (first build only).", flush=True)
        # Unpacked beside its final name and renamed last, so a broken download never looks complete.
        staging = home.with_name(home.name + ".tmp")
        shutil.rmtree(staging, ignore_errors=True)
        staging.mkdir(parents=True)
        archive = staging / "download.zip"
        urllib.request.urlretrieve(url, archive)
        if sha256(archive) != expected:
            shutil.rmtree(staging)
            raise ValueError(f"The downloaded {url.rsplit('/', 1)[1]} does not match its pinned SHA-256")
        with zipfile.ZipFile(archive) as contents:
            contents.extractall(staging / "unpacked")
        (top,) = (staging / "unpacked").iterdir()  # each ZIP holds one versioned folder
        shutil.rmtree(home, ignore_errors=True)
        rename_retrying(top, home)
        shutil.rmtree(staging)
    return bins


def pick_costumes(offered, present):
    """The (name, .xpr path) costumes to install from those offered, in pack
    order, into the room each character's menu has left beside the costumes
    already present. A present name is never replaced."""
    room = {prefix: slots - len({name for name in present if name[:3] == prefix and COSTUME_NAME.fullmatch(name)})
            for prefix, slots in COSTUME_SLOTS.items()}
    queues = {}
    for name, path in offered:
        queue = queues.setdefault(name[:3], {})
        if name not in present and name not in queue and len(queue) < room.get(name[:3], 0):
            queue[name] = path
    return [costume for queue in queues.values() for costume in queue.items()]


def unpack(archive, folder):
    """Unpack a ZIP, or a RAR with bsdtar: Windows' and macOS's tar."""
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as contents:
            contents.extractall(folder)
        return
    tar = shutil.which("bsdtar") or (
        str(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "tar.exe")
        if sys.platform == "win32" else None)
    if tar is None:
        raise ValueError("unpacking a RAR needs bsdtar; install libarchive-tools")
    subprocess.run([tar, "-xf", archive, "-C", folder], check=True)


def download_mediafire(page, path):
    """MediaFire's download link expires, so it is read from the file's page each time."""
    def fetch(url):
        return urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"}),
                                      timeout=60)
    with fetch(page) as response:
        link = re.search(r'href="(https://download[^"]+)"', response.read().decode("utf-8", "replace"))
    if link is None:
        raise ValueError(f"no download link on {page}")
    with fetch(link.group(1)) as response, path.open("wb") as file:
        shutil.copyfileobj(response, file)


def install_costumes(play, title="54430001"):
    """Add the mod costume packs to the play folder's title save folder, once:
    a costume the player deletes stays deleted. A pack that fails is skipped,
    and the next build tries it again."""
    storage = ROOT / "private" / play / ".recomp-storage"
    saves = storage / "partition1" / "TDATA" / title
    record = storage / "costume-packs.txt"
    done = set(record.read_text(encoding="utf-8").splitlines()) if record.is_file() else set()
    staging = ROOT / "private" / "costume-packs.tmp"
    shutil.rmtree(staging, ignore_errors=True)
    offered, fetched = [], []
    try:
        for index, (name, page, expected) in enumerate(COSTUME_PACKS):
            if page in done:
                continue
            print(f"Downloading {name} mod costumes.", flush=True)
            folder = staging / str(index)
            folder.mkdir(parents=True)
            archive = staging / f"{index}.download"
            try:
                cache = _costume_pack_cache_dir()
                cached_pack = cache / f"{index}.download"
                if cached_pack.is_file() and sha256(cached_pack) == expected:
                    unpack(cached_pack, folder)
                    cached_pack.unlink(missing_ok=True)
                else:
                    download_mediafire(page, archive)
                    if sha256(archive) != expected:
                        raise ValueError("the download does not match its pinned SHA-256")
                    unpack(archive, folder)
            except (OSError, ValueError, subprocess.CalledProcessError, http.client.HTTPException) as error:
                print(f"Skipped {name} mod costumes: {error}", flush=True)
                continue
            fetched.append(page)
            offered += sorted((xpr.stem, xpr) for xpr in folder.rglob("*.xpr")
                              if COSTUME_NAME.fullmatch(xpr.stem) and xpr.with_suffix(".cat").is_file())
        if not fetched:
            return
        saves.mkdir(parents=True, exist_ok=True)
        present = {file.stem for file in saves.iterdir() if file.suffix in (".xpr", ".cat")}
        picked = pick_costumes(offered, present)
        for stem, xpr in picked:
            for source in (xpr.with_suffix(".cat"), xpr):
                partial = saves / (source.name + ".tmp")
                shutil.copyfile(source, partial)
                os.replace(partial, saves / source.name)
        record.write_text("".join(f"{page}\n" for page in sorted(done | set(fetched))), encoding="utf-8")
        print(f"Installed {len(picked)} mod costumes of {len(offered)}; the select menu shows "
              "up to 64 per character beside the disc's.", flush=True)
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def build(source, movies=True, extractor=None, costumes=True):
    windows = sys.platform == "win32"
    # Check the tools before extracting, so a missing one stops before the long import.
    check_tools()
    if windows:
        os.environ["PATH"] = os.pathsep.join(map(str, windows_tools() + [os.environ["PATH"]]))
        shutil.rmtree(ROOT / "private" / "w64devkit-2.11.0", ignore_errors=True)  # 0.5's toolchain, 720 MB

    disc = None
    xbe = version = base = filled = None
    staged_xbe = xbe_stage_dir = None
    defer_iso_import = False
    background_pool = None
    import_future = prefetch_future = packs_future = None
    build_ok = False
    try:
        has_extraction = any((i / "receipt.json").is_file() and extracted_disc(i).is_dir() for i in extractions())
        if source is not None and source.is_file() and not has_extraction:
            check_path(source)
            check_path(ROOT / "private")
            bundled = ROOT / "tools" / "artifacts" / "extract-xiso.exe"
            resolved_extractor = extractor or (bundled if bundled.is_file() else "extract-xiso")
            if shutil.which(str(resolved_extractor)):
                staged_xbe, version, xbe_stage_dir = stage_xbe_from_iso(source)
                if staged_xbe is not None:
                    if version.get("pp") and japan_base_disc() is None:
                        # A self-contained DOA3++ ISO needs no base, while a mod-only ISO must
                        # fail before lifting; fall through to the synchronous check.
                        xbe_stage_dir.cleanup()
                        xbe_stage_dir = None
                    else:
                        xbe = staged_xbe
                        defer_iso_import = True
        if not defer_iso_import:
            disc = find_disc(source, movies, extractor)
            xbe, version = disc_version(disc)
            base = japan_base_disc() if version.get("pp") else None
            filled = check_disc_files(disc, version, movies, base)

        play = "play-disc" + version["suffix"]
        build_dir = runner_dir(version)
        print(f"Dead or Alive 3 {version['name']}", flush=True)
        if not defer_iso_import:
            if filled:
                print(f"Filling {len(filled)} missing file(s) from private/{base.relative_to(ROOT / 'private').as_posix()}",
                      flush=True)
            print(f"Linking the disc into private/{play}" + ("" if movies else " without movies"), flush=True)
            prepare_play_disc(disc, movies, play, base=base, verify=bool(version.get("pp")))

        # A build folder cannot change generator; earlier Windows builds used
        # Visual Studio, then Ninja with w64devkit's GCC. Clear stale/moved
        # build folders before prefetching downloads into build_dir.
        generator = ["-G", "MinGW Makefiles" if windows else "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                     "-DRECOMP_BUILD_TESTS=OFF"]
        cache = build_dir / "CMakeCache.txt"
        # A move leaves FetchContent's _deps subbuilds stale too, even once the root cache is gone, so the
        # whole folder goes, downloads included.
        if build_dir.exists() and (cache_moved(build_dir, ROOT / "recomp-runtime") or cache.exists() and
                                   f"CMAKE_GENERATOR:INTERNAL={generator[1]}\n" not in cache.read_text(errors="replace")):
            shutil.rmtree(build_dir)

        # Overlap ISO extraction, CMake archive prefetch, Windows SDL3 cache,
        # and costume pack downloads with lifting and compiling.
        background_pool = ThreadPoolExecutor(max_workers=3)
        if defer_iso_import:
            import_future = background_pool.submit(find_disc, source, movies, extractor)

        def prepare_cmake():
            if windows:
                compiler = shutil.which("clang")
                cached = find_windows_sdl3_cache(compiler) if compiler else None
                prefetch_cmake_downloads(build_dir, need_sdl3=(cached is None))
                if cached is not None:
                    return cached
                return ensure_windows_sdl3_cache(build_dir, compiler) if compiler else None
            prefetch_cmake_downloads(build_dir)
            return None

        prefetch_future = background_pool.submit(prepare_cmake)
        if costumes and not version["eur"]:
            packs_future = background_pool.submit(_prefetch_costume_packs, play)

        recipe_dir = ROOT / "tools" / version["recipe"]
        # The recipe's stored disassembly result spares every build about three minutes.
        functions_bytes = gzip.decompress((recipe_dir / "functions.json.gz").read_bytes())
        recipe = program_recipe(xbe, functions_bytes, recipe_dir, ROOT / "recomp-runtime" / version["forwards"])
        work = reusable_program((ROOT / "private").glob("program-????????"), recipe,
                                (version["program"], version["ebp"]))
        if work is not None:
            generated = work / "generated"
            print("The generated program already matches this disc and lifter; skipping the lift.", flush=True)
        else:
            work = ROOT / "private" / ("program-" + uuid.uuid4().hex[:8])
            work.mkdir(parents=True)
            generated = work / "generated"
            functions = work / "functions.json"
            functions.write_bytes(functions_bytes)
            print(f"Lifting {xbe.name} takes a few minutes.", flush=True)
            run_logged([sys.executable, "-u", ROOT / "tools" / "lift_parallel.py", xbe,
                        "--split", "1000", "--game-name", "Dead or Alive 3",
                        "--functions", functions,
                        "--manual-functions", recipe_dir / "manual_functions.json",
                        "--exclude-manual", ROOT / "recomp-runtime" / version["forwards"],
                        "--gen-dir", generated, "--output-dir", work / "metadata"],
                       work / "lift.log", ROOT)
            use_windows_newlines(generated)
        # Surface an early background ISO extraction failure before compiling.
        if import_future is not None and import_future.done():
            exc = import_future.exception()
            if exc is not None:
                raise exc
        # run_logged refuses a log that exists, and a reused program folder still has the old ones.
        for log in ("configure.log", "build.log"):
            (work / log).unlink(missing_ok=True)
        manifest, ebp = program_manifest(generated)
        if (manifest, ebp) != (version["program"], version["ebp"]):
            raise ValueError(f"Generated program {manifest} differs from the validated {version['program']}")
        # What a later build may reuse: this program's recipe and the manifest it wrote.
        (work / "receipt.json").write_text(json.dumps(
            {"recipe": recipe, "manifest_sha256": manifest, "ebp_count": ebp}, indent=2) + "\n", encoding="utf-8")

        cached_sdl3 = None
        if prefetch_future is not None:
            try:
                cached_sdl3 = prefetch_future.result()
            except Exception:
                cached_sdl3 = None

        if windows:
            generator += ["-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++"]
            if cached_sdl3 is not None:
                generator += ["-DRECOMP_USE_CACHED_SDL3=ON", f"-DSDL3_DIR={cached_sdl3.as_posix()}"]
            else:
                generator += ["-DRECOMP_USE_CACHED_SDL3=OFF", "-USDL3_DIR"]
        clang = sys.platform == "darwin"  # Apple's cc is clang
        if sys.platform.startswith("linux"):
            generator.append("-DRECOMP_FETCH_SDL3=ON")  # used only when the system has no SDL3
            compilers = linux_compilers()
            if compilers:
                generator += [f"-DCMAKE_C_COMPILER={compilers[0]}", f"-DCMAKE_CXX_COMPILER={compilers[1]}"]
            # The compiler CMake will use: clang, else CC, else cc.
            compiler = compilers[0] if compilers else shutil.which(os.environ.get("CC") or "cc")
            # Clang passed by name may be a ccache link; CC or cc is clang if its name or target says so.
            clang = bool(compilers) or (compiler is not None and any(
                "clang" in name for name in (Path(compiler).name, Path(compiler).resolve().name)))
            drop_stale_cache(build_dir, compiler)
        prepare_program_stubs(generated, build_dir, manifest, version["forwards"])
        run_logged(["cmake", "-S", ROOT / "recomp-runtime", "-B", build_dir, *generator,
                    f"-DRECOMP_PROGRAM_DIR={generated.as_posix()}",
                    f"-DRECOMP_PROGRAM_MANIFEST_SHA256={manifest}",
                    f"-DRECOMP_PROGRAM_EBP_EXPECTED={ebp}",
                    f"-DRECOMP_DOA3_JP={'ON' if version['jp'] else 'OFF'}",
                    f"-DRECOMP_DOA3_EUR={'ON' if version['eur'] else 'OFF'}",
                    f"-DRECOMP_DOA3_PP={'ON' if version.get('pp') else 'OFF'}"], work / "configure.log")
        # Linux builds the settings launcher beside the runner; SteamOS has no compiler.
        # Windows also builds the Vulkan runner, which the launcher's Renderer setting picks.
        targets = ["recomp_program_runner"] + (["recomp_launcher"] if sys.platform.startswith("linux") else [])
        if windows:
            targets.append("recomp_program_runner_vulkan")
        jobs = windows_jobs() if windows else build_jobs(clang, memory=available_memory())
        run_logged(["cmake", "--build", build_dir, "--parallel", str(jobs),
                    "--target", *targets], work / "build.log")
        if import_future is not None:
            disc = import_future.result()
            import_future = None
            xbe, version = disc_version(disc)
            if sha256(xbe) != recipe["xbe_sha256"]:
                raise ValueError("Extracted default.xbe differs from the staged executable; rerun the build")
            base = japan_base_disc() if version.get("pp") else None
            filled = check_disc_files(disc, version, movies, base)
            if filled:
                print(f"Filling {len(filled)} missing file(s) from private/{base.relative_to(ROOT / 'private').as_posix()}",
                      flush=True)
            print(f"Linking the disc into private/{play}" + ("" if movies else " without movies"), flush=True)
            prepare_play_disc(disc, movies, play, base=base, verify=bool(version.get("pp")))
        disc = drop_owned_extraction(disc, ROOT / "private" / play)
        (ROOT / "private" / "disc-path.txt").write_text(
            str(ROOT / "private" / play if filled else disc) + "\n", encoding="utf-8")
        # What is installed, for the launchers and the play scripts.
        record_install(version["name"], play, xbe.name, build_dir)
        # Earlier builds' generated programs; the build folder now uses this one.
        for old in (ROOT / "private").glob("program-????????"):
            if old != work:
                shutil.rmtree(old, ignore_errors=True)
        if packs_future is not None:
            try:
                packs_future.result()
            except Exception:
                pass
            packs_future = None
        if costumes and not version["eur"]:  # Europe saves under another title ID
            try:
                install_costumes(play, version.get("title", "54430001"))
            except OSError as error:  # the game is built; the costumes are extras
                print(f"Mod costumes not installed: {error}", flush=True)
        build_ok = True
    finally:
        if xbe_stage_dir is not None:
            xbe_stage_dir.cleanup()
        if background_pool is not None:
            try:
                if build_ok:
                    if packs_future is not None:
                        try:
                            packs_future.result()
                        except Exception:
                            pass
                elif any(f is not None and not f.done()
                         for f in (import_future, prefetch_future, packs_future)):
                    print("Waiting for background tasks to finish...", flush=True)
            finally:
                background_pool.shutdown(wait=True, cancel_futures=not build_ok)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, nargs="?",
                        help="DOA3 ISO, or a folder holding the extracted disc's default.xbe")
    parser.add_argument("--movies", action=argparse.BooleanOptionalAction,
                        help="Install the movies (3.4 GB); asks when omitted")
    parser.add_argument("--extractor", help="extract-xiso to use instead of the one on PATH")
    parser.add_argument("--costumes", action=argparse.BooleanOptionalAction, default=True,
                        help="Add Gultigargar's and usagiZ's mod costumes (about 220 MB download) once")
    args = parser.parse_args()
    try:
        build(args.source, ask_movies(args.source) if args.movies is None else args.movies,
              args.extractor, args.costumes)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Build failed: {error}", file=sys.stderr)
        return 1
    installed = json.loads((ROOT / "private" / "build.json").read_text(encoding="utf-8"))["version"]
    print(f"Build complete: Dead or Alive 3 {installed}. "
          + ("Choose START GAME in Launcher.exe, or run DOA3.exe, to play." if sys.platform == "win32"
             else "Run ./launcher.sh to play."))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
