/* Derived from Cloudiny / PS5 TOTK Recomp Contributors (MIT),
 * commit 4244c16445dd787943f9828e7847ee623cda093b.
 * See licenses/totk-ps5-recomp.txt. */
/*
 * ps5/platform_ps5.c
 *
 * PlayStation 5 implementation of totk-linux-native-recomp's
 * runtime/platform/platform.h using libkernel + libps5platform + Mesa RADV PS5.
 */

#include "platform/platform.h"
#include "plat_ps5.h"
#include "ps5_platform.h"
#include <ps5platform/shm.h>
#include <ps5platform/heap.h>

#include <cpuid.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <immintrin.h>
#include <pthread.h>
#include <pthread_np.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/umtx.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

/* Direct static Mesa RADV PS5 Vulkan ICD entry point */
extern void *vk_icdGetInstanceProcAddr(void *instance, const char *name);
extern int32_t sceKernelUsleep(uint32_t microseconds);
extern int32_t sceKernelDirectMemoryQuery(int64_t offset, int flags, void *info, size_t size);
extern void ps5_arc4random_buf(void *buf, size_t len);
extern int32_t sceSystemServiceHideSplashScreen(void);
extern int32_t scePthreadGetprio(pthread_t thread, int *prio);
extern int32_t scePthreadSetprio(pthread_t thread, int prio);
extern void rt_log(const char *fmt, ...);
extern const char *cfg_get(const char *name) __attribute__((weak));
extern void *kern_cpu(void) __attribute__((weak));
extern int kern_thread_state(uint32_t handle) __attribute__((weak));
extern uint64_t gfx_counters __attribute__((weak)); /* offset 0 of GfxStats is uint64_t frames */

static inline const char *ps5_cfg_or_env(const char *name) {
    const char *v = cfg_get ? cfg_get(name) : NULL;
    return (v && *v) ? v : getenv(name);
}

/* ---- Live PS5 diagnostic counters, thread sampler & watchdog ---- */
static volatile uint64_t g_wd_fibers = 0;
static volatile uint64_t g_wd_commits = 0;
static volatile uint64_t g_wd_ww_faults = 0;
static volatile uint64_t g_wd_threads_created = 0;
static volatile int32_t g_wd_started = 0;

typedef struct Ps5TrackedThr {
    pthread_t pt;
    char name[32];
    volatile int32_t active;
} Ps5TrackedThr;

#define WD_MAX_THR 32
static Ps5TrackedThr g_wd_thr[WD_MAX_THR];
static volatile int32_t g_wd_thr_n = 0;

typedef struct Ps5Sample {
    volatile int32_t armed;
    volatile int32_t done;
    uintptr_t rip;
    uintptr_t rsp;
    uintptr_t rbp;
    uintptr_t frames[6];
    int nframes;
    uint64_t guest_pc;
    uint64_t guest_lr;
} Ps5Sample;
static Ps5Sample g_wd_sample;

static void ps5_sample_handler(int sig, siginfo_t *si, void *uctx) {
    (void)sig; (void)si;
    if (!__atomic_load_n(&g_wd_sample.armed, __ATOMIC_ACQUIRE)) return;
    const ucontext_t *uc = (const ucontext_t *)uctx;
    uintptr_t rip = uc ? (uintptr_t)uc->uc_mcontext.mc_rip : 0;
    uintptr_t rsp = uc ? (uintptr_t)uc->uc_mcontext.mc_rsp : 0;
    uintptr_t rbp = uc ? (uintptr_t)uc->uc_mcontext.mc_rbp : 0;
    g_wd_sample.rip = rip;
    g_wd_sample.rsp = rsp;
    g_wd_sample.rbp = rbp;
    int nf = 0;
    uintptr_t lo = rsp, hi = rsp + (8u << 20);
    uintptr_t fp = rbp;
    while (nf < 6 && fp >= lo && fp < hi && !(fp & 7)) {
        g_wd_sample.frames[nf++] = ((const uintptr_t *)fp)[1];
        uintptr_t next = ((const uintptr_t *)fp)[0];
        if (next <= fp) break;
        fp = next;
    }
    g_wd_sample.nframes = nf;
    uint64_t gpc = 0, glr = 0;
    if (kern_cpu) {
        const uint64_t *cpu = (const uint64_t *)kern_cpu();
        if (cpu) {
            glr = cpu[30];
            gpc = cpu[33]; /* offset 264 = 33 * 8 */
        }
    }
    g_wd_sample.guest_pc = gpc;
    g_wd_sample.guest_lr = glr;
    __atomic_store_n(&g_wd_sample.armed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wd_sample.done, 1, __ATOMIC_RELEASE);
}

static void ps5_wd_sample_all(int sec) {
    uintptr_t ref = (uintptr_t)&plat_now_ns;
    int n = __atomic_load_n(&g_wd_thr_n, __ATOMIC_ACQUIRE);
    if (n > WD_MAX_THR) n = WD_MAX_THR;
    rt_log("ps5-samp: t=%ds ref(plat_now_ns)=%#llx tracked=%d", sec, (unsigned long long)ref, n);
    for (int i = 0; i < n; ++i) {
        if (!__atomic_load_n(&g_wd_thr[i].active, __ATOMIC_ACQUIRE)) continue;
        memset((void *)&g_wd_sample, 0, sizeof(g_wd_sample));
        __atomic_store_n(&g_wd_sample.armed, 1, __ATOMIC_RELEASE);
        if (pthread_kill(g_wd_thr[i].pt, SIGUSR1) != 0) {
            __atomic_store_n(&g_wd_sample.armed, 0, __ATOMIC_RELEASE);
            continue;
        }
        for (int w = 0; w < 50 && !__atomic_load_n(&g_wd_sample.done, __ATOMIC_ACQUIRE); ++w) {
            sceKernelUsleep(1000u);
        }
        __atomic_store_n(&g_wd_sample.armed, 0, __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_wd_sample.done, __ATOMIC_ACQUIRE)) {
            long long d0 = (long long)(g_wd_sample.rip - ref);
            long long f0 = g_wd_sample.nframes > 0 ? (long long)(g_wd_sample.frames[0] - ref) : 0;
            long long f1 = g_wd_sample.nframes > 1 ? (long long)(g_wd_sample.frames[1] - ref) : 0;
            long long f2 = g_wd_sample.nframes > 2 ? (long long)(g_wd_sample.frames[2] - ref) : 0;
            long long f3 = g_wd_sample.nframes > 3 ? (long long)(g_wd_sample.frames[3] - ref) : 0;
            rt_log("ps5-samp: [%d:%s] rip=%#llx(d=%+lld) bt=[%+lld,%+lld,%+lld,%+lld] gpc=%#llx glr=%#llx",
                   i, g_wd_thr[i].name, (unsigned long long)g_wd_sample.rip, d0,
                   f0, f1, f2, f3,
                   (unsigned long long)g_wd_sample.guest_pc,
                   (unsigned long long)g_wd_sample.guest_lr);
        } else {
            rt_log("ps5-samp: [%d:%s] no-reply (blocked/exited)", i, g_wd_thr[i].name);
        }
    }
    if (kern_thread_state) {
        char stbuf[256];
        int k = 0;
        for (uint32_t h = 0x1001; h <= 0x1014 && k < 220; ++h) {
            int st = kern_thread_state(h);
            if (st >= 0) k += snprintf(stbuf + k, sizeof(stbuf) - (size_t)k, " %#x=%d", h, st);
        }
        rt_log("ps5-samp: guest_states:%s", k ? stbuf : " none");
    }
}

static void *ps5_watchdog_thread(void *arg) {
    (void)arg;
    uint64_t last_fr = 0;
    int stuck_ticks = 0;
    int dumped_this_stall = 0;
    for (int tick = 1;; ++tick) {
        sceKernelUsleep(2000000u); /* 2s poll -> 0.000% CPU overhead */
        const char *verbose = ps5_cfg_or_env("TOTK_PS5_WATCHDOG");
        int log_boot = (verbose && strcmp(verbose, "1") == 0);
        if (log_boot && tick <= 15 && (tick % 3) == 0) {
            struct ps5_memory_stats s;
            unsigned long long free_mb = 0, flex_mb = 0;
            if (ps5_memory_query(&s)) {
                free_mb = (unsigned long long)(s.free_bytes >> 20);
                flex_mb = (unsigned long long)(s.flexible_bytes >> 20);
            }
            rt_log("ps5-wd: t=%ds thr=%llu fib=%llu com=%llu wwf=%llu free=%lluMiB flex=%lluMiB",
                   tick * 2,
                   (unsigned long long)__atomic_load_n(&g_wd_threads_created, __ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&g_wd_fibers, __ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&g_wd_commits, __ATOMIC_RELAXED),
                   (unsigned long long)__atomic_load_n(&g_wd_ww_faults, __ATOMIC_RELAXED),
                   free_mb, flex_mb);
        }
        /* Always-on zero-overhead freeze detector once rendering has started (frames >= 60). */
        uint64_t fr = (&gfx_counters != NULL) ? __atomic_load_n(&gfx_counters, __ATOMIC_RELAXED) : 0;
        if (fr < 60) {
            last_fr = fr;
            stuck_ticks = 0;
            dumped_this_stall = 0;
            continue;
        }
        if (fr == last_fr) {
            stuck_ticks++;
            if (stuck_ticks == 4 && !dumped_this_stall) { /* 8s stalled */
                dumped_this_stall = 1;
                struct ps5_memory_stats s;
                unsigned long long free_mb = 0, flex_mb = 0;
                if (ps5_memory_query(&s)) {
                    free_mb = (unsigned long long)(s.free_bytes >> 20);
                    flex_mb = (unsigned long long)(s.flexible_bytes >> 20);
                }
                rt_log("ps5-hang: FREEZE DETECTED at frame=%llu (8s stalled) thr=%llu free=%lluMiB flex=%lluMiB",
                       (unsigned long long)fr,
                       (unsigned long long)__atomic_load_n(&g_wd_threads_created, __ATOMIC_RELAXED),
                       free_mb, flex_mb);
                ps5_wd_sample_all(tick * 2);
            }
        } else {
            last_fr = fr;
            stuck_ticks = 0;
            dumped_this_stall = 0;
        }
    }
    return NULL;
}

static void ps5_start_watchdog(void) {
    const char *wd = ps5_cfg_or_env("TOTK_PS5_WATCHDOG");
    if (wd && strcmp(wd, "0") == 0) return;
    int32_t zero = 0;
    if (__atomic_compare_exchange_n(&g_wd_started, &zero, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = ps5_sample_handler;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR1, &sa, NULL);
        pthread_t pt;
        if (pthread_create(&pt, NULL, ps5_watchdog_thread, NULL) == 0) {
            pthread_detach(pt);
        }
    }
}

