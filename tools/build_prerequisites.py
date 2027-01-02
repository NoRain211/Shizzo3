# SPDX-License-Identifier: GPL-3.0-or-later
"""Find ffmpeg for tools/import_soundtrack.py (DOA4's XMA audio), downloading it on Windows when missing."""
# Adapted from DOA2U tools/build_prerequisites.py (ffmpeg parts only) at 0.7.5.
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import os
import platform
import shutil
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile

from extract_iso import sha256

# ffmpeg decodes DOA4's XMA audio for tools/import_soundtrack.py.
# Gyan Doshi's essentials build (GPL, as this project; static, with the xma1 decoder), mirrored on GitHub.
FFMPEG_URL = ("https://github.com/GyanD/codexffmpeg/releases/download/9.0.2/"
              "ffmpeg-9.0.2-essentials_build.zip")
FFMPEG_SHA256 = "60f467265b1e312373dbcd92200c2618a74850f98d3d078e94296bb3fa2047ba"
FFMPEG = Path("tools/ffmpeg")

# Archives fetched by recomp-runtime/CMakeLists.txt, prefetched concurrently before configure.
CMAKE_WINDOWS_SDL3 = (
    "SDL3-devel-3.4.16-mingw.zip",
    "https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-devel-3.4.16-mingw.zip",
    "9828bb735cf8a007bcf0ac5aa9f01f3fcb54b7ca67c932e775c905c5d5053a60",
)
CMAKE_WINDOWS_SHADERC = (
    "_deps/lwjgl-shaderc-3.4.3-natives-windows.jar",
    "https://repo1.maven.org/maven2/org/lwjgl/lwjgl-shaderc/3.4.3/lwjgl-shaderc-3.4.3-natives-windows.jar",
    "e8e631d007b36edf1440cb4d42654a9b5c03bcb91b9c333c6a81ec6a3911f8bc",
)
CMAKE_LINUX_SDL3 = (
    "SDL3-3.4.12.tar.gz",
    "https://github.com/libsdl-org/SDL/releases/download/release-3.4.12/SDL3-3.4.12.tar.gz",
    "f07b958a9ac5020fb7a44cadb957f658b2149c3c8abb4f63145fac9303249db7",
)
CMAKE_COMMON_DOWNLOADS = (
    ("imgui-v1.91.9.tar.gz",
     "https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9.tar.gz",
     "3872a5f90df78fced023c1945f4466b654fd74573370b77b17742149763a7a7c"),
    ("miniupnpc_2_3_3.tar.gz",
     "https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_2_3_3.tar.gz",
     "8cf2c833b3e76fc4893ff29c2a376e3394962449e5970e373c0a91421724d222"),
)


def fetch_verified(url, expected_sha256, archive, name, manual=""):
    try:
        import truststore  # the Windows release bundles it; elsewhere Python's own CA store is used
        truststore.inject_into_ssl()
    except ImportError:
        pass
    try:
        with urllib.request.urlopen(url, timeout=60) as response, archive.open("xb") as file:
            shutil.copyfileobj(response, file)
    except (OSError, urllib.error.URLError) as error:
        message = f"Could not download {name}: {error}. Retry when online."
        if isinstance(getattr(error, "reason", error), ssl.SSLCertVerificationError):
            # Antivirus HTTPS scanning, a VPN or a proxy usually re-signs the connection with a root Python lacks.
            message += (f" If antivirus HTTPS scanning, a VPN or a proxy is on, pause it and rerun, or download "
                        f"{url} in your browser. {manual}").rstrip()
        raise ValueError(message) from error
    if sha256(archive) != expected_sha256:
        raise ValueError(f"The {name} download failed its SHA-256 check. Rerun the build.")


def find_ffmpeg(root):
    """The ffmpeg the build fetched (tools/ffmpeg), else the one on PATH, else None."""
    bundled = Path(root) / FFMPEG / "ffmpeg.exe"
    if bundled.is_file():
        return str(bundled)
    # Only absolute PATH entries: a relative one resolves against the working directory, and on
    # Windows shutil.which prepends that directory itself, so a planted ffmpeg.exe there would be
    # found and run. Nothing this starts may come from where the tool happened to be run.
    path = [entry for entry in os.environ.get("PATH", "").split(os.pathsep) if os.path.isabs(entry)]
    found = shutil.which("ffmpeg", path=os.pathsep.join(path))
    if found is None:
        return None
    if os.path.normcase(os.path.dirname(os.path.abspath(found))) == os.path.normcase(os.path.abspath(os.curdir)):
        return None  # shutil.which found it there, not on PATH
    return found


