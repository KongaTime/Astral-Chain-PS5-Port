#include "ps5_preparer.h"
#include "ps5_platform.h"
#include "ps5_extract.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

static bool check_input(const char *path) {
    struct stat st;
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    bool ready = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
    if (fd >= 0) close(fd);
    if (!ready) ps5_log("[BOOT] Missing or unreadable game file: %s", path);
    return ready;
}

bool ps5_preparer_is_ready(void) {
    if (ps5_path_exists(AC_PS5_DATA_DIR "/.preparing")) return false;
    static const char *const required_files[] = {
        AC_PS5_EXEFS_DIR "/main.npdm",
        AC_PS5_EXEFS_DIR "/main",
        AC_PS5_EXEFS_DIR "/sdk",
        AC_PS5_ROMFS_DIR "/romfs-index.bin",
    };
    bool ready = true;
    for (size_t i = 0; i < sizeof required_files / sizeof required_files[0]; ++i) {
        if (!check_input(required_files[i])) ready = false;
    }
    if (ps5_path_exists(AC_PS5_ROMFS_DIR "/romfs.archive")) {
        char message[256];
        Ps5Archive *archive = ps5_archive_open(AC_PS5_BASE_DIR, message, sizeof message);
        if (!archive) { ps5_log("[BOOT] %s", message); ready = false; }
        ps5_archive_close(archive);
    } else if (!check_input(AC_PS5_ROMFS_DIR "/romfs.bin")) ready = false;
    return ready;
}

static pthread_t worker;
static bool join_pending;
static _Atomic int state;
static _Atomic unsigned fraction;
static _Atomic(const char *) phase;
static char error[256];
static unsigned last_bucket;

static void preparation_progress(float progress, const char *message, void *unused) {
    (void)unused;
    atomic_store(&fraction, (unsigned)(progress * 10000));
    atomic_store(&phase, message);
    unsigned bucket = (unsigned)(progress * 10);
    if (bucket != last_bucket) {
        last_bucket = bucket;
        ps5_log("[PREPARE] %u%% %s", (unsigned)(progress * 100), message);
    }
}

static void *prepare_thread(void *unused) {
    (void)unused;
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    bool ok = ps5_extract_game(AC_PS5_BASE_DIR, preparation_progress, NULL, error, sizeof error);
    clock_gettime(CLOCK_MONOTONIC, &end);
    ps5_log("[PREPARE] %s", ok ? "Complete; game hashes verified" : error);
    ps5_log("[PREPARE] Elapsed %.3f seconds", end.tv_sec-start.tv_sec + (end.tv_nsec-start.tv_nsec)/1e9);
    atomic_store(&state, ok ? 2 : 3);
    return NULL;
}

bool ps5_preparer_start(void) {
    if (join_pending) return false;
    atomic_store(&fraction, 0);
    atomic_store(&phase, "CHECKING INPUT FILES");
    atomic_store(&state, 1);
    last_bucket = UINT32_MAX;
    ps5_log("[PREPARE] Starting background preparation");
    pthread_attr_t attr;
    if (pthread_attr_init(&attr)) { atomic_store(&state, 0); return false; }
    pthread_attr_setstacksize(&attr, 2 * 1024 * 1024);
    int rc = pthread_create(&worker, &attr, prepare_thread, NULL);
    pthread_attr_destroy(&attr);
    if (rc) { atomic_store(&state, 0); return false; }
    join_pending = true;
    return true;
}

int ps5_preparer_poll(float *progress, const char **status) {
    int current = atomic_load(&state);
    *progress = atomic_load(&fraction) / 10000.f;
    *status = current == 3 ? error : atomic_load(&phase);
    if (current >= 2 && join_pending) {
        pthread_join(worker, NULL);
        join_pending = false;
    }
    return current;
}
