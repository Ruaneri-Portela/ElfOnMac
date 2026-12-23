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
#define EOM_R_IRELATIVE R_AARCH64_IRELATIVE
#else
#define EOM_R_NONE R_X86_64_NONE
#define EOM_R_RELATIVE R_X86_64_RELATIVE
#define EOM_R_GLOB_DAT R_X86_64_GLOB_DAT
#define EOM_R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define EOM_R_ABS64 R_X86_64_64
#define EOM_R_IRELATIVE R_X86_64_IRELATIVE
#endif

#define MAX_SO 512

#if defined(__arm64__) || defined(__aarch64__)
#ifndef R_AARCH64_TLS_DTPMOD64
#define R_AARCH64_TLS_DTPMOD64 1028
#define R_AARCH64_TLS_DTPREL64 1029
#define R_AARCH64_TLS_TPREL64 1030
#define R_AARCH64_TLSDESC 1031
#endif
#define EOM_R_TLS_DTPMOD64 R_AARCH64_TLS_DTPMOD64
#define EOM_R_TLS_DTPREL64 R_AARCH64_TLS_DTPREL64
#define EOM_R_TLS_TPREL64 R_AARCH64_TLS_TPREL64
#define EOM_R_TLSDESC R_AARCH64_TLSDESC
#endif
/* TLS relocations are delegated to the libc stub's module registry when it
 * is active. Installed through pointers: this object must not create a link
 * dependency on the stub objects (archive scan order). */
int (*elf_tls_active)(void);
unsigned (*elf_tls_module_add)(const uint8_t *, size_t, size_t, size_t,
                               const uint8_t *, const uint8_t *, uint64_t, uint64_t);
int (*elf_tls_relocate)(uint32_t, uint64_t *, unsigned, uint64_t,
                        const char *, int, uint64_t);
void (*elf_tls_module_remove)(unsigned);
/* IFUNC/IRELATIVE resolution is delegated like TLS: the embedder runs the
 * resolver in the guest context and returns the implementation address.
 * Returns 0 on success. Without a hook, IRELATIVE relocations are rejected. */
int (*elf_ifunc_resolve)(uint64_t resolver, uint64_t *value);

/* Relocations that referenced a symbol of an object not loaded yet. They are
 * filled once every dependence is mapped, instead of rejecting the object. */
typedef struct pending_reloc {
  uint64_t *site;
  const char *name;
  uint32_t tls_type;
  unsigned tls_self;
  int tls_defined;
  uint64_t st_value, addend;
  struct pending_reloc *next;
} pending_reloc_t;
static pending_reloc_t *pending_relocs;
static int pending_add(uint64_t *site, const char *name, uint32_t tls_type,
                       unsigned tls_self, uint64_t st_value, uint64_t addend, int tls_defined) {
  pending_reloc_t *p = calloc(1, sizeof(*p));
  if (!p)
    return -1;
  p->site = site;
  p->name = name;
  p->tls_type = tls_type;
  p->tls_self = tls_self;
  p->tls_defined = tls_defined;
  p->st_value = st_value;
  p->addend = addend;
  p->next = pending_relocs;
  pending_relocs = p;
  return 0;
}
static void pending_purge(uintptr_t lo, uintptr_t hi) {
  pending_reloc_t **pp = &pending_relocs;
  while (*pp) {
    pending_reloc_t *p = *pp;
    uintptr_t site = (uintptr_t)p->site;
    if (site >= lo && site < hi) {
      *pp = p->next;
      free(p);
    } else {
      pp = &p->next;
    }
  }
}
const char *elf_dyn_pending_name(void) {
  return pending_relocs ? pending_relocs->name : 0;
}
int elf_dyn_resolve_pending(void) {
  int unresolved = 0;
  int dbg = getenv("GLPROCDBG") != NULL, seen = 0;
  if (dbg) {
    int total = 0;
    for (pending_reloc_t *q = pending_relocs; q; q = q->next) total++;
    fprintf(stderr, "[PEND] start entries=%d\n", total);
  }
  /* The sites live in MAP_JIT pages of the loaded objects. Restore the
   * caller's state: guest code resumes right after this and must be able to
   * write its own data. */
  int toggle = pthread_jit_write_protect_supported_np();
  int prev_wp = eom_jit_protect_state(NULL);
  if (toggle)
    eom_jit_protect(0);
  pending_reloc_t **pp = &pending_relocs;
  while (*pp) {
    pending_reloc_t *p = *pp;
    int done = 0;
    if (p->tls_type) {
      if (elf_tls_relocate &&
          !elf_tls_relocate(p->tls_type, p->site, p->tls_self, p->st_value,
                            p->name, p->tls_defined, p->addend))
        done = 1;
    } else {
      uint64_t v = elf_dyn_resolve(p->name);
      if (!v && elf_dyn_extra_resolve)
        v = elf_dyn_extra_resolve(p->name);
      if (v) {
        v += p->addend;
        memcpy(p->site, &v, sizeof(v));
        done = 1;
      }
    }
    if (dbg && seen++ < 40)
      fprintf(stderr, "[PEND] %s %s\n", p->name ? p->name : "?", done ? "ok" : "unresolved");
    if (done) {
      *pp = p->next;
      free(p);
    } else {
      unresolved++;
      pp = &p->next;
    }
  }
  if (dbg) fprintf(stderr, "[PEND] end unresolved=%d\n", unresolved);
  if (toggle)
    eom_jit_protect(prev_wp);
  return unresolved ? -1 : 0;
}