/* ---- Dynamic PS5 Storage Root (/data, /mnt/ext1 M.2, /mnt/ext0, /mnt/usb0) ---- */
/* ---- TSC Clock Scaling & Startup / klog hook ---- */
static PlatScale g_tsc_scale;
static uint64_t g_tsc_hz = 0;
static volatile int32_t g_tsc_ready = 0;

static inline void ps5_init_tsc_once(void) {
    if (__builtin_expect(__atomic_load_n(&g_tsc_ready, __ATOMIC_ACQUIRE) == 2, 1)) return;
    int32_t expected = 0;
    if (__atomic_compare_exchange_n(&g_tsc_ready, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        uint64_t hz = sceKernelGetTscFrequency();
        if (!hz) hz = 1000000000ull;
        g_tsc_hz = hz;
        g_tsc_scale = plat_scale(1000000000ull, hz);
        __atomic_store_n(&g_tsc_ready, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_tsc_ready, __ATOMIC_ACQUIRE) != 2) {
            _mm_pause();
        }
    }
}

/* ---- 2-CCX / 13-SMT Hardware CPUID Topology ---- */
typedef struct Ps5PhysCore {
    int l3;
    unsigned core;
    uint64_t smt_mask;
} Ps5PhysCore;

static Ps5PhysCore g_phys_cores[64];
static int g_phys_core_cnt = 0;
static uint64_t g_cpu_all = 0;
static uint64_t g_cpu_first = 0;
static uint32_t g_cpu_usable_cnt = 0;
static uint64_t g_l3_mask[2] = { 0, 0 };
static int g_base_prio = 700;
static volatile int32_t g_topo_state = 0;

static void ps5_probe_cpu_topology(void) {
    if (__builtin_expect(__atomic_load_n(&g_topo_state, __ATOMIC_ACQUIRE) == 2, 1)) return;
    int32_t expected = 0;
    if (!__atomic_compare_exchange_n(&g_topo_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        while (__atomic_load_n(&g_topo_state, __ATOMIC_ACQUIRE) != 2) {
            _mm_pause();
        }
        return;
    }

    int prio = 0;
    if (scePthreadGetprio(pthread_self(), &prio) == 0 && prio > 0) {
        g_base_prio = prio;
    } else {
        g_base_prio = 700;
    }

    uint64_t was = 0;
    if (scePthreadGetaffinity(pthread_self(), &was) != 0 || !was) {
        was = 0x1FFFull;
    }

    g_cpu_all = was;
    g_cpu_usable_cnt = (uint32_t)__builtin_popcountll(was);
    g_cpu_first = 0;
    g_phys_core_cnt = 0;
    g_l3_mask[0] = 0;
    g_l3_mask[1] = 0;

    int first_l3 = -1;
    for (int i = 0; i < 64; ++i) {
        if (!((was >> i) & 1ull)) continue;
        if (scePthreadSetaffinity(pthread_self(), 1ull << i) != 0) continue;
        sched_yield();

        unsigned a = 0, b = 0, c = 0, d = 0, share = 0;
        __cpuid_count(0x8000001e, 0, a, b, c, d);
        const unsigned apic = a;
        const unsigned core = b & 0xffu;

        __cpuid_count(0x8000001d, 3, a, b, c, d);
        if ((a & 0x1fu) && ((a >> 5) & 7u) == 3u) {
            share = ((a >> 14) & 0xfffu) + 1u;
        }
        int l3 = (int)apic;
        if (share > 0u) {
            for (unsigned s = share - 1u; s > 0u; s >>= 1) l3 >>= 1;
        }
        if (first_l3 < 0) first_l3 = l3;
        if (share) g_l3_mask[l3 != first_l3] |= (1ull << i);

        int found = -1;
        for (int k = 0; k < g_phys_core_cnt; ++k) {
            if (g_phys_cores[k].l3 == l3 && g_phys_cores[k].core == core) {
                found = k;
                break;
            }
        }
        if (found >= 0) {
            g_phys_cores[found].smt_mask |= (1ull << i);
        } else if (g_phys_core_cnt < 64) {
            g_phys_cores[g_phys_core_cnt].l3 = l3;
            g_phys_cores[g_phys_core_cnt].core = core;
            g_phys_cores[g_phys_core_cnt].smt_mask = (1ull << i);
            g_phys_core_cnt++;
            g_cpu_first |= (1ull << i);
        }
    }
    scePthreadSetaffinity(pthread_self(), was);

    if (g_phys_core_cnt == 0) {
        for (int i = 0; i < 64; ++i) {
            if (!((was >> i) & 1ull)) continue;
            g_phys_cores[g_phys_core_cnt].l3 = 0;
            g_phys_cores[g_phys_core_cnt].core = (unsigned)i;
            g_phys_cores[g_phys_core_cnt].smt_mask = (1ull << i);
            g_phys_core_cnt++;
            g_cpu_first |= (1ull << i);
        }
    }
    if (g_l3_mask[0] == 0 && g_l3_mask[1] == 0) {
        g_l3_mask[0] = was;
    }

    __atomic_store_n(&g_topo_state, 2, __ATOMIC_RELEASE);
}

static uint64_t ps5_nth_core_pair_mask(uint64_t ccx_mask, int idx) {
    if (!ccx_mask) return 0;
    int seen = 0;
    for (int k = 0; k < g_phys_core_cnt; ++k) {
        uint64_t m = g_phys_cores[k].smt_mask & ccx_mask;
        if (m) {
            if (seen == idx) return m;
            seen++;
        }
    }
    return ccx_mask;
}

static uint64_t g_start_ns = 0;
static volatile int32_t g_init_state = 0;

__attribute__((constructor)) static void ps5_early_ctor(void) {
    sceKernelDebugOutText(0, "[totk-ps5] BOOT: eboot constructor entered\n");
    ps5_klog_capture_stderr("[totk-ps5] ");
    setenv("MESA_SHADER_CACHE_MAX_SIZE", "10G", 0);
    ps5_init_tsc_once();
    ps5_probe_cpu_topology();
}

static void ps5_ensure_init(void) {
    if (__builtin_expect(__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) == 2, 1)) return;
    int32_t expected = 0;
    if (__atomic_compare_exchange_n(&g_init_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        ps5_klog_capture_stderr("[totk-ps5] ");
        sceSystemServiceHideSplashScreen();
        sceKernelDebugOutText(0, "[totk-ps5] BOOT: splash hidden, platform init OK\n");
        ps5_probe_cpu_topology();
        ps5_start_watchdog();
        uint64_t now = plat_now_ns();
        __atomic_store_n(&g_start_ns, now ? now : 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_init_state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) != 2) {
            _mm_pause();
        }
    }
}

/* ---- Threads ---- */
struct PlatThread {
    pthread_t pt;
    PlatThreadFn fn;
    void *arg;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done;
    int detached;
};

static _Thread_local uint32_t tl_tid = 0;
static volatile uint32_t g_next_tid = 1;

uint32_t plat_thread_id(void) {
    if (!tl_tid) {
        tl_tid = __atomic_fetch_add(&g_next_tid, 1, __ATOMIC_RELAXED);
    }
    return tl_tid;
}

static void *thread_trampoline(void *p) {
    PlatThread *t = (PlatThread *)p;
    int slot = -1;
    for (int i = 0; i < WD_MAX_THR; ++i) {
        if (__atomic_load_n(&g_wd_thr[i].active, __ATOMIC_ACQUIRE) && pthread_equal(g_wd_thr[i].pt, pthread_self())) {
            slot = i;
            break;
        }
    }
    (void)plat_thread_id();
    t->fn(t->arg);
    if (slot >= 0) __atomic_store_n(&g_wd_thr[slot].active, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&t->mu);
    t->done = 1;
    int det = t->detached;
    pthread_cond_broadcast(&t->cv);
    pthread_mutex_unlock(&t->mu);
    if (det) {
        pthread_mutex_destroy(&t->mu);
        pthread_cond_destroy(&t->cv);
        free(t);
    }
    return NULL;
}

PlatThread *plat_thread_new_ex(PlatThreadFn fn, void *arg, const char *name, size_t stack) {
    ps5_ensure_init();
    PlatThread *t = (PlatThread *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    pthread_mutex_init(&t->mu, NULL);
    pthread_cond_init(&t->cv, NULL);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    /* PS5 eagerly charges pthread stacks to the small flexible memory budget (~720 MiB).
     * TOTK spawns 50-100 guest threads (guest stacks live in direct memory via Cpu::sp),
     * so keep host pthread stacks compact (1 MiB for workers, 2 MiB for guest main). */
    size_t max_st = (name && strcmp(name, "guest main") == 0) ? (2u << 20) : (1u << 20);
    size_t st = stack ? stack : max_st;
    if (st > max_st) st = max_st;
    if (st < (256u << 10)) st = (256u << 10);
    pthread_attr_setstacksize(&attr, st);

    int rc = pthread_create(&t->pt, &attr, thread_trampoline, t);
    if (rc != 0 && st > (512u << 10)) {
        st = (512u << 10);
        pthread_attr_setstacksize(&attr, st);
        rc = pthread_create(&t->pt, &attr, thread_trampoline, t);
    }
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        rt_log("ps5-thr: pthread_create('%s', %zu) FAILED rc=%d (created=%llu)",
               name ? name : "unnamed", st, rc,
               (unsigned long long)__atomic_load_n(&g_wd_threads_created, __ATOMIC_RELAXED));
        pthread_mutex_destroy(&t->mu);
        pthread_cond_destroy(&t->cv);
        free(t);
        return NULL;
    }
    if (name && name[0]) {
        pthread_set_name_np(t->pt, name);
    }
    const char *ccx_env = ps5_cfg_or_env("TOTK_PS5_CCX");
    if (!(ccx_env && strcmp(ccx_env, "0") == 0) && name) {
        uint64_t pin_mask = 0;
        if (strncmp(name, "guest", 5) == 0 || strncmp(name, "core", 4) == 0) {
            pin_mask = g_l3_mask[0];
        } else if (strcmp(name, "vk replay") == 0) {
            pin_mask = ps5_nth_core_pair_mask(g_l3_mask[1], 0);
        } else if (strcmp(name, "vk recorder") == 0) {
            pin_mask = ps5_nth_core_pair_mask(g_l3_mask[1], 1);
        } else if (strcmp(name, "vk present") == 0 ||
                   strcmp(name, "vk completion") == 0 ||
                   strcmp(name, "ps5-audio") == 0) {
            pin_mask = g_l3_mask[1];
        }
        if (pin_mask) {
            scePthreadSetaffinity(t->pt, pin_mask);
        }
    }
    __atomic_fetch_add(&g_wd_threads_created, 1, __ATOMIC_RELAXED);
    int idx = __atomic_fetch_add(&g_wd_thr_n, 1, __ATOMIC_ACQ_REL);
    if (idx >= 0 && idx < WD_MAX_THR) {
        g_wd_thr[idx].pt = t->pt;
        snprintf(g_wd_thr[idx].name, sizeof(g_wd_thr[idx].name), "%s", name ? name : "unnamed");
        __atomic_store_n(&g_wd_thr[idx].active, 1, __ATOMIC_RELEASE);
    }
    return t;
}

