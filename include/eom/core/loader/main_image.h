#ifndef EOM_LOADER_MAIN_IMAGE_H
#define EOM_LOADER_MAIN_IMAGE_H

/* Open, validate and map the main guest ELF image: path resolution, script
 * detection, header/layout/metadata checks, arena placement and the near-JIT
 * reservation. Split out of loader.c. */

#include "eom/elf.h"
#include "eom/guest_exec.h"
#include "eom/guest_paths.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
  int fd;
  Elf64_Ehdr eh;
  uint64_t elf_size;
  const char *elf_path; /* may point into elf_host_path */
  int is_script;
  eom_exec_plan script; /* valid only when is_script */
  void *base;
  uint64_t lo, hi;
  int64_t bias;
  void *arm_arena; /* PROT_NONE arena, or MAP_FAILED */
  size_t arm_arena_size;
  uint64_t vmin, vmax;
  char elf_host_path[EOM_PATH_CAP];
} eom_main_image;

/* Returns 0 on success, or the launcher exit code (1/126/127) on failure. */
int eom_main_image_load(int argc, const char **argv, int exec_mode,
                        uint64_t page, eom_main_image *image);

void eom_main_image_bias_headers(uint8_t *base, const Elf64_Ehdr *eh, int64_t bias);

#endif