typedef struct {
  uint8_t *base;
  size_t size;
  uint64_t lo;
  Elf64_Sym *sym;
  size_t nsym;
  char *str;
  size_t strsz;
  char *name;
  unsigned tls_id; /* libc-stub TLS module, 0 when not registered */
  char **needed;   /* DT_NEEDED sonames */
  int nneeded;
  const uint32_t *ghash; /* DT_GNU_HASH, for fast symbol lookup */
  size_t ghash_span;
  Elf64_Phdr *phdr; /* program header copy (dl_iterate_phdr) */
  unsigned phnum;
  uint64_t init, init_array, init_count; /* constructors run by the stub */
} so_t;

typedef struct {
  uint64_t symtab, strtab, strsz, syment, hash, gnu_hash;
  uint64_t relr,relrsz,relrent;
  uint64_t rela, relasz, relaent, jmprel, pltrelsz, pltrel;
} dyn_t;

static so_t sos[MAX_SO];
static int nso;
/* Placement hint: the caller groups modules near the JIT arena so every
 * patched syscall site stays within branch range. */
static uintptr_t map_hint;
void elf_dyn_set_map_hint(uintptr_t hint) { map_hint = hint; }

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
  if (s->st_shndx == SHN_UNDEF || ELF64_ST_TYPE(s->st_info) == STT_TLS)
    return 0;
  if (s->st_shndx == SHN_ABS)
    return s->st_value;
  return (uintptr_t)image_ptr(so, s->st_value, s->st_size ? s->st_size : 1);
}

uint64_t (*elf_dyn_extra_resolve)(const char *name);
uintptr_t elf_dyn_object_base(int index) {
  if (index < 0 || index >= nso)
    return 0;
  return (uintptr_t)sos[index].base;
}
size_t elf_dyn_object_size(int index) {
  if (index < 0 || index >= nso)
    return 0;
  return sos[index].size;
}

/* The launcher overrides this to also track the current thread's JIT state. */
__attribute__((weak)) void eom_jit_protect(int enable) {
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
  if (pthread_jit_write_protect_supported_np())
    pthread_jit_write_protect_np(enable);
#else
  (void)enable;
#endif
}
__attribute__((weak)) int eom_jit_protect_state(uintptr_t *caller) {
  if (caller) *caller = 0;
  return 0;
}
__attribute__((weak)) int eom_jit_protect_history(uintptr_t *out, int max) {
  (void)out; (void)max;
  return 0;
}

static uint32_t dyn_gnu_hash(const char *s) {
  uint32_t h = 5381;
  for (; *s; s++)
    h += h * 32 + (unsigned char)*s;
  return h;
}
static Elf64_Sym *gnu_lookup(const char *name, uint32_t h, so_t *so) {
  const uint32_t *ht = so->ghash;
  if (!ht || so->ghash_span < 16)
    return 0;
  uint32_t nbuckets = ht[0], symoffset = ht[1], bloom_size = ht[2],
           bloom_shift = ht[3];
  if (!nbuckets || !bloom_size || bloom_shift >= 32 ||
      bloom_size > (so->ghash_span - 16) / 8)
    return 0;
  size_t header_bytes = 16 + (size_t)bloom_size * 8;
  if (nbuckets > (so->ghash_span - header_bytes) / 4)
    return 0;
  size_t chain_count = (so->ghash_span - header_bytes - (size_t)nbuckets * 4) / 4;
  const uint64_t *bloom = (const uint64_t *)(ht + 4);
  const uint32_t *buckets = (const uint32_t *)(bloom + bloom_size);
  const uint32_t *chains = buckets + nbuckets;
  uint64_t word = bloom[(h / 64) % bloom_size];
  uint64_t mask = (1ull << (h % 64)) | (1ull << ((h >> bloom_shift) % 64));
  if ((word & mask) != mask)
    return 0;
  uint32_t i = buckets[h % nbuckets];
  if (!i || i < symoffset)
    return 0;
  /* Bound by nsym: a truncated/partial hash table must not loop forever. */
  for (; i < so->nsym && (size_t)(i - symoffset) < chain_count; i++) {
    uint32_t h2 = chains[i - symoffset];
    if ((h | 1) == (h2 | 1)) {
      Elf64_Sym *s = &so->sym[i];
      unsigned bind = ELF64_ST_BIND(s->st_info);
      unsigned vis = ELF64_ST_VISIBILITY(s->st_other);
      if ((bind == STB_GLOBAL || bind == STB_WEAK) &&
          (vis == STV_DEFAULT || vis == STV_PROTECTED) &&
          s->st_name < so->strsz &&
          memchr(so->str + s->st_name, 0, so->strsz - s->st_name) &&
          !strcmp(name, so->str + s->st_name))
        return s;
    }
    if (h2 & 1)
      break;
  }
  return 0;
}
/* Positive-result cache: the same names are resolved over and over while
 * relocating large dependency graphs, and the module list only grows (an
 * appended object never shadows an earlier match). */