PlatThread *plat_thread_new(PlatThreadFn fn, void *arg, const char *name) {
    return plat_thread_new_ex(fn, arg, name, 0);
}

int plat_thread_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack) {
    PlatThread *t = plat_thread_new_ex(fn, arg, name, stack);
    if (!t) return 0;
    plat_thread_detach(t);
    return 1;
}

void plat_thread_join(PlatThread *t) {
    if (!t) return;
    pthread_join(t->pt, NULL);
    pthread_mutex_destroy(&t->mu);
    pthread_cond_destroy(&t->cv);
    free(t);
}

int plat_thread_join_ns(PlatThread *t, uint64_t ns) {
    if (!t) return 1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t nsec = (uint64_t)ts.tv_nsec + (ns % 1000000000ull);
    ts.tv_sec += (time_t)(ns / 1000000000ull + nsec / 1000000000ull);
    ts.tv_nsec = (long)(nsec % 1000000000ull);

    pthread_mutex_lock(&t->mu);
    while (!t->done) {
        if (pthread_cond_timedwait(&t->cv, &t->mu, &ts) == ETIMEDOUT) break;
    }
    int ok = t->done;
    pthread_mutex_unlock(&t->mu);
    if (ok) {
        plat_thread_join(t);
        return 1;
    }
    return 0;
}

void plat_thread_detach(PlatThread *t) {
    if (!t) return;
    pthread_detach(t->pt);
    pthread_mutex_lock(&t->mu);
    t->detached = 1;
    int done = t->done;
    pthread_mutex_unlock(&t->mu);
    if (done) {
        pthread_mutex_destroy(&t->mu);
        pthread_cond_destroy(&t->cv);
        free(t);
    }
}

uint64_t plat_thread_affinity(PlatThread *t, uint64_t mask) {
    pthread_t pt = t ? t->pt : pthread_self();
    uint64_t prev = 0;
    scePthreadGetaffinity(pt, &prev);
    if (mask) {
        scePthreadSetaffinity(pt, mask);
    }
    return prev;
}

uint32_t plat_cpu_count(void) {
    ps5_ensure_init();
    return g_cpu_usable_cnt ? g_cpu_usable_cnt : 13u;
}

uint32_t plat_cpu_usable(void) {
    ps5_ensure_init();
    return g_cpu_usable_cnt ? g_cpu_usable_cnt : 13u;
}

uint64_t plat_thread_cpu_ns(uint32_t tid) { (void)tid; return 0; }

int plat_cpu_cores(uint64_t *all, uint64_t *first) {
    ps5_ensure_init();
    if (all) *all = g_cpu_all;
    if (first) *first = g_cpu_first;
    return g_phys_core_cnt;
}

int plat_process_affinity(uint64_t mask) {
    (void)mask;
    return 1;
}

static int ps5_map_plat_prio(int prio) {
    ps5_probe_cpu_topology();
    int offset = 0;
    if (prio <= PLAT_PRIO_IDLE) offset = 60;
    else if (prio <= PLAT_PRIO_LOWEST) offset = 30;
    else if (prio == PLAT_PRIO_BELOW_NORMAL) offset = 15;
    else if (prio == PLAT_PRIO_NORMAL) offset = 0;
    else if (prio == PLAT_PRIO_ABOVE_NORMAL) offset = -15;
    else if (prio == PLAT_PRIO_HIGHEST) offset = -30;
    else offset = -60;
    int p = g_base_prio + offset;
    if (p < 256) p = 256;
    if (p > 767) p = 767;
    return p;
}

void plat_thread_priority(int prio) {
    scePthreadSetprio(pthread_self(), ps5_map_plat_prio(prio));
}

void plat_thread_set_priority(PlatThread *t, int prio) {
    scePthreadSetprio(t ? t->pt : pthread_self(), ps5_map_plat_prio(prio));
}

int plat_thread_priority_get(void) {
    ps5_probe_cpu_topology();
    int cur = g_base_prio;
    if (scePthreadGetprio(pthread_self(), &cur) != 0) return PLAT_PRIO_NORMAL;
    int diff = cur - g_base_prio;
    if (diff >= 50) return PLAT_PRIO_IDLE;
    if (diff >= 25) return PLAT_PRIO_LOWEST;
    if (diff >= 10) return PLAT_PRIO_BELOW_NORMAL;
    if (diff > -10) return PLAT_PRIO_NORMAL;
    if (diff > -25) return PLAT_PRIO_ABOVE_NORMAL;
    if (diff > -50) return PLAT_PRIO_HIGHEST;
    return PLAT_PRIO_TIME_CRITICAL;
}

void plat_yield(void) {
    sched_yield();
}

/* ---- Async thread interruption (Phase 1 safe placeholder) ---- */
struct PlatIntr {
    pthread_t pt;
};

PlatIntr *plat_intr_self(void) {
    PlatIntr *in = (PlatIntr *)calloc(1, sizeof(*in));
    if (in) in->pt = pthread_self();
    return in;
}

void plat_intr_free(PlatIntr *t) { free(t); }

int plat_intr_stop(PlatIntr *t, uint64_t *rip, uint64_t *rsp) {
    (void)t;
    if (rip) *rip = 0;
    if (rsp) *rsp = 0;
    return 0;
}

int plat_intr_resume(PlatIntr *t, uint64_t to) {
    (void)t;
    (void)to;
    return 0;
}

/* ---- Fibers (x86_64 SysV ABI callee-saved context switch) ---- */
typedef struct Ps5FiberRegs {
    uint64_t rsp;
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
    uint32_t mxcsr;
    uint16_t fcw;
    uint16_t pad;
} Ps5FiberRegs;

struct PlatFiber {
    Ps5FiberRegs regs;
    void *stack_base;
    size_t stack_size;
    void (*fn)(void *);
    void *arg;
    int is_thread_self;
};

static _Thread_local PlatFiber *tl_cur_fiber = NULL;
static _Thread_local PlatFiber tl_root_fiber;

__attribute__((naked)) static void ps5_fiber_swap(Ps5FiberRegs *from, const Ps5FiberRegs *to) {
    __asm__ volatile(
        "movq %%rsp, 0(%%rdi)\n"
        "movq %%rbx, 8(%%rdi)\n"
        "movq %%rbp, 16(%%rdi)\n"
        "movq %%r12, 24(%%rdi)\n"
        "movq %%r13, 32(%%rdi)\n"
        "movq %%r14, 40(%%rdi)\n"
        "movq %%r15, 48(%%rdi)\n"
        "stmxcsr 56(%%rdi)\n"
        "fnstcw 60(%%rdi)\n"
        "movq 0(%%rsi), %%rsp\n"
        "movq 8(%%rsi), %%rbx\n"
        "movq 16(%%rsi), %%rbp\n"
        "movq 24(%%rsi), %%r12\n"
        "movq 32(%%rsi), %%r13\n"
        "movq 40(%%rsi), %%r14\n"
        "movq 48(%%rsi), %%r15\n"
        "ldmxcsr 56(%%rsi)\n"
        "fldcw 60(%%rsi)\n"
        "ret\n"
        ::: "memory");
}

static void ps5_fiber_entry(void) {
    PlatFiber *f = tl_cur_fiber;
    f->fn(f->arg);
    _exit(1);
}

PlatFiber *plat_fiber_self(void) {
    memset(&tl_root_fiber, 0, sizeof(tl_root_fiber));
    tl_root_fiber.is_thread_self = 1;
    tl_cur_fiber = &tl_root_fiber;
    return &tl_root_fiber;
}

void plat_fiber_unself(void) {
    tl_cur_fiber = NULL;
}

