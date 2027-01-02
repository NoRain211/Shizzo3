#ifdef __linux__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#elif defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif

#include "win32_compat.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif

static uint8_t *protected_base;
static size_t protected_size;
static size_t protected_page;

static void unprotect_on_write(int sig, siginfo_t *info, void *ucontext)
{
    (void)sig;
    (void)ucontext;
    const uintptr_t addr = (uintptr_t)info->si_addr;
    const uintptr_t base = (uintptr_t)protected_base;
    if (protected_base != NULL && addr >= base && addr - base < protected_size) {
        const uintptr_t page = base + ((addr - base) / protected_page) * protected_page;
        if (mprotect((void *)page, protected_page, PROT_READ | PROT_WRITE) == 0) return;
    }
    _exit(128 + sig);
}

/* ReadFile must bounce through a host buffer so writes into mprotect-tracked
   guest RAM fault in user space instead of failing the syscall with EFAULT. */
static int test_read_into_protected_ram(void)
{
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t size = page * 8u; /* spans multiple bounce chunks on 4 KB and 16 KB hosts */
    uint8_t *expected = malloc(size);
    uint8_t *buf = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (expected == NULL || buf == MAP_FAILED) return 1;
    for (size_t i = 0u; i < size; ++i) expected[i] = (uint8_t)((i * 37u) ^ 0x5au);

    HANDLE w = CreateFileA("Dir/protected.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (w == INVALID_HANDLE_VALUE) return 1;
    DWORD written = 0u;
    const BOOL wrote = WriteFile(w, expected, (DWORD)size, &written, NULL);
    CloseHandle(w);
    if (!wrote || written != (DWORD)size) return 1;

    protected_base = buf;
    protected_size = size;
    protected_page = page;
    struct sigaction sa = {0}, old_segv = {0};
    sa.sa_sigaction = unprotect_on_write;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &old_segv) != 0) return 1;
#ifdef __APPLE__
    struct sigaction old_bus = {0};
    if (sigaction(SIGBUS, &sa, &old_bus) != 0) return 1;
#endif

    int failed = 0;
    HANDLE r = CreateFileA("Dir/protected.bin", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (r == INVALID_HANDLE_VALUE) {
        failed = 1;
    } else {
        if (mprotect(buf, size, PROT_READ) != 0) failed = 1;
        DWORD got = 0u;
        if (!failed && (!ReadFile(r, buf, (DWORD)size, &got, NULL) || got != (DWORD)size ||
                memcmp(buf, expected, size) != 0)) {
            failed = 1;
        }
        CloseHandle(r);
    }

    (void)sigaction(SIGSEGV, &old_segv, NULL);
#ifdef __APPLE__
    (void)sigaction(SIGBUS, &old_bus, NULL);
#endif
    protected_base = NULL;
    munmap(buf, size);
    free(expected);
    unlink("Dir/protected.bin");
    return failed;
}

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

