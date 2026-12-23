#ifndef EOM_LOADER_MAIN_RELOCS_H
#define EOM_LOADER_MAIN_RELOCS_H

/* RELATIVE/GLOB_DAT/JUMP_SLOT/ABS64 relocations of the main image when the
 * guest ld.so does not own them (no interpreter, no libc stub). Split out of
 * loader.c. */

#include "eom/elf.h"
#include <stdint.h>

/* Returns 0 on success, 1 after a diagnostic was printed. */
int eom_apply_main_relative_relocs(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                                   uint64_t lo, uint64_t hi, int64_t bias,
                                   int has_interp, int use_libc_stub);

#endif
