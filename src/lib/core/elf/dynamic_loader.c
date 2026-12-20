/* Minimal native-ISA ELF64 loader for the project's trusted shim modules.
 * This is not a general-purpose ld.so or a sandbox. */
#define _GNU_SOURCE
#include "dynamic_loader.h"
#include "elf_reloc.h"
#include "elf.h"
#include "elfonmac.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sys/stat.h>

#if defined(__arm64__) || defined(__aarch64__)
#define EOM_R_NONE R_AARCH64_NONE
#define EOM_R_RELATIVE R_AARCH64_RELATIVE
#define EOM_R_GLOB_DAT R_AARCH64_GLOB_DAT
#define EOM_R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define EOM_R_ABS64 R_AARCH64_ABS64
#else
#define EOM_R_NONE R_X86_64_NONE
#define EOM_R_RELATIVE R_X86_64_RELATIVE
#define EOM_R_GLOB_DAT R_X86_64_GLOB_DAT
#define EOM_R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define EOM_R_ABS64 R_X86_64_64
#endif

#define MAX_SO 8

typedef struct {
  uint8_t *base;
  size_t size;
  uint64_t lo;
  Elf64_Sym *sym;
  size_t nsym;
  char *str;
  size_t strsz;
  char *name;
} so_t;

typedef struct {
  uint64_t symtab, strtab, strsz, syment, hash, gnu_hash;
  uint64_t relr,relrsz,relrent;
  uint64_t rela, relasz, relaent, jmprel, pltrelsz, pltrel;
} dyn_t;

static so_t sos[MAX_SO];
static int nso;

static int within(uint64_t offset, uint64_t length, uint64_t size) {
  return offset <= size && length <= size - offset;
}

static void *image_ptr(const so_t *so, uint64_t va, uint64_t len) {
  if (va < so->lo || !within(va - so->lo, len, so->size))
    return NULL;
  return so->base + (va - so->lo);
}

static int read_at(FILE *f, uint64_t offset, void *ptr, size_t size) {
  return offset <= INT64_MAX && fseeko(f, (off_t)offset, SEEK_SET) == 0 &&
         fread(ptr, 1, size, f) == size;
}

static int loaded_range(const Elf64_Phdr *ph, unsigned n, uint64_t va,
                        uint64_t len, unsigned flags) {
  for (unsigned i = 0; i < n; i++)
    if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & flags) == flags &&
        va >= ph[i].p_vaddr && within(va - ph[i].p_vaddr, len, ph[i].p_memsz))
      return 1;
  return 0;
}

static int parse_dynamic(const so_t *so, const Elf64_Phdr *ph, unsigned n,
                         dyn_t *d) {
  int found = 0;
  d->syment = sizeof(Elf64_Sym);
  d->relaent = sizeof(Elf64_Rela);
  d->relrent=8;
  for (unsigned i = 0; i < n; i++) {
    if (ph[i].p_type != PT_DYNAMIC) continue;
    if (found++ || ph[i].p_memsz % sizeof(Elf64_Dyn) ||
        !loaded_range(ph, n, ph[i].p_vaddr, ph[i].p_memsz, PF_R))
      return -1;
    const uint8_t *p = image_ptr(so, ph[i].p_vaddr, ph[i].p_memsz);
    if (!p) return -1;
    int terminated = 0;
    for (uint64_t off = 0; off < ph[i].p_memsz; off += sizeof(Elf64_Dyn)) {
      Elf64_Dyn entry;
      memcpy(&entry, p + off, sizeof(entry));
      uint64_t val = entry.d_un.d_val;
      if (entry.d_tag == DT_NULL) { terminated = 1; break; }
      switch (entry.d_tag) {
        case DT_SYMTAB: d->symtab = val; break;
        case DT_STRTAB: d->strtab = val; break;
        case DT_STRSZ: d->strsz = val; break;
        case DT_SYMENT: d->syment = val; break;
        case DT_HASH: d->hash = val; break;
        case DT_GNU_HASH:d->gnu_hash=val;break;
        case DT_RELR:d->relr=val;break;
        case DT_RELRSZ:d->relrsz=val;break;
        case DT_RELRENT:d->relrent=val;break;
        case DT_RELA: d->rela = val; break;
        case DT_RELASZ: d->relasz = val; break;
        case DT_RELAENT: d->relaent = val; break;
        case DT_JMPREL: d->jmprel = val; break;
        case DT_PLTRELSZ: d->pltrelsz = val; break;
        case DT_PLTREL: d->pltrel = val; break;
      }
    }
    if (!terminated) return -1;
  }
  return found == 1 ? 0 : -1;
}

