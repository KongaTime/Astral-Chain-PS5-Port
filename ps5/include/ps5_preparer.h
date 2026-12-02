#ifndef AC_PS5_PREPARER_H
#define AC_PS5_PREPARER_H

#include <stdbool.h>

/* Checks that startup can open the prepared game data. The runtime
 * verifies the individual game files before it loads them. */
bool ps5_preparer_is_ready(void);

bool ps5_preparer_start(void);
/* Poll on the UI thread. Returns 1 running, 2 success, 3 failure, 0 idle. */
int ps5_preparer_poll(float *progress, const char **status);

#endif
