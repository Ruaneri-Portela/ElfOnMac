/* IFUNC resolver execution for the minimal dynamic linker. */
#include "ifunc_resolver.h"

#include "elfonmac.h"
#include "x18_abi.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

/* Defined in dynamic_loader.c; installed here for the launcher. */
extern int (*elf_ifunc_resolve)(uint64_t resolver, uint64_t *value);

static int region_of(uint64_t addr, mach_vm_address_t *lo, mach_vm_size_t *size,
                     vm_prot_t *prot) {
  mach_vm_address_t a = (mach_vm_address_t)addr;
  mach_vm_size_t sz = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t object = MACH_PORT_NULL;
  kern_return_t kr =
      mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                     (vm_region_info_t)&info, &count, &object);
  if (object != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), object);
  if (kr != KERN_SUCCESS || a > addr || addr - a >= sz)
    return -1;
  *lo = a;
  *size = sz;
  *prot = info.protection;
  return 0;
}

/* The linker relocates while the object is still mapped RW: the resolver's
 * page has to become executable for the call. The whole containing region is
 * flipped so the resolver can also reach its PLT/helpers, then restored. */
static int resolve_ifunc(uint64_t resolver, uint64_t *value) {
  if (!resolver || !value)
    return -1;
  mach_vm_address_t lo = 0;
  mach_vm_size_t size = 0;
  vm_prot_t prot = 0;
  if (region_of(resolver, &lo, &size, &prot))
    return -1;
  int orig = 0;
  if (prot & VM_PROT_READ) orig |= PROT_READ;
  if (prot & VM_PROT_WRITE) orig |= PROT_WRITE;
  if (prot & VM_PROT_EXECUTE) orig |= PROT_EXEC;
  int needs_flip = !(orig & PROT_EXEC);
  if (needs_flip &&
      mprotect((void *)(uintptr_t)lo, size, (orig & ~PROT_WRITE) | PROT_EXEC))
    return -1;
  eom_x18_guest_enter();
  uint64_t v = ((uint64_t (*)(void))(uintptr_t)resolver)();
  eom_x18_guest_leave();
  if (needs_flip)
    (void)mprotect((void *)(uintptr_t)lo, size, orig);
  *value = v;
  return 0;
}

void eom_ifunc_resolver_install(void) { elf_ifunc_resolve = resolve_ifunc; }
