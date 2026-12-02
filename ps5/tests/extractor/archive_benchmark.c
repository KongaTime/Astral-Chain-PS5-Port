/* Standalone on-console measurement; never touches the installed data/saves.
 * Build with the payload SDK and the same extractor archive as the title. */
#include "ps5_extract.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string.h>

#define ROOT "/data/astral-preparation-benchmark"
#define TITLE "/data/homebrew/PPSA99430"
static FILE *logfile;
static double start;
static double seconds(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static void progress(float fraction, const char *phase, void *unused) {
    (void)unused;
    static int bucket = -1;
    int next = (int)(fraction*10);
    if (next == bucket) return;
    bucket = next;
    fprintf(logfile, "%.3fs %u%% %s\n", seconds()-start, (unsigned)(fraction*100), phase);
    fflush(logfile);
}
int main(void) {
    mkdir(ROOT, 0777);
    logfile = fopen(ROOT "/benchmark.log", "w");
    if (!logfile) return 1;
    setvbuf(logfile, NULL, _IOLBF, 0);
    /* Existing originals stay where they are; only small verified output is
     * created in this separate benchmark directory. */
    mkdir(ROOT "/assets", 0777);
    FILE *index = fopen(TITLE "/assets/romfs-index.bin", "rb");
    FILE *out = fopen(ROOT "/assets/romfs-index.bin", "wb");
    if (!index || !out) { fclose(logfile); return 1; }
    unsigned char copy[16384]; size_t n;
    while ((n = fread(copy, 1, sizeof copy, index))) if (fwrite(copy, 1, n, out) != n) return 1;
    fclose(index); fclose(out);
    setenv("AC_PS5_ARCHIVE_ROMFS", "1", 1);
    start = seconds();
    char error[256];
    bool ok = ps5_extract_game_from(ROOT, TITLE, progress, NULL, error, sizeof error);
    fprintf(logfile, "RESULT %s %.3fs %s\n", ok ? "PASS" : "FAIL", seconds()-start, ok ? "full release hash verified" : error);
    if (ok) {
        Ps5Archive *archive = ps5_archive_open_from(ROOT, TITLE, error, sizeof error);
        unsigned char buffer[0x4000], expected[0x4000];
        FILE *full = fopen(TITLE "/data/romfs/romfs.bin", "rb");
        ok = archive && full;
        uint64_t seed = 1;
        for (unsigned i = 0; ok && i < 512; ++i) {
            seed = seed*UINT64_C(6364136223846793005)+1;
            uint64_t offset = seed%(UINT64_C(10310254332)-sizeof buffer);
            ok = pread(fileno(full), expected, sizeof expected, offset) == sizeof expected &&
                ps5_archive_read(archive, buffer, sizeof buffer, offset) == sizeof buffer &&
                !memcmp(buffer, expected, sizeof buffer);
        }
        fprintf(logfile, "REOPEN/RANDOM READS %s %.3fs\n", ok ? "PASS" : error, seconds()-start);
        if (full) fclose(full);
        ps5_archive_close(archive);
    }
    fclose(logfile);
    return ok ? 0 : 1;
}