def ffmpeg(root):
    """On Windows, fetch the pinned ffmpeg into tools/ffmpeg once (ffmpeg.exe and its licence); return find_ffmpeg."""
    target = Path(root) / FFMPEG
    if sys.platform == "win32" and not (target / "ffmpeg.exe").is_file():
        if target.exists():
            raise ValueError(f"{target} exists but has no ffmpeg.exe. Delete it and rerun.")
        (Path(root) / "private").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="ffmpeg-", dir=Path(root) / "private") as folder:
            archive = Path(folder) / "ffmpeg.zip"
            print("Downloading ffmpeg for DOA4's audio (115 MB)...", flush=True)
            fetch_verified(FFMPEG_URL, FFMPEG_SHA256, archive, "ffmpeg")
            staging = Path(folder) / "ffmpeg"
            staging.mkdir()
            with zipfile.ZipFile(archive) as contents:
                for name in contents.namelist():
                    if name.endswith(("/bin/ffmpeg.exe", "/LICENSE", "/README.txt")):
                        (staging / name.rsplit("/", 1)[1]).write_bytes(contents.read(name))
            if not (staging / "ffmpeg.exe").is_file():
                raise ValueError(f"{FFMPEG_URL} holds no bin/ffmpeg.exe")
            target.parent.mkdir(parents=True, exist_ok=True)
            for attempt in range(30):
                try:
                    staging.replace(target)
                    break
                except PermissionError:
                    if attempt == 29:
                        raise
                    time.sleep(1)
    found = find_ffmpeg(root)
    if found is None:
        # Never the bare name "ffmpeg": a subprocess would resolve it against the working
        # directory on Windows and run whatever file sits there.
        raise FileNotFoundError("ffmpeg was not found: none is bundled in tools/ffmpeg and none is on PATH.")
    return found


def _windows_clang_x64_id(compiler):
    """Return a version+target identity string if compiler is an x86-64 Windows Clang, else None."""
    if not compiler or platform.machine().lower() not in ("amd64", "x86_64", "x64"):
        return None
    try:
        out = subprocess.check_output(
            [str(compiler), "--version"], text=True, stderr=subprocess.STDOUT, timeout=15
        )
    except (OSError, subprocess.SubprocessError):
        return None
    lines = [line.strip() for line in out.splitlines() if line.strip()]
    if len(lines) < 2:
        return None
    head, target = lines[0], lines[1]
    target_lower = target.lower()
    if ("clang" not in head.lower() or "x86_64" not in target_lower
            or not ("mingw" in target_lower or "windows-gnu" in target_lower)):
        return None
    return f"{head} | {target}"


def _windows_sdl3_stamp(compiler_id):
    _, _, digest = CMAKE_WINDOWS_SDL3
    return f"{digest}:{compiler_id}\n"


def windows_sdl3_cache_dir(cache_root=None, stamp=None):
    """Per-user persistent extracted SDL3 package prefix on Windows (keyed by config digest)."""
    base = Path(cache_root) if cache_root is not None else Path(
        os.environ.get("LOCALAPPDATA") or (Path.home() / "AppData" / "Local")
    )
    suffix = f"-{hashlib.sha256(stamp.encode('utf-8')).hexdigest()[:12]}" if stamp else ""
    return base / "doa3-re" / f"sdl3-3.4.16-win64-llvm-mingw{suffix}"


def _find_cached_windows_sdl3_cmake_dir(prefix, expected_stamp):
    stamp = prefix / ".doa3-sdl3-ready"
    try:
        if stamp.read_text(encoding="utf-8") != expected_stamp:
            return None
    except OSError:
        return None
    arch_dir = prefix / "x86_64-w64-mingw32"
    cmake_dir = arch_dir / "lib" / "cmake" / "SDL3"
    if ((cmake_dir / "SDL3Config.cmake").is_file()
            and (arch_dir / "lib" / "libSDL3.dll.a").is_file()
            and (arch_dir / "bin" / "SDL3.dll").is_file()):
        return cmake_dir
    return None


def find_windows_sdl3_cache(compiler, cache_root=None):
    """Return an existing cached Windows SDL3 CMake dir without downloading, or None."""
    compiler_id = _windows_clang_x64_id(compiler)
    if compiler_id is None:
        return None
    stamp = _windows_sdl3_stamp(compiler_id)
    prefix = windows_sdl3_cache_dir(cache_root, stamp=stamp)
    return _find_cached_windows_sdl3_cmake_dir(prefix, stamp)


