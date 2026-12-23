#ifndef EOM_LOADER_JIT_SCAN_H
#define EOM_LOADER_JIT_SCAN_H

/* x86-64 instruction scan right before the main image is patched: collects
 * %fs/%gs sites and absolute-immediate addresses (no-op on ARM64). Split out
 * of loader.c. */

#include <stdint.h>

void eom_scan_main_image(const char *scan_path, uint64_t vmin, uint64_t vmax,
                         int et_exec);

#endif
