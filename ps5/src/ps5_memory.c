#include "ps5_platform.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifdef __PROSPERO__
#include <ps5/kernel.h>
/* Standard PS5 libkernel direct-memory prototypes (from ps5-payload-dev/sdk) */
extern int sceKernelAllocateDirectMemory(int64_t searchStart, int64_t searchEnd,
                                         size_t len, size_t alignment,
                                         int memoryType, int64_t *physAddrOut);
extern int sceKernelReleaseDirectMemory(int64_t start, size_t len);
extern int sceKernelMapDirectMemory(void **addr, size_t len, int prot, int flags,
                                    int64_t directMemoryStart, size_t alignment);
extern int sceKernelMunmap(void *addr, size_t len);
extern int sceKernelMprotect(const void *addr, size_t len, int prot);
#ifndef SCE_KERNEL_WB_ONION
#define SCE_KERNEL_WB_ONION 0
#endif
#endif

static size_t align_up(size_t val, size_t align) {
    if (align == 0) return val;
    return (val + align - 1) & ~(align - 1);
}

bool ps5_alloc_direct_memory(size_t size, size_t alignment, bool executable, Ps5MemRegion *out) {
    if (!out || size == 0) return false;
    memset(out, 0, sizeof(*out));

    size_t page_align = alignment < 0x4000 ? 0x4000 : alignment;
    size_t alloc_size = align_up(size, page_align);

#ifdef __PROSPERO__
    int64_t phys_off = 0;
    /* Search entire 12 GB direct memory space */
    int rc = sceKernelAllocateDirectMemory(0, 0x300000000LL, alloc_size, page_align,
                                           SCE_KERNEL_WB_ONION, &phys_off);
    if (rc < 0) {
        ps5_log("[MEM] sceKernelAllocateDirectMemory(%zu) failed: 0x%08x", alloc_size, rc);
        return false;
    }

    void *mapped = NULL;
    /* PS5 direct memory refuses PROT_EXEC at map time; map RW first, then mprotect RWX. */
    rc = sceKernelMapDirectMemory(&mapped, alloc_size, PROT_READ | PROT_WRITE, 0,
                                  phys_off, page_align);
    if (rc < 0) {
        ps5_log("[MEM] sceKernelMapDirectMemory(%zu) failed: 0x%08x", alloc_size, rc);
        sceKernelReleaseDirectMemory(phys_off, alloc_size);
        return false;
    }

    if (executable) {
        rc = sceKernelMprotect(mapped, alloc_size, PROT_READ | PROT_WRITE | PROT_EXEC);
        if (rc < 0) {
            ps5_log("[MEM] sceKernelMprotect(RWX) failed: 0x%08x", rc);
            sceKernelMunmap(mapped, alloc_size);
            sceKernelReleaseDirectMemory(phys_off, alloc_size);
            return false;
        }
    }

    out->base        = mapped;
    out->size        = alloc_size;
    out->phys_offset = phys_off;
    out->is_direct   = true;
    ps5_log("[MEM] Mapped %zu MB direct memory at %p (exec=%d)",
            alloc_size / (1024 * 1024), mapped, (int)executable);
    return true;
#else
    int prot = PROT_READ | PROT_WRITE | (executable ? PROT_EXEC : 0);
    void *mapped = mmap(NULL, alloc_size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped == MAP_FAILED) return false;
    out->base      = mapped;
    out->size      = alloc_size;
    out->is_direct = false;
    return true;
#endif
}

void ps5_free_direct_memory(Ps5MemRegion *region) {
    if (!region || !region->base) return;
#ifdef __PROSPERO__
    if (region->is_direct) {
        sceKernelMunmap(region->base, region->size);
        sceKernelReleaseDirectMemory(region->phys_offset, region->size);
    } else {
        munmap(region->base, region->size);
    }
#else
    munmap(region->base, region->size);
#endif
    memset(region, 0, sizeof(*region));
}

/* =========================================================================
 * SIGSEGV / SIGBUS Write-Watch (replaces Linux userfaultfd / Win32 guards)
 * ========================================================================= */

static uint8_t  *g_ww_base       = NULL;
static size_t    g_ww_size       = 0;
static size_t    g_ww_num_pages  = 0;
static uint64_t *g_ww_dirty_bits = NULL;
static struct sigaction g_prev_segv;
static struct sigaction g_prev_bus;
static bool      g_ww_active     = false;

static const size_t WW_PAGE_SHIFT = 14; /* 16 KiB pages on PS5 */
static const size_t WW_PAGE_SIZE  = (1ULL << 14);