def ensure_windows_sdl3_cache(build_dir, compiler, cache_root=None):
    """Cache the extracted prebuilt SDL3-devel-3.4.16-mingw tree in %LOCALAPPDATA%\\doa3-re.

    Returns the SDL3 CMake dir on success, or None to let CMake's FetchContent handle it.
    """
    compiler_id = _windows_clang_x64_id(compiler)
    if compiler_id is None:
        return None
    expected_stamp = _windows_sdl3_stamp(compiler_id)
    prefix = windows_sdl3_cache_dir(cache_root, stamp=expected_stamp)
    cached = _find_cached_windows_sdl3_cmake_dir(prefix, expected_stamp)
    if cached is not None:
        return cached
    rel, url, digest = CMAKE_WINDOWS_SDL3
    archive = Path(build_dir) / rel
    prefix.parent.mkdir(parents=True, exist_ok=True)
    staging = prefix.with_name(f"{prefix.name}.tmp-{os.getpid()}")
    shutil.rmtree(staging, ignore_errors=True)
    try:
        with tempfile.TemporaryDirectory(prefix="doa3-sdl3-", dir=prefix.parent) as work:
            work_path = Path(work)
            package = archive if (archive.is_file() and sha256(archive) == digest) else (work_path / rel)
            if package != archive:
                fetch_verified(url, digest, package, rel)
            unpacked = work_path / "unpacked"
            unpacked.mkdir()
            with zipfile.ZipFile(package) as zf:
                zf.extractall(unpacked)
            entries = list(unpacked.iterdir())
            if len(entries) != 1 or not entries[0].is_dir():
                return None
            shutil.copytree(entries[0], staging)
            (staging / ".doa3-sdl3-ready").write_text(expected_stamp, encoding="utf-8")
            if prefix.exists():
                cached = _find_cached_windows_sdl3_cmake_dir(prefix, expected_stamp)
                if cached is not None:
                    shutil.rmtree(staging, ignore_errors=True)
                    return cached
                shutil.rmtree(prefix, ignore_errors=True)
            for attempt in range(30):
                try:
                    os.replace(staging, prefix)
                    break
                except PermissionError:
                    cached = _find_cached_windows_sdl3_cmake_dir(prefix, expected_stamp)
                    if cached is not None:
                        shutil.rmtree(staging, ignore_errors=True)
                        return cached
                    if attempt == 29:
                        raise
                    time.sleep(0.5)
            return _find_cached_windows_sdl3_cmake_dir(prefix, expected_stamp)
    except (OSError, ValueError, zipfile.BadZipFile):
        shutil.rmtree(staging, ignore_errors=True)
        return None


def prefetch_cmake_downloads(build_dir, platform_name=None, need_sdl3=True):
    """Download missing CMake archives concurrently into build_dir.

    Best-effort: CMake's own FetchContent/download helper verifies the same hashes and retries misses.
    """
    build_dir = Path(build_dir)
    target = sys.platform if platform_name is None else platform_name
    if target == "win32":
        entries = (CMAKE_WINDOWS_SDL3, CMAKE_WINDOWS_SHADERC) if need_sdl3 else (CMAKE_WINDOWS_SHADERC,)
        entries = entries + CMAKE_COMMON_DOWNLOADS
    elif target.startswith("linux"):
        entries = (CMAKE_LINUX_SDL3,) + CMAKE_COMMON_DOWNLOADS if need_sdl3 else CMAKE_COMMON_DOWNLOADS
    else:
        entries = CMAKE_COMMON_DOWNLOADS

    pending = []
    for rel, url, digest in entries:
        dest = build_dir / rel
        if dest.is_file() and sha256(dest) == digest:
            continue
        pending.append((rel, url, digest, dest))
    if not pending:
        return []

    def fetch_one(item):
        rel, url, digest, dest = item
        dest.parent.mkdir(parents=True, exist_ok=True)
        partial = dest.with_name(f"{dest.name}.part-{os.getpid()}")
        partial.unlink(missing_ok=True)
        try:
            fetch_verified(url, digest, partial, rel)
            os.replace(partial, dest)
            return rel
        except (OSError, ValueError):
            return None
        finally:
            partial.unlink(missing_ok=True)

    with ThreadPoolExecutor(max_workers=len(pending)) as pool:
        return [name for name in pool.map(fetch_one, pending) if name is not None]