static size_t readable_span(const Elf64_Phdr *ph,unsigned n,uint64_t va){
  for(unsigned i=0;i<n;i++)
    if(ph[i].p_type==PT_LOAD&&(ph[i].p_flags&PF_R)&&va>=ph[i].p_vaddr&&
       va-ph[i].p_vaddr<ph[i].p_memsz)
      return (size_t)(ph[i].p_memsz-(va-ph[i].p_vaddr));
  return 0;
}
static int load_symbols(so_t *so, const dyn_t *d, FILE *f,
                        const Elf64_Ehdr *eh, uint64_t fsz,
                        const Elf64_Phdr *ph) {
  if (!d->symtab || !d->strtab || !d->strsz ||
      d->syment != sizeof(Elf64_Sym) || d->symtab % _Alignof(Elf64_Sym))
    return -1;
  if (!loaded_range(ph, eh->e_phnum, d->strtab, d->strsz, PF_R))
    return -1;
  so->str = image_ptr(so, d->strtab, d->strsz);
  so->strsz = d->strsz;
  if (!so->str) return -1;

  /* DT_HASH gives the exact symbol count. For GNU-hash-only shims, prefer
   * the section header's dynsym size over guessing from adjacent tables. */
  if (d->hash) {
    uint32_t hash[2];
    void *p = image_ptr(so, d->hash, sizeof(hash));
    if (!p || !loaded_range(ph, eh->e_phnum, d->hash, sizeof(hash), PF_R))
      return -1;
    memcpy(hash, p, sizeof(hash));
    uint64_t words=2ULL+hash[0]+hash[1];
    if(!hash[0]||hash[1]>(1u<<20)||
       !loaded_range(ph,eh->e_phnum,d->hash,words*4,PF_R))return -1;
    so->nsym = hash[1];
  } else if(d->gnu_hash){
    size_t span=readable_span(ph,eh->e_phnum,d->gnu_hash);
    size_t max=readable_span(ph,eh->e_phnum,d->symtab)/sizeof(Elf64_Sym);
    const void *p=image_ptr(so,d->gnu_hash,span);
    if(!p||eom_gnu_hash_count(p,span,max,&so->nsym))return -1;
  } else if (eh->e_shnum && eh->e_shentsize == sizeof(Elf64_Shdr) &&
             within(eh->e_shoff, (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr), fsz)) {
    for (unsigned i = 0; i < eh->e_shnum; i++) {
      Elf64_Shdr sh;
      if (!read_at(f, eh->e_shoff + (uint64_t)i * sizeof(sh), &sh, sizeof(sh)))
        return -1;
      if (sh.sh_type == SHT_DYNSYM && sh.sh_addr == d->symtab &&
          sh.sh_entsize == sizeof(Elf64_Sym) && sh.sh_size % sizeof(Elf64_Sym) == 0) {
        so->nsym = sh.sh_size / sizeof(Elf64_Sym);
        break;
      }
    }
  }
  /* Reject unbounded or absent dynamic symbol tables. */
  if (!so->nsym || so->nsym > (1u<<20) || so->nsym > SIZE_MAX / sizeof(Elf64_Sym))
    return -1;
  size_t bytes = so->nsym * sizeof(Elf64_Sym);
  if (!loaded_range(ph, eh->e_phnum, d->symtab, bytes, PF_R))
    return -1;
  so->sym = image_ptr(so, d->symtab, bytes);
  if (!so->sym) return -1;
  for (size_t i = 0; i < so->nsym; i++) {
    uint32_t off = so->sym[i].st_name;
    if (off >= so->strsz || !memchr(so->str + off, '\0', so->strsz - off))
      return -1;
  }
  return 0;
}

static uint64_t symbol_value(const so_t *so, const Elf64_Sym *s) {
  if (s->st_shndx == SHN_UNDEF || ELF64_ST_TYPE(s->st_info) == STT_TLS ||
      ELF64_ST_TYPE(s->st_info)==STT_GNU_IFUNC)
    return 0;
  if (s->st_shndx == SHN_ABS)
    return s->st_value;
  return (uintptr_t)image_ptr(so, s->st_value, s->st_size ? s->st_size : 1);
}

