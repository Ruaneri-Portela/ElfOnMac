#ifndef EOM_LOADER_RUNTIME_ENTRY_H
#define EOM_LOADER_RUNTIME_ENTRY_H

/* Final handoff to the guest: guest argv, emulated heap/TLS mappings, auxv,
   guest stack, and arch_enter(). Split out of loader.c. */

#include "eom/elf.h"
#include "eom/guest_exec.h"

#include <stdint.h>

typedef struct {
  int argc;
  const char **argv;
  int is_script;
  eom_exec_plan script;
  int exec_mode, exec_argv0;
  int fd;
  Elf64_Ehdr eh;
  void *base;
  uint64_t lo, hi;
  const char *elf_path;
  const char *guest_title;
  int use_libc_stub;
  int has_interp;
  void *interp_base;
  uint64_t interp_size;
  int64_t interp_bias;
  uint64_t interp_entry;
} eom_runtime_entry_params;

/* Consumes the descriptors/state above and enters the guest. Returns the
 * launcher exit code (0, or 1 for a rejected applet). */
int eom_runtime_enter(const eom_runtime_entry_params *params);

#endif
