#ifdef __linux__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#elif defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif

#include "guest_snapshot.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif
#ifdef __linux__
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/userfaultfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#if defined(UFFD_FEATURE_WP_ASYNC) && defined(UFFD_FEATURE_WP_UNPOPULATED) && \
    defined(UFFDIO_WRITEPROTECT_MODE_WP) && defined(PAGEMAP_SCAN) && defined(SYS_userfaultfd)
#define RECOMP_LINUX_WRITE_WATCH 1
#endif
#endif
#endif

enum { PAGE = RECOMP_SNAPSHOT_PAGE_SIZE };

#ifndef _WIN32
/* Each block from recomp_guest_ram_allocate keeps a slot here so snapshots
   can track writes via Linux 6.7+ userfaultfd async write-protect when
   available, or fall back to POSIX mprotect + a fault handler on macOS,
   older Linux kernels, or when userfaultfd is blocked. */
enum {
    RAM_SLOTS = 8,
    PAGE_PROTECTED = 0,
    PAGE_WRITABLE = 1,
};

typedef struct RamSlot {
    uint8_t *base;
    size_t size;
    int uffd;                      /* >= 0 for Linux userfaultfd async WP, else -1 */
    bool mprotect_capable;
    size_t host_page;
    /* Slot range read lock-free by the signal handler while in_handler > 0.
       slot_base stays set for the allocation's lifetime so an in-flight fault
       that races with pause/disarm sees an unarmed slot and retries cleanly. */
    _Atomic uintptr_t slot_base;
    _Atomic size_t slot_size;
    _Atomic uintptr_t active_base; /* (uintptr_t)base while armed, 0 when off */
    _Atomic size_t tracked_size;   /* tracked prefix (e.g. 64 MB of 128 MB guest RAM) */
    size_t host_page_count;
    _Atomic uint8_t *page_state;
    uint32_t *dirty_pages;
    _Atomic size_t dirty_count;
    _Atomic int overflow;
    _Atomic uint32_t in_handler;
} RamSlot;

static RamSlot ram_slots[RAM_SLOTS];
static atomic_flag slot_lock = ATOMIC_FLAG_INIT;
static bool fault_handler_installed;
static struct sigaction prev_segv;
static _Atomic int prev_segv_valid;
#ifdef __APPLE__
static struct sigaction prev_bus;
static _Atomic int prev_bus_valid;
#endif
static bool force_mprotect_test;
/* Faults in a row whose page was open already. Threads that lost a race get a few;
   more mean the fault is no write (guest RAM run as code). */
enum { STUCK_FAULTS = 1000 };
static _Atomic unsigned stuck_count;

/* Internal hook for guest_snapshot_test.c so ctest exercises mprotect even on Linux 6.7+. */
void recomp_guest_ram_force_mprotect_for_test(bool force)
{
    force_mprotect_test = force;
}

static void lock_slots(void)
{
    while (atomic_flag_test_and_set_explicit(&slot_lock, memory_order_acquire)) {}
}

static void unlock_slots(void)
{
    atomic_flag_clear_explicit(&slot_lock, memory_order_release);
}

static int ram_slot(const uint8_t *ram)
{
    for (int i = 0; ram != NULL && i < RAM_SLOTS; ++i) {
        if (ram_slots[i].base == ram) return i;
    }
    return -1;
}

/* Guest RAM is always readable and never executed, so a protection fault inside
   a tracked slot is a write. A bug can break that; open_page_fault ends its retries. */
static bool is_protection_fault(int sig, const siginfo_t *info)
{
    if (info == NULL) return false;
#ifdef __APPLE__
    /* Apple Silicon reports every SIGBUS as BUS_ADRALN, Intel as BUS_ADRERR. */
    return sig == SIGBUS ||
           (sig == SIGSEGV && info->si_code == SEGV_ACCERR);
#else
    return sig == SIGSEGV && info->si_code == SEGV_ACCERR;
#endif
}

/* Async-signal-safe forwarding for faults outside every known guest RAM slot. */
static void chain_signal(int sig, siginfo_t *info, void *ucontext)
{
    const struct sigaction *prev = NULL;
    if (sig == SIGSEGV && atomic_load_explicit(&prev_segv_valid, memory_order_acquire) != 0) {
        prev = &prev_segv;
    }
#ifdef __APPLE__
    else if (sig == SIGBUS && atomic_load_explicit(&prev_bus_valid, memory_order_acquire) != 0) {
        prev = &prev_bus;
    }
#endif
    if (prev != NULL) {
        if ((prev->sa_flags & SA_SIGINFO) != 0 && prev->sa_sigaction != NULL) {
            prev->sa_sigaction(sig, info, ucontext);
            return;
        }
        if (prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
            prev->sa_handler(sig);
            return;
        }
    }
    struct sigaction dfl = {0};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    (void)sigaction(sig, &dfl, NULL);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    (void)sigprocmask(SIG_UNBLOCK, &unblock, NULL);
    (void)raise(sig);
    _exit(128 + sig);
}