uint64_t elf_dyn_resolve(const char *name) {
  if (!name || !*name) return 0;
  for (int i = 0; i < nso; i++) {
    so_t *so = &sos[i];
    for (size_t k = 0; k < so->nsym; k++) {
      Elf64_Sym *s = &so->sym[k];
      unsigned bind = ELF64_ST_BIND(s->st_info);
      unsigned vis = ELF64_ST_VISIBILITY(s->st_other);
      if ((bind != STB_GLOBAL && bind != STB_WEAK) ||
          (vis != STV_DEFAULT && vis != STV_PROTECTED))
        continue;
      if (!strcmp(so->str + s->st_name, name)) {
        uint64_t value = symbol_value(so, s);
        if (value) return value;
      }
    }
  }
  return 0;
}

static int relocate_table(so_t *so, const Elf64_Phdr *ph, unsigned n,
                          uint64_t va, uint64_t bytes) {
  if (!bytes) return 0;
  if (!va || bytes % sizeof(Elf64_Rela) ||
      !loaded_range(ph, n, va, bytes, PF_R))
    return -1;
  const uint8_t *table = image_ptr(so, va, bytes);
  if (!table) return -1;
  for (uint64_t off = 0; off < bytes; off += sizeof(Elf64_Rela)) {
    Elf64_Rela r;
    memcpy(&r, table + off, sizeof(r));
    uint32_t type = ELF64_R_TYPE(r.r_info);
    uint64_t index = ELF64_R_SYM(r.r_info);
    if (type == EOM_R_NONE) continue;
    void *site = image_ptr(so, r.r_offset, sizeof(uint64_t));
    if (!site || !loaded_range(ph, n, r.r_offset, sizeof(uint64_t), PF_W))
      return -1;
    uint64_t value;
    if (type == EOM_R_RELATIVE) {
      value = (uintptr_t)so->base - so->lo + (uint64_t)r.r_addend;
    } else if (type == EOM_R_GLOB_DAT || type == EOM_R_JUMP_SLOT ||
               type == EOM_R_ABS64) {
      if (index >= so->nsym) return -1;
      const Elf64_Sym *s = &so->sym[index];
      if(ELF64_ST_TYPE(s->st_info)==STT_TLS||ELF64_ST_TYPE(s->st_info)==STT_GNU_IFUNC)
        return -1;
      value = symbol_value(so, s);
      if (!value) value = elf_dyn_resolve(so->str + s->st_name);
      if (!value && ELF64_ST_BIND(s->st_info) != STB_WEAK) {
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[DYN] unresolved symbol: %s\n", so->str + s->st_name);
        return -1;
      }
      if (type == EOM_R_ABS64) value += (uint64_t)r.r_addend;
    } else {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] unsupported relocation: %u\n", type);
      return -1;
    }
    memcpy(site, &value, sizeof(value));
  }
  return 0;
}

typedef struct { so_t *so;const Elf64_Phdr *ph;unsigned n; } relr_ctx;
static void *relr_slot(void *opaque,uint64_t va){
  relr_ctx *c=opaque;
  if(!loaded_range(c->ph,c->n,va,8,PF_W))return NULL;
  return image_ptr(c->so,va,8);
}
static int relocate_relr(so_t *so,const Elf64_Phdr *ph,unsigned n,const dyn_t *d){
  if(!d->relrsz)return 0;
  if(!d->relr||d->relrent!=8||!loaded_range(ph,n,d->relr,d->relrsz,PF_R))return -1;
  relr_ctx ctx={so,ph,n};
  return eom_relr_apply(image_ptr(so,d->relr,d->relrsz),d->relrsz,d->relr,
                        (uintptr_t)so->base-so->lo,relr_slot,&ctx);
}
int elf_dyn_load(const char *path) {
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DYN] load request path=%s host-machine=%d nso=%d\n",
            path ? path : "(null)", arch_machine(), nso);
  if (!path) return -1;
  for (int i = 0; i < nso; i++)
    if (!strcmp(sos[i].name, path)) return 0;
  if (nso >= MAX_SO) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] shared-object table full\n");
    return -1;
  }
  FILE *f = fopen(path, "rb");
  if (!f) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] cannot open shared object %s: errno=%d\n", path,
              errno);
    return -1;
  }
  int rc = -1;
  const char *failure_stage = "ELF inspection";
  struct stat st;
  Elf64_Ehdr eh;
  Elf64_Phdr *ph = NULL;
  so_t so = {0};
  uint8_t *page_prot = NULL;
