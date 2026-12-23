#ifndef EOM_LOADER_IMAGE_PERMISSIONS_H
#define EOM_LOADER_IMAGE_PERMISSIONS_H

/* Final PT_LOAD protections, PT_GNU_STACK policy and PT_GNU_RELRO handling
 * for the main image. Split out of loader.c. */

#include "eom/elf.h"
#include <stdint.h>

void eom_apply_image_permissions(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                                 uint64_t lo, uint64_t page, int use_libc_stub);

#endif
