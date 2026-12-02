#include "nca.h"
#include "aes.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

_Noreturn void ac_extract_abort(int status) { exit(status); }

static void check_section(bool encrypted) {
    unsigned char key[16], plain[4096], encoded[4096], result[512], padding[635];
    for (unsigned i = 0; i < sizeof key; ++i) key[i] = (unsigned char)i;
    for (unsigned i = 0; i < sizeof plain; ++i) plain[i] = (unsigned char)(i * 37);
    memset(padding, 0xee, sizeof padding);
    aes_ctx_t *aes = new_aes_ctx(key, sizeof key, AES_MODE_CTR);
    unsigned char iv[16] = {0}; iv[15] = 32; /* Section at NCA offset 512. */
    aes_setiv(aes, iv, sizeof iv);
    if (encrypted) aes_encrypt(aes, encoded, plain, sizeof plain);
    else memcpy(encoded, plain, sizeof plain);
    FILE *file = tmpfile(); assert(file);
    assert(fwrite(padding, 1, sizeof padding, file) == sizeof padding);
    assert(fwrite(encoded, 1, sizeof encoded, file) == sizeof encoded);
    /* Data belonging to a different container entry must never be returned. */
    assert(fwrite(padding, 1, sizeof padding, file) == sizeof padding);
    assert(fflush(file) == 0);
    nca_section_ctx_t section = {.file = file, .container_offset = 123, .container_size = 512 + sizeof plain, .offset = 512,
        .size = sizeof plain, .aes = aes, .is_decrypted = !encrypted,
        .type = PFS0, .crypt_type = encrypted ? CRYPT_CTR : CRYPT_NONE};
    memcpy(section.ctr, iv, sizeof iv);
    static const unsigned offsets[] = {0, 1, 7, 15, 16, 31, 99, 509, 1025};
    static const unsigned lengths[] = {1, 2, 16, 17, 31, 100, 257};
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i)
        for (unsigned n = 0; n < sizeof lengths / sizeof lengths[0]; ++n) {
            nca_section_fseek(&section, offsets[i]);
            assert(nca_section_fread(&section, result, lengths[n]) == lengths[n]);
            assert(!memcmp(result, plain + offsets[i], lengths[n]));
        }
    nca_section_fseek(&section, 7);
    assert(nca_section_fread(&section, result, 5) == 5);
    assert(!memcmp(result, plain + 7, 5));
    assert(nca_section_fread(&section, result, 19) == 19);
    assert(!memcmp(result, plain + 12, 19));
    nca_section_fseek(&section, sizeof plain - 10);
    assert(nca_section_fread(&section, result, 64) == 10);
    fclose(file); free_aes_ctx(aes);
}

int main(void) {
    check_section(false);
    check_section(true);
    puts("Container-relative plain/CTR section reads passed");
}
