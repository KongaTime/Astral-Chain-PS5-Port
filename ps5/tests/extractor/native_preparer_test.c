#include "ps5_extract.h"
#include "nca.h"
#include "aes.h"
#include <stdio.h>
#include <string.h>

/* A tiny encrypted container containing no game content. Exercises title
 * selection and structural rejection before any real data can be published. */
static int fixture(const char *path, bool correct_title) {
    unsigned char key[32];
    for (unsigned i = 0; i < sizeof key; ++i) key[i] = (unsigned char)i;
    nca_header_t header = {.magic = MAGIC_NCA3, .nca_size = sizeof header,
        .title_id = correct_title ? UINT64_C(0x01007300020fa000) : UINT64_C(0x1234)};
    nca_header_t encrypted;
    aes_ctx_t *aes = new_aes_ctx(key, sizeof key, AES_MODE_XTS);
    aes_xts_encrypt(aes, &encrypted, &header, sizeof header, 0, 512);
    free_aes_ctx(aes);
    uint32_t pfs[4] = {MAGIC_PFS0, 1, 12, 0};
    pfs0_file_entry_t entry = {.size = sizeof encrypted};
    FILE *file = fopen(path, "wb");
    if (!file) return 1;
    bool ok = fwrite(pfs, 1, sizeof pfs, file) == sizeof pfs &&
        fwrite(&entry, 1, sizeof entry, file) == sizeof entry &&
        fwrite("program.nca", 1, 12, file) == 12 &&
        fwrite(&encrypted, 1, sizeof encrypted, file) == sizeof encrypted;
    if (fclose(file)) ok = false;
    return ok ? 0 : 1;
}

static void progress(float fraction, const char *phase, void *unused) {
    (void)unused;
    static int previous = -1;
    int percent = (int)(fraction * 100);
    if (percent == previous) return;
    previous = percent;
    printf("%d%% %s\n", percent, phase);
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--fixture")) return fixture(argv[2], !strcmp(argv[3], "correct"));
    if (argc != 2) return 2;
    char error[256];
    if (!ps5_extract_game(argv[1], progress, NULL, error, sizeof error)) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    return 0;
}