/* The page is open: true to retry the write, false once retrying has not helped. */
static bool open_page_fault(void)
{
    if (atomic_fetch_add_explicit(&stuck_count, 1u, memory_order_acq_rel) < STUCK_FAULTS) return true;
    atomic_store_explicit(&stuck_count, 0u, memory_order_release);
    return false;
}

static void fault_handler(int sig, siginfo_t *info, void *ucontext)
{
    const int saved_errno = errno;
    if (is_protection_fault(sig, info)) {
        const uintptr_t addr = (uintptr_t)info->si_addr;
        for (int i = 0; i < RAM_SLOTS; ++i) {
            RamSlot *slot = &ram_slots[i];
            const uintptr_t sbase = atomic_load_explicit(&slot->slot_base, memory_order_acquire);
            if (sbase == 0u) continue;
            /* Pairs with drain_handlers: the owner sees this count, or this sees the cleared base. */
            atomic_fetch_add_explicit(&slot->in_handler, 1u, memory_order_seq_cst);
            if (atomic_load_explicit(&slot->slot_base, memory_order_seq_cst) != sbase) {
                atomic_fetch_sub_explicit(&slot->in_handler, 1u, memory_order_release);
                continue;
            }
            const size_t ssize = atomic_load_explicit(&slot->slot_size, memory_order_acquire);
            if (addr < sbase || addr - sbase >= ssize) {
                atomic_fetch_sub_explicit(&slot->in_handler, 1u, memory_order_release);
                continue;
            }
            const uintptr_t base = atomic_load_explicit(&slot->active_base, memory_order_seq_cst);
            const size_t tsize = atomic_load_explicit(&slot->tracked_size, memory_order_acquire);
            bool handled = false;
            if (base == 0u || addr - base >= tsize) {
                /* Unarmed slot (or past tracked prefix): page is open now, retry the write. */
                handled = open_page_fault();
            } else {
                const size_t hp = (addr - base) / slot->host_page;
                const uintptr_t page_addr = base + hp * slot->host_page;
                if (mprotect((void *)page_addr, slot->host_page, PROT_READ | PROT_WRITE) == 0) {
                    if (atomic_exchange_explicit(&slot->page_state[hp], PAGE_WRITABLE,
                            memory_order_acq_rel) != PAGE_PROTECTED) {
                        handled = open_page_fault();
                    } else {
                        handled = true;
                        atomic_store_explicit(&stuck_count, 0u, memory_order_release);
                        /* Counted before it is listed; candidates checks in_handler for the gap. */
                        const size_t idx = atomic_fetch_add_explicit(&slot->dirty_count, 1u,
                            memory_order_release);
                        if (idx < slot->host_page_count) {
                            slot->dirty_pages[idx] = (uint32_t)hp;
                        } else {
                            atomic_store_explicit(&slot->overflow, 1, memory_order_release);
                        }
                    }
                } else if (mprotect((void *)base, tsize, PROT_READ | PROT_WRITE) == 0) {
                    /* VMA limit reached: unprotect all and fall back to full compare for this save. */
                    atomic_store_explicit(&slot->overflow, 1, memory_order_release);
                    atomic_store_explicit(&slot->page_state[hp], PAGE_WRITABLE, memory_order_release);
                    handled = true;
                }
            }
            atomic_fetch_sub_explicit(&slot->in_handler, 1u, memory_order_release);
            if (handled) {
                errno = saved_errno;
                return;
            }
            break;
        }
    }
    errno = saved_errno;
    chain_signal(sig, info, ucontext);
}

/* Caller holds slot_lock. Installed once and never removed so an in-flight
   fault racing with session end never hits a removed handler. */
static bool ensure_fault_handler(void)
{
    if (fault_handler_installed) return true;
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, NULL, &prev_segv) != 0) return false;
    atomic_store_explicit(&prev_segv_valid, 1, memory_order_release);
    if (sigaction(SIGSEGV, &sa, NULL) != 0) {
        atomic_store_explicit(&prev_segv_valid, 0, memory_order_release);
        return false;
    }
#ifdef __APPLE__
    if (sigaction(SIGBUS, NULL, &prev_bus) != 0) {
        (void)sigaction(SIGSEGV, &prev_segv, NULL);
        atomic_store_explicit(&prev_segv_valid, 0, memory_order_release);
        return false;
    }
    atomic_store_explicit(&prev_bus_valid, 1, memory_order_release);
    if (sigaction(SIGBUS, &sa, NULL) != 0) {
        (void)sigaction(SIGSEGV, &prev_segv, NULL);
        atomic_store_explicit(&prev_segv_valid, 0, memory_order_release);
        atomic_store_explicit(&prev_bus_valid, 0, memory_order_release);
        return false;
    }
#endif
    fault_handler_installed = true;
    return true;
}

/* Clears `base` (slot_base or active_base), then waits out the faults that read it before. */
static void drain_handlers(RamSlot *slot, _Atomic uintptr_t *base)
{
    atomic_store_explicit(base, 0u, memory_order_seq_cst);
    while (atomic_load_explicit(&slot->in_handler, memory_order_seq_cst) != 0u) {}
}

/* Caller holds slot_lock. Returns true only when the whole tracked range is
   writable again; otherwise keeps fault handling active so writes can still
   recover instead of tripping STUCK_FAULTS on an unarmed slot. */
