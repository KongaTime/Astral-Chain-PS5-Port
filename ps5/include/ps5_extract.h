#ifndef AC_PS5_EXTRACT_H
#define AC_PS5_EXTRACT_H

#include <stdbool.h>
#include <stdint.h>
typedef void (*Ps5ExtractProgress)(float fraction, const char *phase, void *user);
/* Input files and staging directory are below base. Does not publish partial output. */
bool ps5_extract_game(const char *base, Ps5ExtractProgress progress, void *user,
                      char *error, unsigned error_size);
/* Raw-archive benchmark variant: originals below input_base/input, assets
 * and output below base. Prepared-dump import uses the normal entry point. */
bool ps5_extract_game_from(const char *base, const char *input_base, Ps5ExtractProgress progress,
                           void *user, char *error, unsigned error_size);

/* Optional archive-backed RomFS. Open/close happen outside signal handlers.
 * Reads allocate nothing, take no locks and never change shared cursors or
 * cipher state, so the same reader also serves guest read faults. */
typedef struct Ps5Archive Ps5Archive;
Ps5Archive *ps5_archive_open(const char *base, char *error, unsigned error_size);
Ps5Archive *ps5_archive_open_from(const char *base, const char *input_base, char *error, unsigned error_size);
int64_t ps5_archive_read(Ps5Archive *archive, void *buffer, uint32_t size, uint64_t offset);
void ps5_archive_close(Ps5Archive *archive);

#endif
