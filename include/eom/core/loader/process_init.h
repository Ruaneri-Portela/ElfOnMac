#ifndef EOM_LOADER_PROCESS_INIT_H
#define EOM_LOADER_PROCESS_INIT_H

/* Per-process initialization before the image is loaded: guest path,
 * thread pointer/TLS, /proc, sessions, limits and page sizes. Split out of
 * loader.c. */

#include <stdint.h>

/* Returns 0 to continue, or the launcher exit code. page_out receives the
 * host page size. */
int eom_process_init(int argc, const char **argv, int exec_mode,
                     const char *loader_path, uint64_t *page_out);

#endif
