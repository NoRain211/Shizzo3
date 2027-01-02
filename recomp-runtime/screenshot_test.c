#include "overlay_text.h"
#include "screenshot.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <wchar.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static int failures;

static void check(bool condition, const char *what)
{
    if (!condition) {
        fprintf(stderr, "screenshot test failed: %s\n", what);
        ++failures;
    }
}

static void set_folder(const char *folder)
{
#ifdef _WIN32
    _putenv_s("RECOMP_SCREENSHOT_DIR", folder);
#else
    setenv("RECOMP_SCREENSHOT_DIR", folder, 1);
#endif
}

static int make_dir(const char *path)
{
#ifdef _WIN32
    return _mkdir(path);
#else
    return mkdir(path, 0700);
#endif
}

static int remove_dir(const char *path)
{
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

static bool make_fresh_dir(char *out, size_t out_size, const char *prefix)
{
#ifdef _WIN32
    const unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    const unsigned long pid = (unsigned long)getpid();
#endif
    const unsigned long stamp = (unsigned long)time(NULL);
    for (unsigned attempt = 0u; attempt < 64u; ++attempt) {
        const int needed = snprintf(out, out_size, "%s_%lu_%lu_%u", prefix, pid, stamp, attempt);
        if (needed < 0 || (size_t)needed >= out_size) return false;
        if (make_dir(out) == 0) return true;
        if (errno != EEXIST) return false;
    }
    return false;
}

static bool create_exclusive_file(const char *path)
{
#ifdef _WIN32
    FILE *file = fopen(path, "wbx");
    if (file == NULL) return false;
    fclose(file);
    return true;
#else
    const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    close(fd);
    return true;
#endif
}

static bool ends_with_png(const char *name)
{
    const size_t len = strlen(name);
    return len > 4u && strcmp(name + len - 4u, ".png") == 0;
}

static bool find_single_png(const char *dir, char *out_path, size_t out_size,
    unsigned *png_count, unsigned *other_count)
{
    *png_count = 0u;
    *other_count = 0u;
    if (out_size > 0u) out_path[0] = '\0';
#ifdef _WIN32
    char pattern[512];
    const int pat_len = snprintf(pattern, sizeof pattern, "%s\\*", dir);
    if (pat_len < 0 || (size_t)pat_len >= sizeof pattern) return false;
    WIN32_FIND_DATAA data;
    HANDLE handle = FindFirstFileA(pattern, &data);
    if (handle == INVALID_HANDLE_VALUE) return false;
    do {
        const char *name = data.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (ends_with_png(name)) {
            ++(*png_count);
            if (*png_count == 1u) {
                const int needed = snprintf(out_path, out_size, "%s/%s", dir, name);
                if (needed < 0 || (size_t)needed >= out_size) {
                    FindClose(handle);
                    return false;
                }
            }
        } else {
            ++(*other_count);
        }
    } while (FindNextFileA(handle, &data));
    const DWORD err = GetLastError();
    FindClose(handle);
    return err == ERROR_NO_MORE_FILES;
#else
    DIR *handle = opendir(dir);
    if (handle == NULL) return false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(handle);
        if (entry == NULL) {
            const int err = errno;
            closedir(handle);
            return err == 0;
        }
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (ends_with_png(name)) {
            ++(*png_count);
            if (*png_count == 1u) {
                const int needed = snprintf(out_path, out_size, "%s/%s", dir, name);
                if (needed < 0 || (size_t)needed >= out_size) {
                    closedir(handle);
                    return false;
                }
            }
        } else {
            ++(*other_count);
        }
    }
#endif
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "screenshot_test.png";
    enum { W = 300, H = 250, PITCH = W * 4 + 8 };
    static uint8_t bgra[H * PITCH];
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            uint8_t *p = bgra + y * PITCH + x * 4;
            p[0] = (uint8_t)x; p[1] = (uint8_t)y; p[2] = 200; p[3] = 255;
        }
    }

    check(!recomp_screenshot_take_request(), "no request at first");
    RecompOverlayText shown;
    recomp_screenshot_request();
    check(recomp_screenshot_take_request(), "a request is taken");
    recomp_overlay_take(&shown);
    check(!shown.toast.visible, "no toast before the frame is captured");
    check(!recomp_screenshot_take_request(), "a request is taken once");

    check(!recomp_screenshot_write_png(path, bgra, W, H, W * 3), "a pitch shorter than a row is refused");
    check(recomp_screenshot_write_png(path, bgra, W, H, PITCH), "a PNG is written");

    FILE *file = fopen(path, "rb");
    unsigned char head[33] = {0};
    long size = 0;
    if (file != NULL) {
        size = (long)fread(head, 1, sizeof head, file);
        fseek(file, 0, SEEK_END);
        size = ftell(file);
        fclose(file);
    }
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    check(memcmp(head, signature, 8) == 0, "the file starts with the PNG signature");
    check(memcmp(head + 12, "IHDR", 4) == 0, "the header chunk comes first");
    check(head[16] == 0 && head[17] == 0 && head[18] == 1 && head[19] == 44, "the width is stored");
    check(head[24] == 8 && head[25] == 2, "8-bit RGB");
    check(size > (long)(W * 3 + 1) * H, "the image data is all there");
    if (argc <= 1) remove(path);