PlatFiber *plat_fiber_new(size_t stack, void (*fn)(void *arg), void *arg) {
    PlatFiber *f = (PlatFiber *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    size_t sz = stack ? stack : (1u << 20);
    if (sz > (1u << 20)) sz = (1u << 20);
    if (sz < (256u << 10)) sz = (256u << 10);
    void *mem = NULL;
    if (posix_memalign(&mem, 4096, sz) != 0 || !mem) {
        free(f);
        return NULL;
    }
    f->stack_base = mem;
    f->stack_size = sz;
    f->fn = fn;
    f->arg = arg;

    /* x86_64 SysV ABI requires RSP % 16 == 8 upon function entry (as if entered via CALL).
     * Since ps5_fiber_swap pops 8 bytes via RET into ps5_fiber_entry, place the return slot
     * at a 16-byte aligned address so RSP % 16 == 8 immediately after RET. */
    uintptr_t top = (((uintptr_t)mem + sz) & ~(uintptr_t)15) - 16;
    *(uint64_t *)top = (uint64_t)(uintptr_t)&ps5_fiber_entry;
    f->regs.rsp = top;
    f->regs.mxcsr = 0x1F80u;
    f->regs.fcw = 0x037Fu;
    return f;
}

void plat_fiber_switch(PlatFiber *to) {
    PlatFiber *from = tl_cur_fiber;
    if (!from || !to || from == to) return;
    __atomic_fetch_add(&g_wd_fibers, 1, __ATOMIC_RELAXED);
    tl_cur_fiber = to;
    ps5_fiber_swap(&from->regs, &to->regs);
}

void plat_fiber_free(PlatFiber *f) {
    if (!f || f->is_thread_self) return;
    free(f->stack_base);
    free(f);
}

/* ---- Clocks & sleep ---- */
uint64_t plat_now_ns(void) {
    ps5_init_tsc_once();
    return plat_scaled(g_tsc_scale, sceKernelReadTsc());
}

uint64_t plat_counter(void) { return sceKernelReadTsc(); }

uint64_t plat_counter_hz(void) {
    ps5_init_tsc_once();
    return g_tsc_hz;
}

void plat_timer_1ms(void) {}
int plat_power_full(void) { return -1; }
int plat_perf_core_setup(char *why, size_t n) {
    if (why && n) snprintf(why, n, "PS5 Zen 2 (OS scheduler across 7 cores)");
    return 0;
}
int plat_thread_perf_core(void) {
    /* Let PS5 OS scheduler balance all 7 homogeneous Zen 2 cores; 1-core pinning starves worker threads. */
    return 0;
}

static void ps5_usleep_ns(uint64_t ns) {
    if (ns == 0) return;
    if (ns > 60000000000ull) ns = 60000000000ull; /* clamp huge sleeps to 60s */
    uint64_t us = (ns + 999ull) / 1000ull;
    while (us > 1000000ull) {
        sceKernelUsleep(1000000u);
        us -= 1000000ull;
    }
    if (us > 0) sceKernelUsleep((uint32_t)us);
}

void plat_sleep_ns(uint64_t ns) {
    if (ns == 0) return;
    if (ns > 60000000000ull) ns = 60000000000ull;
    uint64_t deadline = plat_now_ns() + ns;
    for (;;) {
        uint64_t now = plat_now_ns();
        if (now >= deadline) return;
        uint64_t rem = deadline - now;
        if (rem <= 250000ull) break;
        uint64_t us = (rem - 150000ull) / 1000ull;
        if (us > 1000000ull) us = 1000000ull;
        if (us > 0) sceKernelUsleep((uint32_t)us);
    }
    while (plat_now_ns() < deadline) {
        _mm_pause();
    }
}

void plat_wait_ns(uint64_t ns) {
    ps5_usleep_ns(ns);
}

void plat_sleep_ms(uint32_t ms) {
    ps5_usleep_ns((uint64_t)ms * 1000000ull);
}

/* ---- Locks & Condition Variables (inline single-word _umtx_op SRW & seq condvar) ---- */
_Static_assert(sizeof(PlatMutex) >= sizeof(uint32_t), "PlatMutex size");
_Static_assert(sizeof(PlatCond) >= sizeof(uint32_t), "PlatCond size");

typedef volatile uint32_t __attribute__((__may_alias__)) ps5_u32_v;
#define MTX_W(m) ((ps5_u32_v *)&(m)->p)
#define CV_W(c) ((ps5_u32_v *)&(c)->p)

#define PS5_SRW_W 0x80000000u
#define PS5_SRW_S 0x40000000u
#define PS5_SRW_R 0x3fffffffu
#define PS5_SRW_SPINS 64

static inline void ps5_srw_sleep(ps5_u32_v *w, uint32_t seen) {
    if (!(seen & PS5_SRW_S) &&
        !__atomic_compare_exchange_n(w, &seen, seen | PS5_SRW_S, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        return;
    }
    _umtx_op((void *)(uintptr_t)w, UMTX_OP_WAIT_UINT_PRIVATE, seen | PS5_SRW_S, NULL, NULL);
}

static inline void ps5_srw_wake(ps5_u32_v *w) {
    __atomic_fetch_and(w, ~PS5_SRW_S, __ATOMIC_RELAXED);
    _umtx_op((void *)(uintptr_t)w, UMTX_OP_WAKE_PRIVATE, 0x7fffffff, NULL, NULL);
}

static inline int hos_srw_try_lock(ps5_u32_v *w) {
    uint32_t s = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!(s & (PS5_SRW_W | PS5_SRW_R))) {
        if (__atomic_compare_exchange_n(w, &s, s | PS5_SRW_W, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    }
    return 0;
}

static inline void hos_srw_lock(ps5_u32_v *w) {
    for (int spin = 0;; ++spin) {
        uint32_t s = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!(s & (PS5_SRW_W | PS5_SRW_R))) {
            if (__atomic_compare_exchange_n(w, &s, s | PS5_SRW_W, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            continue;
        }
        if (spin < PS5_SRW_SPINS) _mm_pause();
        else ps5_srw_sleep(w, s);
    }
}

static inline void hos_srw_unlock(ps5_u32_v *w) {
    if (__atomic_fetch_and(w, ~PS5_SRW_W, __ATOMIC_RELEASE) & PS5_SRW_S) {
        ps5_srw_wake(w);
    }
}

static inline int hos_srw_try_lock_shared(ps5_u32_v *w) {
    uint32_t s = __atomic_load_n(w, __ATOMIC_RELAXED);
    while (!(s & (PS5_SRW_W | PS5_SRW_S))) {
        if (__atomic_compare_exchange_n(w, &s, s + 1u, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    }
    return 0;
}

static inline void hos_srw_lock_shared(ps5_u32_v *w) {
    for (int spin = 0;; ++spin) {
        uint32_t s = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (!(s & (PS5_SRW_W | PS5_SRW_S))) {
            if (__atomic_compare_exchange_n(w, &s, s + 1u, 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            continue;
        }
        if (spin < PS5_SRW_SPINS) _mm_pause();
        else ps5_srw_sleep(w, s);
    }
}

static inline void hos_srw_unlock_shared(ps5_u32_v *w) {
    uint32_t s = __atomic_sub_fetch(w, 1u, __ATOMIC_RELEASE);
    if (!(s & PS5_SRW_R) && (s & PS5_SRW_S)) {
        ps5_srw_wake(w);
    }
}

void plat_mutex_init(PlatMutex *m) {
    m->p = NULL;
    __atomic_store_n(MTX_W(m), 0u, __ATOMIC_RELAXED);
}

void plat_mutex_lock(PlatMutex *m) { hos_srw_lock(MTX_W(m)); }
int plat_mutex_trylock(PlatMutex *m) { return hos_srw_try_lock(MTX_W(m)); }
void plat_mutex_unlock(PlatMutex *m) { hos_srw_unlock(MTX_W(m)); }
void plat_mutex_lock_shared(PlatMutex *m) { hos_srw_lock_shared(MTX_W(m)); }
int plat_mutex_trylock_shared(PlatMutex *m) { return hos_srw_try_lock_shared(MTX_W(m)); }
void plat_mutex_unlock_shared(PlatMutex *m) { hos_srw_unlock_shared(MTX_W(m)); }

void plat_cond_init(PlatCond *c) {
    c->p = NULL;
    __atomic_store_n(CV_W(c), 0u, __ATOMIC_RELAXED);
}

void plat_cond_wait(PlatCond *c, PlatMutex *m) {
    uint32_t seq = __atomic_load_n(CV_W(c), __ATOMIC_RELAXED);
    plat_mutex_unlock(m);
    _umtx_op((void *)(uintptr_t)CV_W(c), UMTX_OP_WAIT_UINT_PRIVATE, seq, NULL, NULL);
    plat_mutex_lock(m);
}

int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns) {
    if (ns == 0) {
        plat_mutex_unlock(m);
        plat_mutex_lock(m);
        return 0;
    }
    const uint64_t max_ns = 31536000ull * 1000000000ull; /* 1 year */
    if (ns > max_ns) ns = max_ns;
    struct timespec rel = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    uint32_t seq = __atomic_load_n(CV_W(c), __ATOMIC_RELAXED);
    plat_mutex_unlock(m);
    errno = 0;
    int rc = _umtx_op((void *)(uintptr_t)CV_W(c), UMTX_OP_WAIT_UINT_PRIVATE, seq, (void *)(uintptr_t)sizeof(rel), &rel);
    int to = (rc == ETIMEDOUT || (rc < 0 && errno == ETIMEDOUT));
    plat_mutex_lock(m);
    return to ? 0 : 1;
}

void plat_cond_signal(PlatCond *c) {
    __atomic_add_fetch(CV_W(c), 1u, __ATOMIC_RELEASE);
    _umtx_op((void *)(uintptr_t)CV_W(c), UMTX_OP_WAKE_PRIVATE, 1, NULL, NULL);
}

void plat_cond_broadcast(PlatCond *c) {
    __atomic_add_fetch(CV_W(c), 1u, __ATOMIC_RELEASE);
    _umtx_op((void *)(uintptr_t)CV_W(c), UMTX_OP_WAKE_PRIVATE, 0x7fffffff, NULL, NULL);
}

/* ---- Virtual Memory (PS5 Direct Memory via libps5platform ps5_vrange_*) ---- */
#define PG_PROT_MASK 0x03u  /* 0=reserved, 1=none, 2=read, 3=rw */
#define PG_DIRTY     0x04u  /* 4 KiB page written since last plat_mem_written reset */
#define PG_WATCHED   0x08u  /* 4 KiB page has been queried by plat_mem_written */

typedef struct Ps5MemRange {
    uint64_t base;
    uint64_t size;
    int watch;
    uint8_t *page_state;        /* 1 byte per 4 KiB page: PG_PROT_MASK | PG_DIRTY | PG_WATCHED */
    volatile uint8_t *hw_clean; /* 1 byte per 16 KiB HW page: 1 = write-protected RO for write-watch */
} Ps5MemRange;

#define MAX_PS5_RANGES 64
static Ps5MemRange g_ranges[MAX_PS5_RANGES];
static volatile int g_range_count = 0;
static pthread_mutex_t g_mem_mu = PTHREAD_MUTEX_INITIALIZER;

static size_t align_up_sz(size_t v, size_t a) { return (v + a - 1u) & ~(a - 1u); }

static Ps5MemRange *find_range(uint64_t addr) {
    int n = __atomic_load_n(&g_range_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; ++i) {
        if (addr >= g_ranges[i].base && addr < g_ranges[i].base + g_ranges[i].size) {
            return &g_ranges[i];
        }
    }
    return NULL;
}

int plat_mem_reserve(uint64_t addr, uint64_t n, int watch) {
    ps5_ensure_init();
    pthread_mutex_lock(&g_mem_mu);
    int cur_n = __atomic_load_n(&g_range_count, __ATOMIC_RELAXED);
    if (cur_n >= MAX_PS5_RANGES || n == 0) {
        pthread_mutex_unlock(&g_mem_mu);
        return 0;
    }
    uint64_t aligned_addr = addr & ~(uint64_t)(PS5_KERNEL_DIRECT_ALIGNMENT - 1u);
    size_t aligned_size = align_up_sz((size_t)(addr + n - aligned_addr), PS5_KERNEL_DIRECT_ALIGNMENT);

    /* Never use MAP_FIXED over occupied PS5 kernel/GPU/heap ranges!
     * ps5_vrange_reserve_at safely rejects collisions with PS5_SHM_NO_PLACE. */
    int rc = ps5_vrange_reserve_at((void *)(uintptr_t)aligned_addr, aligned_size);
    if (rc != 0) {
        pthread_mutex_unlock(&g_mem_mu);
        return 0;
    }

    size_t npages = aligned_size >> 12;
    uint8_t *states = (uint8_t *)calloc(npages, 1);
    if (!states) {
        ps5_vrange_release((void *)(uintptr_t)aligned_addr, aligned_size);
        pthread_mutex_unlock(&g_mem_mu);
        return 0;
    }
    uint8_t *clean = NULL;
    if (watch) {
        size_t nhw = aligned_size >> 14;
        clean = (uint8_t *)calloc(nhw, 1);
        if (!clean) {
            free(states);
            ps5_vrange_release((void *)(uintptr_t)aligned_addr, aligned_size);
            pthread_mutex_unlock(&g_mem_mu);
            return 0;
        }
    }

    Ps5MemRange *r = &g_ranges[cur_n];
    r->base = aligned_addr;
    r->size = aligned_size;
    r->watch = watch;
    r->page_state = states;
    r->hw_clean = clean;
    __atomic_store_n(&g_range_count, cur_n + 1, __ATOMIC_RELEASE);
    totk_ps5_klogf("[totk-ps5] plat_mem_reserve OK: 0x%llx + 0x%llx (%llu MiB, watch=%d)\n",
                   (unsigned long long)aligned_addr, (unsigned long long)aligned_size,
                   (unsigned long long)(aligned_size >> 20), watch);
    pthread_mutex_unlock(&g_mem_mu);
    return 1;
}

void *plat_mem_alloc(size_t n) {
    ps5_ensure_init();
    if (n == 0) return NULL;
    void *mapping = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return mapping == MAP_FAILED ? NULL : mapping;
}

static int hw_prot_for_16k(const Ps5MemRange *r, uint64_t hp) {
    uint64_t base_p = hp << 2;
    uint8_t mx = 0;
    for (uint64_t k = 0; k < 4; ++k) {
        uint8_t s = r->page_state[base_p + k] & PG_PROT_MASK;
        if (s > mx) mx = s;
    }
    if (mx >= 3) return PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_PROT_GPU_RW;
    if (mx == 2) return PS5_KERNEL_PROT_CPU_READ | PS5_PROT_GPU_RW;
    return 0;
}

static volatile int32_t g_ww_in_handler = 0;

static void clear_hw_clean(Ps5MemRange *r, uint64_t p0, uint64_t p1) {
    if (!r->hw_clean) return;
    uint64_t max_hp = r->size >> 14;
    uint64_t hp0 = p0 >> 2;
    uint64_t hp1 = (p1 + 3u) >> 2;
    if (hp1 > max_hp) hp1 = max_hp;
    for (uint64_t hp = hp0; hp < hp1; ++hp) {
        while (__atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) == 2) {
            _mm_pause();
        }
        __atomic_store_n(&r->hw_clean[hp], 0, __ATOMIC_RELEASE);
    }
    /* Drain any in-flight SIGSEGV handler before changing HW page protection downward or decommitting. */
    while (__atomic_load_n(&g_ww_in_handler, __ATOMIC_ACQUIRE) > 0) {
        _mm_pause();
    }
}

static void ps5_sync_hw_prot(const Ps5MemRange *r, uint64_t p0, uint64_t p1) {
    uint64_t max_hp = r->size >> 14;
    uint64_t hp0 = p0 >> 2;
    uint64_t hp1 = (p1 + 3u) >> 2;
    if (hp1 > max_hp) hp1 = max_hp;
    uint64_t hp = hp0;
    while (hp < hp1) {
        int prot = hw_prot_for_16k(r, hp);
        uint64_t end_hp = hp + 1;
        while (end_hp < hp1 && hw_prot_for_16k(r, end_hp) == prot) end_hp++;
        void *va = (void *)(uintptr_t)(r->base + (hp << 14));
        size_t len = (size_t)((end_hp - hp) << 14);
        sceKernelMprotect(va, len, prot);
        hp = end_hp;
    }
}

static void ps5_ww_touch_range(uint64_t addr, size_t n) {
    if (n == 0) return;
    const int rw_prot = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_PROT_GPU_RW;
    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (r && r->hw_clean && addr + n <= r->base + r->size) {
        uint64_t p0 = (addr - r->base) >> 12;
        uint64_t p1 = ((addr + n - r->base) + 0xFFFull) >> 12;
        uint64_t hp0 = p0 >> 2;
        uint64_t hp1 = (p1 + 3u) >> 2;
        uint64_t max_hp = r->size >> 14;
        if (hp1 > max_hp) hp1 = max_hp;
        uint64_t hp = hp0;
        while (hp < hp1) {
            if (__atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) &&
                hw_prot_for_16k(r, hp) == rw_prot) {
                uint64_t end_hp = hp + 1;
                while (end_hp < hp1 &&
                       __atomic_load_n(&r->hw_clean[end_hp], __ATOMIC_ACQUIRE) &&
                       hw_prot_for_16k(r, end_hp) == rw_prot) {
                    end_hp++;
                }
                sceKernelMprotect((void *)(uintptr_t)(r->base + (hp << 14)),
                                  (size_t)((end_hp - hp) << 14),
                                  rw_prot);
                for (uint64_t h = hp; h < end_hp; ++h) {
                    __atomic_store_n(&r->hw_clean[h], 0, __ATOMIC_RELEASE);
                }
                hp = end_hp;
            } else {
                hp++;
            }
        }
    }
    pthread_mutex_unlock(&g_mem_mu);
}

int plat_mem_commit(uint64_t addr, size_t n) {
    if (n == 0) return 1;
    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (!r || addr + n > r->base + r->size) {
        pthread_mutex_unlock(&g_mem_mu);
        return 0;
    }

    int rc = ps5_vrange_commit((void *)(uintptr_t)addr, n, PS5_SHM_READ | PS5_SHM_WRITE);
    if (rc != 0) {
        rt_log("ps5-mem: ps5_vrange_commit(0x%llx, %zu) FAILED: 0x%x",
               (unsigned long long)addr, n, (unsigned)rc);
        totk_ps5_klogf("[totk-ps5] ps5_vrange_commit(0x%llx, %zu) failed: 0x%x\n",
                       (unsigned long long)addr, n, (unsigned)rc);
        pthread_mutex_unlock(&g_mem_mu);
        return 0;
    }

    uint64_t p0 = (addr - r->base) >> 12;
    uint64_t p1 = ((addr + n - r->base) + 0xFFFull) >> 12;
    clear_hw_clean(r, p0, p1);
    for (uint64_t p = p0; p < p1; ++p) r->page_state[p] = 3u | PG_DIRTY; /* RW + dirty */
    ps5_sync_hw_prot(r, p0, p1);
    __atomic_fetch_add(&g_wd_commits, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_mem_mu);
    return 1;
}

static int unit_64k_is_free(const Ps5MemRange *r, uint64_t u) {
    uint64_t base_p = u << 4;
    for (uint64_t k = 0; k < 16; ++k) {
        if ((r->page_state[base_p + k] & PG_PROT_MASK) != 0) return 0;
    }
    return 1;
}

int plat_mem_decommit(uint64_t addr, uint64_t n) {
    if (n == 0) return 1;
    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (r && addr + n <= r->base + r->size) {
        uint64_t p0 = (addr - r->base) >> 12;
        uint64_t p1 = ((addr + n - r->base) + 0xFFFull) >> 12;
        /* Mark freed 4 KiB pages; only decommit 64 KiB units that are completely empty
         * so adjacent live Switch 4 KiB pages inside the same 16 KiB/64 KiB PS5 unit are preserved. */
        uint64_t u0 = p0 >> 4;
        uint64_t u1 = (p1 + 15u) >> 4;
        uint64_t max_u = r->size >> 16;
        if (u1 > max_u) u1 = max_u;

        clear_hw_clean(r, p0, p1);
        for (uint64_t p = p0; p < p1; ++p) r->page_state[p] = 0;

        uint64_t u = u0;
        while (u < u1) {
            if (unit_64k_is_free(r, u)) {
                uint64_t end_u = u + 1;
                while (end_u < u1 && unit_64k_is_free(r, end_u)) end_u++;
                ps5_vrange_decommit((void *)(uintptr_t)(r->base + (u << 16)),
                                    (size_t)((end_u - u) << 16));
                u = end_u;
            } else {
                /* Unit still has live 4 KiB neighbors: zero only the newly freed 4 KiB sub-pages. */
                uint64_t zp0 = (u << 4) > p0 ? (u << 4) : p0;
                uint64_t zp1 = ((u + 1) << 4) < p1 ? ((u + 1) << 4) : p1;
                if (zp0 < zp1) {
                    void *hw_va = (void *)(uintptr_t)(r->base + ((zp0 >> 2) << 14));
                    size_t hw_len = (size_t)((((zp1 + 3u) >> 2) - (zp0 >> 2)) << 14);
                    sceKernelMprotect(hw_va, hw_len,
                                      PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_PROT_GPU_RW);
                    memset((void *)(uintptr_t)(r->base + (zp0 << 12)), 0, (size_t)((zp1 - zp0) << 12));
                    ps5_sync_hw_prot(r, zp0, zp1);
                }
                u++;
            }
        }
    }
    pthread_mutex_unlock(&g_mem_mu);
    return 1;
}

int plat_mem_protect(uint64_t addr, uint64_t n, int prot) {
    if (n == 0) return 1;
    uint8_t st = 1;
    if (prot == PLAT_PROT_READ) st = 2;
    else if (prot == PLAT_PROT_RW) st = 3;

    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (!r) {
        pthread_mutex_unlock(&g_mem_mu);
        /* Independent mappings, including the dispatch table, can be sealed
         * directly when their start is aligned to a hardware page. */
        const uint64_t page_mask = PS5_KERNEL_PAGE_SIZE - 1u;
        if ((addr & page_mask) || n > UINT64_MAX - page_mask) return 0;
        const uint64_t length = (n + page_mask) & ~page_mask;
        if (length > UINT64_MAX - addr) return 0;
        int hardware_prot = st == 3 ? PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE
                            : st == 2 ? PS5_KERNEL_PROT_CPU_READ : 0;
        return sceKernelMprotect((void *)(uintptr_t)addr, length, hardware_prot) == 0;
    }
    const bool in_range = n <= r->size - (addr - r->base);
    if (in_range) {
        uint64_t p0 = (addr - r->base) >> 12;
        uint64_t p1 = ((addr + n - r->base) + 0xFFFull) >> 12;
        int had_uncommitted = 0;
        clear_hw_clean(r, p0, p1);
        for (uint64_t p = p0; p < p1; ++p) {
            uint8_t old = r->page_state[p];
            if ((old & PG_PROT_MASK) == 0) {
                if (st < 2) continue; /* leave uncommitted PLAT_MEM_RESERVED at state 0 (NOACCESS) */
                had_uncommitted = 1;
            }
            uint8_t flags = (old & PG_WATCHED) | ((st == 3) ? PG_DIRTY : (old & PG_DIRTY));
            r->page_state[p] = st | flags;
        }
        /* PS5 hardware pages are 16 KiB while Switch pages are 4 KiB.
         * Never strip permissions from a 16 KiB hardware page if any sibling 4 KiB page
         * still needs higher access (e.g. ThreadType living next to a 4 KiB-aligned moved stack). */
        if (had_uncommitted && st >= 2) {
            ps5_vrange_commit((void *)(uintptr_t)addr, (size_t)n, PS5_SHM_READ | PS5_SHM_WRITE);
        }
        ps5_sync_hw_prot(r, p0, p1);
    }
    pthread_mutex_unlock(&g_mem_mu);
    return in_range;
}

int plat_mem_state(uint64_t addr, uint64_t limit, uint64_t *end) {
    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (!r) {
        if (end) *end = limit;
        pthread_mutex_unlock(&g_mem_mu);
        return PLAT_MEM_FREE;
    }
    uint64_t p = (addr - r->base) >> 12;
    uint64_t max_p = (r->size) >> 12;
    uint8_t s0 = r->page_state[p] & PG_PROT_MASK;
    while (p < max_p && (r->page_state[p] & PG_PROT_MASK) == s0 && (r->base + (p << 12)) < limit) p++;
    if (end) {
        uint64_t e = r->base + (p << 12);
        *end = e < limit ? e : limit;
    }
    pthread_mutex_unlock(&g_mem_mu);
    if (s0 == 0) return PLAT_MEM_RESERVED;
    if (s0 == 1) return PLAT_PROT_NONE;
    if (s0 == 2) return PLAT_PROT_READ;
    return PLAT_PROT_RW;
}

uint64_t plat_mem_written(uint64_t addr, uint64_t n, uint64_t *pages, uint64_t max, int reset) {
    if (!max || !n) return 0;
    pthread_mutex_lock(&g_mem_mu);
    Ps5MemRange *r = find_range(addr);
    if (!r || !r->hw_clean || addr + n > r->base + r->size) {
        pthread_mutex_unlock(&g_mem_mu);
        return UINT64_MAX;
    }

    uint64_t p0 = (addr - r->base) >> 12;
    uint64_t p1 = ((addr + n - r->base) + 0xFFFull) >> 12;
    uint64_t hp0 = p0 >> 2;
    uint64_t hp1 = (p1 + 3u) >> 2;
    uint64_t max_hp = r->size >> 14;
    if (hp1 > max_hp) hp1 = max_hp;

    uint64_t got = 0;
    const int rw_prot = PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_PROT_GPU_RW;
    const int ro_prot = PS5_KERNEL_PROT_CPU_READ | PS5_PROT_GPU_RW;

    /* Pass 1: find the max-bounded prefix [hp0, hp_lim) and promote all RW sub-pages of !is_clean pages to PG_DIRTY. */
    uint64_t total_need = 0;
    uint64_t hp_lim = hp0;
    for (uint64_t hp = hp0; hp < hp1; ++hp) {
        if (hw_prot_for_16k(r, hp) != rw_prot) {
            hp_lim = hp + 1;
            continue;
        }
        int is_clean = __atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) != 0;
        uint64_t base_p = hp << 2;
        if (!is_clean) {
            for (uint64_t k = 0; k < 4; ++k) {
                uint64_t sp = base_p + k;
                uint8_t s = r->page_state[sp];
                if ((s & PG_PROT_MASK) == 3u) {
                    r->page_state[sp] = s | PG_DIRTY;
                }
            }
        }
        uint64_t q0 = base_p > p0 ? base_p : p0;
        uint64_t q1 = (base_p + 4u) < p1 ? (base_p + 4u) : p1;
        uint64_t need = 0;
        for (uint64_t sp = q0; sp < q1; ++sp) {
            uint8_t s = r->page_state[sp];
            if ((s & PG_PROT_MASK) == 3u && (s & PG_DIRTY)) need++;
        }
        if (total_need + need > max) {
            break;
        }
        total_need += need;
        hp_lim = hp + 1;
    }

    /* Pass 2 (when reset=1): arm RO + hw_clean=1 BEFORE clearing PG_DIRTY so any concurrent write before
     * sceKernelMprotect(RO) is still reported by Pass 3, while any write after traps via SIGSEGV. */
    if (reset) {
        uint64_t wp_start = 0, wp_end = 0;
        for (uint64_t hp = hp0; hp < hp_lim; ++hp) {
            if (hw_prot_for_16k(r, hp) != rw_prot) continue;
            if (__atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) != 0) continue;
            uint64_t base_p = hp << 2;
            uint64_t q0 = base_p > p0 ? base_p : p0;
            uint64_t q1 = (base_p + 4u) < p1 ? (base_p + 4u) : p1;
            int outside_dirty = 0;
            for (uint64_t k = 0; k < 4; ++k) {
                uint64_t sp = base_p + k;
                if (sp >= q0 && sp < q1) continue;
                uint8_t s = r->page_state[sp];
                if ((s & PG_PROT_MASK) == 3u && (s & PG_DIRTY)) {
                    outside_dirty = 1;
                    break;
                }
            }
            if (!outside_dirty) {
                __atomic_store_n(&r->hw_clean[hp], 1, __ATOMIC_RELEASE);
                if (wp_end == hp) {
                    wp_end = hp + 1;
                } else {
                    if (wp_end > wp_start) {
                        sceKernelMprotect((void *)(uintptr_t)(r->base + (wp_start << 14)),
                                          (size_t)((wp_end - wp_start) << 14),
                                          ro_prot);
                    }
                    wp_start = hp;
                    wp_end = hp + 1;
                }
            }
        }
        if (wp_end > wp_start) {
            sceKernelMprotect((void *)(uintptr_t)(r->base + (wp_start << 14)),
                              (size_t)((wp_end - wp_start) << 14),
                              ro_prot);
        }
    }

    /* Pass 3: collect dirty sub-pages inside [hp0, hp_lim) and reset PG_DIRTY (without clobbering hw_clean). */
    for (uint64_t hp = hp0; hp < hp_lim; ++hp) {
        if (hw_prot_for_16k(r, hp) != rw_prot) continue;
        uint64_t base_p = hp << 2;
        uint64_t q0 = base_p > p0 ? base_p : p0;
        uint64_t q1 = (base_p + 4u) < p1 ? (base_p + 4u) : p1;
        for (uint64_t sp = q0; sp < q1; ++sp) {
            uint8_t s = r->page_state[sp];
            if ((s & PG_PROT_MASK) == 3u) {
                s |= PG_WATCHED;
                if (s & PG_DIRTY) {
                    pages[got++] = r->base + (sp << 12);
                    if (reset) s &= (uint8_t)~PG_DIRTY;
                }
                r->page_state[sp] = s;
            }
        }
    }

    pthread_mutex_unlock(&g_mem_mu);
    return got;
}

static int (*g_read_fault_hook)(uint64_t addr);
static int (*g_fault_hook)(uint64_t addr) = NULL;
static void (*g_crash_hook)(const PlatCrash *c) = NULL;

static void ps5_sigsegv_handler(int sig, siginfo_t *si, void *uctx) {
    uint64_t fault_addr = (uint64_t)(uintptr_t)(si ? si->si_addr : NULL);
    /* Lock-free fast path for PS5 write-watch: state 1 (CLEAN) -> 2 (FAULTING) -> 0 (DIRTY). */
    if (sig == SIGSEGV && fault_addr) {
        Ps5MemRange *r = find_range(fault_addr);
        if (r && r->hw_clean) {
            __atomic_fetch_add(&g_ww_in_handler, 1, __ATOMIC_ACQ_REL);
            uint64_t hp = (fault_addr - r->base) >> 14;
            uint8_t cur = __atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE);
            if (cur == 1) {
                uint8_t exp = 1;
                if (__atomic_compare_exchange_n(&r->hw_clean[hp], &exp, 2, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    void *hp_va = (void *)(uintptr_t)(r->base + (hp << 14));
                    sceKernelMprotect(hp_va, PS5_KERNEL_PAGE_SIZE,
                                      PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_PROT_GPU_RW);
                    __atomic_store_n(&r->hw_clean[hp], 0, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&g_wd_ww_faults, 1, __ATOMIC_RELAXED);
                } else {
                    while (__atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) == 2) {
                        _mm_pause();
                    }
                }
                __atomic_fetch_sub(&g_ww_in_handler, 1, __ATOMIC_RELEASE);
                return;
            }
            if (cur == 2) {
                while (__atomic_load_n(&r->hw_clean[hp], __ATOMIC_ACQUIRE) == 2) {
                    _mm_pause();
                }
                __atomic_fetch_sub(&g_ww_in_handler, 1, __ATOMIC_RELEASE);
                return;
            }
            __atomic_fetch_sub(&g_ww_in_handler, 1, __ATOMIC_RELEASE);
        }
    }
    /* x86-64 page-fault error code bits: write (1) and instruction fetch (4). */
    unsigned access = uctx ? (unsigned)((ucontext_t *)uctx)->uc_mcontext.mc_err : 0;
    if (sig == SIGSEGV && fault_addr && !(access & 16u)) {
        int (*hook)(uint64_t) = (access & 2u) ? g_fault_hook : g_read_fault_hook;
        if (hook && hook(fault_addr)) return;
    }
    uintptr_t rip = 0;
    if (uctx) {
        ucontext_t *uc = (ucontext_t *)uctx;
        rip = (uintptr_t)uc->uc_mcontext.mc_rip;
    }
    rt_log("ps5-sig: UNHANDLED signal=%d addr=%#llx rip=%#llx",
           sig, (unsigned long long)fault_addr, (unsigned long long)rip);
    if (g_crash_hook) {
        PlatCrash c;
        memset(&c, 0, sizeof(c));
        c.what = sig == SIGSEGV ? "access violation" : "signal";
        c.code = (uint32_t)sig;
        c.addr = fault_addr;
        c.access = (access & 16u) ? 2 : (access & 2u) ? 1 : 0;
        c.rip = rip;
        g_crash_hook(&c);
    }
    _exit(128 + sig);
}

static void install_signal_handlers(void) {
    static int installed = 0;
    if (installed) return;
    installed = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = ps5_sigsegv_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

void plat_mem_fault_hook(int (*fn)(uint64_t addr)) {
    g_fault_hook = fn;
    install_signal_handlers();
}

void plat_mem_read_fault_hook(int (*fn)(uint64_t addr)) {
    g_read_fault_hook = fn;
    install_signal_handlers();
}

void plat_mem_will_write(uint64_t addr, uint64_t n) {
    ps5_ww_touch_range(addr, n);
}

void *plat_mem_stage(uint64_t n) {
    if (!n) return NULL;
    void *buffer = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    return buffer == MAP_FAILED ? NULL : buffer;
}

int plat_mem_replace(uint64_t addr, void *stage, uint64_t n) {
    int ok = plat_mem_protect(addr, n, PLAT_PROT_RW);
    if (ok) memcpy((void *)(uintptr_t)addr, stage, n);
    munmap(stage, n);
    return ok;
}

int plat_console_close(void) { return 0; }
void plat_exit_skip_unload(void) {}
uint32_t plat_cpu_mhz(void) { return 0; }

void plat_cpu_boost(int mode, uint64_t spin_ns, char *out, size_t cap) {
    (void)mode;
    (void)spin_ns;
    if (out && cap) snprintf(out, cap, "PS5 host scheduling");
}

int plat_cpu_boost_note(char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    return 0;
}

void plat_crash_hook(void (*fn)(const PlatCrash *c)) {
    g_crash_hook = fn;
    install_signal_handlers();
}

_Noreturn void plat_reexec(void) { _exit(0); }

int plat_mem_readable(uint64_t addr, uint64_t n) {
    if (n == 0) return 1;
    uint64_t cur = addr;
    uint64_t lim = addr + n;
    while (cur < lim) {
        uint64_t end = lim;
        int st = plat_mem_state(cur, lim, &end);
        if (st != PLAT_PROT_READ && st != PLAT_PROT_RW) return 0;
        if (end <= cur) break;
        cur = end;
    }
    return 1;
}

int plat_mem_read(uint64_t addr, void *out, size_t n) {
    if (!plat_mem_readable(addr, n)) return 0;
    memcpy(out, (const void *)(uintptr_t)addr, n);
    return 1;
}

extern int gfx_window_monitor_size(int *w, int *h) __attribute__((weak));

int plat_screen_size(int *w, int *h) {
    if (gfx_window_monitor_size) return gfx_window_monitor_size(w, h);
    if (w) *w = 1920;
    if (h) *h = 1080;
    return 1;
}

void *plat_aligned_alloc(size_t size, size_t align) {
    void *p = NULL;
    if (align < sizeof(void *)) align = sizeof(void *);
    return posix_memalign(&p, align, size) == 0 ? p : NULL;
}

void plat_aligned_free(void *p) { free(p); }

/* ---- Process & Time ---- */
_Noreturn void plat_exit(int code) { _exit(code); }

int plat_setenv(const char *name, const char *value) {
    if (!name) return 0;
    return (value ? setenv(name, value, 1) : unsetenv(name)) == 0 ? 1 : 0;
}

uint32_t plat_process_id(void) { return (uint32_t)getpid(); }
uint64_t plat_process_cpu_ns(void) { return 0; }
uint64_t plat_process_uptime_ns(void) {
    ps5_ensure_init();
    uint64_t now = plat_now_ns();
    return now >= g_start_ns ? now - g_start_ns : 0;
}

uint64_t plat_unix_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void plat_local_time(struct tm *out) {
    time_t t = time(NULL);
    localtime_r(&t, out);
}

int plat_localtime(int64_t unix_s, struct tm *out) {
    time_t t = (time_t)unix_s;
    return localtime_r(&t, out) != NULL ? 1 : 0;
}

int plat_gmtime(int64_t unix_s, struct tm *out) {
    time_t t = (time_t)unix_s;
    return gmtime_r(&t, out) != NULL ? 1 : 0;
}

long plat_tz_west(void) { return 0; }

int plat_run_self(const char *e, const char *v, char *out, size_t cap, uint32_t ms) {
    (void)e; (void)v; (void)ms;
    if (out && cap) out[0] = '\0';
    return -1;
}

int plat_random(void *out, size_t n) {
    if (!out || n == 0) return 1;
    ps5_arc4random_buf(out, n);
    return 1;
}

/* ---- Files & Host FS ---- */
static _Thread_local int tl_fs_err = 0;

static int map_errno(int e) {
    tl_fs_err = e;
    switch (e) {
    case 0: return PLAT_FS_OK;
    case ENOENT: return PLAT_FS_NOT_FOUND;
    case EEXIST: return PLAT_FS_EXISTS;
    case ENOTEMPTY: return PLAT_FS_NOT_EMPTY;
    case EBUSY: return PLAT_FS_BUSY;
    default: return PLAT_FS_ERROR;
    }
}

int plat_fs_os_error(void) { return tl_fs_err; }

int plat_file_exists(const char *path) {
    struct stat st;
    return (path && stat(path, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
}

int plat_dir_exists(const char *path) {
    struct stat st;
    return (path && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0;
}

int plat_full_path(const char *path, char *out, size_t cap) {
    if (!path || !out || cap == 0) return 0;
    if (path[0] == '/') {
        if (strlen(path) + 1 > cap) return 0;
        strcpy(out, path);
        return 1;
    }
    int n = snprintf(out, cap, AC_PS5_BASE_DIR "/%s", path);
    return n > 0 && (size_t)n < cap;
}

void plat_file_mkdir_p(const char *path) {
    if (!path || !*path) return;
    char tmp[PLAT_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
    mkdir(tmp, 0777);
}

uint8_t *plat_file_read(const char *path, uint64_t *size) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > (1ll << 30)) {
        close(fd);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)st.st_size + 1u);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + got, (size_t)st.st_size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != (size_t)st.st_size) {
        free(buf);
        return NULL;
    }
    buf[got] = 0;
    if (size) *size = got;
    return buf;
}

int plat_file_write(const char *path, const void *data, size_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return 0;
    size_t done = 0;
    const uint8_t *p = (const uint8_t *)data;
    while (done < n) {
        ssize_t w = write(fd, p + done, n - done);
        if (w <= 0) { close(fd); return 0; }
        done += (size_t)w;
    }
    close(fd);
    return 1;
}

int plat_file_replace(const char *from, const char *to) {
    return rename(from, to) == 0 ? 1 : 0;
}

int plat_file_write_atomic(const char *path, const void *data, size_t n) {
    char tmp[PLAT_PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.%u.%u.tmp", path, plat_process_id(), plat_thread_id());
    if (!plat_file_write(tmp, data, n)) return 0;
    return rename(tmp, path) == 0 ? 1 : 0;
}

int plat_file_flush(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    int ok = fsync(fd) == 0 ? 1 : 0;
    close(fd);
    return ok;
}

int plat_file_sync(FILE *f) {
    if (!f) return 0;
    fflush(f);
    return fsync(fileno(f)) == 0 ? 1 : 0;
}

void plat_file_delete(const char *path) { if (path) unlink(path); }
int plat_file_truncate(const char *path, uint64_t size) { return truncate(path, (off_t)size) == 0 ? 1 : 0; }

int64_t plat_file_size(const char *path) {
    struct stat st;
    return (path && stat(path, &st) == 0) ? (int64_t)st.st_size : -1;
}

int plat_file_set_readonly(const char *path, int on) {
    return chmod(path, on ? 0444 : 0666) == 0 ? 1 : 0;
}

struct PlatAppend { int fd; };

PlatAppend *plat_append_open(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0666);
    if (fd < 0) return NULL;
    PlatAppend *a = (PlatAppend *)malloc(sizeof(*a));
    if (!a) { close(fd); return NULL; }
    a->fd = fd;
    return a;
}

int plat_append_write(PlatAppend *f, const void *data, size_t n) {
    if (!f) return 0;
    return write(f->fd, data, n) == (ssize_t)n ? 1 : 0;
}

int plat_file_list(const char *dir, const char *ext, int (*cb)(const char *name, void *ctx), void *ctx) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    size_t elen = ext ? strlen(ext) : 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        size_t nlen = strlen(de->d_name);
        if (elen && (nlen < elen || strcmp(de->d_name + nlen - elen, ext) != 0)) continue;
        if (!cb(de->d_name, ctx)) break;
    }
    closedir(d);
    return 1;
}

struct PlatFile {
    int fd;
    void *mapped;
    size_t mapped_size;
};

PlatFile *plat_file_open(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    PlatFile *f = (PlatFile *)calloc(1, sizeof(*f));
    if (!f) { close(fd); return NULL; }
    f->fd = fd;
    return f;
}

PlatFile *plat_file_open_unbuffered(const char *path) {
    return plat_file_open(path);
}

void plat_file_close(PlatFile *f) {
    if (!f) return;
    if (f->fd >= 0) close(f->fd);
    free(f);
}

int64_t plat_file_pread(PlatFile *f, void *buf, uint32_t n, uint64_t off) {
    if (!f) return -1;
    ssize_t r = pread(f->fd, buf, n, (off_t)off);
    if (r < 0 && errno == EFAULT) {
        ps5_ww_touch_range((uint64_t)(uintptr_t)buf, n);
        r = pread(f->fd, buf, n, (off_t)off);
        if (r < 0 && errno == EFAULT) return -2;
    }
    return (int64_t)r;
}

int plat_file_id(PlatFile *f, PlatFileId *out) {
    if (!f || !out) return 0;
    struct stat st;
    if (fstat(f->fd, &st) != 0) return 0;
    out->volume = (uint64_t)st.st_dev;
    out->file_id = (uint64_t)st.st_ino;
    out->size = (uint64_t)st.st_size;
    out->write_time = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
    out->create_time = (uint64_t)st.st_ctim.tv_sec * 1000000000ull + (uint64_t)st.st_ctim.tv_nsec;
    return 1;
}

const void *plat_file_map(PlatFile *f) {
    if (!f) return NULL;
    if (f->mapped) return f->mapped;
    struct stat st;
    if (fstat(f->fd, &st) != 0 || st.st_size <= 0) return NULL;
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, f->fd, 0);
    if (p == MAP_FAILED) return NULL;
    f->mapped = p;
    f->mapped_size = (size_t)st.st_size;
    return p;
}

