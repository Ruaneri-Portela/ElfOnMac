/* ELF image layout and segment copy, extracted from loader.c. */
#include "eom/core/loader/image_map.h"
#include "eom/core/loader/elf_image.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint64_t align_down(uint64_t x, uint64_t page) {
  return x & ~(page - 1);
}
static uint64_t align_up(uint64_t x, uint64_t page) {
  return (x + page - 1) & ~(page - 1);
}

int eom_elf_layout_read(int fd, const Elf64_Ehdr *eh, uint64_t file_size,
                        uint64_t page, eom_elf_layout *out) {
  memset(out, 0, sizeof(*out));
  uint64_t vmin = UINT64_MAX, vmax = 0;
  int nseg = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph)) != sizeof(ph))
      return EOM_ELF_LAYOUT_READ_ERR;
    if (ph.p_type != PT_LOAD)
      continue;
    if (!eom_elf_load_segment_ok(&ph, file_size, page)) {
      out->bad_segment = i;
      return EOM_ELF_LAYOUT_BAD_SEGMENT;
    }
    if (ph.p_memsz == 0)
      continue;
    if (ph.p_vaddr < vmin)
      vmin = ph.p_vaddr;
    if (ph.p_vaddr + ph.p_memsz > vmax)
      vmax = ph.p_vaddr + ph.p_memsz;
    if (nseg < EOM_ELF_MAX_SEGS) {
      out->seg_lo[nseg] = ph.p_vaddr;
      out->seg_hi[nseg] = ph.p_vaddr + ph.p_memsz;
      nseg++;
    }
  }
  if (vmin == UINT64_MAX)
    return EOM_ELF_LAYOUT_EMPTY;
  out->vmin = vmin;
  out->vmax = vmax;
  out->nseg = nseg;
  out->lo = align_down(vmin, page);
  out->hi = align_up(vmax, page);

  /* Sort the segment spans so gaps are found in address order. */
  for (int i = 1; i < nseg; i++) {
    uint64_t l = out->seg_lo[i], h = out->seg_hi[i];
    int j = i - 1;
    while (j >= 0 && out->seg_lo[j] > l) {
      out->seg_lo[j + 1] = out->seg_lo[j];
      out->seg_hi[j + 1] = out->seg_hi[j];
      j--;
    }
    out->seg_lo[j + 1] = l;
    out->seg_hi[j + 1] = h;
  }
  /* Page-aligned holes between PT_LOAD segments: unused address space inside
   * the image that the ARM64 JIT can use for near trampolines. */
  for (int i = 1; i < nseg; i++) {
    uint64_t a = align_up(out->seg_hi[i - 1], page);
    uint64_t b = align_down(out->seg_lo[i], page);
    if (b >= a + page && out->ngap < EOM_ELF_MAX_GAPS) {
      out->gap_lo[out->ngap] = a;
      out->gap_hi[out->ngap] = b;
      out->ngap++;
    }
  }
  /* Page-aligned holes between allocated sections: linker padding inside a
   * PT_LOAD that no section uses. The ARM64 shadow trampoline must stay
   * within +/-128 MiB of its site, so an oversized image needs these. */
  if (eh->e_machine == EM_AARCH64 && eh->e_shoff &&
      eh->e_shentsize == sizeof(Elf64_Shdr) && eh->e_shnum) {
    struct sec_span {
      uint64_t lo, hi;
    } *ss = calloc(eh->e_shnum, sizeof(*ss));
    size_t ns = 0;
    if (ss) {
      for (int i = 0; i < eh->e_shnum; i++) {
        Elf64_Shdr sh;
        if (pread(fd, &sh, sizeof(sh), eh->e_shoff + i * sizeof(sh)) != sizeof(sh))
          continue;
        if (!(sh.sh_flags & SHF_ALLOC) || !sh.sh_size || sh.sh_addr < out->lo ||
            sh.sh_addr >= out->hi || sh.sh_size > out->hi - sh.sh_addr)
          continue;
        size_t j = ns++;
        while (j > 0 && ss[j - 1].lo > sh.sh_addr) {
          ss[j] = ss[j - 1];
          j--;
        }
        ss[j].lo = sh.sh_addr;
        ss[j].hi = sh.sh_addr + sh.sh_size;
      }
      uint64_t run = ns ? ss[0].hi : 0;
      for (size_t i = 1; i < ns && out->nhole < EOM_ELF_MAX_HOLES; i++) {
        if (ss[i].lo > run) {
          uint64_t a = align_up(run, page), b = align_down(ss[i].lo, page);
          if (b >= a + page) {
            out->hole_lo[out->nhole] = a;
            out->hole_hi[out->nhole] = b;
            out->nhole++;
          }
        }
        if (ss[i].hi > run)
          run = ss[i].hi;
      }
      free(ss);
    }
  }
  return EOM_ELF_LAYOUT_OK;
}

int eom_elf_map_segments(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                         uint64_t lo) {
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph)) != sizeof(ph))
      return EOM_ELF_MAP_READ_PHDR;
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;
    void *seg = base + (ph.p_vaddr - lo);
    if (pread(fd, seg, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz)
      return EOM_ELF_MAP_READ_SEGMENT;
    if (ph.p_memsz > ph.p_filesz)
      memset((uint8_t *)seg + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);
  }
  return EOM_ELF_MAP_OK;
}
