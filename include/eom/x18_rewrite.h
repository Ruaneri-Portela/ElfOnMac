#ifndef EOM_X18_REWRITE_H
#define EOM_X18_REWRITE_H

#include <stddef.h>
#include <stdint.h>

#include "eom/elf.h"

/* Rewrite uses of x18 in an already-mapped AArch64 image.
 *
 * Darwin reserves x18 as the platform register and restores it from the
 * thread's platform state on exception returns, silently corrupting Linux
 * guest code that uses x18 as a general register. For every function that
 * touches x18 this picks a substitute register that is provably dead across
 * the x18 uses (liveness over the recovered region, callee-saved only when
 * the function itself preserves it) and patches the instructions in place,
 * verifying each patch by re-disassembling.
 *
 * @fd: open ELF file; @eh: its header; the image is mapped at @base with
 * guest virtual address @lo at @base. Returns the number of patched
 * instructions, or -1 when the image cannot be analysed. */
int eom_x18_rewrite_image(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                         uint64_t lo, uint64_t hi);

/* Apply the same rewrite to one executable segment that the guest's ld.so
 * mapped from @fd at file offset @file_off into the writable anonymous
 * mapping @mapped (@len bytes) whose first byte is guest vaddr @vaddr. The
 * vaddr cannot be derived from @file_off alone: a page-rounded offset may
 * also fall inside the file range of an earlier segment, and deriving it
 * shifted the rewrite by a whole segment (zeroing real code). Words already
 * modified by the JIT svc patching are left untouched. Returns the number of
 * patched words, or -1 when the file is not a supported ELF. */
int eom_x18_rewrite_mapping(int fd, const Elf64_Ehdr *eh, uint8_t *mapped,
                           uint64_t file_off, size_t len, uint64_t vaddr);


#endif
