/* Native NCA/BKTR extraction. The reader is the same hactool implementation
 * used by upstream/tools/extract.py; the launcher owns all I/O and progress.
 * Exact release hashes verify the resulting code, merged RomFS and index. */
#include "ps5_extract.h"
#include "nca.h"
#include "aes.h"
#include "sha.h"
#include "extkeys.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
#include <time.h>
#include "ps5_platform.h"
static double profile_time(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
}
#endif

#define ROMFS_SIZE UINT64_C(10310254332)
#define ROMFS_HASH "20904f305195bff4b4cac18413ce5b844cc0a72596c0b03ae9ad1dda5258ffb6"
#define INDEX_HASH "19cc4675df259d0c2f4e3fbbebb0feac8817a8e8ee180c23bc58c131dfd86ca9"
#define BLOCK (1024 * 1024)

static _Thread_local jmp_buf *extract_abort;
/* Vendor fatal errors stop this job, never terminate the title/UI thread. */
_Noreturn void ac_extract_abort(int status) {
    (void)status;
    if (extract_abort) longjmp(*extract_abort, 1);
    abort();
}

typedef struct { uint64_t offset, size; } Range;
typedef struct {
    hactool_ctx_t tools[2];
    nca_ctx_t ncas[2];
    FILE *input[2], *program[2], *output;
    unsigned char *buffer;
    aes_ctx_t *header_aes;
    sha_ctx_t *hash;
    char base[1024], stage[1100];
    char *error;
    unsigned error_size;
    Ps5ExtractProgress progress;
    void *user;
    bool resuming, move_input[5], already_published[5];
    jmp_buf jump;
} Job;

static bool fail(Job *j, const char *message) {
    snprintf(j->error, j->error_size, "%s", message);
    return false;
}

static void report(Job *j, float fraction, const char *phase) {
    if (j->progress) j->progress(fraction, phase, j->user);
}

