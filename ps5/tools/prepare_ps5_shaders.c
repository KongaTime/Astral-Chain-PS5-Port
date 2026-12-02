/* Host-only seed translation for the tested PS5 Mesa RADV profile. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "sha256.h"

const char *cfg_get(const char *name) { return getenv(name); }
int kern_core_away(void) { return 0; }
void kern_core_back(int *away) { (void)away; }
uint64_t perf_begin(void) { return 0; }
void perf_end(int kind, uint64_t started) { (void)kind; (void)started; }
void vk_hdr_shader_swap(uint32_t **spirv, uint64_t *words) { (void)spirv; (void)words; }
void rt_sha256(const void *data, size_t size, uint8_t out[32]) { sha256(data, size, out); }

static void log_line(const char *format, va_list args) {
    flockfile(stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    funlockfile(stderr);
}

void rt_log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    log_line(format, args);
    va_end(args);
}

_Noreturn void rt_fatal(const char *format, ...) {
    va_list args;
    va_start(args, format);
    log_line(format, args);
    va_end(args);
    exit(EXIT_FAILURE);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s CACHE_DIR HOST_AC_XLATE [CAPTURE_ID ...]\n", argv[0]);
        return 2;
    }
    if (setenv("AC_SHADER_CACHE", argv[1], 1) != 0 || setenv("AC_XLATE", argv[2], 1) != 0) {
        perror("shader cache environment");
        return 1;
    }
    /* RADV reports 64 lanes and permits 32-lane pinning on fragment and
       compute stages. Default Astral Chain config enables pinning. */
    static const uint32_t subgroup[] = {64, 32, 32};
    gfx_shader_set_host(1, 0, subgroup, 8);
    if (argc == 3) return gfx_shader_prepare_seed(argv[1], 4, 4);

    const char *hex = "0123456789abcdef";
    int result = 0;
    for (int i = 3; i < argc; ++i) {
        const char *id = argv[i];
        if (strlen(id) != 64 || strspn(id, hex) != 64) {
            fprintf(stderr, "invalid shader capture ID: %s\n", id);
            result = 2;
            continue;
        }
        uint8_t bytes[32];
        for (size_t j = 0; j < sizeof bytes; ++j) {
            unsigned high = (unsigned)(strchr(hex, id[j * 2]) - hex);
            unsigned low = (unsigned)(strchr(hex, id[j * 2 + 1]) - hex);
            bytes[j] = (uint8_t)(high * 16 + low);
        }
        if (!gfx_shader_load_input(bytes, 1)) {
            fprintf(stderr, "could not translate shader capture: %s\n", id);
            if (!result) result = 1;
        }
    }
    return result;
}
