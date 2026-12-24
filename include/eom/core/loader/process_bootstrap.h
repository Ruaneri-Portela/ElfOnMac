#ifndef EOM_LOADER_PROCESS_BOOTSTRAP_H
#define EOM_LOADER_PROCESS_BOOTSTRAP_H

/* Initial Linux ABI handoff: auxiliary vector and the guest-address strings
 * AT_RANDOM/AT_PLATFORM/AT_EXECFN. Split out of loader.c. */

#include <stdint.h>

typedef struct {
  uint64_t page_size; /* Linux ABI page size, not the host VM page */
  uint64_t phdr;      /* AT_PHDR: address of the program headers */
  uint16_t phent;     /* AT_PHENT */
  uint16_t phnum;     /* AT_PHNUM */
  uint64_t base;      /* AT_BASE: interpreter bias, 0 without one */
  uint64_t entry;     /* AT_ENTRY */
  uint32_t uid, euid, gid, egid;
  const char *execfn; /* AT_EXECFN */
  const char *platform;
  uint64_t hwcap;
} eom_bootstrap_auxv_params;

extern const uint64_t *g_guest_auxv;

/* Build the initial auxv and publish it as g_guest_auxv. */
void eom_bootstrap_auxv(const eom_bootstrap_auxv_params *p);

/* On AArch64, relocate AT_RANDOM/AT_PLATFORM/AT_EXECFN into the reserved area
 * at the top of the guest stack so they are guest addresses. */
void eom_bootstrap_stack_fixup(void *stack_top, const char *execfn,
                               const char *platform);

#endif