#define DYN_RESOLVE_CACHE 2048
static struct { char *name; uint64_t value; } dyn_cache[DYN_RESOLVE_CACHE];
static unsigned dyn_cache_used;
static uint64_t elf_dyn_resolve_uncached(const char *name);
uint64_t elf_dyn_resolve(const char *name) {
  if (!name || !*name) return 0;
  uint32_t h = dyn_gnu_hash(name);
  for (unsigned probe = 0, slot = h % DYN_RESOLVE_CACHE; probe < 8;
       probe++, slot = (slot + 1) % DYN_RESOLVE_CACHE) {
    if (!dyn_cache[slot].name) break;
    if (!strcmp(dyn_cache[slot].name, name))
      return dyn_cache[slot].value;
  }
  uint64_t value = elf_dyn_resolve_uncached(name);
  if (value && dyn_cache_used < DYN_RESOLVE_CACHE) {
    for (unsigned probe = 0, slot = h % DYN_RESOLVE_CACHE; probe < 8;
         probe++, slot = (slot + 1) % DYN_RESOLVE_CACHE) {
      if (dyn_cache[slot].name) continue;
      char *copy = strdup(name);
      if (!copy) break;
      dyn_cache[slot].name = copy;
      dyn_cache[slot].value = value;
      dyn_cache_used++;
      break;
    }
  }
  return value;
}
static uint64_t elf_dyn_resolve_uncached(const char *name) {
  uint32_t gh = dyn_gnu_hash(name);
  for (int i = 0; i < nso; i++) {
    so_t *so = &sos[i];
    if (so->ghash) {
      Elf64_Sym *hs = gnu_lookup(name, gh, so);
      if (hs) {
        uint64_t hv = symbol_value(so, hs);
        if (hv) return hv;
      }
      /* Fall through: a partial hash table must not hide a symbol. */
    }
    for (size_t k = 0; k < so->nsym; k++) {
      Elf64_Sym *s = &so->sym[k];
      unsigned bind = ELF64_ST_BIND(s->st_info);
      unsigned vis = ELF64_ST_VISIBILITY(s->st_other);
      if ((bind != STB_GLOBAL && bind != STB_WEAK) ||
          (vis != STV_DEFAULT && vis != STV_PROTECTED))
        continue;
      if (!strcmp(so->str + s->st_name, name)) {
        uint64_t value = symbol_value(so, s);
        if (value) {
          if (getenv("EOM_DYN_RESOLVE_DEBUG"))
            fprintf(stderr, "[DYN-RESOLVE] %s -> %s+%#llx type=%u\n", name, so->name,
                    (unsigned long long)value, (unsigned)ELF64_ST_TYPE(s->st_info));
          return value;
        }
      }
    }
  }
  return 0;
}

