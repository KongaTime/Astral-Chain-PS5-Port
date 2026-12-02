/* Optional real-input integration check, never registers copyrighted fixtures
 * with CTest. Compare concurrent/reentrant reads with a verified full image. */
#include "ps5_extract.h"
#include "sha.h"
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static Ps5Archive *archive;
static int expected_fd;
static unsigned char signal_expected[127];
static _Atomic int handled;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "signal test requires lock-free counters");
static void proof_rejection(const char *base) {
    char path[2048], temp[] = "/tmp/astral-proof-XXXXXX";
    snprintf(path, sizeof path, "%s/data/romfs/romfs.archive", base);
    FILE *source = fopen(path, "rb"); assert(source);
    unsigned char proof[4096]; size_t length = fread(proof, 1, sizeof proof, source);
    assert(length > 64 && length < sizeof proof); fclose(source);
    assert(mkdtemp(temp));
    snprintf(path, sizeof path, "%s/data", temp); assert(!mkdir(path, 0700));
    snprintf(path, sizeof path, "%s/data/romfs", temp); assert(!mkdir(path, 0700));
    snprintf(path, sizeof path, "%s/data/romfs/romfs.archive", temp);
    char error[256];
    for (unsigned test = 0; test < 3; ++test) {
        if (test == 1) proof[length-1] ^= 1; /* Damaged checksum. */
        if (test == 2) {
            proof[24] ^= 1; /* Different source identity with valid checksum. */
            sha256_hash_buffer(proof+length-32, proof, length-32);
        }
        FILE *out = fopen(path, "wb"); assert(out);
        assert(fwrite(proof, 1, length, out) == length && !fclose(out));
        Ps5Archive *a = ps5_archive_open_from(temp, base, error, sizeof error);
        assert(test == 0 ? a != NULL : a == NULL);
        ps5_archive_close(a);
    }
    assert(!unlink(path));
    snprintf(path, sizeof path, "%s/data/romfs", temp); assert(!rmdir(path));
    snprintf(path, sizeof path, "%s/data", temp); assert(!rmdir(path));
    assert(!rmdir(temp));
}
static void interrupt_read(int signal_number) {
    (void)signal_number;
    unsigned char actual[127];
    if (ps5_archive_read(archive, actual, sizeof actual, 37) != sizeof actual ||
        memcmp(actual, signal_expected, sizeof actual)) _exit(90);
    atomic_fetch_add(&handled, 1);
}
static void *reader(void *parameter) {
    uintptr_t seed = (uintptr_t)parameter;
    unsigned char *actual = malloc(1024*1024), *expected = malloc(1024*1024);
    assert(actual && expected);
    for (unsigned i = 0; i < 200; ++i) {
        seed = seed*UINT64_C(6364136223846793005)+1;
        uint32_t count = i%4 ? 127+(seed%32768) : 1024*1024;
        uint64_t offset = seed%(UINT64_C(10310254332)-count);
        assert(pread(expected_fd, expected, count, offset) == count);
        assert(ps5_archive_read(archive, actual, count, offset) == count);
        assert(!memcmp(actual, expected, count));
    }
    free(actual); free(expected);
    return NULL;
}
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    proof_rejection(argv[1]);
    char error[256];
    archive = ps5_archive_open(argv[1], error, sizeof error);
    if (!archive) { fprintf(stderr, "%s\n", error); return 1; }
    expected_fd = open(argv[2], O_RDONLY); assert(expected_fd >= 0);
    assert(pread(expected_fd, signal_expected, sizeof signal_expected, 37) == sizeof signal_expected);
    struct sigaction action = {.sa_handler = interrupt_read};
    sigemptyset(&action.sa_mask); assert(!sigaction(SIGUSR1, &action, NULL));
    pthread_t threads[4];
    for (uintptr_t i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, reader, (void *)(i+1)));
    for (unsigned n = 0; n < 100; ++n) {
        for (unsigned i = 0; i < 4; ++i) {
            int rc = pthread_kill(threads[i], SIGUSR1); assert(!rc);
        }
        usleep(1000);
    }
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
    assert(atomic_load(&handled) > 0);
    unsigned char tail[17], expected_tail[17];
    assert(ps5_archive_read(archive, tail, sizeof tail, UINT64_C(10310254332)-7) == 7);
    assert(pread(expected_fd, expected_tail, 7, UINT64_C(10310254332)-7) == 7 && !memcmp(tail, expected_tail, 7));
    assert(ps5_archive_read(archive, tail, sizeof tail, UINT64_C(10310254332)) == 0);
    ps5_archive_close(archive); close(expected_fd);
    puts("800 random reads across four threads, interrupted reads and EOF passed");
    return 0;
}