#ifdef _WIN32
    /* A folder outside the ANSI code page, as a non-English user name gives. */
    static const wchar_t folder[] = L"screenshot_test_\u00e9\u4e16";
    _wputenv_s(L"RECOMP_SCREENSHOT_DIR", folder);
    char shot[1200] = {0};
    wchar_t wide[1200] = {0};
    check(recomp_screenshot_path(shot, sizeof shot), "a path under a Unicode folder");
    check(recomp_screenshot_write_png(shot, bgra, W, H, PITCH), "a PNG under a Unicode folder");
    MultiByteToWideChar(CP_UTF8, 0, shot, -1, wide, 1200);
    check(wcsstr(wide, folder) == wide, "the path is the folder's, in UTF-8");
    FILE *unicode = _wfopen(wide, L"rb");
    check(unicode != NULL, "the PNG is under the Unicode folder");
    if (unicode != NULL) fclose(unicode);
    _wremove(wide);
    _wrmdir(folder);
    _wputenv_s(L"RECOMP_SCREENSHOT_DIR", L"");
#endif

    /* The toast follows the outcome. Isolate both cases in a fresh test-owned directory. */
    char save_dir[128] = {0};
    const bool made_save_dir = make_fresh_dir(save_dir, sizeof save_dir, "screenshot_test_dir");
    check(made_save_dir, "a fresh screenshot test folder is created");
    if (made_save_dir) {
        char blocker[256] = {0};
        char blocked_dir[320] = {0};
        snprintf(blocker, sizeof blocker, "%s/blocker", save_dir);
        snprintf(blocked_dir, sizeof blocked_dir, "%s/below", blocker);
        const bool made_blocker = create_exclusive_file(blocker);
        check(made_blocker, "the blocking fixture file is created exclusively");
        if (made_blocker) {
            set_folder(blocked_dir);
            recomp_screenshot_save(bgra, W, H, PITCH);
            recomp_overlay_take(&shown);
            check(shown.toast.visible && strcmp(shown.toast.text, "Screenshot failed") == 0,
                "a failed save says so");
            check(remove(blocker) == 0, "the blocking fixture file is removed");
        }

        char output_dir[256] = {0};
        snprintf(output_dir, sizeof output_dir, "%s/out", save_dir);
        const bool made_output_dir = make_dir(output_dir) == 0;
        check(made_output_dir, "the output subfolder is created");
        if (made_output_dir) {
            set_folder(output_dir);
            recomp_screenshot_save(bgra, W, H, PITCH);
            recomp_overlay_take(&shown);
            check(shown.toast.visible && strcmp(shown.toast.text, "Screenshot saved") == 0,
                "a save says so");
            char saved[1200] = {0};
            unsigned png_count = 0u, other_count = 0u;
            check(find_single_png(output_dir, saved, sizeof saved, &png_count, &other_count) &&
                png_count == 1u && other_count == 0u,
                "the save creates one PNG in the folder");
            if (png_count == 1u && saved[0] != '\0') {
                check(remove(saved) == 0, "the saved PNG is removed");
            }
            check(remove_dir(output_dir) == 0, "the output subfolder is removed");
        }
        set_folder("");
        check(remove_dir(save_dir) == 0, "the screenshot test folder is removed");
    }

    if (failures == 0) printf("screenshot test passed\n");
    return failures == 0 ? 0 : 1;
}
