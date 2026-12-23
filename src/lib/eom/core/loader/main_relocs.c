/* Main image relocations, extracted from loader.c. */
#include "eom/core/loader/main_relocs.h"

#include "eom/core/loader/elf_image.h"
#include "eom/elfonmac.h"
#include "eom/core/elf/dynamic_loader.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static uint64_t elf_undyn(uint64_t v, uint64_t lo, int64_t bias) {
  return v >= lo + (uint64_t)bias ? v - (uint64_t)bias : v;
}

int eom_apply_main_relative_relocs(int fd, const Elf64_Ehdr *eh, uint8_t *base,
                                   uint64_t lo, uint64_t hi, int64_t bias,
                                   int has_interp, int use_libc_stub) {
  /* Relocacoes R_X86_64_RELATIVE de binarios PIE/ET_DYN.
   * Com interprete, quem relocaliza e o ld.so do convidado. */
  for (int i = 0; !use_libc_stub && !has_interp && i < eh->e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh->e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_DYNAMIC)
      continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    uint64_t symtab_off = 0, strtab_off = 0, strsz = 0;
    uint64_t jmprel = 0, pltrelsz = 0;
    Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
    for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_un.d_val;
      if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_SYMTAB) symtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRTAB) strtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRSZ) strsz = dyn->d_un.d_val;
    }
    rela = elf_undyn(rela, lo, bias);
    jmprel = elf_undyn(jmprel, lo, bias);
    symtab_off = elf_undyn(symtab_off, lo, bias);
    strtab_off = elf_undyn(strtab_off, lo, bias);
    size_t nreloc = 0;
    if (getenv("ELFONMAC_RELDBG"))
      fprintf(stderr, "[RELTAB] rela=%llx relasz=%llx jmprel=%llx pltrelsz=%llx\n",
              (unsigned long long)rela, (unsigned long long)relasz,
              (unsigned long long)jmprel, (unsigned long long)pltrelsz);
    for (int tab = 0; tab < 2; tab++) {
    uint64_t table = tab ? jmprel : rela;
    uint64_t tablesz = tab ? pltrelsz : relasz;
    if (!tablesz) continue;
    if (relaent != sizeof(Elf64_Rela) || tablesz % relaent || table < lo ||
        !eom_elf_range_ok(table-lo,tablesz,hi-lo)) return 1;
    for (uint64_t off = 0; off < tablesz; off += relaent) {
      Elf64_Rela *r = (Elf64_Rela *)((uint8_t *)base + table - lo + off);
      uint32_t type = ELF64_R_TYPE(r->r_info);
      if (!type) continue;
      if (r->r_offset < lo || !eom_elf_range_ok(r->r_offset-lo,8,hi-lo)) return 1;
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (r->r_offset - lo));
      if (getenv("ELFONMAC_RELDBG"))
        fprintf(stderr, "[REL] tab=%d off=%llx roff=%llx type=%u slot=%p\n",
                tab, (unsigned long long)off, (unsigned long long)r->r_offset,
                type, (void*)slot);
      if ((eh->e_machine == EM_X86_64 && type == R_X86_64_RELATIVE) ||
          (eh->e_machine == EM_AARCH64 && type == R_AARCH64_RELATIVE))
        *slot = (uint64_t)base + (r->r_addend - lo);
      else if (eh->e_machine == EM_X86_64 && type == R_X86_64_IRELATIVE) {
        fprintf(stderr,"[-] legacy loader cannot safely execute an unpatched IFUNC\n");
        return 1;
      } else if (eh->e_machine == EM_X86_64 && (type == 6 || type == 7 || type == 1)) {
        uint64_t idx = ELF64_R_SYM(r->r_info);
        if (symtab_off < lo || idx > (UINT64_MAX-symtab_off)/sizeof(Elf64_Sym) ||
            !eom_elf_range_ok(symtab_off-lo+idx*sizeof(Elf64_Sym),sizeof(Elf64_Sym),hi-lo) ||
            strtab_off < lo || !eom_elf_range_ok(strtab_off-lo,strsz,hi-lo)) return 1;
        Elf64_Sym *sym = (Elf64_Sym *)((uint8_t *)base + symtab_off - lo) + idx;
        if (sym->st_name >= strsz) return 1;
        const char *nm = (const char *)((uint8_t *)base + strtab_off - lo + sym->st_name);
        if (!memchr(nm,0,strsz-sym->st_name)) return 1;
        /* A directly executed dynamic linker defines its own data symbols
         * (musl's __daylight, for example); no dependency owns them. */
        uint64_t v = sym->st_shndx == SHN_ABS ? sym->st_value
                     : sym->st_shndx != SHN_UNDEF ? (uint64_t)bias + sym->st_value
                                                 : elf_dyn_resolve(nm);
        if (!v && ELF64_ST_BIND(sym->st_info) != STB_WEAK) {
          fprintf(stderr, "[DYN] unresolved symbol: %s\n", nm); return 1;
        }
        *slot = v + (type == R_X86_64_64 ? r->r_addend : 0);
      } else
        continue;
      nreloc++;
    }
    }
    if (nreloc)
      if (elfonmac_verbose)
        fprintf(stderr, "[+] applied %zu RELATIVE relocation(s)\n", nreloc);
  }


  return 0;
}
