#ifndef EOM_LOADER_INTERP_LOADER_H
#define EOM_LOADER_INTERP_LOADER_H

/* PT_INTERP handling: locate the guest dynamic loader, map it next to the
 * main image, patch its svc sites, and publish its entry/bias. Split out of
 * loader.c. */

#include "eom/elf.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
  int fd;                 /* main image descriptor */
  const Elf64_Ehdr *eh;   /* main image header */
  uint64_t elf_size;
  uint64_t page;          /* host page size */
  void *base;             /* main image mapping */
  uint64_t lo, hi;        /* main image aligned span */
  void *arm_arena;        /* PROT_NONE arena, or MAP_FAILED on x86-64 */
  size_t arm_arena_size;
  const char *elf_path;   /* host path of the main image */
  const char *guest_elf;  /* guest-visible name, may be NULL */
} eom_interp_params;

typedef struct {
  int has_interp;
  int use_libc_stub;
  void *interp_base;
  uint64_t interp_size;
  int64_t interp_bias;
  uint64_t interp_entry;
} eom_interp_result;

/* Returns 0 on success, -1 after printing a diagnostic. Never closes the main
 * image descriptor; the caller owns it. */
int eom_load_interp(const eom_interp_params *params, eom_interp_result *result);

#endif
