#ifndef EOM_LOADER_ELF_IMAGE_H
#define EOM_LOADER_ELF_IMAGE_H

/* ELF header/segment/metadata validation, split out of loader.c. Every entry
 * point rejects malformed guest-controlled ranges before anything is mapped
 * or read. */

#include "eom/elf.h"
#include <stdint.h>

/* Upper bound for metadata regions read from guest files. */
#define EOM_ELF_METADATA_MAX (16ULL * 1024 * 1024)

int eom_elf_file_size(int fd, uint64_t *size);
int eom_elf_range_ok(uint64_t off, uint64_t len, uint64_t size);
int eom_elf_header_ok(const Elf64_Ehdr *eh, uint64_t size);
int eom_elf_load_segment_ok(const Elf64_Phdr *ph, uint64_t size, uint64_t page);
int eom_elf_metadata_ok(int fd, const Elf64_Ehdr *eh, uint64_t size,
                       uint64_t lo, uint64_t hi);

#endif