int plat_fs_kind(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) { tl_fs_err = errno; return PLAT_FS_MISSING; }
    if (S_ISDIR(st.st_mode)) return PLAT_FS_DIR;
    return PLAT_FS_FILE;
}

int plat_fs_mkdir(const char *path) {
    if (mkdir(path, 0777) == 0) return PLAT_FS_OK;
    int e = errno;
    struct stat st;
    if (stat(path, &st) == 0) return PLAT_FS_EXISTS;
    return map_errno(e);
}
int plat_fs_rmdir(const char *path) { return rmdir(path) == 0 ? PLAT_FS_OK : map_errno(errno); }
int plat_fs_unlink(const char *path) { return unlink(path) == 0 ? PLAT_FS_OK : map_errno(errno); }

int plat_fs_rename(const char *from, const char *to, int durable) {
    (void)durable;
    struct stat st;
    if (stat(to, &st) == 0) return map_errno(EEXIST);
    return rename(from, to) == 0 ? PLAT_FS_OK : map_errno(errno);
}

int plat_fs_link(const char *existing, const char *path) {
    /* PS5 libkernel does not export hardlink link(); returning PLAT_FS_ERROR makes
     * fs_host.c fall back cleanly to copy_file(). */
    (void)existing;
    (void)path;
    tl_fs_err = ENOSYS;
    return PLAT_FS_ERROR;
}

