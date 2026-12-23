#ifndef EOM_LOADER_DYN_SHIMS_H
#define EOM_LOADER_DYN_SHIMS_H

/* Load the x86-64 shim modules a directly executed dynamic image needs when
 * the guest ld.so is absent. Split out of loader.c. */

#include "eom/elf.h"
#include <stdint.h>

/* Returns 0 on success, 1 after a diagnostic (caller returns 1). */
int eom_load_dynamic_shims(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                           uint64_t lo, uint64_t hi, int64_t bias,
                           int has_interp, int use_libc_stub);

#endif