static bool disarm_mprotect_slot(RamSlot *slot)
{
    if (atomic_load_explicit(&slot->active_base, memory_order_acquire) == 0u) return true;
    const size_t tsize = atomic_load_explicit(&slot->tracked_size, memory_order_relaxed);
    bool unprotected = mprotect(slot->base, tsize, PROT_READ | PROT_WRITE) == 0;
    if (!unprotected && slot->host_page != 0u) {
        unprotected = true;
        for (size_t off = 0u; off < tsize; off += slot->host_page) {
            if (mprotect(slot->base + off, slot->host_page, PROT_READ | PROT_WRITE) != 0) {
                unprotected = false;
            }
        }
    }
    if (!unprotected) return false;
    drain_handlers(slot, &slot->active_base);
    return true;
}

/* Caller holds slot_lock and the slot is disarmed, so no handler uses its page state or list. */
static bool arm_mprotect_slot(RamSlot *slot)
{
    if (!ensure_fault_handler()) return false;
    const size_t tsize = atomic_load_explicit(&slot->tracked_size, memory_order_relaxed);
    atomic_store_explicit(&slot->dirty_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&slot->overflow, 0, memory_order_relaxed);
    for (size_t i = 0u; i < slot->host_page_count; ++i) {
        atomic_store_explicit(&slot->page_state[i], PAGE_PROTECTED, memory_order_relaxed);
    }
    atomic_store_explicit(&slot->active_base, (uintptr_t)slot->base, memory_order_release);
    if (mprotect(slot->base, tsize, PROT_READ) != 0) {
        if (!disarm_mprotect_slot(slot)) {
            atomic_store_explicit(&slot->overflow, 1, memory_order_release);
            return true;
        }
        return false;
    }
    return true;
}
#endif

#ifdef RECOMP_LINUX_WRITE_WATCH
/* Fills up to `vec_len` regions of written pages in [start, end); the walk
   stops at *walk_end, short of `end` only when the regions ran out. */
static long scan_written(int pagemap, uintptr_t start, uintptr_t end, struct page_region *vec,
    size_t vec_len, uintptr_t *walk_end)
{
    struct pm_scan_arg arg = {0};
    arg.size = sizeof arg;
    arg.start = start;
    arg.end = end;
    arg.vec = (uintptr_t)vec;
    arg.vec_len = vec_len;
    arg.category_mask = PAGE_IS_WRITTEN;
    arg.return_mask = PAGE_IS_WRITTEN;
    const long found = ioctl(pagemap, PAGEMAP_SCAN, &arg);
    *walk_end = (uintptr_t)arg.walk_end;
    return found;
}

static bool write_protect(int uffd, const uint8_t *ram, size_t size)
{
    struct uffdio_writeprotect wp = {0};
    wp.range.start = (uintptr_t)ram;
    wp.range.len = size;
    wp.mode = UFFDIO_WRITEPROTECT_MODE_WP;
    return ioctl(uffd, UFFDIO_WRITEPROTECT, &wp) == 0;
}

/* A userfaultfd with async write-protect armed over the block, or -1. */
static int open_tracking(uint8_t *ram, size_t size)
{
    if (size % PAGE != 0u || sysconf(_SC_PAGESIZE) != (long)PAGE) return -1;
    const int pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (pagemap < 0) return -1;
    struct page_region probe;
    uintptr_t walk_end;
    const bool scans = scan_written(pagemap, (uintptr_t)ram, (uintptr_t)ram + size, &probe, 1u, &walk_end) >= 0;
    close(pagemap);
    if (!scans) return -1;
    int flags = O_CLOEXEC | O_NONBLOCK;
#ifdef UFFD_USER_MODE_ONLY
    flags |= UFFD_USER_MODE_ONLY; /* no privilege needed when vm.unprivileged_userfaultfd is 0 */
#endif
    const int uffd = (int)syscall(SYS_userfaultfd, flags);
    if (uffd < 0) return -1;
    struct uffdio_api api = {0};
    api.api = UFFD_API;
    api.features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED;
    struct uffdio_register reg = {0};
    reg.range.start = (uintptr_t)ram;
    reg.range.len = size;
    reg.mode = UFFDIO_REGISTER_MODE_WP;
    if (ioctl(uffd, UFFDIO_API, &api) == 0 && ioctl(uffd, UFFDIO_REGISTER, &reg) == 0 &&
        write_protect(uffd, ram, size)) {
        return uffd;
    }
    close(uffd);
    return -1;
}
#endif

