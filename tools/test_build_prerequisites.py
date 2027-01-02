# SPDX-License-Identifier: GPL-3.0-or-later
"""ffmpeg lookup and download checks without network access."""
import hashlib
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

import build_prerequisites as prerequisites


class PrerequisiteTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.download = self.enterContext(mock.patch.object(
            prerequisites.urllib.request, "urlopen", side_effect=AssertionError("Unexpected download")))
        self.enterContext(mock.patch("builtins.print"))
        # Absolute, as find_ffmpeg only searches absolute PATH entries.
        self.enterContext(mock.patch.dict(os.environ, PATH=str(self.root / "system-tools")))

    def ffmpeg_zip(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("ffmpeg-test/bin/ffmpeg.exe", b"ffmpeg")
            archive.writestr("ffmpeg-test/LICENSE", b"license")
        return data.getvalue()

    def test_ffmpeg_is_never_the_bare_name_that_a_working_directory_could_supply(self):
        with mock.patch.object(prerequisites.sys, "platform", "linux"), \
                mock.patch.object(prerequisites.shutil, "which", return_value=None):
            self.assertIsNone(prerequisites.find_ffmpeg(self.root))
            with self.assertRaisesRegex(FileNotFoundError, "tools/ffmpeg.*PATH"):
                prerequisites.ffmpeg(self.root)

    def test_ffmpeg_from_the_working_directory_is_refused(self):
        # shutil.which prepends the working directory on Windows unless NoDefaultCurrentDirectoryInExePath
        # is set, so a planted ffmpeg.exe there must not be returned.
        planted = os.path.join(os.getcwd(), "ffmpeg.exe")
        for found in (planted, os.path.join(os.curdir, "ffmpeg.exe")):
            with self.subTest(found=found), \
                    mock.patch.object(prerequisites.shutil, "which", return_value=found):
                self.assertIsNone(prerequisites.find_ffmpeg(self.root))

    def test_ffmpeg_searches_only_absolute_path_entries(self):
        elsewhere = tempfile.gettempdir()
        for entries, expected in ((("system-tools", os.curdir), ""), (("system-tools", elsewhere), elsewhere)):
            with self.subTest(entries=entries), \
                    mock.patch.dict(os.environ, PATH=os.pathsep.join(entries)), \
                    mock.patch.object(prerequisites.shutil, "which", return_value=None) as which:
                prerequisites.find_ffmpeg(self.root)
            which.assert_called_once_with("ffmpeg", path=expected)

    def test_bundled_ffmpeg_comes_before_path(self):
        bundled = self.root / prerequisites.FFMPEG / "ffmpeg.exe"
        bundled.parent.mkdir(parents=True)
        bundled.write_bytes(b"ffmpeg")
        with mock.patch.object(prerequisites.shutil, "which") as which:
            self.assertEqual(prerequisites.find_ffmpeg(self.root), str(bundled))
        which.assert_not_called()

    def test_ffmpeg_partial_folder_is_reported_before_download(self):
        (self.root / prerequisites.FFMPEG).mkdir(parents=True)
        with mock.patch.object(prerequisites.sys, "platform", "win32"):
            with self.assertRaisesRegex(ValueError, "exists but has no ffmpeg.exe"):
                prerequisites.ffmpeg(self.root)
        self.download.assert_not_called()

    def test_ffmpeg_retries_antivirus_lock_and_installs_once(self):
        payload = self.ffmpeg_zip()
        self.download.side_effect = lambda *args, **kwargs: io.BytesIO(payload)
        original = Path.replace
        calls = []
        def replace(path, target):
            calls.append(path)
            if len(calls) < 3: raise PermissionError("antivirus scan")
            return original(path, target)
        with mock.patch.object(prerequisites.sys, "platform", "win32"), \
                mock.patch.object(prerequisites, "FFMPEG_SHA256", hashlib.sha256(payload).hexdigest()), \
                mock.patch.object(Path, "replace", replace), \
                mock.patch.object(prerequisites.time, "sleep") as sleep:
            tool = prerequisites.ffmpeg(self.root)
            self.assertEqual(prerequisites.ffmpeg(self.root), tool)
        self.assertEqual(Path(tool).read_bytes(), b"ffmpeg")
        self.assertEqual(len(calls), 3)
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(list((self.root / "private").iterdir()), [])

    def test_ensure_windows_sdl3_cache_reuses_ready_prefix_and_validates_target(self):
        cache_root = self.root / "localappdata"
        x64_ver = "clang version 23.1.3\nTarget: x86_64-w64-windows-gnu\n"
        arm64_ver = "clang version 23.1.3\nTarget: aarch64-w64-windows-gnu\n"
        msvc_ver = "clang version 23.1.3\nTarget: x86_64-pc-windows-msvc\n"
        compiler_id = "clang version 23.1.3 | Target: x86_64-w64-windows-gnu"
        stamp = prerequisites._windows_sdl3_stamp(compiler_id)
        prefix = prerequisites.windows_sdl3_cache_dir(cache_root, stamp=stamp)
        arch = prefix / "x86_64-w64-mingw32"
        cmake_dir = arch / "lib" / "cmake" / "SDL3"
        cmake_dir.mkdir(parents=True)
        (cmake_dir / "SDL3Config.cmake").write_text("# cached\n", encoding="utf-8")
        (arch / "lib" / "libSDL3.dll.a").write_bytes(b"!<arch>\n")
        (arch / "bin").mkdir(parents=True)
        (arch / "bin" / "SDL3.dll").write_bytes(b"MZ")
        (prefix / ".doa3-sdl3-ready").write_text(stamp, encoding="utf-8")
        with mock.patch.object(prerequisites.platform, "machine", return_value="AMD64"), \
                mock.patch.object(prerequisites.subprocess, "check_output", return_value=x64_ver):
            self.assertEqual(
                prerequisites.ensure_windows_sdl3_cache(
                    self.root / "build", self.root / "clang.exe", cache_root=cache_root
                ),
                cmake_dir,
            )
            self.assertEqual(
                prerequisites.find_windows_sdl3_cache(self.root / "clang.exe", cache_root=cache_root),
                cmake_dir,
            )
            for other_ver in (arm64_ver, msvc_ver):
                with mock.patch.object(prerequisites.subprocess, "check_output", return_value=other_ver):
                    self.assertIsNone(
                        prerequisites.find_windows_sdl3_cache(self.root / "clang.exe", cache_root=cache_root)
                    )
            (arch / "lib" / "libSDL3.dll.a").unlink()
            self.assertIsNone(prerequisites._find_cached_windows_sdl3_cmake_dir(prefix, stamp))
            (arch / "lib" / "libSDL3.dll.a").write_bytes(b"!<arch>\n")
            (arch / "bin" / "SDL3.dll").unlink()
            self.assertIsNone(prerequisites._find_cached_windows_sdl3_cmake_dir(prefix, stamp))

    def test_prefetch_cmake_downloads_skips_sdl3_when_cached_and_keeps_verified(self):
        build_dir = self.root / "build"
        fetched = []

        def fake_fetch(_url, _digest, dest, name):
            fetched.append(name)
            dest.write_bytes(b"ok")

        with mock.patch.object(prerequisites, "fetch_verified", side_effect=fake_fetch):
            win_names = prerequisites.prefetch_cmake_downloads(build_dir, platform_name="win32", need_sdl3=False)
            self.assertNotIn(prerequisites.CMAKE_WINDOWS_SDL3[0], win_names)
            self.assertIn(prerequisites.CMAKE_WINDOWS_SHADERC[0], win_names)
            self.assertEqual(len(win_names), 1 + len(prerequisites.CMAKE_COMMON_DOWNLOADS))
            for rel, _url, _digest in (prerequisites.CMAKE_WINDOWS_SHADERC, *prerequisites.CMAKE_COMMON_DOWNLOADS):
                self.assertTrue((build_dir / rel).is_file())
            # A second call with matching hashes skips already-present archives.
            expected = {
                build_dir / rel: digest
                for rel, _url, digest in (prerequisites.CMAKE_WINDOWS_SHADERC, *prerequisites.CMAKE_COMMON_DOWNLOADS)
            }
            with mock.patch.object(prerequisites, "sha256", side_effect=expected.__getitem__):
                fetched.clear()
                self.assertEqual(
                    prerequisites.prefetch_cmake_downloads(build_dir, platform_name="win32", need_sdl3=False),
                    [],
                )
                self.assertEqual(fetched, [])


if __name__ == "__main__":
    unittest.main()
