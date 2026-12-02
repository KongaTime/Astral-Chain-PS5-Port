#ifndef AC_PS5_EXTRACT_H
#define AC_PS5_EXTRACT_H

#include <stdbool.h>
typedef void (*Ps5ExtractProgress)(float fraction, const char *phase, void *user);
/* Input files and staging directory are below base. Does not publish partial output. */
bool ps5_extract_game(const char *base, Ps5ExtractProgress progress, void *user,
                      char *error, unsigned error_size);

#endif