uint8_t *recomp_guest_ram_allocate(size_t size, bool *write_watch)
{
#ifdef _WIN32
    *write_watch = true;
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
#else
    *write_watch = false;
    if (size == 0u) return NULL;
    lock_slots();
    int slot = -1;
    for (int i = 0; slot < 0 && i < RAM_SLOTS; ++i) {
        if (ram_slots[i].base == NULL) slot = i;
    }
    if (slot >= 0) {
        void *block = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (block == MAP_FAILED) {
            unlock_slots();
            return NULL;
        }
        int uffd = -1;
#ifdef RECOMP_LINUX_WRITE_WATCH
        if (!force_mprotect_test) uffd = open_tracking(block, size);
#endif
        const long page_raw = sysconf(_SC_PAGESIZE);
        const size_t host_page = page_raw > 0 ? (size_t)page_raw : 0u;
        bool mprotect_ok = false;
        if (uffd < 0 && host_page >= PAGE && host_page % PAGE == 0u && size % host_page == 0u) {
            /* Probe mprotect once so platforms that deny it report write_watch=false early. */
            if (mprotect(block, host_page, PROT_READ) == 0) {
                if (mprotect(block, host_page, PROT_READ | PROT_WRITE) != 0) {
                    munmap(block, size);
                    unlock_slots();
                    return NULL;
                }
                mprotect_ok = true;
            }
        }
        ram_slots[slot].base = block;
        ram_slots[slot].size = size;
        ram_slots[slot].uffd = uffd;
        ram_slots[slot].mprotect_capable = mprotect_ok;
        ram_slots[slot].host_page = host_page;
        atomic_store_explicit(&ram_slots[slot].active_base, 0u, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].tracked_size, 0u, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].slot_size, size, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].slot_base, (uintptr_t)block, memory_order_release);
        *write_watch = uffd >= 0 || mprotect_ok;
        unlock_slots();
        return block;
    }
    unlock_slots();
    return calloc(size, 1u);
#endif
}

void recomp_guest_ram_free(uint8_t *ram)
{
#ifdef _WIN32
    if (ram != NULL) VirtualFree(ram, 0u, MEM_RELEASE);
#else
    if (ram == NULL) return;
    lock_slots();
    const int slot = ram_slot(ram);
    if (slot >= 0) {
        disarm_mprotect_slot(&ram_slots[slot]);
        drain_handlers(&ram_slots[slot], &ram_slots[slot].slot_base);
        free(ram_slots[slot].page_state);
        free(ram_slots[slot].dirty_pages);
        if (ram_slots[slot].uffd >= 0) close(ram_slots[slot].uffd);
        const size_t size = ram_slots[slot].size;
        /* Leave slot_base, active_base (already 0) and in_handler untouched: a fault on
           another slot can still finish its slot_base recheck and balance in_handler. */
        ram_slots[slot].base = NULL;
        ram_slots[slot].size = 0u;
        ram_slots[slot].uffd = -1;
        ram_slots[slot].mprotect_capable = false;
        ram_slots[slot].host_page = 0u;
        ram_slots[slot].host_page_count = 0u;
        ram_slots[slot].page_state = NULL;
        ram_slots[slot].dirty_pages = NULL;
        atomic_store_explicit(&ram_slots[slot].slot_size, 0u, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].tracked_size, 0u, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].dirty_count, 0u, memory_order_relaxed);
        atomic_store_explicit(&ram_slots[slot].overflow, 0, memory_order_relaxed);
        unlock_slots();
        munmap(ram, size);
        return;
    }
    unlock_slots();
    free(ram);
#endif
}

static size_t (*ram_end)(void);

void recomp_guest_ram_set_end(size_t (*end)(void)) { ram_end = end; }

size_t recomp_snapshots_used(const RecompGuestSnapshots *s)
{
    if (ram_end == NULL) return s->size;
    const size_t end = ram_end();
    if (end >= s->size) return s->size;
    /* Round up to a snapshot page so partial trailing pages are never dropped
       and kernel write-watch APIs (GetWriteWatch / UFFDIO_WRITEPROTECT /
       PAGEMAP_SCAN) always receive a page-aligned length. */
    const size_t mask = (size_t)PAGE - 1u;
    const size_t aligned = end > SIZE_MAX - mask ? s->size : (end + mask) & ~mask;
    return aligned < s->size ? aligned : s->size;
}

#ifdef _WIN32
/* The snapshot that last restarted write watch, NULL before the first restart.
   The list belongs to the RAM block, so another's restart may have dropped
   writes these never saw. */
static const RecompGuestSnapshots *watch_owner;
#endif

static void reset_tracking(RecompGuestSnapshots *s)
{
    const size_t used = recomp_snapshots_used(s);
#ifdef _WIN32
    if (s->write_watch) {
        if (used != 0u) ResetWriteWatch(s->ram, used);
        watch_owner = s;
    }
#else
    if (s->mprotect_watch) {
        lock_slots();
        const int slot = ram_slot(s->ram);
        if (slot >= 0 && ram_slots[slot].page_state != NULL) {
            /* A fault still in flight would list its page in the new epoch, so disarm first. */
            if (!disarm_mprotect_slot(&ram_slots[slot])) {
                atomic_store_explicit(&ram_slots[slot].overflow, 1, memory_order_release);
            } else if (arm_mprotect_slot(&ram_slots[slot])) {
                s->mprotect_armed = true;
            } else if (s->mprotect_armed) {
                /* Compare every page; the next save tries to arm again. */
                atomic_store_explicit(&ram_slots[slot].overflow, 1, memory_order_release);
            } else {
                /* mprotect_watch stays set: recomp_snapshots_free still owns the slot's buffers. */
                s->write_watch = false;
            }
        }
        unlock_slots();
        return;
    }
#ifdef RECOMP_LINUX_WRITE_WATCH
    /* Init only enables write_watch for a block with a slot, and the caller
       owns the block until it frees it. */
    if (s->write_watch && used != 0u) (void)write_protect(ram_slots[ram_slot(s->ram)].uffd, s->ram, used);
#else
    (void)used;
    (void)s;
#endif
#endif
}

