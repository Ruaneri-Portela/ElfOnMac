/* Image relocations extracted from loader.c. */
#include "eom/core/loader/relocations.h"
#include "eom/elfonmac.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Aplica relocações R_AARCH64_RELATIVE de binários static-PIE (ET_DYN). */
void eom_apply_relocations(int fd, const Elf64_Ehdr *eh, void *base,
                           Elf64_Addr min) {
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    lseek(fd, eh->e_phoff + i * sizeof(ph), SEEK_SET);
    if (read(fd, &ph, sizeof(ph)) < 0) return;
    if (ph.p_type != PT_DYNAMIC) continue;

    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    size_t dynsz = ph.p_filesz;
    Elf64_Dyn *dyn = malloc(dynsz);
    if (!dyn) return;
    lseek(fd, ph.p_offset, SEEK_SET);
    if (read(fd, dyn, dynsz) < 0) { free(dyn); return; }
    for (size_t k = 0; k < dynsz / sizeof(*dyn); k++) {
      if (dyn[k].d_tag == DT_NULL) break;
      if (dyn[k].d_tag == DT_RELA) rela = dyn[k].d_un.d_ptr;
      if (dyn[k].d_tag == DT_RELASZ) relasz = dyn[k].d_un.d_val;
      if (dyn[k].d_tag == DT_RELAENT) relaent = dyn[k].d_un.d_val;
    }
    free(dyn);
    if (!rela || !relasz) return;

    /* vaddr -> file offset através dos PT_LOAD */
    size_t fileoff = 0;
    for (int j = 0; j < eh->e_phnum; j++) {
      Elf64_Phdr lp;
      lseek(fd, eh->e_phoff + j * sizeof(lp), SEEK_SET);
      read(fd, &lp, sizeof(lp));
      if (lp.p_type == PT_LOAD && rela >= lp.p_vaddr &&
          rela < lp.p_vaddr + lp.p_filesz) {
        fileoff = lp.p_offset + (rela - lp.p_vaddr);
        break;
      }
    }
    Elf64_Rela *r = malloc(relasz);
    if (!r) return;
    lseek(fd, fileoff, SEEK_SET);
    if (read(fd, r, relasz) < 0) { free(r); return; }
    int n = 0;
    for (size_t off = 0; off + relaent <= relasz; off += relaent) {
      Elf64_Rela *rel = (Elf64_Rela *)((char *)r + off);
      uint64_t type = rel->r_info & 0xffffffff;
      if (type != 1027) continue; /* R_AARCH64_RELATIVE */
      uint64_t where = rel->r_offset;
      uint64_t value = (uint64_t)base + rel->r_addend;
      uint8_t *p = (uint8_t *)base + (where - min);
      memcpy(p, &value, sizeof(value));
      n++;
    }
    EOM_LOG("[+] RELATIVE relocations applied: %d\n", n);
    free(r);
  }
}

/* ET_EXEC binaries carry absolute (link-time) addresses in .got.
 * We load the image at an arbitrary address, so those pointers must be
 * rebased by (base - min_vaddr). */
void eom_relocate_got(int fd, const Elf64_Ehdr *eh, void *base,
                      Elf64_Addr min, Elf64_Addr max, eom_reloc_die_fn die) {
  if (!eh->e_shoff || !eh->e_shnum)
    return;

  Elf64_Shdr *shdr = malloc((size_t)eh->e_shnum * sizeof(*shdr));
  if (!shdr)
    die("malloc shdr");
  lseek(fd, eh->e_shoff, SEEK_SET);
  if (read(fd, shdr, (size_t)eh->e_shnum * sizeof(*shdr)) < 0)
    die("read shdr");

  Elf64_Shdr *shstr = &shdr[eh->e_shstrndx];
  char *names = malloc(shstr->sh_size);
  if (!names)
    die("malloc shstr");
  lseek(fd, shstr->sh_offset, SEEK_SET);
  if (read(fd, names, shstr->sh_size) < 0)
    die("read shstr");

  uint64_t delta = (uint64_t)base - min;
  int relocated = 0;

  for (int i = 0; i < eh->e_shnum; i++) {
    Elf64_Shdr *s = &shdr[i];
    const char *name = names + s->sh_name;
    if (getenv("ELFONMAC_DEBUG"))
      printf("[DBG] sec '%s' addr=%#llx size=%#llx\n", name,
             (unsigned long long)s->sh_addr, (unsigned long long)s->sh_size);
    /* Qualquer secção gravável pode conter ponteiros absolutos (tabelas
     * internas do glibc como __libc_IO_vtables, __libc_atexit, etc.). */
    int writable = (s->sh_flags & 0x1) != 0;
    if (!writable || s->sh_addr < min ||
        s->sh_addr + s->sh_size > max)
      continue;

    uint8_t *dst = (uint8_t *)base + (s->sh_addr - min);
    for (size_t off = 0; off + 8 <= s->sh_size; off += 8) {
      uint64_t v;
      memcpy(&v, dst + off, sizeof(v));
      if (getenv("ELFONMAC_DEBUG") && off < 0x40)
        printf("[DBG] got[%#zx]=%#llx\n", off, (unsigned long long)v);
      if (v >= min && v < max) {
        v += delta;
        memcpy(dst + off, &v, sizeof(v));
        relocated++;
      }
    }
  }

  EOM_LOG("[+] GOT relocations applied: %d (delta=%#llx)\n", relocated,
          (unsigned long long)delta);
  free(names);
  free(shdr);
}
