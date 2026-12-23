#include "eom/guest_trap.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
  uintptr_t site = 0;
  assert(EOM_ARM64_SYSCALL_BRK == (UINT32_C(0xd4200000) | (0xe0u << 5)));
  assert(eom_trap_site_address(EOM_TRAP_X86_INT3, 0x1001, &site) && site == 0x1000);
  assert(eom_trap_site_address(EOM_TRAP_X86_UD2, 0x2000, &site) && site == 0x2000);
  assert(eom_trap_site_address(EOM_TRAP_ARM64_BRK, 0x3000, &site) && site == 0x3000);
  assert(!eom_trap_site_address(EOM_TRAP_ARM64_BRK, 0x3001, &site));
  assert(!eom_trap_site_address(EOM_TRAP_X86_INT3, 0, &site));
  assert(!eom_trap_site_address(EOM_TRAP_X86_INT3, 1, &site));
  assert(!eom_trap_site_address((enum eom_trap_kind)0, 0x1000, &site));
  struct eom_trap_site sites[] = {
    {0x1000, 0x5000, EOM_TRAP_X86_INT3},
    {0x2000, 0x6000, EOM_TRAP_X86_UD2},
    {0x3000, 0x7000, EOM_TRAP_ARM64_BRK},
    {0x1000, 0x8000, EOM_TRAP_X86_INT3},
    {0x2000, 0x9000, EOM_TRAP_X86_INT3}
  };
  assert(eom_trap_lookup(sites, 3, EOM_TRAP_X86_INT3, 0x1001) == 0x5000);
  assert(eom_trap_lookup(sites, 3, EOM_TRAP_X86_UD2, 0x2000) == 0x6000);
  assert(eom_trap_lookup(sites, 3, EOM_TRAP_ARM64_BRK, 0x3000) == 0x7000);
  assert(!eom_trap_lookup(sites, 3, EOM_TRAP_X86_INT3, 0x1002));
  assert(!eom_trap_lookup(sites, 3, EOM_TRAP_X86_INT3, 0x7777));
  assert(!eom_trap_lookup(sites, 3, EOM_TRAP_X86_UD2, 0x1000));
  assert(eom_trap_lookup(sites, 4, EOM_TRAP_X86_INT3, 0x1001) == 0x8000);
  assert(!eom_trap_lookup(sites, 5, EOM_TRAP_X86_UD2, 0x2000));
  assert(eom_trap_lookup(sites, 5, EOM_TRAP_X86_INT3, 0x2001) == 0x9000);
  puts("trap PC and site regression passed");
  return 0;
}