/* Returns how many candidate pages may differ from the shadow, filling
   s->watch_addresses when *watched is true. Returns SIZE_MAX on failure. */
static size_t candidates(RecompGuestSnapshots *s, bool *watched)
{
    *watched = false;
    const size_t used = recomp_snapshots_used(s);
    if (used == 0u) return 0u;
#ifdef _WIN32
    if (s->write_watch) {
        ULONG_PTR found = used / PAGE;
        DWORD granularity = 0u;
        if (GetWriteWatch(0u, s->ram, used, s->watch_addresses, &found, &granularity) != 0u ||
            granularity != PAGE) {
            return SIZE_MAX;
        }
        *watched = true;
        return found;
    }
#else
    if (s->write_watch && s->mprotect_watch) {
        if (!s->mprotect_armed) return used / PAGE;
        const int slot_idx = ram_slot(s->ram);
        if (slot_idx < 0) return SIZE_MAX;
        RamSlot *slot = &ram_slots[slot_idx];
        /* In this order: a fault counted in `dirty` has either left the handler, so its
           entry is written, or still shows in in_handler. A fault in flight has opened
           its page but may not have listed it, so compare every page instead. */
        const size_t dirty = atomic_load_explicit(&slot->dirty_count, memory_order_acquire);
        if (atomic_load_explicit(&slot->in_handler, memory_order_acquire) != 0u ||
            atomic_load_explicit(&slot->overflow, memory_order_acquire) != 0 ||
            dirty > slot->host_page_count) {
            return used / PAGE;
        }
        const size_t sub_pages = slot->host_page / PAGE;
        const size_t total_pages = used / PAGE;
        size_t found = 0u;
        for (size_t i = 0u; i < dirty; ++i) {
            const size_t base_page = (size_t)slot->dirty_pages[i] * sub_pages;
            for (size_t sub = 0u; sub < sub_pages && base_page + sub < total_pages && found < total_pages; ++sub) {
                s->watch_addresses[found++] = s->ram + (base_page + sub) * PAGE;
            }
        }
        *watched = true;
        return found;
    }
#ifdef RECOMP_LINUX_WRITE_WATCH
    if (s->write_watch) {
        struct page_region vec[256];
        const uintptr_t end = (uintptr_t)s->ram + used;
        uintptr_t start = (uintptr_t)s->ram;
        size_t found = 0u;
        while (start < end) {
            uintptr_t walk_end;
            const long regions = scan_written(s->pagemap_fd, start, end, vec, sizeof vec / sizeof *vec, &walk_end);
            if (regions < 0 || walk_end <= start || walk_end > end) return SIZE_MAX;
            for (long i = 0; i < regions; ++i) {
                for (uint64_t page = vec[i].start; page < vec[i].end && found < used / PAGE; page += PAGE) {
                    s->watch_addresses[found++] = (void *)(uintptr_t)page;
                }
            }
            start = walk_end;
        }
        *watched = true;
        return found;
    }
#endif
#endif
    return used / PAGE;
}

static size_t candidate_page(const RecompGuestSnapshots *s, bool watched, size_t i)
{
    return watched ? (size_t)((uint8_t *)s->watch_addresses[i] - s->ram) / PAGE : i;
}

/* Tracking starts again only once its list is mostly pages that no longer
   change. After a reset the first write to each page faults, about 0.7 us
   under kernel tracking or a few us through a POSIX signal handler, against
   ~0.1 us to compare a 4 KB page. Callers stop every writer, so no write
   falls between a compare and this. */
static void retrack(RecompGuestSnapshots *s, bool watched, size_t written, size_t changed)
{
#ifndef _WIN32
    if (s->mprotect_watch && s->mprotect_armed) {
        const int slot_idx = ram_slot(s->ram);
        if (slot_idx >= 0) {
            RamSlot *slot = &ram_slots[slot_idx];
            if (atomic_load_explicit(&slot->overflow, memory_order_acquire) != 0) {
                reset_tracking(s);
                return;
            }
            const size_t sub_pages = slot->host_page / PAGE;
            /* Scale by host/snapshot page ratio so 16 KB pages do not reset every frame. */
            if (watched && written > 4u * sub_pages * changed + 64u * sub_pages) reset_tracking(s);
            return;
        }
    }
#endif
    if (watched && written > 2u * changed + 64u) reset_tracking(s);
}

/* A page whose shadow changed is hashed again at the next recomp_snapshots_hash. */
static void hash_stale(RecompGuestSnapshots *s, size_t page)
{
    if (s->hash_stale != NULL) s->hash_stale[page / 8u] |= (uint8_t)(1u << (page % 8u));
}

/* Makes the shadow equal RAM and starts tracking. When `owner` was the last to
   restart write watch, only the pages it lists can differ: from the shadow a
   finished session left, or, with NULL, from the zeroes a RAM block starts as.
   Elsewhere tracking may have paused, so all RAM in use is copied. */