static int relocate_table(so_t *so, const Elf64_Phdr *ph, unsigned n,
                          uint64_t va, uint64_t bytes) {
  if (!bytes) return 0;
  if (!va || bytes % sizeof(Elf64_Rela) ||
      !loaded_range(ph, n, va, bytes, PF_R)) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] bad reloc table va=%#llx bytes=%#llx\n",
              (unsigned long long)va, (unsigned long long)bytes);
    return -1;
  }
  const uint8_t *table = image_ptr(so, va, bytes);
  if (!table) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] reloc table outside image va=%#llx bytes=%#llx lo=%#llx size=%#zx\n",
              (unsigned long long)va, (unsigned long long)bytes,
              (unsigned long long)so->lo, so->size);
    return -1;
  }
  for (uint64_t off = 0; off < bytes; off += sizeof(Elf64_Rela)) {
    Elf64_Rela r;
    memcpy(&r, table + off, sizeof(r));
    uint32_t type = ELF64_R_TYPE(r.r_info);
    uint64_t index = ELF64_R_SYM(r.r_info);
    if (type == EOM_R_NONE) continue;
    /* IRELATIVE resolvers may depend on any ordinary relocation, so they
     * are applied in a second pass (relocate_ifunc). */
    if (type == EOM_R_IRELATIVE) continue;
    size_t width = sizeof(uint64_t);
#if defined(__arm64__) || defined(__aarch64__)
    if (type == EOM_R_TLSDESC)
      width = 2 * sizeof(uint64_t);
#endif
    void *site = image_ptr(so, r.r_offset, width);
    if (!site || !loaded_range(ph, n, r.r_offset, width, PF_W) ||
        (r.r_offset < va + bytes && va < r.r_offset + width)) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] bad reloc site=%#llx so=%s\n",
                (unsigned long long)r.r_offset, so->name);
      return -1;
    }
    uint64_t value;
    if (type == EOM_R_RELATIVE) {
      value = (uintptr_t)so->base - so->lo + (uint64_t)r.r_addend;
    } else if (type == EOM_R_GLOB_DAT || type == EOM_R_JUMP_SLOT ||
               type == EOM_R_ABS64) {
      if (index >= so->nsym) {
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[DYN] symbol index %llu >= nsym %zu in %s\n",
                  (unsigned long long)index, so->nsym, so->name);
        return -1;
      }
      const Elf64_Sym *s = &so->sym[index];
      if(ELF64_ST_TYPE(s->st_info)==STT_TLS){
        if(getenv("ELFONMAC_DEBUG"))
          fprintf(stderr,"[DYN] unsupported symbol type: %s type=%u\n",
                  so->str+s->st_name, ELF64_ST_TYPE(s->st_info));
        return -1;
      }
      /* IFUNC: the resolver may depend on any ordinary relocation, so the
       * reference is applied in the second pass (relocate_ifunc). */
      if (ELF64_ST_TYPE(s->st_info) == STT_GNU_IFUNC)
        continue;
      value = symbol_value(so, s);
      if (!value) value = elf_dyn_resolve(so->str + s->st_name);
      if (!value && elf_dyn_extra_resolve)
        value = elf_dyn_extra_resolve(so->str + s->st_name);
      uint64_t addend = type == EOM_R_ABS64 ? (uint64_t)r.r_addend : 0;
#if defined(__arm64__) || defined(__aarch64__)
      /* AArch64 GLOB_DAT/JUMP_SLOT are S+A; x86-64 uses S. */
      addend = (uint64_t)r.r_addend;
#endif
      if (!value && ELF64_ST_BIND(s->st_info) != STB_WEAK) {
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[DYN] deferred symbol: %s\n", so->str + s->st_name);
        if (pending_add((uint64_t *)site, so->str + s->st_name, 0, 0, 0, addend, 0))
          return -1;
        continue;
      }
      value += addend;
#if defined(__arm64__) || defined(__aarch64__)
    } else if (type == EOM_R_TLS_TPREL64 || type == EOM_R_TLS_DTPMOD64 ||
               type == EOM_R_TLS_DTPREL64 || type == EOM_R_TLSDESC) {
      if (index >= so->nsym) return -1;
      const Elf64_Sym *s = &so->sym[index];
      /* Symbol index 0 means "no symbol": the TLS offset is in the
       * addend relative to this object's TLS block (TLSDESC local form). */
      int defined = index == 0 ? 1 : (s->st_shndx != SHN_UNDEF);
      const char *sym_name = index == 0 ? "" : so->str + s->st_name;
      uint64_t sym_val = index == 0 ? 0 : s->st_value;
      if (!elf_tls_relocate)
        return -1;
      if (elf_tls_relocate(type, site, so->tls_id, sym_val, sym_name, defined,
                           (uint64_t)r.r_addend)) {
        if (pending_add((uint64_t *)site, sym_name, type, so->tls_id, sym_val,
                        (uint64_t)r.r_addend, defined))
          return -1;
      }
      continue;
#endif
    } else {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] unsupported relocation: %u\n", type);
      return -1;
    }
    memcpy(site, &value, sizeof(value));
  }
  return 0;
}

/* Second relocation pass: IRELATIVE (IFUNC) entries, after every ordinary
 * relocation of this object has been written. Covers both DT_RELA and
 * DT_JMPREL, the usual home of local IFUNC resolvers. */