int plat_fs_links(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (int)st.st_nlink : 0;
}

void plat_fs_sync_dir(const char *path) {
    (void)path;
}

void plat_fs_busy_reason(const char *dir, char *out, size_t cap) {
    (void)dir;
    if (out && cap) out[0] = '\0';
}

int plat_fs_list(const char *dir, int (*cb)(const char *name, int kind, uint64_t size, void *ctx), void *ctx) {
    DIR *d = opendir(dir);
    if (!d) return map_errno(errno);
    struct dirent *de;
    char full[PLAT_PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        int kind = PLAT_FS_FILE;
        uint64_t sz = 0;
        if (stat(full, &st) == 0) {
            kind = S_ISDIR(st.st_mode) ? PLAT_FS_DIR : PLAT_FS_FILE;
            sz = (uint64_t)st.st_size;
        }
        if (!cb(de->d_name, kind, sz, ctx)) break;
    }
    closedir(d);
    return PLAT_FS_OK;
}

PlatFile *plat_fs_open(const char *path, int write, int *err) {
    int fd = open(path, write ? O_RDWR : O_RDONLY);
    if (fd < 0) {
        if (err) *err = map_errno(errno);
        return NULL;
    }
    PlatFile *f = (PlatFile *)calloc(1, sizeof(*f));
    if (!f) { close(fd); if (err) *err = PLAT_FS_ERROR; return NULL; }
    f->fd = fd;
    if (err) *err = PLAT_FS_OK;
    return f;
}