static void take_shadow(RecompGuestSnapshots *s, const RecompGuestSnapshots *owner)
{
    bool watched = false;
    size_t written = 0u;
#ifdef _WIN32
    if (watch_owner == owner) written = candidates(s, &watched);
#endif
    /* Reset before copying: a write in between is only reported, never lost.
       An init that armed mprotect has just reset. */
    if (owner != NULL || !s->mprotect_armed) reset_tracking(s);
    if (!watched) memcpy(s->shadow, s->ram, recomp_snapshots_used(s));
    for (size_t i = 0u; watched && i < written; ++i) {
        const size_t offset = candidate_page(s, watched, i) * PAGE;
        memcpy(s->shadow + offset, s->ram + offset, PAGE);
    }
}

bool recomp_snapshots_init(RecompGuestSnapshots *s, uint8_t *ram, size_t size,
    bool write_watch, size_t slot_count)
{
    memset(s, 0, sizeof *s);
    s->pagemap_fd = -1;
    if (ram == NULL || size == 0u || size % PAGE != 0u || size / PAGE > UINT32_MAX ||
        slot_count == 0u) {
        return false;
    }
    const size_t page_count = size / PAGE;
    s->ram = ram;
    s->size = size;
#ifdef _WIN32
    s->write_watch = write_watch;
#else
    /* Only a block from recomp_guest_ram_allocate with tracking is watched. */
    lock_slots();
    const int slot_idx = write_watch ? ram_slot(ram) : -1;
#ifdef RECOMP_LINUX_WRITE_WATCH
    if (slot_idx >= 0 && ram_slots[slot_idx].uffd >= 0 && ram_slots[slot_idx].size >= size) {
        s->pagemap_fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
        s->write_watch = s->pagemap_fd >= 0;
    }
#endif
    bool want_mprotect = false;
    if (!s->write_watch && slot_idx >= 0 && ram_slots[slot_idx].mprotect_capable &&
        ram_slots[slot_idx].size >= size && size % ram_slots[slot_idx].host_page == 0u &&
        ram_slots[slot_idx].page_state == NULL) {
        want_mprotect = true;
    }
    unlock_slots();
#endif
    s->slot_count = slot_count;
    s->newest = slot_count - 1u;
    s->shadow = calloc(1u, size); /* zero, as RAM is where it was never written */
    s->records = calloc(slot_count, sizeof *s->records);
    s->restored = malloc((page_count + 7u) / 8u);
#ifndef _WIN32
    const bool need_watch_buf = s->write_watch || want_mprotect;
#else
    const bool need_watch_buf = s->write_watch;
#endif
    if (need_watch_buf) s->watch_addresses = malloc(page_count * sizeof *s->watch_addresses);
    if (s->shadow == NULL || s->records == NULL || s->restored == NULL ||
        (need_watch_buf && s->watch_addresses == NULL)) {
        recomp_snapshots_free(s);
        return false;
    }
#ifndef _WIN32
    if (want_mprotect) {
        lock_slots();
        const int idx = ram_slot(ram);
        if (idx >= 0 && ram_slots[idx].page_state == NULL) {
            RamSlot *slot = &ram_slots[idx];
            const size_t hcount = size / slot->host_page;
            _Atomic uint8_t *states = malloc(hcount * sizeof *states);
            uint32_t *dirty = malloc(hcount * sizeof *dirty);
            if (states != NULL && dirty != NULL) {
                atomic_store_explicit(&slot->tracked_size, size, memory_order_relaxed);
                slot->host_page_count = hcount;
                slot->page_state = states;
                slot->dirty_pages = dirty;
                if (arm_mprotect_slot(slot)) {
                    s->write_watch = true;
                    s->mprotect_watch = true;
                    s->mprotect_armed = true;
                } else {
                    free(states);
                    free(dirty);
                    slot->page_state = NULL;
                    slot->dirty_pages = NULL;
                }
            } else {
                free(states);
                free(dirty);
            }
        }
        unlock_slots();
    }
#endif
    take_shadow(s, NULL);
    return true;
}

static bool reserve(RecompSnapshotRecord *record, size_t count)
{
    if (count <= record->capacity) return true;
    uint32_t *pages = realloc(record->pages, count * sizeof *pages);
    if (pages == NULL) return false;
    record->pages = pages;
    uint8_t *data = realloc(record->data, count * PAGE);
    if (data == NULL) return false;
    record->data = data;
    record->capacity = count;
    return true;
}

