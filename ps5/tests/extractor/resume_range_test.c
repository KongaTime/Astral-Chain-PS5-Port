/* Exercise recovery against real files and section reads, without game data. */
#include "../../src/ps5_extract.c"
#include <assert.h>

static size_t written;
ssize_t __real_pwrite(int fd, const void *buffer, size_t count, off_t offset);
ssize_t __wrap_pwrite(int fd, const void *buffer, size_t count, off_t offset) {
    ssize_t result = __real_pwrite(fd, buffer, count, offset);
    if (result > 0) written += (size_t)result;
    return result;
}

static void check_resume(unsigned scenario) {
    char directory[] = "/tmp/astral-resume-XXXXXX";
    assert(mkdtemp(directory));
    char folder[256], target[256];
    snprintf(folder, sizeof folder, "%s/romfs", directory); assert(!mkdir(folder, 0700));
    snprintf(target, sizeof target, "%s/romfs/romfs.bin", directory);
    size_t size = 3 * BLOCK + 123;
    unsigned char *plain = malloc(size), *actual = malloc(size); assert(plain && actual);
    for (size_t i = 0; i < size; ++i) plain[i] = (unsigned char)(i * 37 + i / BLOCK);
    FILE *source = tmpfile(); assert(source);
    assert(fwrite(plain, 1, size, source) == size && !fflush(source));
    size_t prefix = scenario == 0 ? BLOCK + 19 : scenario == 1 ? 2 * BLOCK + 19 : size + 1;
    FILE *partial = fopen(target, "wb"); assert(partial);
    assert(fwrite(plain, 1, prefix > size ? size : prefix, partial) == (prefix > size ? size : prefix));
    if (scenario == 1) { assert(!fseek(partial, 5000, SEEK_SET)); assert(fputc(plain[5000] ^ 255, partial) != EOF); }
    if (scenario == 2) assert(fputc(1, partial) != EOF);
    assert(!fclose(partial));
    unsigned char digest[32]; char expected[65];
    sha256_hash_buffer(digest, plain, size);
    for (unsigned i = 0; i < 32; ++i) snprintf(expected + i * 2, 3, "%02x", digest[i]);
    char error[256] = {0}; Job job = {.error = error, .error_size = sizeof error};
    snprintf(job.stage, sizeof job.stage, "%s", directory);
    job.buffer = malloc(2 * BLOCK); assert(job.buffer);
    nca_section_ctx_t section = {.file = source, .container_size = size, .is_decrypted = 1, .type = PFS0};
    written = 0;
    assert(extract_range(&job, &section, 0, size, "romfs/romfs.bin", expected, 0, 1));
    assert(written == (scenario == 2 ? size : size - BLOCK));
    FILE *result = fopen(target, "rb"); assert(result);
    assert(file_size(result) == size && fread(actual, 1, size, result) == size);
    assert(!memcmp(actual, plain, size));
    fclose(result); fclose(source); free(job.buffer); free(plain); free(actual);
    assert(!unlink(target) && !rmdir(folder) && !rmdir(directory));
}

int main(void) {
    check_resume(0); /* Matching complete chunks are verified and not rewritten. */
    check_resume(1); /* Corrupt chunks and an incomplete trailing chunk are repaired. */
    check_resume(2); /* Oversized output is discarded rather than reused. */
    puts("Interrupted output recovery passed");
}
