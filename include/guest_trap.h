#ifndef EOM_GUEST_TRAP_H
#define EOM_GUEST_TRAP_H

#include <stddef.h>
#include <stdint.h>

enum eom_trap_kind {
  EOM_TRAP_X86_INT3 = 1,
  EOM_TRAP_X86_UD2 = 2,
  EOM_TRAP_ARM64_BRK = 3
};

#define EOM_ARM64_SYSCALL_BRK UINT32_C(0xd4201c00)

struct eom_trap_site {
  uintptr_t address;
  uintptr_t trampoline;
  enum eom_trap_kind kind;
};

/* Architectural exception PCs: INT3 reports the following byte;
 * UD2 and AArch64 BRK report the faulting instruction. */
static inline int eom_trap_site_address(enum eom_trap_kind kind,
                                        uintptr_t pc, uintptr_t *site) {
  if (!site || !pc)
    return 0;
  switch (kind) {
  case EOM_TRAP_X86_INT3:
    *site = pc - 1;
    return *site != 0;
  case EOM_TRAP_X86_UD2:
    *site = pc;
    return 1;
  case EOM_TRAP_ARM64_BRK:
    if (pc & 3)
      return 0;
    *site = pc;
    return 1;
  default:
    return 0;
  }
}

/* Entries are immutable after publication; search the latest mapping first.
 * An unrelated breakpoint or an already-advanced PC must never dispatch. */
static inline uintptr_t eom_trap_lookup(const struct eom_trap_site *sites,
                                        size_t count, enum eom_trap_kind kind,
                                        uintptr_t pc) {
  uintptr_t site;
  if (!eom_trap_site_address(kind, pc, &site))
    return 0;
  while (count) {
    const struct eom_trap_site *entry = &sites[--count];
    if (entry->address == site)
      return entry->kind == kind ? entry->trampoline : 0;
  }
  return 0;
}
#endif
