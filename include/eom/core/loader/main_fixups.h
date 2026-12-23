#ifndef EOM_LOADER_MAIN_FIXUPS_H
#define EOM_LOADER_MAIN_FIXUPS_H

/* Absolute-pointer fixups of the main image (ET_EXEC loaded at a bias, GOT
 * slots, non-PIE heuristics). Split out of loader.c. */

#include "eom/elf.h"
#include <stddef.h>
#include <stdint.h>

size_t eom_fixup_main_image(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                            uint64_t lo, uint64_t hi, uint64_t vmin,
                            uint64_t vmax, int64_t bias, int has_interp,
                            int use_libc_stub);

void eom_fixup_report(uint8_t *base, uint64_t lo, uint64_t vmin, uint64_t vmax);

#endif
