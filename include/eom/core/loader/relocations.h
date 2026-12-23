#ifndef EOM_LOADER_RELOCATIONS_H
#define EOM_LOADER_RELOCATIONS_H

/* Image relocations handled by the loader itself (not by the guest dynamic
 * linker): R_AARCH64_RELATIVE of static-PIE images and absolute GOT pointers
 * of ET_EXEC images loaded at a bias. Split out of loader.c. */

#include "eom/elf.h"
#include <stdint.h>

/* The loader owns the fatal-error policy; the unit reports it through this
 * callback instead of depending on loader.c's static helper. */
typedef void (*eom_reloc_die_fn)(const char *msg);

void eom_apply_relocations(int fd, const Elf64_Ehdr *eh, void *base,
                           Elf64_Addr min);
void eom_relocate_got(int fd, const Elf64_Ehdr *eh, void *base,
                      Elf64_Addr min, Elf64_Addr max, eom_reloc_die_fn die);

#endif