PlatFile *plat_fs_create(const char *path, int *err) {
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        if (err) *err = map_errno(errno);
        return NULL;
    }
    PlatFile *f = (PlatFile *)calloc(1, sizeof(*f));
    if (!f) { close(fd); if (err) *err = PLAT_FS_ERROR; return NULL; }
    f->fd = fd;
    if (err) *err = PLAT_FS_OK;
    return f;
}

int64_t plat_file_pwrite(PlatFile *f, const void *buf, uint32_t n, uint64_t off) {
    if (!f) return -1;
    return (int64_t)pwrite(f->fd, buf, n, (off_t)off);
}

int plat_file_set_size(PlatFile *f, uint64_t size) {
    if (!f) return PLAT_FS_ERROR;
    return ftruncate(f->fd, (off_t)size) == 0 ? PLAT_FS_OK : map_errno(errno);
}

int plat_file_fsync(PlatFile *f) {
    return (f && fsync(f->fd) == 0) ? 1 : 0;
}

int plat_temp_dir(char *out, size_t cap) {
    const char dir[] = AC_PS5_BASE_DIR "/tmp";
    if (!out || cap < sizeof dir) return 0;
    plat_file_mkdir_p(dir);
    if (!plat_dir_exists(dir)) return 0;
    memcpy(out, dir, sizeof dir);
    return 1;
}