static void ps5_ww_signal_handler(int sig, siginfo_t *info, void *uctx) {
    uintptr_t addr = (uintptr_t)info->si_addr;
    uintptr_t base = (uintptr_t)g_ww_base;

    if (g_ww_base && addr >= base && addr < base + g_ww_size) {
        size_t page = (addr - base) >> WW_PAGE_SHIFT;
        uintptr_t page_addr = base + (page << WW_PAGE_SHIFT);

        __atomic_fetch_or(&g_ww_dirty_bits[page >> 6],
                          (1ULL << (page & 63)), __ATOMIC_RELEASE);

        /* Re-enable write access so faulting instruction succeeds on resume */
#ifdef __PROSPERO__
        sceKernelMprotect((void *)page_addr, WW_PAGE_SIZE, PROT_READ | PROT_WRITE);
#else
        mprotect((void *)page_addr, WW_PAGE_SIZE, PROT_READ | PROT_WRITE);
#endif
        return;
    }

    /* Forward unrelated faults to previous handler */
    struct sigaction *prev = (sig == SIGBUS) ? &g_prev_bus : &g_prev_segv;
    if (prev->sa_flags & SA_SIGINFO) {
        prev->sa_sigaction(sig, info, uctx);
    } else if (prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

bool ps5_writewatch_init(void *guest_base, size_t guest_size) {
    if (g_ww_active) ps5_writewatch_shutdown();

    g_ww_base      = (uint8_t *)guest_base;
    g_ww_size      = guest_size;
    g_ww_num_pages = (guest_size + WW_PAGE_SIZE - 1) >> WW_PAGE_SHIFT;
    size_t words   = (g_ww_num_pages + 63) >> 6;

    g_ww_dirty_bits = (uint64_t *)calloc(words, sizeof(uint64_t));
    if (!g_ww_dirty_bits) return false;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = ps5_ww_signal_handler;
    sa.sa_flags     = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGSEGV, &sa, &g_prev_segv) != 0 ||
        sigaction(SIGBUS,  &sa, &g_prev_bus)  != 0) {
        free(g_ww_dirty_bits);
        g_ww_dirty_bits = NULL;
        return false;
    }

    g_ww_active = true;
    ps5_log("[WW] Installed SIGSEGV/SIGBUS write-watch (%zu pages @ 16 KiB)", g_ww_num_pages);
    return true;
}

void ps5_writewatch_shutdown(void) {
    if (!g_ww_active) return;
    sigaction(SIGSEGV, &g_prev_segv, NULL);
    sigaction(SIGBUS,  &g_prev_bus,  NULL);
    free(g_ww_dirty_bits);
    g_ww_dirty_bits = NULL;
    g_ww_base       = NULL;
    g_ww_size       = 0;
    g_ww_active     = false;
}

void ps5_writewatch_protect_range(uintptr_t guest_offset, size_t len) {
    if (!g_ww_active || !g_ww_base || len == 0) return;

    uintptr_t start = guest_offset & ~(WW_PAGE_SIZE - 1);
    uintptr_t end   = align_up(guest_offset + len, WW_PAGE_SIZE);
    if (end > g_ww_size) end = g_ww_size;

    void *ptr = g_ww_base + start;
#ifdef __PROSPERO__
    sceKernelMprotect(ptr, end - start, PROT_READ);
#else
    mprotect(ptr, end - start, PROT_READ);
#endif
}

bool ps5_writewatch_consume_dirty_page(size_t page_index) {
    if (!g_ww_dirty_bits || page_index >= g_ww_num_pages) return false;
    uint64_t mask = 1ULL << (page_index & 63);
    uint64_t prev = __atomic_fetch_and(&g_ww_dirty_bits[page_index >> 6], ~mask, __ATOMIC_ACQ_REL);
    return (prev & mask) != 0;
}

void ps5_writewatch_flush_all_dirty(void (*cb)(uintptr_t offset, size_t len, void *ctx), void *ctx) {
    if (!g_ww_dirty_bits || !cb) return;
    size_t words = (g_ww_num_pages + 63) >> 6;
    for (size_t w = 0; w < words; ++w) {
        uint64_t bits = __atomic_exchange_n(&g_ww_dirty_bits[w], 0ULL, __ATOMIC_ACQ_REL);
        while (bits) {
            int bit = __builtin_ctzll(bits);
            size_t page = (w << 6) + (size_t)bit;
            cb(page << WW_PAGE_SHIFT, WW_PAGE_SIZE, ctx);
            bits &= (bits - 1);
        }
    }
}