#if defined(__arm64__) || defined(__aarch64__)
  int jit_write_enabled = 0;
#endif
  long page = sysconf(_SC_PAGESIZE);
  if (page <= 0 || ((unsigned long)page & ((unsigned long)page - 1)) ||
      fstat(fileno(f), &st) || st.st_size < 0 || !S_ISREG(st.st_mode) ||
      !read_at(f, 0, &eh, sizeof(eh))) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] cannot inspect shared object %s page=%ld size=%lld mode=%o errno=%d\n",
              path, page, (long long)st.st_size, (unsigned)st.st_mode, errno);
    goto done;
  }
  uint64_t fsz = st.st_size;
  if (memcmp(eh.e_ident, ELFMAG, SELFMAG) ||
      eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
      eh.e_ident[EI_VERSION] != EV_CURRENT || eh.e_version != EV_CURRENT ||
       eh.e_ehsize != sizeof(eh) || eh.e_type != ET_DYN ||
       eh.e_machine != arch_machine() ||
      !eh.e_phnum || eh.e_phnum == PN_XNUM || eh.e_phentsize != sizeof(Elf64_Phdr) ||
       !within(eh.e_phoff, (uint64_t)eh.e_phnum * sizeof(Elf64_Phdr), fsz)) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] bad ELF type=%u machine=%u expected=%d phnum=%u phentsize=%u\n",
              eh.e_type, eh.e_machine, arch_machine(), eh.e_phnum,
              eh.e_phentsize);
    goto done;
  }
  size_t phsize = eh.e_phnum * sizeof(Elf64_Phdr);
  failure_stage = "program headers";
  ph = malloc(phsize);
  if (!ph || !read_at(f, eh.e_phoff, ph, phsize)) goto done;
  uint64_t lo = UINT64_MAX, hi = 0, mask = (uint64_t)page - 1;
  for (unsigned i = 0; i < eh.e_phnum; i++) {
    failure_stage = "load segment bounds";
    if (ph[i].p_type != PT_LOAD) continue;
    if (ph[i].p_filesz > ph[i].p_memsz ||
        !within(ph[i].p_offset, ph[i].p_filesz, fsz) ||
        !within(ph[i].p_vaddr, ph[i].p_memsz, UINT64_MAX - mask))
      goto done;
    if (!ph[i].p_memsz) continue;
    if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
    uint64_t end = ph[i].p_vaddr + ph[i].p_memsz;
    if (end > hi) hi = end;
  }
  if (lo == UINT64_MAX) goto done;
  lo &= ~mask;
  hi = (hi + mask) & ~mask;
  /* Reject sparse/corrupt ELF spans before committing host memory. */
  if (hi <= lo || hi - lo > 256ULL * 1024 * 1024) goto done;
  so.lo = lo;
  so.size = hi - lo;
  failure_stage = "image mapping";
  int map_prot = PROT_READ | PROT_WRITE;
  int map_flags = MAP_PRIVATE | MAP_ANON;
#if defined(__arm64__) || defined(__aarch64__)
  map_prot |= PROT_EXEC;
  map_flags |= MAP_JIT;
#endif
  so.base = mmap(NULL, so.size, map_prot, map_flags, -1, 0);
  if (so.base == MAP_FAILED) { so.base = NULL; goto done; }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DYN] mapped %s at %p size=%#zx flags=%#x prot=%#x\n",
            path, so.base, so.size, map_flags, map_prot);
#if defined(__arm64__) || defined(__aarch64__)
  jit_write_enabled = pthread_jit_write_protect_supported_np();
  if (jit_write_enabled) pthread_jit_write_protect_np(0);