static int relocate_ifunc(so_t *so, const Elf64_Phdr *ph, unsigned n,
                          uint64_t va, uint64_t bytes) {
  if (!bytes) return 0;
  if (!va || bytes % sizeof(Elf64_Rela) ||
      !loaded_range(ph, n, va, bytes, PF_R))
    return -1;
  const uint8_t *table = image_ptr(so, va, bytes);
  if (!table)
    return -1;
  for (uint64_t off = 0; off < bytes; off += sizeof(Elf64_Rela)) {
    Elf64_Rela r;
    memcpy(&r, table + off, sizeof(r));
    uint32_t type = ELF64_R_TYPE(r.r_info);
    uint64_t index = ELF64_R_SYM(r.r_info);
    int irel = type == EOM_R_IRELATIVE;
    if (!irel) {
      if (type != EOM_R_GLOB_DAT && type != EOM_R_JUMP_SLOT &&
          type != EOM_R_ABS64)
        continue;
      if (index >= so->nsym)
        return -1;
      /* Ordinary symbols were already applied by the first pass. */
      if (ELF64_ST_TYPE(so->sym[index].st_info) != STT_GNU_IFUNC)
        continue;
    }
    void *site = image_ptr(so, r.r_offset, sizeof(uint64_t));
    if (!site || !loaded_range(ph, n, r.r_offset, sizeof(uint64_t), PF_W) ||
        (r.r_offset < va + bytes && va < r.r_offset + sizeof(uint64_t)))
      return -1;
    uint64_t resolver, addend = 0;
    if (irel) {
      resolver = (uintptr_t)so->base - so->lo + (uint64_t)r.r_addend;
    } else {
      const Elf64_Sym *s = &so->sym[index];
      resolver = symbol_value(so, s);
      if (!resolver)
        resolver = elf_dyn_resolve(so->str + s->st_name);
      if (!resolver && elf_dyn_extra_resolve)
        resolver = elf_dyn_extra_resolve(so->str + s->st_name);
      if (!resolver) {
        if (ELF64_ST_BIND(s->st_info) == STB_WEAK) {
          uint64_t zero = 0;
          memcpy(site, &zero, sizeof(zero));
          continue;
        }
        return -1;
      }
#if defined(__arm64__) || defined(__aarch64__)
      addend = (uint64_t)r.r_addend;
#else
      addend = type == EOM_R_ABS64 ? (uint64_t)r.r_addend : 0;
#endif
    }
    if (!elf_ifunc_resolve) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] IFUNC site=%#llx without a resolver hook in %s\n",
                (unsigned long long)r.r_offset, so->name ? so->name : "?");
      return -1;
    }
    uint64_t value = 0;
    if (elf_ifunc_resolve(resolver, &value))
      return -1;
    value += addend;
    memcpy(site, &value, sizeof(value));
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] IFUNC site=%#llx resolver=%#llx -> %#llx\n",
              (unsigned long long)r.r_offset, (unsigned long long)resolver,
              (unsigned long long)value);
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
  int prev_wp = eom_jit_protect_state(NULL);
  const char *failure_stage = "ELF inspection";
  struct stat st = {0};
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
  /* Reject sparse/corrupt ELF spans before committing host memory. Large
   * allocator runtimes (scudo, sanitizers) legitimately reserve hundreds of
   * MiB of lazy BSS. */
  if (hi <= lo || hi - lo > (1ULL << 30)) goto done;
  so.lo = lo;
  so.size = hi - lo;
  failure_stage = "image mapping";
  int map_prot = PROT_READ | PROT_WRITE;
  int map_flags = MAP_PRIVATE | MAP_ANON;
  /* No MAP_JIT for guest objects: the per-thread W^X state would then govern
   * writes to their data too, and guest code runs in execute mode, so data
   * writes from library code would fault. Plain RW + per-segment mprotect is
   * musl's model and is allowed in this process; executable pages are
   * finalized RX after syscall patching. */
  so.base = map_hint ? mmap((void *)map_hint, so.size, map_prot, map_flags, -1, 0)
                     : mmap(NULL, so.size, map_prot, map_flags, -1, 0);
  if (so.base == MAP_FAILED) { so.base = NULL; goto done; }
  if (map_hint)
    map_hint = (uintptr_t)so.base + so.size + 0x40000;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DYN] mapped %s at %p size=%#zx flags=%#x prot=%#x\n",
            path, so.base, so.size, map_flags, map_prot);
  size_t pages = so.size / (size_t)page;
  page_prot = calloc(pages, 1);
  if (!page_prot) goto done;
  failure_stage = "load segment copy";
  for (unsigned i = 0; i < eh.e_phnum; i++) {
    if (ph[i].p_type != PT_LOAD || !ph[i].p_memsz) continue;
    uint8_t *seg = image_ptr(&so, ph[i].p_vaddr, ph[i].p_memsz);
    if (!seg) goto done;
    if (!read_at(f, ph[i].p_offset, seg, ph[i].p_filesz)) {
      /* A failed copy into freshly mapped JIT memory (EFAULT) is retried
       * through a temporary buffer. */
      int saved = errno, ferr = ferror(f);
      clearerr(f);
      void *tmp = ph[i].p_filesz ? malloc((size_t)ph[i].p_filesz) : NULL;
      if (!tmp || !read_at(f, ph[i].p_offset, tmp, ph[i].p_filesz)) {
        free(tmp);
        errno = saved;
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[DYN] segment copy failed i=%u seg=%p off=%#llx filesz=%#llx memsz=%#llx lo=%#llx size=%#llx errno=%d ferr=%d tmp=%p\n",
                  i, (void *)seg, (unsigned long long)ph[i].p_offset,
                  (unsigned long long)ph[i].p_filesz, (unsigned long long)ph[i].p_memsz,
                  (unsigned long long)so.lo, (unsigned long long)so.size, saved, ferr, tmp);
        goto done;
      }
      memcpy(seg, tmp, (size_t)ph[i].p_filesz);
      free(tmp);
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] segment copy recovered via tmp i=%u seg=%p filesz=%#llx\n",
                i, (void *)seg, (unsigned long long)ph[i].p_filesz);
    }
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
  if (d.gnu_hash) {
    size_t hash_count = 0;
    so.ghash_span = readable_span(ph, eh.e_phnum, d.gnu_hash);
    so.ghash = image_ptr(&so, d.gnu_hash, so.ghash_span);
    /* Validate GNU hash even when DT_HASH provided the symbol count. */
    if ((d.gnu_hash & 7) || !so.ghash ||
        eom_gnu_hash_count(so.ghash, so.ghash_span, so.nsym, &hash_count))
      goto done;
  }
  {
    /* Keep DT_NEEDED so the libc stub can recurse into dependencies. */
    const unsigned char *dynv = NULL;
    size_t dyn_count = 0;
    for (unsigned i = 0; i < eh.e_phnum && !dynv; i++)
      if (ph[i].p_type == PT_DYNAMIC && ph[i].p_memsz) {
        dynv = image_ptr(&so, ph[i].p_vaddr, ph[i].p_memsz);
        dyn_count = ph[i].p_memsz / sizeof(Elf64_Dyn);
      }
    if (dynv) {
      uint64_t init = 0, ia = 0, iasz = 0;
      for (size_t i = 0; i < dyn_count; i++) {
        Elf64_Dyn entry;
        memcpy(&entry, dynv + i * sizeof(entry), sizeof(entry));
        if (entry.d_tag == DT_NULL) break;
        uint64_t val = entry.d_un.d_val;
        if (entry.d_tag == DT_NEEDED) {
          if (val >= so.strsz || !memchr(so.str + val, 0, so.strsz - val) ||
              !so.str[val] || so.nneeded == INT_MAX)
            goto done;
          so.nneeded++;
        } else if (entry.d_tag == DT_INIT)
          init = val;
        else if (entry.d_tag == DT_INIT_ARRAY)
          ia = val;
        else if (entry.d_tag == DT_INIT_ARRAYSZ)
          iasz = val;
      }
      if ((init && !loaded_range(ph, eh.e_phnum, init, 1, PF_X)) ||
          (iasz % sizeof(uint64_t)) ||
          (iasz && (!ia || !loaded_range(ph, eh.e_phnum, ia, iasz, PF_R))))
        goto done;
      /* Store runtime addresses: vaddrs are relative to the load bias. */
      so.init = init ? (uintptr_t)so.base - so.lo + init : 0;
      so.init_array = ia ? (uintptr_t)so.base - so.lo + ia : 0;
      so.init_count = iasz / sizeof(uint64_t);
      if (so.nneeded) {
        so.needed = calloc((size_t)so.nneeded, sizeof(*so.needed));
        int k = 0;
        if (!so.needed) { so.nneeded = 0; goto done; }
        for (size_t i = 0; i < dyn_count; i++) {
          Elf64_Dyn entry;
          memcpy(&entry, dynv + i * sizeof(entry), sizeof(entry));
          if (entry.d_tag == DT_NULL) break;
          if (entry.d_tag == DT_NEEDED)
            so.needed[k++] = so.str + entry.d_un.d_val;
        }
      }
    }
  }
  if (d.relaent != sizeof(Elf64_Rela) ||
      (d.pltrelsz && d.pltrel != DT_RELA)) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] unsupported relocation table format\n");
    goto done;
  }
  /* Register PT_TLS even for objects without a RELA/PLT table. */
  if (elf_tls_active && elf_tls_active() && elf_tls_module_add) {
    for (unsigned i = 0; i < eh.e_phnum; i++) {
      if (ph[i].p_type != PT_TLS || !ph[i].p_memsz) continue;
      uint64_t align = ph[i].p_align;
      if (so.tls_id || ph[i].p_filesz > ph[i].p_memsz ||
          (align && (align & (align - 1))) ||
          !loaded_range(ph, eh.e_phnum, ph[i].p_vaddr, ph[i].p_memsz, PF_R))
        goto done;
      const uint8_t *img = image_ptr(&so, ph[i].p_vaddr, ph[i].p_memsz);
      if (!img) goto done;
      so.tls_id = elf_tls_module_add(img, ph[i].p_filesz, ph[i].p_memsz,
                                    align, (const uint8_t *)so.sym,
                                    (const uint8_t *)so.str, so.strsz,
                                    (uint64_t)so.nsym);
      if (!so.tls_id) goto done;
    }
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
  if (relocate_ifunc(&so, ph, eh.e_phnum, d.rela, d.relasz) ||
      relocate_ifunc(&so, ph, eh.e_phnum, d.jmprel, d.pltrelsz)) {
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] IFUNC relocation failed\n");
    goto done;
  }
  so.name = strdup(path);
  if (!so.name) goto done;
  so.phdr = malloc((size_t)eh.e_phnum * sizeof(Elf64_Phdr));
  if (!so.phdr) goto done;
  memcpy(so.phdr, ph, (size_t)eh.e_phnum * sizeof(Elf64_Phdr));
  so.phnum = eh.e_phnum;
  failure_stage = "executable page protection";
  /* Validate executable protection before registering trampolines. */
  for (size_t p = 0; p < pages;) {
    size_t end = p + 1;
    while (end < pages && page_prot[end] == page_prot[p]) end++;
    int prot = page_prot[p];
#if defined(__x86_64__)
    if (prot & PROT_EXEC) prot |= PROT_WRITE;
#else
    /* Temporary window for syscall patching: RW, never W+X. */
    if (prot & PROT_EXEC) prot = PROT_READ | PROT_WRITE;
#endif
    if (mprotect(so.base + p * page, (end - p) * page, prot)) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[DYN] mprotect failed page=%zu prot=%#x errno=%d\n",
                p, prot, errno);
      goto done;
    }
    p = end;
  }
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
  if (jit_write_enabled) eom_jit_protect(prev_wp);
