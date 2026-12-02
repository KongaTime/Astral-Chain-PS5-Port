#include "ps5_platform.h"
#include "ps5_preparer.h"
#include "ps5_launcher.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static FILE *g_log_fp = NULL;

#ifndef __PROSPERO__
void ps5_fp_ieee(void) {
    /* PS5 titles boot with MXCSR FTZ (bit 15) and DAZ (bit 6) set.
     * Clear both so lifted ARM64 floating-point math is IEEE-754 compliant. */
#if defined(__x86_64__) || defined(_M_X64)
    uint32_t mxcsr = 0;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    mxcsr &= ~((1u << 15) | (1u << 6));
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
#endif
}
#endif

bool ps5_path_exists(const char *path) {
    /* Avoid access() on PS5 — some firmwares return EPERM for title paths. */
    struct stat st;
    return (stat(path, &st) == 0);
}

void ps5_chmod_public(const char *path) {
    chmod(path, 0666);
}

int ps5_mkdir_public(const char *path) {
    if (mkdir(path, 0777) == 0 || errno == EEXIST) {
        chmod(path, 0777);
        return 0;
    }
    return -1;
}

void ps5_log_init(void) {
    ps5_mkdir_public(AC_PS5_BASE_DIR);
    ps5_mkdir_public(AC_PS5_DATA_DIR);
    ps5_mkdir_public(AC_PS5_SHADER_DIR);
    ps5_mkdir_public(AC_PS5_PROFILE_DIR);
    ps5_mkdir_public(AC_PS5_BASE_DIR "/input");

    g_log_fp = fopen(AC_PS5_LOG_PATH, "w");
    if (g_log_fp) {
        ps5_chmod_public(AC_PS5_LOG_PATH);
        setvbuf(g_log_fp, NULL, _IOLBF, 0);
    }
}

void ps5_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);

    if (g_log_fp) {
        va_start(ap, fmt);
        vfprintf(g_log_fp, fmt, ap);
        fputc('\n', g_log_fp);
        fflush(g_log_fp);
        va_end(ap);
    }
}

/* A host-built cache needs its translator identity even though the console
 * cannot spawn the host translator. An explicit environment value wins. */
static void shader_cache_identity(void) {
    if (getenv("AC_XLATE_ID")) return;
    FILE *file = fopen(AC_PS5_SHADER_DIR "/ac_xlate.id", "r");
    if (!file) return;
    char id[66];
    bool ok = fgets(id, sizeof id, file) != NULL;
    fclose(file);
    if (!ok) return;
    size_t len = strcspn(id, "\r\n");
    if (len != 64) return;
    for (size_t i = 0; i < len; ++i) {
        if (!isxdigit((unsigned char)id[i])) return;
    }
    id[len] = 0;
    if (setenv("AC_XLATE_ID", id, 0) != 0)
        ps5_log("[BOOT] Could not set the shader cache identity: %s", strerror(errno));
}

int main(void) {
    ps5_fp_ieee();
    ps5_log_init();
    ps5_log("=== Astral Chain PS5 Port (%s) ===", AC_PS5_TITLE_ID);

    int rc = 1;
    int action = ps5_launcher_run();
    if (action <= 0) { rc = action < 0 ? 1 : 0; goto finish; }
    if (!ps5_preparer_is_ready()) {
        ps5_log("[BOOT] The prepared ExeFS and RomFS are required under %s", AC_PS5_DATA_DIR);
        goto finish;
    }
    if (setenv("AC_ROMFS_INDEX", AC_PS5_ROMFS_DIR "/romfs-index.bin", 1) != 0 ||
        setenv("AC_SHADER_CACHE", AC_PS5_SHADER_DIR, 1) != 0 ||
        setenv("AC_PIPELINE_CACHE", AC_PS5_SHADER_DIR "/pipeline-cache.bin", 1) != 0 ||
        setenv("AC_PROMPTS", "playstation", 0) != 0) {
        ps5_log("[BOOT] Could not configure the runtime: %s", strerror(errno));
        goto finish;
    }

    shader_cache_identity();

    char *ac_argv[] = {
        "astralchain",
        "--exefs", AC_PS5_EXEFS_DIR,
        "--romfs", AC_PS5_ROMFS_DIR,
        "--profile", AC_PS5_PROFILE_DIR,
        NULL
    };
    int ac_argc = sizeof ac_argv / sizeof ac_argv[0] - 1;

    rc = ac_runtime_main(ac_argc, ac_argv);
    ps5_log("[EXIT] ac_runtime_main returned %d", rc);

finish:
    if (g_log_fp) {
        fclose(g_log_fp);
        g_log_fp = NULL;
    }
    return rc;
}
