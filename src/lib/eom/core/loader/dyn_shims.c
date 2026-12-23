/* Dynamic-linker shim loading, extracted from loader.c. */
#include "eom/core/loader/dyn_shims.h"

#include "eom/core/loader/elf_image.h"
#include "eom/elfonmac.h"
#include "eom/core/elf/dynamic_loader.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static uint64_t elf_undyn(uint64_t v, uint64_t lo, int64_t bias) {
  return v >= lo + (uint64_t)bias ? v - (uint64_t)bias : v;
}

int eom_load_dynamic_shims(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                           uint64_t lo, uint64_t hi, int64_t bias,
                           int has_interp, int use_libc_stub) {
  /* Native guest ld.so owns its dependencies; these shims are x86-64 only. */
  if (!use_libc_stub && !has_interp && eh->e_machine == EM_X86_64) {
    const char *libdir = getenv("ELFONMAC_LIB_PATH");
    for (int i = 0; libdir && i < eh->e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_DYNAMIC) continue;
      Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
      Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
      for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag != DT_NEEDED) continue;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] NEEDED val=%llu\n",
                  (unsigned long long)dyn->d_un.d_val);
        const char *name = 0;
        /* string vem da tabela dinamica; procuramos em .dynstr via DT_STRTAB */
        Elf64_Dyn *d2 = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
        uint64_t strtab = 0, strsz = 0;
        for (; d2 < end && d2->d_tag != DT_NULL; d2++) {
          if (d2->d_tag == DT_STRTAB) strtab = d2->d_un.d_ptr;
          if (d2->d_tag == DT_STRSZ) strsz = d2->d_un.d_val;
        }
        strtab = elf_undyn(strtab, lo, bias);
        uint64_t noff = dyn->d_un.d_val;
        if (strtab < lo || !eom_elf_range_ok(strtab-lo,strsz,hi-lo) || noff >= strsz)
          return 1;
        name = (const char *)((uint8_t *)base + strtab - lo + noff);
        if (!memchr(name,0,strsz-noff) || !*name || strchr(name,'/')) return 1;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] name=%s strtab=%llx\n", name,
                  (unsigned long long)strtab);
        char path[512];
        if (snprintf(path, sizeof(path), "%s/%s", libdir, name) >= (int)sizeof(path))
          return 1;
        if (elf_dyn_load(path) == 0 && elfonmac_verbose)
          fprintf(stderr, "[+] modulo %s carregado\n", name);
      }
    }
  }

  return 0;
}
