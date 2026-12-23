#ifndef EOM_LOADER_IMAGE_MAP_H
#define EOM_LOADER_IMAGE_MAP_H

/* ELF image layout (span, inter-segment gaps, section holes) and the copy of
 * PT_LOAD contents into the reserved mapping. Split out of loader.c; no
 * loader-global state is touched. */

#include "eom/elf.h"
#include <stdint.h>

#define EOM_ELF_MAX_SEGS 64
#define EOM_ELF_MAX_GAPS 64
#define EOM_ELF_MAX_HOLES 32

enum {
  EOM_ELF_LAYOUT_OK = 0,
  EOM_ELF_LAYOUT_READ_ERR = -1,
  EOM_ELF_LAYOUT_BAD_SEGMENT = -2,
  EOM_ELF_LAYOUT_EMPTY = -3,
};

enum {
  EOM_ELF_MAP_OK = 0,
  EOM_ELF_MAP_READ_PHDR = -1,
  EOM_ELF_MAP_READ_SEGMENT = -2,
};

typedef struct {
  uint64_t vmin, vmax; /* raw PT_LOAD span */
  uint64_t lo, hi;     /* page-aligned span */
  int bad_segment;     /* index for EOM_ELF_LAYOUT_BAD_SEGMENT */
  int nseg;
  uint64_t seg_lo[EOM_ELF_MAX_SEGS], seg_hi[EOM_ELF_MAX_SEGS];
  int ngap;
  uint64_t gap_lo[EOM_ELF_MAX_GAPS], gap_hi[EOM_ELF_MAX_GAPS];
  int nhole;
  uint64_t hole_lo[EOM_ELF_MAX_HOLES], hole_hi[EOM_ELF_MAX_HOLES];
} eom_elf_layout;

int eom_elf_layout_read(int fd, const Elf64_Ehdr *eh, uint64_t file_size,
                       uint64_t page, eom_elf_layout *out);
int eom_elf_map_segments(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                         uint64_t lo);

#endif