bool recomp_snapshots_save(RecompGuestSnapshots *s)
{
    bool watched;
    const size_t written = candidates(s, &watched);
    const size_t next = (s->newest + 1u) % s->slot_count;
    RecompSnapshotRecord *record = &s->records[next];
    size_t count = 0u;
    bool ok = written != SIZE_MAX;
    /* Each changed page is compared once, then its old bytes go to the record
       and its new ones to the shadow. */
    for (size_t i = 0u; ok && i < written; ++i) {
        const size_t page = candidate_page(s, watched, i);
        const size_t offset = page * PAGE;
        if (memcmp(s->ram + offset, s->shadow + offset, PAGE) == 0) continue;
        ok = count < record->capacity || reserve(record, record->capacity != 0u ? 2u * record->capacity : 64u);
        if (!ok) break;
        record->pages[count] = (uint32_t)page;
        memcpy(record->data + count * PAGE, s->shadow + offset, PAGE);
        memcpy(s->shadow + offset, s->ram + offset, PAGE);
        hash_stale(s, page);
        ++count;
    }
    if (!ok) {
        s->depth = 0u;
        reset_tracking(s);
        memcpy(s->shadow, s->ram, s->size);
        if (s->hash_stale != NULL) memset(s->hash_stale, 0xff, (s->size / PAGE + 7u) / 8u);
        return false;
    }
    record->count = count;
    retrack(s, watched, written, count);
    s->newest = next;
    if (s->depth < s->slot_count) ++s->depth;
    return true;
}

bool recomp_snapshots_load(RecompGuestSnapshots *s, size_t back)
{
    if (back > s->depth) return false;
    /* Read before any write below, which tracking would count as the game's. */
    bool watched;
    const size_t written = candidates(s, &watched);
    if (written == SIZE_MAX) return false;
    /* A page takes its value from the oldest undone record that holds it, else
       from the shadow. Walking oldest first writes each page once; a fight
       writes most of the same pages every frame. */
    size_t changed = 0u;
    memset(s->restored, 0, (s->size / PAGE + 7u) / 8u);
    for (size_t step = back; step-- > 0u;) {
        RecompSnapshotRecord *record = &s->records[(s->newest + s->slot_count - step) % s->slot_count];
        for (size_t i = 0u; i < record->count; ++i) {
            const uint32_t page = record->pages[i];
            if ((s->restored[page / 8u] & (1u << (page % 8u))) != 0u) continue;
            s->restored[page / 8u] |= (uint8_t)(1u << (page % 8u));
            const size_t offset = (size_t)page * PAGE;
            memcpy(s->ram + offset, record->data + i * PAGE, PAGE);
            memcpy(s->shadow + offset, record->data + i * PAGE, PAGE);
            hash_stale(s, page);
            ++changed;
        }
        record->count = 0u;
    }
    /* Pages the records restored need no compare; the rest go back to the shadow. */
    for (size_t i = 0u; i < written; ++i) {
        const size_t page = candidate_page(s, watched, i);
        if ((s->restored[page / 8u] & (1u << (page % 8u))) != 0u) continue;
        const size_t offset = page * PAGE;
        if (memcmp(s->ram + offset, s->shadow + offset, PAGE) == 0) continue;
        memcpy(s->ram + offset, s->shadow + offset, PAGE);
        ++changed;
    }
    /* Reset only after the restore's own writes, or they would be tracked. */
    retrack(s, watched, written, changed);
    s->newest = (s->newest + s->slot_count - back) % s->slot_count;
    s->depth -= back;
    /* The restore's own writes leave RAM equal to the shadow, so the next save drops them. */
    return true;
}

static uint64_t rotl(uint64_t x, unsigned r) { return x << r | x >> (64u - r); }

/* Eight multiply-rotate lanes, seeded with the page's index so equal pages
   at different addresses differ; about 20 GB/s on a cached page. */
static uint64_t page_hash(const uint8_t *data, uint64_t seed)
{
    const uint64_t k1 = 0x9e3779b185ebca87u, k2 = 0xc2b2ae3d27d4eb4fu;
    uint64_t lane[8];
    for (unsigned j = 0u; j < 8u; ++j) lane[j] = seed + j * k2;
    for (size_t i = 0u; i < PAGE; i += 64u) {
        for (unsigned j = 0u; j < 8u; ++j) {
            uint64_t word;
            memcpy(&word, data + i + 8u * j, sizeof word);
            lane[j] = rotl((lane[j] ^ word) * k1, 29u);
        }
    }
    uint64_t h = 0u;
    for (unsigned j = 0u; j < 8u; ++j) h = (h ^ lane[j]) * k2;
    h ^= h >> 33;
    h *= k1;
    return h ^ h >> 29;
}

/* Hashes one page of the shadow, with the stored ranges read as zero, into the sum. */
static void rehash_page(RecompGuestSnapshots *s, size_t page)
{
    const size_t offset = page * PAGE;
    const uint8_t *data = s->shadow + offset;
    uint8_t masked[PAGE];
    for (size_t i = 0u; i < s->hash_ignored_count; ++i) {
        const RecompRamRange *range = &s->hash_ignored[i];
        const size_t start = range->start > offset ? range->start : offset;
        const size_t stop = range->stop < offset + PAGE ? range->stop : offset + PAGE;
        if (start >= stop) continue;
        if (stop - start == PAGE) {
            data = NULL; /* wholly ignored: a constant 0, so moving stacks cost little */
            break;
        }
        if (data != masked) {
            memcpy(masked, data, PAGE);
            data = masked;
        }
        memset(masked + (start - offset), 0, stop - start);
    }
    const uint64_t h = data != NULL ? page_hash(data, page) : 0u;
    s->hash += h - s->page_hashes[page];
    s->page_hashes[page] = h;
}