#endif
  /* Drop temporary write permission from executable pages. */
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
  sos[nso++] = so;
  rc = 0;
  /* A symbol can live in an object loaded after the one that referenced it
   * (e.g. dlsym in libc while relocating the main executable). Retry the
   * deferred GLOB_DAT/TLS sites now that this object is registered, or the
   * slot stays zero forever outside the libc-stub path. */
  elf_dyn_resolve_pending();
done:
  if (rc) pending_purge((uintptr_t)so.base, (uintptr_t)so.base + so.size);
  if (rc && so.tls_id && elf_tls_module_remove) elf_tls_module_remove(so.tls_id);
#if defined(__arm64__) || defined(__aarch64__)
  if (jit_write_enabled) eom_jit_protect(prev_wp);
#endif
  if (rc) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] load failed during %s\n", failure_stage);
    if (so.base) munmap(so.base, so.size);
    free(so.name);
    free(so.phdr);
    free(so.needed);
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr, "[DYN] rejected shim: %s\n", path);
  }
  free(page_prot);
  free(ph);
  fclose(f);
  return rc;
}

/* DT_NEEDED list of an already loaded object (pathname as given to
 * elf_dyn_load). Used by the libc stub to load dependencies transitively. */
int elf_dyn_needed_count(const char *path) {
  for (int i = 0; i < nso && path; i++)
    if (!strcmp(sos[i].name, path))
      return sos[i].nneeded;
  return 0;
}
const char *elf_dyn_needed_name(const char *path, int index) {
  for (int i = 0; i < nso && path; i++)
    if (!strcmp(sos[i].name, path))
      return index >= 0 && index < sos[i].nneeded ? sos[i].needed[index] : 0;
  return 0;
}