/* The disc's names differ in case from the game's, so lookups must ignore case. */
int main(void)
{
    char root[] = "/tmp/recomp-case-XXXXXX";
    char path[PATH_MAX];
    CHECK(mkdtemp(root) != NULL);
    snprintf(path, sizeof path, "%s/Dir", root);
    CHECK(mkdir(path, 0755) == 0);
    snprintf(path, sizeof path, "%s/Dir/File.TXT", root);
    FILE *file = fopen(path, "w");
    CHECK(file != NULL);
    fclose(file);

    snprintf(path, sizeof path, "%s/dir/file.txt", root);
    CHECK(GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES);
    CHECK(chdir(root) == 0);
    CHECK(GetFileAttributesA("DIR/FILE.txt") != INVALID_FILE_ATTRIBUTES);

    /* A new leaf keeps its own case inside the matched directory. */
    HANDLE handle = CreateFileA("dir/NewLeaf.bin", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    CHECK(handle != INVALID_HANDLE_VALUE);
    CloseHandle(handle);
    struct stat info;
    CHECK(stat("Dir/NewLeaf.bin", &info) == 0);

    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA("dir/*.TXT", &found);
    CHECK(find != INVALID_HANDLE_VALUE);
    CHECK(strcmp(found.cFileName, "File.TXT") == 0);
    FindClose(find);

    /* Windows tells a missing name from a missing directory. */
    CHECK(FindFirstFileA("dir/*.none", &found) == INVALID_HANDLE_VALUE);
    CHECK(GetLastError() == ERROR_FILE_NOT_FOUND);
    CHECK(FindFirstFileA("missing/*", &found) == INVALID_HANDLE_VALUE);
    CHECK(GetLastError() == ERROR_PATH_NOT_FOUND);
    CHECK(CreateFileA("missing/leaf", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL) ==
        INVALID_HANDLE_VALUE);
    CHECK(GetLastError() == ERROR_PATH_NOT_FOUND);

    /* Wide names reach the disk as UTF-8 whatever the C locale. */
    handle = CreateFileW(L"dir/caf\u00e9.bin", GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    CHECK(handle != INVALID_HANDLE_VALUE);
    CloseHandle(handle);
    CHECK(stat("Dir/caf\xc3\xa9.bin", &info) == 0);
    unlink("Dir/caf\xc3\xa9.bin");

    /* A -1 or 0 time leaves that time alone. */
    handle = CreateFileA("Dir/NewLeaf.bin", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(handle != INVALID_HANDLE_VALUE);
    FILE_BASIC_INFO basic;
    memset(&basic, 0, sizeof basic);
    basic.LastWriteTime.QuadPart = 116444736000000000LL + 10000000LL; // 1970-01-01 00:00:01
    CHECK(SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof basic));
    basic.LastAccessTime.QuadPart = -1;
    basic.LastWriteTime.QuadPart = -1;
    CHECK(SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof basic));
    CloseHandle(handle);
    CHECK(stat("Dir/NewLeaf.bin", &info) == 0);
    CHECK(info.st_mtime == 1);

    /* Listings come back in NTFS order: upcased, so '_' sorts after letters. */
    CHECK(mkdir("order", 0700) == 0);
    const char *const listed[] = {".", "..", "Alpha", "zeta", "_under"};
    for (int i = 2; i < 5; ++i) {
        char name[64];
        snprintf(name, sizeof name, "order/%s", listed[i]);
        FILE *file = fopen(name, "w");
        CHECK(file != NULL);
        fclose(file);
    }
    find = FindFirstFileA("order\\*", &found);
    CHECK(find != INVALID_HANDLE_VALUE);
    for (int i = 0; i < 5; ++i) {
        CHECK(strcmp(found.cFileName, listed[i]) == 0);
        CHECK(FindNextFileA(find, &found) == (i < 4));
    }
    FindClose(find);
    find = FindFirstFileA("order/*.*", &found);
    CHECK(find != INVALID_HANDLE_VALUE);
    CHECK(FindNextFileA(find, &found) && FindNextFileA(find, &found));
    CHECK(strcmp(found.cFileName, "Alpha") == 0);
    FindClose(find);
    for (int i = 2; i < 5; ++i) {
        char name[64];
        snprintf(name, sizeof name, "order/%s", listed[i]);
        unlink(name);
    }
    rmdir("order");

    /* Read-only must not drop the other attributes, also on a file that is already
       read-only, and clearing it must stick. */
    const DWORD hidden_readonly = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN;
    CHECK(SetFileAttributesA("Dir/File.TXT", FILE_ATTRIBUTE_READONLY));
    CHECK(SetFileAttributesA("Dir/File.TXT", hidden_readonly));
    CHECK((GetFileAttributesA("Dir/File.TXT") & hidden_readonly) == hidden_readonly);
    CHECK((GetFileAttributesA("Dir/File.TXT") & FILE_ATTRIBUTE_NORMAL) == 0);
    CHECK(SetFileAttributesA("Dir/File.TXT", FILE_ATTRIBUTE_NORMAL));
    CHECK((GetFileAttributesA("Dir/File.TXT") & hidden_readonly) == 0);

    CHECK(test_read_into_protected_ram() == 0);

    unlink("Dir/NewLeaf.bin");
    unlink("Dir/File.TXT");
    rmdir("Dir");
    CHECK(chdir("/") == 0);
    rmdir(root);
    return 0;
}