static bool read_at(FILE *file, uint64_t offset, void *data, size_t size) {
    if (offset > INT64_MAX || size > INT64_MAX - offset) return false;
    for (size_t done = 0; done < size;) {
        ssize_t count = pread(fileno(file), (unsigned char *)data + done, size - done, (off_t)(offset + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

static bool write_all(FILE *file, const void *data, size_t size) {
    for (size_t done = 0; done < size;) {
        ssize_t count = write(fileno(file), (const unsigned char *)data + done, size - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

static bool write_at(FILE *file, uint64_t offset, const void *data, size_t size) {
    if (offset > INT64_MAX || size > INT64_MAX - offset) return false;
    for (size_t done = 0; done < size;) {
        ssize_t count = pwrite(fileno(file), (const unsigned char *)data + done,
            size - done, (off_t)(offset + done));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

static uint64_t file_size(FILE *file) {
    struct stat st;
    return fstat(fileno(file), &st) == 0 && S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
}

static bool unhex(unsigned char *out, const char *value, size_t size) {
    if (strlen(value) != size * 2) return false;
    for (size_t i = 0; i < size; ++i) {
        unsigned a = (unsigned char)tolower((unsigned char)value[i * 2]);
        unsigned b = (unsigned char)tolower((unsigned char)value[i * 2 + 1]);
        if (!isxdigit(a) || !isxdigit(b)) return false;
        a = a <= '9' ? a - '0' : a - 'a' + 10;
        b = b <= '9' ? b - '0' : b - 'a' + 10;
        out[i] = (unsigned char)(a * 16 + b);
    }
    return true;
}

static bool load_keys(Job *j) {
    char path[1200], line[2048], name[128], value[256];
    snprintf(path, sizeof path, "%s/input/prod.keys", j->base);
    FILE *file = fopen(path, "r");
    if (!file) return fail(j, "MISSING input/prod.keys");
    bool header = false, valid = true;
    nca_keyset_t *keys = &j->tools[0].settings.keyset;
    while (fgets(line, sizeof line, file)) {
        char *comment = strchr(line, '#');
        if (comment) *comment = 0;
        if (sscanf(line, " %127[^= \t] = %255s", name, value) != 2) continue;
        unsigned generation;
        int consumed = 0;
        if (!strcmp(name, "header_key")) {
            header = unhex(keys->header_key, value, 32);
            valid &= header;
        } else if (sscanf(name, "titlekek_%x%n", &generation, &consumed) == 1 && !name[consumed] && generation < 32)
            valid &= unhex(keys->titlekeks[generation], value, 16);
        else {
            static const char *const areas[] = {"application", "ocean", "system"};
            for (unsigned i = 0; i < 3; ++i) {
                char prefix[80];
                snprintf(prefix, sizeof prefix, "key_area_key_%s_", areas[i]);
                size_t n = strlen(prefix);
                if (!strncmp(name, prefix, n) && sscanf(name + n, "%x%n", &generation, &consumed) == 1 &&
                    !name[n + consumed] && generation < 32)
                    valid &= unhex(keys->key_area_keys[generation][i], value, 16);
            }
        }
    }
    if (ferror(file)) valid = false;
    fclose(file);
    memset(line, 0, sizeof line);
    memset(value, 0, sizeof value);
    if (!valid || !header) return fail(j, "INVALID prod.keys OR MISSING header_key");
    j->header_aes = new_aes_ctx(keys->header_key, 32, AES_MODE_XTS);
    return j->header_aes != NULL;
}

/* Bounded partition parsing; only the requested Program NCA is materialized. */
static bool partition(Job *j, unsigned which, Range range, bool hfs, bool root, Range *program) {
    FILE *file = j->input[which];
    uint32_t hdr[4];
    if (range.size < 16 || !read_at(file, range.offset, hdr, sizeof hdr) ||
        hdr[0] != (hfs ? UINT32_C(0x30534648) : UINT32_C(0x30534650)) ||
        hdr[1] > 4096 || hdr[2] > BLOCK) return fail(j, "INVALID GAME PARTITION");
    size_t stride = hfs ? 64 : 24;
    uint64_t table_size = 16 + hdr[1] * stride + hdr[2];
    if (table_size > range.size || table_size > 2 * BLOCK ||
        !read_at(file, range.offset, j->buffer, (size_t)table_size))
        return fail(j, "TRUNCATED GAME PARTITION");
    /* Recursion overwrites the shared I/O buffer, so copy this small table. */
    unsigned char *table = malloc((size_t)table_size);
    if (!table) return fail(j, "OUT OF MEMORY");
    memcpy(table, j->buffer, (size_t)table_size);
    bool found = false, ok = true;
    for (uint32_t i = 0; i < hdr[1] && ok; ++i) {
        const unsigned char *entry = table + 16 + i * stride;
        Range item;
        uint32_t name_offset;
        memcpy(&item.offset, entry, 8);
        memcpy(&item.size, entry + 8, 8);
        memcpy(&name_offset, entry + 16, 4);
        if (name_offset >= hdr[2] || item.offset > range.size - table_size ||
            item.size > range.size - table_size - item.offset) { ok = false; break; }
        const char *name = (const char *)table + 16 + hdr[1] * stride + name_offset;
        const char *end = memchr(name, 0, hdr[2] - name_offset);
        if (!end || strchr(name, '/') || strchr(name, '\\')) { ok = false; break; }
        item.offset += range.offset + table_size;
        if (root) {
            if (!strcmp(name, "secure")) {
                ok = !found && partition(j, which, item, true, false, program);
                found = true;
            }
        } else if (end - name >= 4 && !strcmp(end - 4, ".nca")) {
            nca_header_t encrypted, header;
            if (item.size < sizeof encrypted || !read_at(file, item.offset, &encrypted, sizeof encrypted)) { ok = false; break; }
            aes_xts_decrypt(j->header_aes, &header, &encrypted, sizeof header, 0, 512);
            if (header.magic != MAGIC_NCA3 || header.nca_size != item.size) { ok = false; break; }
            if (header.crypto_type > 32 || header.crypto_type2 > 32 || header.kaek_ind > 2) { ok = false; break; }
            for (unsigned s = 0; s < 4; ++s) {
                uint64_t start = (uint64_t)header.section_entries[s].media_start_offset * 512;
                uint64_t end_offset = (uint64_t)header.section_entries[s].media_end_offset * 512;
                if ((start || end_offset) && (start < 0xc00 || end_offset <= start || end_offset > item.size)) ok = false;
            }
            if (!ok) break;
            /* The update container title is ...A800; its Program NCA still
             * uses the base ...A000 title. Release hashes select 1.0.1. */
            uint64_t title = UINT64_C(0x01007300020fa000);
            if (header.title_id == title && header.content_type == NCACONTENTTYPE_PROGRAM) {
                if (found) { ok = false; break; }
                *program = item;
                found = true;
            }
        } else if (which && end - name >= 4 && !strcmp(end - 4, ".tik")) {
            unsigned char ticket[0x400];
            uint32_t signature;
            if (item.size < 4 || !read_at(file, item.offset, &signature, 4)) { ok = false; break; }
            unsigned body = (signature == 0x10000 || signature == 0x10003) ? 0x240 :
                (signature == 0x10001 || signature == 0x10004) ? 0x140 :
                (signature == 0x10002 || signature == 0x10005) ? 0x80 : 0;
            if (!body || item.size < body + 0x180 || !read_at(file, item.offset + body, ticket, 0x180) || ticket[0x141]) {
                ok = false; break;
            }
            settings_add_titlekey(&j->tools[0].settings, ticket + 0x160, ticket + 0x40);
            memset(ticket, 0, sizeof ticket);
        }
    }
    free(table);
    if (!ok || !found) return fail(j, "INVALID INPUT OR WRONG GAME VERSION");
    return true;
}

static bool find_program(Job *j, unsigned which, Range *program) {
    char path[1200];
    snprintf(path, sizeof path, "%s/input/%s", j->base, which ? "update.nsp" : "game.xci");
    j->input[which] = fopen(path, "rb");
    if (!j->input[which]) return fail(j, which ? "MISSING input/update.nsp (1.0.1)" : "MISSING input/game.xci");
    uint64_t size = file_size(j->input[which]);
    uint32_t magic;
    if (!read_at(j->input[which], 0, &magic, 4)) return fail(j, "EMPTY GAME INPUT");
    if (magic == 0x30534650) return partition(j, which, (Range){0, size}, false, false, program);
    uint64_t root;
    if (which || size < 0x138 || !read_at(j->input[which], 0x100, &magic, 4) || magic != 0x44414548 ||
        !read_at(j->input[which], 0x130, &root, 8) || root >= size)
        return fail(j, "INVALID XCI OR NSP");
    return partition(j, which, (Range){root, size - root}, true, true, program);
}

static bool close_output(Job *j) {
    bool ok = fflush(j->output) == 0 && fsync(fileno(j->output)) == 0;
    if (fclose(j->output)) ok = false;
    j->output = NULL;
    return ok || fail(j, "COULD NOT FINISH WRITING GAME DATA");
}

static bool open_program(Job *j, unsigned which, Range program) {
    char path[1200];
    snprintf(path, sizeof path, "%s/input/%s", j->base, which ? "update.nsp" : "game.xci");
    j->program[which] = fopen(path, "rb");
    j->ncas[which].container_offset = program.offset;
    report(j, .01f, "READING GAME FILES");
    return j->program[which] != NULL || fail(j, "COULD NOT OPEN GAME DATA");
}

static bool extract_range(Job *j, nca_section_ctx_t *section, uint64_t offset, uint64_t size,
                          const char *name, const char *expected, float start, float length) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", j->stage, name);
    bool resume = !strcmp(name, "romfs/romfs.bin");
    j->output = resume ? fopen(path, "r+b") : NULL;
    uint64_t prefix = j->output ? file_size(j->output) : 0;
    if (prefix > size) { fclose(j->output); j->output = NULL; prefix = 0; }
    if (!j->output) j->output = fopen(path, "w+b");
    if (!j->output) return fail(j, "COULD NOT CREATE PREPARED FILE");
    /* Set the final logical extent once; repeated small growth can force
     * expensive metadata work on the console filesystem. Existing bytes are
     * preserved, and the newly exposed tail is still decrypted and verified. */
    if (resume) {
        int extent_rc = ftruncate(fileno(j->output), (off_t)size);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        ps5_log("[PREPARE-PROFILE] Final output extent result=%d", extent_rc);
#else
        (void)extent_rc;
#endif
    }
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
    double reading = 0, writing = 0, hashing = 0, checking = 0;
    if (size > BLOCK) ps5_log("[PREPARE-PROFILE] %s flags=%#x reusable-prefix=%llu MiB",
        name, fcntl(fileno(j->output), F_GETFL), (unsigned long long)(prefix / BLOCK));
#endif
    j->hash = new_sha_ctx(HASH_TYPE_SHA256, 0);
    for (uint64_t done = 0; done < size;) {
        size_t count = size - done > BLOCK ? BLOCK : (size_t)(size - done);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        double before = profile_time();
#endif
        nca_section_fseek(section, offset + done);
        if (nca_section_fread(section, j->buffer, count) != count)
            return fail(j, "COULD NOT READ GAME DATA");
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        double after_read = profile_time(); reading += after_read - before;
#endif
        /* Existing bytes are retained only after comparing them with a fresh
         * decryption of the supplied archives. The final release hash still
         * covers every byte, including this verified prefix. */
        bool same = done < prefix && count <= prefix - done &&
            read_at(j->output, done, j->buffer + BLOCK, count) &&
            !memcmp(j->buffer, j->buffer + BLOCK, count);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        double after_check = profile_time(); checking += after_check - after_read;
#endif
        if (!same && !write_at(j->output, done, j->buffer, count))
            return fail(j, "EXTRACTION FAILED - CHECK FREE SPACE");
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        double after_write = profile_time(); writing += after_write - after_check;
#endif
        sha_update(j->hash, j->buffer, count);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        hashing += profile_time() - after_write;
#endif
        done += count;
        report(j, start + length * (float)((double)done / size), done <= prefix ?
            "VERIFYING PREVIOUS PROGRESS" : "PREPARING AND VERIFYING GAME");
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
        if (size > BLOCK && done % (256 * BLOCK) == 0)
            ps5_log("[PREPARE-PROFILE] %llu MiB read/decrypt=%.3fs check=%.3fs write=%.3fs hash=%.3fs",
                (unsigned long long)(done / BLOCK), reading, checking, writing, hashing);
#endif
    }
    unsigned char digest[32], target[32];
    sha_get_hash(j->hash, digest);
    free_sha_ctx(j->hash); j->hash = NULL;
    if (!close_output(j)) return false;
    if (expected && (!unhex(target, expected, 32) || memcmp(digest, target, 32)))
        return fail(j, "GAME HASH MISMATCH - EXPECTED ASTRAL CHAIN 1.0.1");
    return true;
}

static bool extract_contents(Job *j) {
    j->tools[1].settings = j->tools[0].settings;
    for (unsigned i = 0; i < 2; ++i) {
        j->ncas[i].file = j->program[i];
        j->ncas[i].tool_ctx = &j->tools[i];
        j->tools[i].file = j->program[i];
        j->tools[i].settings.suppress_keydata_output = 1;
        j->tools[i].settings.skip_key_warnings = 1;
    }
    j->tools[1].base_file = j->program[0];
    j->tools[1].base_file_type = BASEFILE_NCA;
    j->tools[1].base_nca_ctx = &j->ncas[0];
    nca_process(&j->ncas[0]);
    nca_process(&j->ncas[1]);
    nca_section_ctx_t *exefs = NULL, *romfs = NULL;
    for (unsigned i = 0; i < 4; ++i) {
        nca_section_ctx_t *s = &j->ncas[1].section_contexts[i];
        if (s->is_present && s->superblock_hash_validity == VALIDITY_VALID) {
            if (s->type == PFS0 && s->pfs0_ctx.is_exefs) exefs = s;
            if (s->type == BKTR) romfs = s;
        }
    }
    if (!exefs || !romfs || romfs->bktr_ctx.header.header_size != 80 ||
        romfs->bktr_ctx.ivfc_levels[5].data_size != ROMFS_SIZE)
        return fail(j, "COULD NOT READ UPDATED EXEFS AND ROMFS");
    static const char *const names[] = {"main", "sdk", "rtld", "main.npdm"};
    static const char *const hashes[] = {
        "dc47cae835866379c597e1c507bf52ee0f865ec4412930dfdf1bbc20b6bb9c3b",
        "d58f76a49d32c1a8192befc8cd6341e45d802eade3a474f7117a842232446d7e",
        "52735462296339700ae8c54b3d84f8fd0d96113a313a15a4e0a6973ec63dffb4", NULL
    };
    pfs0_header_t *header = exefs->pfs0_ctx.header;
    for (unsigned n = 0; n < 4; ++n) {
        bool found = false;
        for (uint32_t i = 0; i < header->num_files; ++i) {
            if (strcmp(pfs0_get_file_name(header, i), names[n])) continue;
            pfs0_file_entry_t *entry = pfs0_get_file_entry(header, i);
            uint64_t offset = pfs0_get_header_size(header) + entry->offset;
            if (offset > exefs->pfs0_ctx.superblock->pfs0_size ||
                entry->size > exefs->pfs0_ctx.superblock->pfs0_size - offset) return fail(j, "EXEFS FILE OUT OF BOUNDS");
            char path[80]; snprintf(path, sizeof path, "exefs/%s", names[n]);
            if (!extract_range(j, exefs, exefs->pfs0_ctx.superblock->pfs0_offset + offset,
                    entry->size, path, hashes[n], .02f + n * .02f, .02f)) return false;
            found = true;
            break;
        }
        if (!found) return fail(j, "MISSING REQUIRED EXEFS MODULE");
    }
    return extract_range(j, romfs, romfs->bktr_ctx.romfs_offset, ROMFS_SIZE,
        "romfs/romfs.bin", ROMFS_HASH, .1f, .89f);
}

static bool copy_index(Job *j) {
    char path[1200]; snprintf(path, sizeof path, "%s/assets/romfs-index.bin", j->base);
    FILE *file = fopen(path, "rb");
    if (!file) return fail(j, "MISSING LAUNCHER ROMFS INDEX ASSET");
    uint64_t size = file_size(file);
    bool ok = size > 0 && size <= BLOCK && fread(j->buffer, 1, (size_t)size, file) == size;
    fclose(file);
    unsigned char digest[32], target[32];
    if (ok) sha256_hash_buffer(digest, j->buffer, (size_t)size);
    if (!ok || !unhex(target, INDEX_HASH, 32) || memcmp(digest, target, 32))
        return fail(j, "LAUNCHER ROMFS INDEX ASSET IS DAMAGED");
    snprintf(path, sizeof path, "%s/romfs/romfs-index.bin", j->stage);
    j->output = fopen(path, "wb");
    if (!j->output || !write_all(j->output, j->buffer, (size_t)size)) return fail(j, "COULD NOT WRITE ROMFS INDEX");
    return close_output(j);
}

static void clean_stage(Job *j) {
    static const char *const files[] = {"base.nca", "update.nca", "exefs/main", "exefs/sdk",
        "exefs/rtld", "exefs/main.npdm", "romfs/romfs.bin", "romfs/romfs-index.bin"};
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; ++i) {
        char path[1200]; snprintf(path, sizeof path, "%s/data/.prepare/%s", j->base, files[i]);
        unlink(path);
    }
}

static bool import_prepared(Job *j) {
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
    double reading = 0, writing = 0, hashing = 0;
#endif
    static const char *const files[] = {"exefs/main", "exefs/sdk", "exefs/rtld", "exefs/main.npdm", "romfs/romfs.bin"};
    static const char *const hashes[] = {
        "dc47cae835866379c597e1c507bf52ee0f865ec4412930dfdf1bbc20b6bb9c3b",
        "d58f76a49d32c1a8192befc8cd6341e45d802eade3a474f7117a842232446d7e",
        "52735462296339700ae8c54b3d84f8fd0d96113a313a15a4e0a6973ec63dffb4", NULL, ROMFS_HASH
    };
    for (unsigned i = 0; i < 5; ++i) {
        char path[1200], source[1200]; snprintf(source, sizeof source, "%s/input/%s", j->base, files[i]);
        j->input[0] = fopen(source, "rb");
        if (!j->input[0] && j->resuming) {
            snprintf(source, sizeof source, "%s/data/%s", j->base, files[i]);
            j->input[0] = fopen(source, "rb");
            j->already_published[i] = j->input[0] != NULL;
        }
        if (!j->input[0]) return fail(j, "INCOMPLETE EXTRACTED GAME IN input FOLDER");
        uint64_t size = file_size(j->input[0]);
        if (!size || (i == 4 ? size != ROMFS_SIZE : size > 256 * BLOCK)) return fail(j, "INVALID EXTRACTED GAME FILE SIZE");
        snprintf(path, sizeof path, "%s/%s", j->stage, files[i]);
        /* Verify an existing dump in place, then move it only after every
         * hash passes. A same-filesystem rename avoids duplicating 10 GiB.
         * Cross-filesystem imports still use verified staged copies. */
        struct stat source_stat, destination_stat;
        char destination[1200]; snprintf(destination, sizeof destination, "%s/data", j->base);
        j->move_input[i] = !j->already_published[i] && fstat(fileno(j->input[0]), &source_stat) == 0 &&
            stat(destination, &destination_stat) == 0 && source_stat.st_dev == destination_stat.st_dev;
        bool in_place = j->move_input[i] || j->already_published[i];
        if (!in_place) {
            struct statvfs space;
            if (statvfs(j->base, &space) || size + BLOCK * 64 > (uint64_t)space.f_bavail * space.f_frsize)
                return fail(j, "NOT ENOUGH FREE SPACE TO IMPORT GAME");
            j->output = fopen(path, "wb");
            if (!j->output) return fail(j, "COULD NOT CREATE PREPARED FILE");
        }
        j->hash = new_sha_ctx(HASH_TYPE_SHA256, 0);
        for (uint64_t done = 0; done < size;) {
            size_t count = size - done > BLOCK ? BLOCK : (size_t)(size - done);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
            double before = profile_time();
#endif
            if (!read_at(j->input[0], done, j->buffer, count)) return fail(j, "COULD NOT READ INPUT FILE");
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
            double after_read = profile_time();
            reading += after_read - before;
#endif
            if (!in_place && !write_all(j->output, j->buffer, count)) return fail(j, "COPY FAILED - CHECK FREE SPACE");
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
            double after_write = profile_time();
            writing += after_write - after_read;
#endif
            sha_update(j->hash, j->buffer, count);
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
            hashing += profile_time() - after_write;
#endif
            done += count;
#ifdef AC_PS5_LAUNCHER_TEST_CONTROL
            if (i == 4 && done % (256 * BLOCK) == 0)
                ps5_log("[PREPARE-PROFILE] %llu MiB read=%.3fs write=%.3fs hash=%.3fs",
                    (unsigned long long)(done / BLOCK), reading, writing, hashing);
#endif
            report(j, i == 4 ? .1f + .89f * (float)((double)done / size) : .02f * i,
                "IMPORTING AND VERIFYING GAME");
        }
        unsigned char digest[32], target[32];
        sha_get_hash(j->hash, digest); free_sha_ctx(j->hash); j->hash = NULL;
        fclose(j->input[0]); j->input[0] = NULL;
        if (!in_place && !close_output(j)) return false;
        if (hashes[i] && (!unhex(target, hashes[i], 32) || memcmp(digest, target, 32)))
            return fail(j, "GAME HASH MISMATCH - EXPECTED ASTRAL CHAIN 1.0.1");
    }
    return copy_index(j);
}

static bool sync_directory(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return false;
    bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

static bool run(Job *j) {
    char path[1200];
    snprintf(path, sizeof path, "%s/input/exefs/main", j->base);
    struct stat st;
    bool prepared = stat(path, &st) == 0;
    snprintf(path, sizeof path, "%s/data/.preparing", j->base);
    FILE *marker = fopen(path, "r");
    char marker_kind[16] = {0};
    if (marker) {
        if (fgets(marker_kind, sizeof marker_kind, marker)) {
            marker_kind[strcspn(marker_kind, "\r\n")] = 0;
            j->resuming = !strcmp(marker_kind, "import");
        }
        fclose(marker);
    }
    prepared |= j->resuming;
    Range programs[2] = {{0}};
    if (!prepared && (!load_keys(j) || !find_program(j, 0, &programs[0]) || !find_program(j, 1, &programs[1]))) return false;
    uint64_t reusable = 0;
    snprintf(path, sizeof path, "%s/data/.prepare/romfs/romfs.bin", j->base);
    if (!prepared && stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_size > 0 && (uint64_t)st.st_size <= ROMFS_SIZE) reusable = (uint64_t)st.st_size;
    struct statvfs space;
    if (statvfs(j->base, &space) || (prepared ? 0 : ROMFS_SIZE - reusable) + BLOCK * 64 >
        (uint64_t)space.f_bavail * space.f_frsize) return fail(j, "NOT ENOUGH FREE SPACE TO PREPARE GAME");
    snprintf(j->stage, sizeof j->stage, "%s/data/.prepare", j->base);
    snprintf(path, sizeof path, "%s/data", j->base); mkdir(path, 0777);
    mkdir(j->stage, 0777);
    snprintf(path, sizeof path, "%s/exefs", j->stage); mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/romfs", j->stage); mkdir(path, 0777);
    if (prepared) {
        if (!import_prepared(j)) return false;
    } else if (!open_program(j, 0, programs[0]) || !open_program(j, 1, programs[1]) ||
        !extract_contents(j) || !copy_index(j)) return false;
    /* All content is verified before publishing. A durable marker prevents
     * a power loss during these renames from exposing a partial installation. */
    snprintf(path, sizeof path, "%s/data/.preparing", j->base);
    j->output = fopen(path, "wb");
    if (!j->output || fputs(prepared ? "import\n" : "raw\n", j->output) == EOF || !close_output(j)) return fail(j, "COULD NOT PUBLISH PREPARED GAME");
    snprintf(path, sizeof path, "%s/data", j->base);
    if (!sync_directory(path)) return fail(j, "COULD NOT SYNC PREPARATION MARKER");
    static const char *const files[] = {"exefs/main", "exefs/sdk", "exefs/rtld", "exefs/main.npdm", "romfs/romfs.bin", "romfs/romfs-index.bin"};
    snprintf(path, sizeof path, "%s/data/exefs", j->base); mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/data/romfs", j->base); mkdir(path, 0777);
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; ++i) {
        char source[1200];
        snprintf(source, sizeof source, "%s/%s", j->stage, files[i]);
        snprintf(path, sizeof path, "%s/data/%s", j->base, files[i]);
        if (prepared && i < 5 && j->already_published[i]) continue;
        if (prepared && i < 5 && j->move_input[i])
            snprintf(source, sizeof source, "%s/input/%s", j->base, files[i]);
        if (rename(source, path)) return fail(j, "COULD NOT PUBLISH PREPARED FILES - RETRY");
        chmod(path, 0666);
    }
    snprintf(path, sizeof path, "%s/data/exefs", j->base); chmod(path, 0777);
    if (!sync_directory(path)) return fail(j, "COULD NOT SYNC EXEFS - RETRY");
    snprintf(path, sizeof path, "%s/data/romfs", j->base); chmod(path, 0777);
    if (!sync_directory(path)) return fail(j, "COULD NOT SYNC ROMFS - RETRY");
    snprintf(path, sizeof path, "%s/data", j->base);
    if (!sync_directory(path)) return fail(j, "COULD NOT SYNC PREPARED DIRECTORIES - RETRY");
    snprintf(path, sizeof path, "%s/data/.preparing", j->base);
    if (unlink(path)) return fail(j, "COULD NOT FINISH PREPARATION - RETRY");
    snprintf(path, sizeof path, "%s/data", j->base);
    if (!sync_directory(path)) return fail(j, "COULD NOT SYNC PREPARED GAME");
    report(j, 1, "GAME READY");
    return true;
}

bool ps5_extract_game(const char *base, Ps5ExtractProgress progress, void *user, char *error, unsigned error_size) {
    if (!base || strlen(base) >= 1024 || !error || !error_size) return false;
    Job *j = calloc(1, sizeof *j);
    if (!j) { snprintf(error, error_size, "OUT OF MEMORY"); return false; }
    strcpy(j->base, base);
    j->progress = progress; j->user = user; j->error = error; j->error_size = error_size;
    snprintf(error, error_size, "EXTRACTION FAILED - CHECK INPUT FILES");
    j->buffer = malloc(BLOCK * 2);
    bool ok = false;
    extract_abort = &j->jump;
    if (!setjmp(j->jump) && j->buffer) ok = run(j);
    extract_abort = NULL;
    if (j->output) fclose(j->output);
    if (j->header_aes) free_aes_ctx(j->header_aes);
    if (j->hash) free_sha_ctx(j->hash);
    for (unsigned i = 0; i < 2; ++i) {
        nca_free_section_contexts(&j->ncas[i]);
        if (j->program[i]) fclose(j->program[i]);
        if (j->input[i]) fclose(j->input[i]);
    }
    clean_stage(j);
    free(j->tools[0].settings.known_titlekeys.titlekeys);
    free(j->buffer);
    memset(j, 0, sizeof *j); free(j);
    return ok;
}