/* Object list for dl_iterate_phdr (main image is not in this table). */
int elf_dyn_object_count(void) { return nso; }
int elf_dyn_object(int idx, uintptr_t *addr, const char **name, const void **phdr,
                   unsigned *phnum) {
  if (idx < 0 || idx >= nso)
    return -1;
  so_t *so = &sos[idx];
  if (addr) *addr = (uintptr_t)so->base - so->lo;
  if (name) *name = so->name;
  if (phdr) *phdr = so->phdr;
  if (phnum) *phnum = so->phnum;
  return 0;
}

/* Mapping span of a loaded object, for the crash handler's module table. */
int elf_dyn_object_span(int idx, uintptr_t *base, size_t *size, const char **name) {
  if (idx < 0 || idx >= nso)
    return -1;
  so_t *so = &sos[idx];
  if (base) *base = (uintptr_t)so->base;
  if (size) *size = so->size;
  if (name) *name = so->name;
  return 0;
}

/* Constructor metadata of a loaded object (dependencies are initialized by
 * the libc stub, which owns the process entry). */
int elf_dyn_object_init(int idx, uint64_t *init, uint64_t *array, uint64_t *count) {
  if (idx < 0 || idx >= nso)
    return -1;
  if (init) *init = sos[idx].init;
  if (array) *array = sos[idx].init_array;
  if (count) *count = sos[idx].init_count;
  return 0;
}