int plat_exe_path(char *out, size_t cap) {
    // Upstream derives its writable config and log directory from this path.
    const char path[] = AC_PS5_BASE_DIR "/eboot.bin";
    if (!out || cap < sizeof path) return 0;
    memcpy(out, path, sizeof path);
    return sizeof path - 1;
}

uintptr_t plat_exe_base(void) { return 0; }

int plat_module_of(uintptr_t addr, char *name, size_t cap, uintptr_t *base) {
    (void)addr;
    if (name && cap) name[0] = '\0';
    if (base) *base = 0;
    return 0;
}

size_t plat_getenv(const char *name, char *out, size_t cap) {
    const char *v = name ? getenv(name) : NULL;
    if (!v || !out || cap == 0) return 0;
    size_t len = strlen(v);
    if (len >= cap) len = cap - 1;
    memcpy(out, v, len);
    out[len] = '\0';
    return len;
}

const char *plat_ui_language(void) { return "en-US"; }
const char *plat_user_locale(void) { return "en-US"; }
int plat_font_path(const char *lang, char *out, size_t cap) {
    (void)lang;
    if (out && cap) out[0] = '\0';
    return 0;
}

int plat_os_version(char *out, size_t cap) {
    struct ps5_kernel_sw_version sw;
    memset(&sw, 0, sizeof(sw));
    sw.size = sizeof(sw);
    if (sceKernelGetSystemSwVersion(&sw) == 0) {
        snprintf(out, cap, "PS5 FW %s", sw.text);
        return 1;
    }
    snprintf(out, cap, "PS5");
    return 1;
}

int plat_is_wine(void) { return 0; }
int plat_stderr_path(char *out, size_t cap) { if (out && cap) out[0] = '\0'; return 0; }
int plat_clipboard_set(const char *utf8) { (void)utf8; return 0; }
int plat_open_folder(const char *path) { (void)path; return 0; }

/* ---- Static Mesa RADV PS5 Vulkan bridge ---- */
static int g_vulkan_sentinel = 1;

void *plat_lib_open(const char *name) {
    if (name && strstr(name, "vulkan")) {
        return &g_vulkan_sentinel;
    }
    return NULL;
}

void *plat_lib_sym(void *lib, const char *name) {
    if (lib == &g_vulkan_sentinel && name &&
        (strcmp(name, "vkGetInstanceProcAddr") == 0 ||
         strcmp(name, "vk_icdGetInstanceProcAddr") == 0)) {
        return (void *)(uintptr_t)&vk_icdGetInstanceProcAddr;
    }
    return NULL;
}

const char *plat_lib_error(void) {
    return "dynamic libraries unavailable on PS5";
}

int plat_ngx_core_path(char *out, size_t cap) { if (out && cap) out[0] = '\0'; return 0; }
int plat_exe_dir_wide(wchar_t *out, size_t cap) { if (out && cap) out[0] = 0; return 0; }

/* ---- Telemetry & Memory Stats (via ps5_memory_query) ---- */
struct PlatLoad { int dummy; };
PlatLoad *plat_load_open(const uint8_t *gpu_luid, int pci_bus, int integrated) {
    (void)gpu_luid; (void)pci_bus; (void)integrated;
    return (PlatLoad *)calloc(1, sizeof(PlatLoad));
}
void plat_load_close(PlatLoad *l) { free(l); }
void plat_cpu_load(PlatLoad *l, float *total_pct, float *proc_pct, float *temp_c) {
    (void)l;
    if (total_pct) *total_pct = 0.0f;
    if (proc_pct) *proc_pct = 0.0f;
    if (temp_c) *temp_c = 0.0f;
}
void plat_gpu_load(PlatLoad *l, float *load_pct, float *vram_used_mb) {
    (void)l;
    if (load_pct) *load_pct = 0.0f;
    if (vram_used_mb) *vram_used_mb = 0.0f;
}

static int ps5_direct_totals_cached(uint64_t *out_total, uint64_t *out_free) {
    static pthread_mutex_t s_dm_mu = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t s_last_ns = 0;
    static uint64_t s_total = 0;
    static uint64_t s_free = 0;
    static int32_t s_ok = 0;

    pthread_mutex_lock(&s_dm_mu);
    uint64_t now = plat_now_ns();
    if (s_last_ns == 0 || now < s_last_ns || (now - s_last_ns) > 50000000ull) {
        struct { int64_t start, end; int type; } q;
        int64_t total = sceKernelGetDirectMemorySize();
        uint64_t tot = 0, free_b = 0;
        int ok = 0;
        if (total > 0) {
            uint64_t held = 0;
            int64_t off = 0;
            while (off < total && sceKernelDirectMemoryQuery(off, 1, &q, sizeof q) == 0 && q.end > q.start) {
                held += (uint64_t)(q.end - q.start);
                off = q.end;
            }
            tot = (uint64_t)total;
            free_b = (held <= tot) ? (tot - held) : 0;
            ok = 1;
        }
        s_total = tot;
        s_free = free_b;
        s_ok = ok;
        uint64_t done_ns = plat_now_ns();
        s_last_ns = done_ns ? done_ns : 1;
    }
    uint64_t tot = s_total;
    uint64_t free_b = s_free;
    int ok = s_ok;
    pthread_mutex_unlock(&s_dm_mu);

    if (out_total) *out_total = tot;
    if (out_free) *out_free = free_b;
    return ok;
}

void plat_mem_info(float *used_mb, float *total_mb, float *proc_mb) {
    uint64_t tot_b = 0, free_b = 0;
    if (ps5_direct_totals_cached(&tot_b, &free_b)) {
        float tot = (float)((double)tot_b / (1024.0 * 1024.0));
        float used = (float)((double)(tot_b >= free_b ? tot_b - free_b : 0) / (1024.0 * 1024.0));
        if (total_mb) *total_mb = tot;
        if (used_mb) *used_mb = used;
        if (proc_mb) *proc_mb = used;
    } else {
        if (total_mb) *total_mb = 12288.0f;
        if (used_mb) *used_mb = 0.0f;
        if (proc_mb) *proc_mb = 0.0f;
    }
}

void plat_commit_info(double *proc_mb, double *used_mb, double *limit_mb) {
    float u = 0, t = 0, p = 0;
    plat_mem_info(&u, &t, &p);
    if (proc_mb) *proc_mb = p;
    if (used_mb) *used_mb = u;
    if (limit_mb) *limit_mb = t;
}

void plat_mem_room(uint64_t *commit_room, uint64_t *phys_room) {
    uint64_t free_b = 0;
    if (ps5_direct_totals_cached(NULL, &free_b)) {
        if (commit_room) *commit_room = free_b;
        if (phys_room) *phys_room = free_b;
    } else {
        if (commit_room) *commit_room = 4ull << 30;
        if (phys_room) *phys_room = 4ull << 30;
    }
}

void plat_process_memory(uint64_t *resident, uint64_t *private_bytes) {
    uint64_t tot_b = 0, free_b = 0;
    uint64_t used = 0;
    if (ps5_direct_totals_cached(&tot_b, &free_b) && tot_b >= free_b) {
        used = tot_b - free_b;
    }
    if (resident) *resident = used;
    if (private_bytes) *private_bytes = used;
}

/* ---- Child processes / IPC (PS5 forbids child process spawning) ---- */
struct PlatChild { int dummy; };
PlatChild *plat_child_start(const char *exe, const char *arg, uint32_t *err) {
    totk_ps5_klogf("[totk-ps5] plat_child_start(%s, %s): child processes unsupported on PS5; use pre-translated shader cache\n",
                   exe ? exe : "(null)", arg ? arg : "(null)");
    if (err) *err = EPERM;
    return NULL;
}
void plat_child_stop(PlatChild *c) { free(c); }
int plat_child_write(PlatChild *c, const void *data, size_t n) { (void)c; (void)data; (void)n; return 0; }
long plat_child_read(PlatChild *c, void *buf, size_t cap) { (void)c; (void)buf; (void)cap; return -1; }

int plat_restart(void) { return 0; }
int plat_spawn(const char *const *argv, const char *cwd) { (void)argv; (void)cwd; return 0; }
int plat_restart_wait(uint32_t timeout_ms) { (void)timeout_ms; return 0; }

/* PS5 libkernel does not export fork() or isatty(); keep hidden so eboot.bin has zero unexported imports. */
__attribute__((visibility("hidden")))
pid_t fork(void) {
    errno = ENOSYS;
    return -1;
}

__attribute__((visibility("hidden")))
int isatty(int fd) {
    (void)fd;
    return 0;
}