static void rehash_all(RecompGuestSnapshots *s)
{
    for (size_t page = 0u; page < s->size / PAGE; ++page) rehash_page(s, page);
    memset(s->hash_stale, 0, (s->size / PAGE + 7u) / 8u);
}

static void rehash_stale(RecompGuestSnapshots *s)
{
    for (size_t byte = 0u; byte < (s->size / PAGE + 7u) / 8u; ++byte) {
        /* The last byte's high bits are past the last page after a 0xff fill. */
        for (unsigned bit = 0u; s->hash_stale[byte] != 0u && bit < 8u && byte * 8u + bit < s->size / PAGE; ++bit) {
            if ((s->hash_stale[byte] & (1u << bit)) != 0u) rehash_page(s, byte * 8u + bit);
        }
        s->hash_stale[byte] = 0u;
    }
}

static void rehash_ranges(RecompGuestSnapshots *s, const RecompRamRange *ranges, size_t count)
{
    for (size_t i = 0u; i < count; ++i)
        for (size_t page = ranges[i].start / PAGE; page < s->size / PAGE && page * PAGE < ranges[i].stop; ++page)
            rehash_page(s, page);
}

bool recomp_snapshots_hash(RecompGuestSnapshots *s, const RecompRamRange *ignored, size_t count, uint64_t *hash)
{
    if (count > RECOMP_SNAPSHOT_HASH_RANGES) return false;
    const bool moved = count != s->hash_ignored_count ||
        (count != 0u && memcmp(ignored, s->hash_ignored, count * sizeof *ignored) != 0);
    RecompRamRange old[RECOMP_SNAPSHOT_HASH_RANGES];
    const size_t old_count = s->hash_ignored_count;
    if (old_count != 0u) memcpy(old, s->hash_ignored, old_count * sizeof *old);
    if (count != 0u) memcpy(s->hash_ignored, ignored, count * sizeof *ignored);
    s->hash_ignored_count = count;
    if (s->page_hashes == NULL) {
        s->page_hashes = calloc(s->size / PAGE, sizeof *s->page_hashes);
        s->hash_stale = malloc((s->size / PAGE + 7u) / 8u);
        if (s->page_hashes == NULL || s->hash_stale == NULL) {
            free(s->page_hashes);
            free(s->hash_stale);
            s->page_hashes = NULL;
            s->hash_stale = NULL;
            return false;
        }
        s->hash = 0u;
        rehash_all(s);
    } else {
        rehash_stale(s);
        if (moved) {
            /* A range that moved changes the mask of pages no save touched. */
            rehash_ranges(s, old, old_count);
            rehash_ranges(s, ignored, count);
        }
    }
    *hash = s->hash;
    return true;
}

void recomp_snapshots_reset(RecompGuestSnapshots *s)
{
    for (size_t i = 0u; i < s->slot_count; ++i) s->records[i].count = 0u;
    s->newest = s->slot_count - 1u;
    s->depth = 0u;
    take_shadow(s, s);
    /* The page hashes belong to the old shadow. */
    free(s->page_hashes);
    free(s->hash_stale);
    s->page_hashes = NULL;
    s->hash_stale = NULL;
    s->hash = 0u;
    s->hash_ignored_count = 0u;
}

void recomp_snapshots_pause(RecompGuestSnapshots *s)
{
#ifndef _WIN32
    if (s == NULL || !s->mprotect_watch || !s->mprotect_armed) return;
    lock_slots();
    const int slot = ram_slot(s->ram);
    if (slot < 0 || disarm_mprotect_slot(&ram_slots[slot])) {
        s->mprotect_armed = false;
    }
    unlock_slots();
#else
    (void)s;
#endif
}

void recomp_snapshots_free(RecompGuestSnapshots *s)
{
    recomp_snapshots_pause(s);
    if (s->records != NULL) {
        for (size_t i = 0u; i < s->slot_count; ++i) {
            free(s->records[i].pages);
            free(s->records[i].data);
        }
    }
#ifndef _WIN32
    if (s->mprotect_watch && !s->mprotect_armed) {
        lock_slots();
        const int slot = ram_slot(s->ram);
        if (slot >= 0) {
            free(ram_slots[slot].page_state);
            free(ram_slots[slot].dirty_pages);
            ram_slots[slot].page_state = NULL;
            ram_slots[slot].dirty_pages = NULL;
            ram_slots[slot].host_page_count = 0u;
            atomic_store_explicit(&ram_slots[slot].tracked_size, 0u, memory_order_relaxed);
            atomic_store_explicit(&ram_slots[slot].dirty_count, 0u, memory_order_relaxed);
            atomic_store_explicit(&ram_slots[slot].overflow, 0, memory_order_relaxed);
        }
        unlock_slots();
    }
#ifdef RECOMP_LINUX_WRITE_WATCH
    if (s->write_watch && !s->mprotect_watch && s->pagemap_fd >= 0) close(s->pagemap_fd);
#endif
#endif
    free(s->records);
    free(s->shadow);
    free(s->restored);
    free(s->watch_addresses);
    free(s->page_hashes);
    free(s->hash_stale);
    memset(s, 0, sizeof *s);
    s->pagemap_fd = -1;
}