/* Object lookup for dlsym handles. */
int elf_dyn_find_object(const char *name) {
  if (!name)
    return -1;
  const char *base = strrchr(name, '/');
  base = base ? base + 1 : name;
  for (int i = 0; i < nso; i++) {
    if (!strcmp(sos[i].name, name))
      return i;
    const char *nb = strrchr(sos[i].name, '/');
    nb = nb ? nb + 1 : sos[i].name;
    if (!strcmp(nb, base))
      return i;
    /* libSDL3.so.0 matches the stored libSDL3.so.0.4.20 */
    size_t bl = strlen(base);
    if (!strncmp(nb, base, bl) && (nb[bl] == 0 || nb[bl] == '.'))
      return i;
  }
  return -1;
}
uint64_t elf_dyn_resolve_in(int idx, const char *name) {
  if (idx < 0 || idx >= nso || !name)
    return 0;
  so_t *so = &sos[idx];
  if (so->ghash) {
    Elf64_Sym *s = gnu_lookup(name, dyn_gnu_hash(name), so);
    uint64_t v = s ? symbol_value(so, s) : 0;
    if (v) return v;
  }
  for (size_t k = 0; k < so->nsym; k++) {
    Elf64_Sym *s = &so->sym[k];
    unsigned bind = ELF64_ST_BIND(s->st_info);
    unsigned vis = ELF64_ST_VISIBILITY(s->st_other);
    if ((bind != STB_GLOBAL && bind != STB_WEAK) ||
        (vis != STV_DEFAULT && vis != STV_PROTECTED))
      continue;
    if (!strcmp(so->str + s->st_name, name))
      return symbol_value(so, s);
  }
  return 0;
}

/* dlsym-visible resolution: STT_GNU_IFUNC symbols must yield the selected
 * implementation, not the resolver that symbol_value returns for internal
 * relocation use. */
static uint64_t ifunc_finalize(const so_t *so, const Elf64_Sym *s,
                               uint64_t value) {
  if (!value || ELF64_ST_TYPE(s->st_info) != STT_GNU_IFUNC)
    return value;
  if (!elf_ifunc_resolve)
    return 0;
  uint64_t resolved = 0;
  if (elf_ifunc_resolve(value, &resolved))
    return 0;
  if (getenv("EOM_DYN_RESOLVE_DEBUG"))
    fprintf(stderr, "[DYN-IFUNC] %s in %s: %#llx -> %#llx\n",
            so->str + s->st_name, so->name, (unsigned long long)value,
            (unsigned long long)resolved);
  return resolved;
}

uint64_t elf_dyn_resolve_ifunc_in(int idx, const char *name) {
  if (idx < 0 || idx >= nso || !name)
    return 0;
  so_t *so = &sos[idx];
  if (so->ghash) {
    Elf64_Sym *s = gnu_lookup(name, dyn_gnu_hash(name), so);
    uint64_t v = s ? ifunc_finalize(so, s, symbol_value(so, s)) : 0;
    if (v) return v;
  }
  for (size_t k = 0; k < so->nsym; k++) {
    Elf64_Sym *s = &so->sym[k];
    unsigned bind = ELF64_ST_BIND(s->st_info);
    unsigned vis = ELF64_ST_VISIBILITY(s->st_other);
    if ((bind != STB_GLOBAL && bind != STB_WEAK) ||
        (vis != STV_DEFAULT && vis != STV_PROTECTED))
      continue;
    if (!strcmp(so->str + s->st_name, name))
      return ifunc_finalize(so, s, symbol_value(so, s));
  }
  return 0;
}

uint64_t elf_dyn_resolve_ifunc(const char *name) {
  uint64_t value = elf_dyn_resolve(name);
  if (!value)
    return 0;
  /* elf_dyn_resolve returns the resolver for an IFUNC: find it again to know
   * the symbol type, then finalize through the resolver hook. */
  uint32_t gh = dyn_gnu_hash(name);
  for (int i = 0; i < nso; i++) {
    so_t *so = &sos[i];
    Elf64_Sym *s = so->ghash ? gnu_lookup(name, gh, so) : NULL;
    if (!s) {
      for (size_t k = 0; k < so->nsym; k++) {
        Elf64_Sym *c = &so->sym[k];
        unsigned bind = ELF64_ST_BIND(c->st_info);
        unsigned vis = ELF64_ST_VISIBILITY(c->st_other);
        if ((bind == STB_GLOBAL || bind == STB_WEAK) &&
            (vis == STV_DEFAULT || vis == STV_PROTECTED) &&
            !strcmp(so->str + c->st_name, name)) {
          s = c;
          break;
        }
      }
    }
    if (s && symbol_value(so, s) == value)
      return ifunc_finalize(so, s, value);
  }
  return value;
}