#endif
  size_t pages = so.size / (size_t)page;
  page_prot = calloc(pages, 1);
  if (!page_prot) goto done;
  failure_stage = "load segment copy";
  for (unsigned i = 0; i < eh.e_phnum; i++) {
    if (ph[i].p_type != PT_LOAD || !ph[i].p_memsz) continue;
    uint8_t *seg = image_ptr(&so, ph[i].p_vaddr, ph[i].p_memsz);
    if (!seg || !read_at(f, ph[i].p_offset, seg, ph[i].p_filesz)) goto done;
    memset(seg + ph[i].p_filesz, 0, ph[i].p_memsz - ph[i].p_filesz);
    unsigned prot = ((ph[i].p_flags & PF_R) ? PROT_READ : 0) |
                    ((ph[i].p_flags & PF_W) ? PROT_WRITE : 0) |
                    ((ph[i].p_flags & PF_X) ? PROT_EXEC : 0);
    size_t first = (ph[i].p_vaddr - lo) / (size_t)page;
    size_t end = (ph[i].p_vaddr - lo + ph[i].p_memsz + mask) / (size_t)page;
    for (size_t p = first; p < end; p++) page_prot[p] |= prot;
  }
  dyn_t d = {0};
  failure_stage = "dynamic tables and relocations";
  if (parse_dynamic(&so, ph, eh.e_phnum, &d)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] invalid dynamic table\n");
    goto done;
  }
  if (load_symbols(&so, &d, f, &eh, fsz, ph)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] invalid symbol tables\n");
    goto done;
  }
  if (d.relaent != sizeof(Elf64_Rela) ||
      (d.pltrelsz && d.pltrel != DT_RELA)) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] unsupported relocation table format\n");
    goto done;
  }
  if (relocate_relr(&so,ph,eh.e_phnum,&d)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] invalid RELR table\n");
    goto done;
  }
  if (relocate_table(&so, ph, eh.e_phnum, d.rela, d.relasz)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] RELA relocation failed\n");
    goto done;
  }
  if (relocate_table(&so, ph, eh.e_phnum, d.jmprel, d.pltrelsz)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] PLT relocation failed\n");
    goto done;
  }
  so.name = strdup(path);
  if (!so.name) goto done;
  failure_stage = "executable page protection";
  /* Validate executable protection before registering trampolines. */
  /* Darwin does not allow per-page mprotect changes on MAP_JIT mappings.
   * Keep the trusted shim in its JIT mapping; writes still obey thread W^X. */
#if defined(__arm64__) || defined(__aarch64__)
  (void)pages;
#else
  for (size_t p = 0; p < pages;) {
    size_t end = p + 1;
    while (end < pages && page_prot[end] == page_prot[p]) end++;
    int prot = page_prot[p];
    if (prot & PROT_EXEC) prot |= PROT_WRITE;
    if (mprotect(so.base + p * page, (end - p) * page, prot)) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] mprotect failed page=%zu prot=%#x errno=%d\n",
                p, prot, errno);
      goto done;
    }
    p = end;
  }
#endif
#if defined(__x86_64__)
  /* Per-image ISA lists: the shim has its own %fs: sites. */
  arch_reset_isa_lists();
  eom_auto_instruction_lists(path, so.lo, so.lo + so.size, 0);
#endif
  for (unsigned i = 0; i < eh.e_phnum; i++)
    if (ph[i].p_type == PT_LOAD && ph[i].p_memsz && (ph[i].p_flags & PF_X)) {
      arch_patch_module(image_ptr(&so, ph[i].p_vaddr, ph[i].p_memsz),
                        ph[i].p_vaddr, ph[i].p_memsz);
    }
#if defined(__arm64__) || defined(__aarch64__)
  if (jit_write_enabled) pthread_jit_write_protect_np(1);
#endif
  /* Drop temporary write permission from executable pages when possible. */
#if !defined(__arm64__) && !defined(__aarch64__)
  for (size_t p = 0; p < pages;) {
    size_t end = p + 1;
    while (end < pages && page_prot[end] == page_prot[p]) end++;
    if (mprotect(so.base + p * page, (end - p) * page, page_prot[p])) {
      /* JIT sites may already have been registered; do not unmap them. */
      fprintf(stderr, "[DYN] failed to finalize shim page protections\n");
      exit(1);
    }
    p = end;
  }
#endif
  sos[nso++] = so;
  rc = 0;
done:
#if defined(__arm64__) || defined(__aarch64__)
  if (jit_write_enabled) pthread_jit_write_protect_np(1);
#endif
  if (rc) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] load failed during %s\n", failure_stage);
    if (so.base) munmap(so.base, so.size);
    free(so.name);
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] rejected shim: %s\n", path);
  }
  free(page_prot);
  free(ph);
  fclose(f);
  return rc;
}
