#ifndef EOM_LOADER_OBJDUMP_SCAN_H
#define EOM_LOADER_OBJDUMP_SCAN_H

/* Disassembly pass shared by the x86-64 fixup lists: collects %fs/%gs patch
 * sites and absolute-immediate addresses. Split out of loader.c. */

#include <stddef.h>
#include <stdint.h>

size_t eom_objdump_scan(const char *path, uint64_t vmin, uint64_t vmax,
                        int collect_imm, int use_range);
void eom_auto_instruction_lists(const char *path, uint64_t vmin, uint64_t vmax,
                                int collect_imm);

#endif
