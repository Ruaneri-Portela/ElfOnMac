/*
 * dynload.c — loader dinamico minimo para os shims de OpenGL/X11.
 * Suporta ET_DYN, DT_NEEDED, simbolos dynsym e relocacoes
 * RELATIVE / GLOB_DAT / JUMP_SLOT / R_X86_64_64.
 */
#define _GNU_SOURCE
#include "dynload.h"
#include "elf.h"
#include "elfonmac.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

#define MAX_SO 8
typedef struct {
  uint8_t *base;
  size_t size;
  Elf64_Sym *sym;
  size_t nsym;
  char *str;
  size_t strsz;
  char name[128];
} so_t;

static so_t sos[MAX_SO];
static int nso;

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

static void relocate(uint8_t *base, int64_t bias, so_t *so) {
  uint64_t lo = 0;
  Elf64_Ehdr *eh = (Elf64_Ehdr *)base;
  Elf64_Phdr *ph = (Elf64_Phdr *)((uint8_t *)base + eh->e_phoff);
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type != PT_DYNAMIC) continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)(base + ph[i].p_vaddr - lo);
    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    for (; dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_un.d_val;
    }
    if (!rela || !relasz) continue;
    Elf64_Rela *r = (Elf64_Rela *)(base + rela - lo);
    for (size_t k = 0; k < relasz / relaent; k++, r++) {
      uint32_t type = ELF64_R_TYPE(r->r_info);
      uint64_t symidx = ELF64_R_SYM(r->r_info);
      uint8_t *site = base + r->r_offset - lo;
      if (type == 8) { /* RELATIVE */
        *(uint64_t *)site = (uint64_t)base + r->r_addend - lo;
      } else if (type == 6 || type == 7) { /* GLOB_DAT / JUMP_SLOT */
        const char *name = "";
        if (so && so->sym && symidx < so->nsym) {
          Elf64_Sym *s = &so->sym[symidx];
          name = so->str + s->st_name;
        }
        uint64_t v = elf_dyn_resolve(name);
        if (!v) fprintf(stderr, "[DYN] simbolo nao resolvido: %s\n", name);
        *(uint64_t *)site = v + (type == 6 ? r->r_addend : 0);
      } else if (type == 1) { /* R_X86_64_64 */
        const char *name = "";
        if (so && so->sym && symidx < so->nsym)
          name = so->str + so->sym[symidx].st_name;
        uint64_t v = elf_dyn_resolve(name);
        *(uint64_t *)site = v + r->r_addend;
      }
    }
  }
}

static void load_symbols(so_t *so) {
  uint64_t lo = 0;
  Elf64_Ehdr *eh = (Elf64_Ehdr *)so->base;
  Elf64_Phdr *ph = (Elf64_Phdr *)(so->base + eh->e_phoff);
  int64_t bias = (int64_t)so->base;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type != PT_DYNAMIC) continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)(so->base + ph[i].p_vaddr - lo);
    for (; dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_SYMTAB) so->sym = (Elf64_Sym *)(so->base + dyn->d_un.d_ptr - lo);
      if (dyn->d_tag == DT_STRTAB) so->str = (char *)(so->base + dyn->d_un.d_ptr - lo);
      if (dyn->d_tag == DT_STRSZ) so->strsz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_SYMTAB) /* nothing */ ;
      if (dyn->d_tag == DT_HASH) {
        uint32_t *h = (uint32_t *)(so->base + dyn->d_un.d_ptr - lo);
        so->nsym = h[1]; /* nchain */
      }
    }
    if (!so->nsym && so->sym && so->str && (char *)so->str > (char *)so->sym)
      so->nsym = ((char *)so->str - (char *)so->sym) / sizeof(Elf64_Sym);
  }
}

int elf_dyn_load(const char *path) {
  if (nso >= MAX_SO) return -1;
  FILE *f = fopen(path, "rb");
  if (!f) { if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] nao abre %s\n", path); return -1; }
  fseek(f, 0, SEEK_END); long fsz = ftell(f); fseek(f, 0, SEEK_SET);
  Elf64_Ehdr eh;
  if (fread(&eh, sizeof(eh), 1, f) != 1) { fclose(f); return -1; }
  uint64_t vmin = UINT64_MAX, vmax = 0;
  Elf64_Phdr *ph = malloc(eh.e_phnum * sizeof(Elf64_Phdr));
  fseek(f, eh.e_phoff, SEEK_SET);
  fread(ph, sizeof(Elf64_Phdr), eh.e_phnum, f);
  for (int i = 0; i < eh.e_phnum; i++)
    if (ph[i].p_type == PT_LOAD) {
      if (ph[i].p_vaddr < vmin) vmin = ph[i].p_vaddr;
      if (ph[i].p_vaddr + ph[i].p_memsz > vmax)
        vmax = ph[i].p_vaddr + ph[i].p_memsz;
    }
  uint64_t lo = vmin & ~0xfffULL;
  uint64_t span = align_up(vmax, 0x1000) - lo;
  void *base = mmap(NULL, span, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANON, -1, 0);
  if (base == MAP_FAILED) { free(ph); fclose(f); return -1; }
  int64_t bias = (int64_t)base - (int64_t)lo;
  for (int i = 0; i < eh.e_phnum; i++) {
    if (ph[i].p_type != PT_LOAD) continue;
    uint8_t *seg = (uint8_t *)base + ph[i].p_vaddr - lo;
    fseek(f, ph[i].p_offset, SEEK_SET);
    fread(seg, 1, ph[i].p_filesz, f);
    int prot = PROT_READ | PROT_WRITE;
    if (ph[i].p_flags & PF_X) prot |= PROT_EXEC;
    if (ph[i].p_memsz > ph[i].p_filesz)
      memset(seg + ph[i].p_filesz, 0, ph[i].p_memsz - ph[i].p_filesz);
  }
  fclose(f);
  free(ph);
  mprotect(base, span, PROT_READ | PROT_WRITE | PROT_EXEC);
  arch_patch_module(base, lo, span);

  so_t *so = &sos[nso++];
  memset(so, 0, sizeof(*so));
  so->base = base; so->size = span;
  snprintf(so->name, sizeof(so->name), "%s", path);
  load_symbols(so);
  relocate(base, bias, so);
  if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] carregado %s @ %p\n", path, base);
  return 0;
}

uint64_t elf_dyn_resolve(const char *name) {
  if (!name || !*name) return 0;
  for (int i = 0; i < nso; i++) {
    so_t *so = &sos[i];
    if (!so->sym || !so->str) continue;
    for (size_t k = 0; k < so->nsym; k++) {
      Elf64_Sym *s = &so->sym[k];
      const char *sn = so->str + s->st_name;
      if (sn && *sn && !strcmp(sn, name) && s->st_value)
        return (uint64_t)so->base + s->st_value;
    }
  }
  return 0;
}

void elf_dyn_relocate(uint8_t *base, int64_t bias) {
  relocate(base, bias, NULL);
}
