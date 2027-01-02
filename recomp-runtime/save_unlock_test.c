/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Built twice: for USA 3.0 and, with the Japan and Europe bindings, Europe 3.2. */
#include "fiber_adapter.h"
#include "kernel_abi.h"
#include "save_adapter.h"
#include "save_transaction.h"
#include "stop_report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t ram[0x01000000];
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= sizeof ram || width > sizeof ram - address) abort();
    return ram + address;
}
uint32_t *recomp_memory_u32_checked(uint32_t address) { return (uint32_t *)(void *)recomp_memory(address, 4u); }

/* The save code beside it, which this test never runs. */
RecompFunction recomp_lookup(uint32_t address) { (void)address; abort(); }
void recomp_dispatch_indirect_site(uint32_t address, uint32_t saved_esp, const char *member, int line)
{
    (void)address; (void)saved_esp; (void)member; (void)line;
    abort();
}
const RecompFiberModel *recomp_fiber_adapter_model(void) { abort(); }
bool recomp_kernel_save_handles_closed(uint32_t owner) { (void)owner; abort(); }
void recomp_kernel_release_profile_handles(void) { abort(); }
bool recomp_save_begin(uint32_t owner) { (void)owner; abort(); }
bool recomp_save_end(uint32_t owner, bool success) { (void)owner; (void)success; abort(); }
bool recomp_save_end_recovers(uint32_t owner, bool success) { (void)owner; (void)success; abort(); }
void recomp_save_note_failure(uint32_t owner) { (void)owner; abort(); }
bool recomp_save_ready(void) { abort(); }
void recomp_stop(int code, const char *format, ...) { (void)code; (void)format; abort(); }

/* docs/doa3-select.md */
#ifdef RECOMP_DOA3_EUR_BINDINGS
enum { EARNED = 0x005a0556, SLOT_CHARACTER = 0x00300268, TIER_COUNT = 0x0029d11c, EXTRA = 0x005a1587 };
#else
enum { EARNED = 0x00487806, SLOT_CHARACTER = 0x00309cb8, TIER_COUNT = 0x0036806c, EXTRA = 0x00488837 };
#endif

static int failures;
static void expect(const char *what, int ok)
{
    if (!ok) { fprintf(stderr, "FAIL save unlock: %s\n", what); ++failures; }
}

static void set_option(const char *value)
{
#ifdef _WIN32
    _putenv_s("RECOMP_UNLOCK_ALL", value); /* "" unsets it */
#else
    if (value[0] == '\0') unsetenv("RECOMP_UNLOCK_ALL");
    else setenv("RECOMP_UNLOCK_ALL", value, 1);
#endif
}

/* A new save, then a frame: whether everything is unlocked, or nothing. */
static void frame(const char *what, bool online, bool unlocked)
{
    memset(ram + EARNED, 2, 19u);
    ram[EXTRA] = 0u;
    recomp_save_unlock_install(online);
    recomp_save_unlock_all();
    int ok = ram[EXTRA] == (unlocked ? 1u : 0u);
    for (unsigned character = 0u; character < 19u; ++character)
        ok &= ram[EARNED + character] == (unlocked ? 3u + character % 3u : 2u);
    expect(what, ok);
}

int main(void)
{
    /* 19 characters with 3 to 5 tiers; the other six slots share character 0 and have one. */
    for (unsigned slot = 0u; slot < 25u; ++slot) {
        ram[SLOT_CHARACTER + slot] = (uint8_t)(slot < 19u ? slot : 0u);
        ram[TIER_COUNT + slot] = (uint8_t)(slot < 19u ? 3u + slot % 3u : 1u);
    }
    set_option("");
    frame("default", false, true);
    set_option("0");
    frame("earn", false, false);
    frame("online ignores earn", true, true);
    set_option("1");
    frame("everything", false, true);
    if (failures == 0) puts("save unlock: ok");
    return failures != 0;
}
