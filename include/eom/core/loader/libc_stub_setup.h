#ifndef EOM_LOADER_LIBC_STUB_SETUP_H
#define EOM_LOADER_LIBC_STUB_SETUP_H

/* Libc-stub bring-up: trampoline storage, initialization and relocation of
 * the main image. Split out of loader.c. */

#include "eom/elf.h"
#include <stdint.h>

/* Returns 0 on success, 1 after printing the failure diagnostics. */
int eom_prepare_libc_stub(int fd, const Elf64_Ehdr *eh, void *base, uint64_t lo,
                         uint64_t hi, void *arm_arena);

#endif
