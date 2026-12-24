/* Minimal eager ELF linker for executables using the built-in libc bridge. */
#define _DARWIN_C_SOURCE
#include "eom/bind/libc/libc_stub.h"
#include "eom/bind/audio/openal_bridge.h"
#include "eom/core/elf/dynamic_loader.h"
#include "eom/elf_reloc.h"
#include "eom/guest_tls_layout.h"
#include <pthread.h>
#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include <errno.h>
#include <sys/stat.h>

typedef struct {
  uint64_t sym, str, strsz, syment, rela, relasz, relaent, plt, pltsz, pltrel;
  uint64_t init, ia, iasz, fini, fa, fasz;
  uint64_t relr,relrsz,relrent,hash,gnu_hash;
  int unsupported;
} dynamic_t;
typedef struct {
  const Elf64_Ehdr *eh;
  Elf64_Phdr *ph;
  uint8_t *base;
  uint64_t lo, hi;
} image_t;
static int range(uint64_t a, uint64_t n, uint64_t limit) {
  return a <= limit && n <= limit-a;
}
static uint64_t unbias_dynamic(uint64_t value,uint64_t lo,uint64_t bias) {
  return value>=lo+bias ? value-bias : value;
}
static void *ptr(const image_t *im,uint64_t va,uint64_t n,unsigned flags) {
  if (va<im->lo || !range(va-im->lo,n,im->hi-im->lo)) return NULL;
  for(unsigned i=0;i<im->eh->e_phnum;i++){
    const Elf64_Phdr *p=&im->ph[i];
    if(p->p_type==PT_LOAD && (p->p_flags&flags)==flags && va>=p->p_vaddr &&
       range(va-p->p_vaddr,n,p->p_memsz)) return im->base+(va-im->lo);
  }
  return NULL;
}
static int phdrs(int fd,const Elf64_Ehdr *eh,Elf64_Phdr **out) {
  size_t n=eh->e_phnum*sizeof(Elf64_Phdr);
  *out=malloc(n);
  if(!*out) return -1;
  if(pread(fd,*out,n,eh->e_phoff)!=(ssize_t)n){free(*out);*out=NULL;return -1;}
  return 0;
}
static int file_offset(const Elf64_Ehdr *eh,const Elf64_Phdr *ph,
                        uint64_t va,uint64_t n,uint64_t *off) {
  for(unsigned i=0;i<eh->e_phnum;i++){
    const Elf64_Phdr *p=ph+i;
    if(p->p_type==PT_LOAD && va>=p->p_vaddr && range(va-p->p_vaddr,n,p->p_filesz)){
      *off=p->p_offset+(va-p->p_vaddr);return 0;
    }
  }
  return -1;
}
static int libc_name(const char *s) {
  const char *slash = strrchr(s, '/');
  if (slash) s = slash + 1;
  return !strcmp(s,"libc.so") || !strcmp(s,"libc.so.6") ||
         !strcmp(s,"libm.so") || !strcmp(s,"libm.so.6") ||
         !strcmp(s,"linux.so") || !strncmp(s,"libc.musl-",10) ||
         !strncmp(s,"ld-linux",8) || !strncmp(s,"ld-musl",7);
}
/* Dependencies whose entry points the stub provides itself. A guest may
 * still fail later on an unimplemented symbol, but the library itself does
 * not have to be loaded: none of its Linux ABI structures reach Darwin.
 * libpcre2 is not listed: when the rootfs ships it, its real symbols are
 * preferable to the stub's small fallback set. */
static int shimmed_name(const char *s) {
  const char *slash = strrchr(s, '/');
  if (slash) s = slash + 1;
  return !strncmp(s,"libselinux.so",13) ||
         !strncmp(s,"libpthread.so",13) || !strncmp(s,"libdl.so",8) ||
         !strncmp(s,"librt.so",8);
}
static int file_exists(const char *guest) {
  char host[EOM_PATH_CAP];
  const char *p=map_guest_path(guest,host,sizeof(host));
  struct stat st;
  return p && !stat(p,&st) && S_ISREG(st.st_mode);
}
static int interpreter_exists(const char *interp) {
  if (file_exists(interp))
    return 1;
  const char *name = strrchr(interp, '/');
  name = name ? name + 1 : interp;
  static const char *const dirs[] = {
      "/lib/aarch64-linux-gnu",
      "/usr/lib/aarch64-linux-gnu",
      "/opt/google/runtime/lib/aarch64-linux-gnu",
      NULL};
  char path[EOM_PATH_CAP];
  for (size_t i = 0; dirs[i]; i++) {
    if (snprintf(path, sizeof(path), "%s/%s", dirs[i], name) <
            (int)sizeof(path) &&
        file_exists(path))
      return 1;
  }
  return 0;
}
static int host_elf_exists(const char *p, uint16_t machine) {
  if (!p) return 0;
  int fd=open(p,O_RDONLY | O_NONBLOCK);
  if (fd<0) return 0;
  Elf64_Ehdr eh;
  struct stat st;
  int ok=!fstat(fd,&st) && S_ISREG(st.st_mode) &&
         pread(fd,&eh,sizeof(eh),0)==sizeof(eh) &&
         !memcmp(eh.e_ident,ELFMAG,SELFMAG) &&
         eh.e_ident[EI_CLASS]==ELFCLASS64 && eh.e_ident[EI_DATA]==ELFDATA2LSB &&
         eh.e_machine==machine && eh.e_type==ET_DYN;
  close(fd);
  return ok;
}
static int library_elf_exists(const char *guest, uint16_t machine) {
  char host[EOM_PATH_CAP];
  const char *p=map_guest_path(guest,host,sizeof(host));
  return host_elf_exists(p,machine);
}

/* Resolve standard loader tokens without executing the guest or a shell. */
static int expand_search_dir(const char *input,const char *elf_path,
                             char *out,size_t cap) {
  const char *slash=elf_path?strrchr(elf_path,'/'):NULL;
  const char *origin=slash?elf_path:".";
  size_t origin_len=slash?(size_t)(slash-elf_path):1;
  if(slash && slash==elf_path)origin_len=1;
  size_t n=0;
  for(const char *p=input;*p;){
    size_t token=0;
    if(!strncmp(p,"${ORIGIN}",9))token=9;
    else if(!strncmp(p,"$ORIGIN",7))token=7;
    if(token){
      if(origin_len>=cap-n)return -1;
      memcpy(out+n,origin,origin_len);n+=origin_len;p+=token;
    }else{
      if(*p==36 || n+1>=cap)return -1; /* unsupported $ token */
      out[n++]=*p++;
    }
  }
  if(!n){if(cap<2)return -1;out[n++]='.';}
  out[n]=0;return 0;
}

/* DT_RUNPATH (or DT_RPATH) of an object. path may be a host or guest path. */
static int object_runpath(const char *path, char *out, size_t cap) {
  out[0] = 0;
  if (!path || !*path) return 0;
  /* A guest absolute path can also exist on the host (e.g. /usr/bin/man),
   * so the chroot mapping must win when one is configured. */
  int fd = -1;
  char host[EOM_PATH_CAP];
  const char *hp = map_guest_path(path, host, sizeof(host));
  if (hp)
    fd = open(hp, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  int ok = 0;
  Elf64_Ehdr eh;
  if (pread(fd, &eh, sizeof(eh), 0) == sizeof(eh) &&
      !memcmp(eh.e_ident, ELFMAG, SELFMAG) &&
      eh.e_ident[EI_CLASS] == ELFCLASS64 && eh.e_phnum < 1024 &&
      eh.e_phentsize == sizeof(Elf64_Phdr)) {
    size_t bytes = (size_t)eh.e_phnum * sizeof(Elf64_Phdr);
    Elf64_Phdr *ph = malloc(bytes);
    if (ph && pread(fd, ph, bytes, (off_t)eh.e_phoff) == (ssize_t)bytes) {
      for (unsigned i = 0; i < eh.e_phnum && !ok; i++) {
        if (ph[i].p_type != PT_DYNAMIC || !ph[i].p_filesz ||
            ph[i].p_filesz > 16 * 1024 * 1024 ||
            ph[i].p_filesz % sizeof(Elf64_Dyn))
          continue;
        Elf64_Dyn *d = malloc(ph[i].p_filesz);
        if (!d) continue;
        if (pread(fd, d, ph[i].p_filesz, (off_t)ph[i].p_offset) ==
            (ssize_t)ph[i].p_filesz) {
          uint64_t str = 0, sz = 0, which = UINT64_MAX;
          size_t n = ph[i].p_filesz / sizeof(*d);
          for (size_t j = 0; j < n && d[j].d_tag != DT_NULL; j++) {
            if (d[j].d_tag == DT_STRTAB) str = d[j].d_un.d_ptr;
            else if (d[j].d_tag == DT_STRSZ) sz = d[j].d_un.d_val;
            else if (d[j].d_tag == DT_RUNPATH) which = d[j].d_un.d_val;
            else if (d[j].d_tag == DT_RPATH && which == UINT64_MAX)
              which = d[j].d_un.d_val;
          }
          uint64_t off = 0;
          char *strings = NULL;
          if (str && sz && sz <= 16 * 1024 * 1024 &&
              !file_offset(&eh, ph, str, sz, &off))
            strings = malloc(sz);
          if (strings && pread(fd, strings, sz, (off_t)off) == (ssize_t)sz &&
              which < sz && memchr(strings + which, 0, sz - which)) {
            snprintf(out, cap, "%s", strings + which);
            ok = 1;
          }
          free(strings);
        }
        free(d);
      }
      free(ph);
    }
  }
  close(fd);
  return ok;
}

static int search_list(const char *list,const char *name,const char *elf_path,
                       uint16_t machine,int *unknown) {
  if(!list)return 0;
  char *copy=strdup(list);
  if(!copy){*unknown=1;return 0;}
  char *p=copy;
  for(;;){
    char *colon=strchr(p,':');
    if(colon)*colon=0;
    char dir[EOM_PATH_CAP],path[EOM_PATH_CAP];
    if(expand_search_dir(p,elf_path,dir,sizeof(dir))) *unknown=1;
    else if(snprintf(path,sizeof(path),"%s/%s",dir,name)<(int)sizeof(path) &&
            library_elf_exists(path,machine)){free(copy);return 1;}
    if(!colon)break;
    p=colon+1;
  }
  free(copy);return 0;
}
static int library_exists(const char *name,const char *interp,const char *elf_path,
                          uint16_t machine,const char *search,int *unknown) {
  char path[EOM_PATH_CAP];
  if(strchr(name,'/'))return library_elf_exists(name,machine);
  if(search_list(getenv("LD_LIBRARY_PATH"),name,elf_path,machine,unknown) ||
     search_list(search,name,elf_path,machine,unknown))return 1;
  const char *dirs[]={"/lib","/lib64","/usr/lib","/usr/lib64","/usr/local/lib",
    machine==EM_AARCH64?"/lib/aarch64-linux-gnu":"/lib/x86_64-linux-gnu",
    machine==EM_AARCH64?"/usr/lib/aarch64-linux-gnu":"/usr/lib/x86_64-linux-gnu",
    machine==EM_AARCH64?"/opt/google/runtime/lib/aarch64-linux-gnu":NULL,
    machine==EM_AARCH64?"/opt/google/runtime/usr/lib/aarch64-linux-gnu":NULL,
    NULL};
  for(unsigned i=0;dirs[i];i++)
    if(snprintf(path,sizeof(path),"%s/%s",dirs[i],name)<(int)sizeof(path)&&
       library_elf_exists(path,machine))return 1;
  const char *origins[]={interp,elf_path};
  for(unsigned i=0;i<2;i++){
    const char *p=origins[i];if(!p)continue;
    const char *slash=strrchr(p,'/');if(!slash)continue;
    if(snprintf(path,sizeof(path),"%.*s/%s",(int)(slash-p),p,name)<(int)sizeof(path)&&
       library_elf_exists(path,machine))return 1;
  }
  return 0;
}

/* Prefer the real Linux runtime when a matching ELF is found. Search
 * standard paths, LD_LIBRARY_PATH and RPATH/RUNPATH with ORIGIN expansion.
 * Unsupported tokens are left to native ld.so instead of guessing. */
int eom_libc_missing(int fd,const void *header,const char *interp,const char *elf_path){
  const Elf64_Ehdr *eh=header;
  const char *mode=getenv("ELFONMAC_LIBC_STUB");
  if(mode && !strcmp(mode,"0"))return 0;
  if(interp && !interpreter_exists(interp))return 1;
  Elf64_Phdr *ph=NULL; if(phdrs(fd,eh,&ph))return 0;
  int use=0;
  for(unsigned i=0;i<eh->e_phnum;i++){
    if(ph[i].p_type!=PT_DYNAMIC || ph[i].p_filesz>16*1024*1024 ||
       ph[i].p_filesz%sizeof(Elf64_Dyn))continue;
    size_t n=ph[i].p_filesz/sizeof(Elf64_Dyn);
    Elf64_Dyn *d=malloc(ph[i].p_filesz);
    if(!d)break;
    if(pread(fd,d,ph[i].p_filesz,ph[i].p_offset)!=(ssize_t)ph[i].p_filesz){free(d);break;}
    uint64_t str=0,sz=0,off=0,runpath=UINT64_MAX,rpath=UINT64_MAX; int needed=0;
    for(size_t j=0;j<n&&d[j].d_tag!=DT_NULL;j++){
      if(d[j].d_tag==DT_STRTAB)str=d[j].d_un.d_ptr;
      if(d[j].d_tag==DT_STRSZ)sz=d[j].d_un.d_val;
      if(d[j].d_tag==DT_RPATH)rpath=d[j].d_un.d_val;
      if(d[j].d_tag==DT_RUNPATH)runpath=d[j].d_un.d_val;
      if(d[j].d_tag==DT_NEEDED)needed=1;
    }
    if(mode && !strcmp(mode,"1") && (interp||needed))use=1;
    if(str && sz && sz<=16*1024*1024 && !file_offset(eh,ph,str,sz,&off)){
      char *strings=malloc(sz);
      if(strings && pread(fd,strings,sz,off)==(ssize_t)sz){
        for(size_t j=0;j<n&&d[j].d_tag!=DT_NULL;j++)if(d[j].d_tag==DT_NEEDED){
          uint64_t k=d[j].d_un.d_val;
          if(k>=sz||!memchr(strings+k,0,sz-k))continue;
          if(libc_name(strings+k)){
            uint64_t which=runpath!=UINT64_MAX?runpath:rpath;
            int unknown=0;
            const char *search=NULL;
            if(which!=UINT64_MAX){
              if(which>=sz||!memchr(strings+which,0,sz-which))unknown=1;
              else search=strings+which;
            }
            int exists=library_exists(strings+k,interp,elf_path,eh->e_machine,search,&unknown);
            if(!interp||(!exists&&!unknown))use=1;
          }
        }
      }
      free(strings);
    }
    free(d);break;
  }
  free(ph);return use;
}
extern const char **g_guest_envp;
extern const char *g_guest_elf;
extern void eom_libc_set_startup(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,char **);
extern void eom_libc_set_env(char **);
extern void eom_libc_note_copy(const char *,void *);

static void *stub_relr_slot(void *ctx,uint64_t va){
  return ptr(ctx,va,8,PF_W);
}
/* ---- static TLS -------------------------------------------------------
 * Layout follows musl aarch64 (TLS_ABOVE_TP): the guest TP points at the
 * thread control block and module TLS blocks live above it, the executable
 * first at GAP_ABOVE_TP (arch/aarch64/pthread_arch.h). The stub owns TP, so
 * it fills the TPREL/DTPMOD/DTPOFF relocations itself. */
#ifndef R_AARCH64_TLSDESC
#define R_AARCH64_TLSDESC 1031
#endif
#ifndef R_AARCH64_TLS_DTPMOD64
#define R_AARCH64_TLS_DTPMOD64 1028
#define R_AARCH64_TLS_DTPREL64 1029
#define R_AARCH64_TLS_TPREL64 1030
#endif
#define EOM_TLS_MAX 128
#define EOM_TLS_GAP 16
static struct {
  uint64_t offset, size, filesz;
  const uint8_t *image, *sym, *str;
  uint64_t strsz, nsym;
  int active;
} eom_tls_mods[EOM_TLS_MAX];
static unsigned eom_tls_count;
/* The executable's baked TPREL immediates assume it starts at GAP_ABOVE_TP,
 * independent of load order (musl installs the main app first). Reserve that
 * window so dependencies loaded before it cannot shift its offset. */
static uint64_t eom_tls_used = EOM_TLS_GAP;
static pthread_mutex_t tls_layout_lock=PTHREAD_MUTEX_INITIALIZER;
static int tls_layout_frozen;
#if defined(__x86_64__)
#define EOM_TLS_VARIANT2 1
#else
#define EOM_TLS_VARIANT2 0
#endif
/* Static TLS must be initialized before creating a worker. Later modules
 * requiring new static slots are rejected rather than exposing uninitialized
 * TLS in already-running threads. */
void eom_tls_freeze_layout(void) {
  pthread_mutex_lock(&tls_layout_lock);
  tls_layout_frozen=1;
  pthread_mutex_unlock(&tls_layout_lock);
}
static int tls_find_by_name(const char *name, unsigned *module, uint64_t *value);
extern uintptr_t g_guest_tp;

uint64_t eom_tls_module_offset(unsigned module) {
  if (!module || module > eom_tls_count || !eom_tls_mods[module-1].active)
    return 0;
  return eom_tls_mods[module - 1].offset;
}

/* TLSDESC resolver: x0 is the descriptor itself (aarch64 ABI), and its
 * second word is the TP-relative offset the caller adds to the thread
 * pointer. Same layout as musl's __tlsdesc_static.
 *
 * The AArch64 SysV ABI requires a resolver to preserve every general-purpose
 * and SIMD&FP register it modifies except x0, x1, x30 and the flags: callers
 * keep live values in caller-saved registers (libpython keeps x8 across the
 * call). A C function cannot promise that, so the ARM64 version is written
 * in assembly and only touches x0. */
#if defined(__aarch64__) || defined(__arm64__)
__attribute__((naked)) uint64_t eom_tlsdesc_static(uint64_t *desc) {
  __asm__ volatile("cbz x0, 1f\n"
                   "ldr x0, [x0, #8]\n"
                   "ret\n"
                   "1: mov x0, #0\n"
                   "ret\n");
}
#elif defined(__x86_64__)
/* x86-64 TLSDESC receives the descriptor in RAX, not RDI. */
__attribute__((naked)) uint64_t eom_tlsdesc_static(void) {
  __asm__ volatile("movq 8(%rax), %rax\nretq");
}
#else
#error Unsupported native TLS ABI
#endif
static int tls_register(const uint8_t *, size_t, size_t, size_t, int, unsigned *);

/* Look up an undefined TLS symbol in the registered modules. */
static int tls_find_by_name(const char *name, unsigned *module, uint64_t *value) {
  for (unsigned mi = 0; mi < eom_tls_count; mi++) {
    const uint8_t *msym = eom_tls_mods[mi].sym, *mstr = eom_tls_mods[mi].str;
    if (!eom_tls_mods[mi].active || !msym || !mstr || !eom_tls_mods[mi].nsym)
      continue;
    for (unsigned si = 1; si < eom_tls_mods[mi].nsym; si++) {
      Elf64_Sym cand;
      memcpy(&cand, msym + si * sizeof(Elf64_Sym), sizeof(cand));
      if (cand.st_name >= eom_tls_mods[mi].strsz)
        break;
      if (!memchr(mstr+cand.st_name,0,eom_tls_mods[mi].strsz-cand.st_name) ||
          strcmp((const char *)mstr+cand.st_name,name)) continue;
      unsigned bind=ELF64_ST_BIND(cand.st_info),vis=ELF64_ST_VISIBILITY(cand.st_other);
      if (cand.st_shndx==SHN_UNDEF || ELF64_ST_TYPE(cand.st_info)!=STT_TLS ||
          (bind!=STB_GLOBAL && bind!=STB_WEAK) ||
          (vis!=STV_DEFAULT && vis!=STV_PROTECTED) ||
          cand.st_value>eom_tls_mods[mi].size ||
          cand.st_size>eom_tls_mods[mi].size-cand.st_value) continue;
      *module = mi + 1;
      *value = cand.st_value;
      return 1;
    }
  }
  return 0;
}

/* Called by the guest ELF loader for dependences: registers their TLS block
 * and returns its module id (0 on failure). */
unsigned eom_tls_module_add(const uint8_t *image, size_t filesz, size_t memsz,
                            size_t align, const uint8_t *sym,
                            const uint8_t *str, uint64_t strsz,
                            uint64_t nsym) {
  unsigned id = 0;
  /* Once any pthread exists the layout is frozen. The stub has no per-thread
   * DTV: offsets are baked into the guest's TP-relative code at relocation
   * time and every live thread owns a private block. Initializing a new
   * module in other threads would require stopping all of them at a safe
   * point; without that stop-the-world, writing their TLS concurrently can
   * tear a running thread's state. Rejection matches the kernel's failure
   * when static TLS surplus is exhausted (dlopen returns an error). */
  if (tls_register(image, filesz, memsz, align, 0, &id))
    return 0;
  eom_tls_mods[id - 1].sym = sym;
  eom_tls_mods[id - 1].str = str;
  eom_tls_mods[id - 1].strsz = strsz;
  eom_tls_mods[id - 1].nsym = nsym;
  return id;
}

/* Synthetic TLS module for data symbols of the shimmed libc. The guest's
 * libc.so is not mapped, so its PT_TLS never reaches the module registry and
 * relocations against names like __h_errno would otherwise stay unresolved. */
static Elf64_Sym synth_tls_syms[5];
static char synth_tls_strtab[] = "\0__h_errno\0__resp\0errno";
static unsigned char synth_tls_image[16]; /* h_errno @0, errno @4, __resp @8 */
static uint64_t synth_tls_off;
static int synth_tls_done;
static uint64_t synth_tls_value(const char *name) {
  if (!strcmp(name, "__h_errno") || !strcmp(name, "h_errno"))
    return 0;
  if (!strcmp(name, "errno"))
    return 4;
  if (!strcmp(name, "__resp"))
    return 8;
  return UINT64_MAX;
}
static void tls_register_synthetic(void) {
  if (synth_tls_done)
    return;
  synth_tls_done = 1;
  memset(synth_tls_syms, 0, sizeof(synth_tls_syms));
  synth_tls_syms[1].st_name = 1; /* __h_errno */
  synth_tls_syms[1].st_info = (STB_GLOBAL << 4) | STT_TLS;
  synth_tls_syms[1].st_shndx = 1;
  synth_tls_syms[1].st_size = 4;
  synth_tls_syms[2].st_name = 11; /* __resp */
  synth_tls_syms[2].st_info = (STB_GLOBAL << 4) | STT_TLS;
  synth_tls_syms[2].st_shndx = 1;
  synth_tls_syms[2].st_value = 8;
  synth_tls_syms[2].st_size = 8;
  synth_tls_syms[3].st_name = 18; /* errno */
  synth_tls_syms[3].st_info = (STB_GLOBAL << 4) | STT_TLS;
  synth_tls_syms[3].st_shndx = 1;
  synth_tls_syms[3].st_value = 4;
  synth_tls_syms[3].st_size = 4;
  unsigned id = 0;
  if (tls_register(synth_tls_image, sizeof(synth_tls_image),
                   sizeof(synth_tls_image), 8, 0, &id))
    return;
  eom_tls_mods[id - 1].sym = (const uint8_t *)synth_tls_syms;
  eom_tls_mods[id - 1].str = (const uint8_t *)synth_tls_strtab;
  eom_tls_mods[id - 1].strsz = sizeof(synth_tls_strtab);
  eom_tls_mods[id - 1].nsym = 4;
  synth_tls_off = eom_tls_module_offset(id);
}
uint64_t eom_tls_symbol_offset(const char *name) {
  if (!name || !synth_tls_off)
    return 0;
  uint64_t value = synth_tls_value(name);
  return value == UINT64_MAX ? 0 : synth_tls_off + value;
}

/* Fills a TLS relocation slot for a module relocated by the ELF loader. */
int eom_tls_relocate(uint32_t type, uint64_t *site, unsigned self_id,
                     uint64_t st_value, const char *sym_name, int sym_defined,
                     uint64_t addend) {
  unsigned module = self_id;
  uint64_t val = st_value;
  if (!sym_defined && !tls_find_by_name(sym_name, &module, &val))
    return -1;
  if (!module || module>eom_tls_count || !eom_tls_mods[module-1].active)
    return -1;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[TLSREL] type=%u self=%u name=%s def=%d val=%llu addend=%lld module=%u\n",
            type, self_id, sym_name ? sym_name : "?", sym_defined,
            (unsigned long long)st_value, (long long)addend, module);
  uint64_t words[2];
  unsigned n=1;
  if (type==R_AARCH64_TLS_DTPMOD64 || type==R_X86_64_DTPMOD64)
    words[0]=module;
  else {
    uint64_t displacement;
    if(eom_tls_displacement(val,addend,eom_tls_mods[module-1].size,&displacement))
      return -1;
    if(type==R_AARCH64_TLS_DTPREL64 || type==R_X86_64_DTPOFF64)
      words[0]=displacement;
    else if(type==R_AARCH64_TLS_TPREL64 || type==R_X86_64_TPOFF64)
      words[0]=eom_tls_module_offset(module)+displacement;
    else if(type==R_AARCH64_TLSDESC || type==R_X86_64_TLSDESC) {
      words[0]=(uint64_t)(uintptr_t)&eom_tlsdesc_static;
      words[1]=eom_tls_module_offset(module)+displacement;
      n=2;
    } else return -1;
  }
  memcpy(site,words,n*sizeof(uint64_t));
  return 0;
}

void eom_tls_module_remove(unsigned module) {
  pthread_mutex_lock(&tls_layout_lock);
  if(module && module<=eom_tls_count && eom_tls_mods[module-1].active) {
    free((void *)eom_tls_mods[module-1].image);
    memset(&eom_tls_mods[module-1],0,sizeof(eom_tls_mods[0]));
    /* Failed tail registrations have never been published. Other IDs
     * stay stable, even if a hole remains in the registry. */
    while(eom_tls_count && !eom_tls_mods[eom_tls_count-1].active)
      eom_tls_count--;
  }
  pthread_mutex_unlock(&tls_layout_lock);
}

/* Both main and worker TPs are centered in a 1 MiB mapping. Retain the
 * original base/length in the thread descriptor for exact unmapping. */
uint64_t eom_tls_thread_size(void) { return 2*EOM_TLS_SIDE; }
uint64_t eom_tls_thread_tp(void *base) { return (uintptr_t)base+EOM_TLS_SIDE; }
uintptr_t eom_tls_address(uintptr_t tp,unsigned module,uint64_t displacement) {
  if(!tp||!module||module>eom_tls_count||!eom_tls_mods[module-1].active||
     displacement>eom_tls_mods[module-1].size)return 0;
  return tp+eom_tls_mods[module-1].offset+displacement;
}
int eom_tls_copy_thread(uintptr_t tp) {
  if (!tp) return -1;
  pthread_mutex_lock(&tls_layout_lock);
  for (unsigned i=0;i<eom_tls_count;i++) {
    if(!eom_tls_mods[i].active)continue;
    if(eom_tls_mods[i].filesz)
      memcpy((void *)(tp+eom_tls_mods[i].offset),eom_tls_mods[i].image,eom_tls_mods[i].filesz);
    memset((void *)(tp+eom_tls_mods[i].offset+eom_tls_mods[i].filesz),0,
           eom_tls_mods[i].size-eom_tls_mods[i].filesz);
  }
  pthread_mutex_unlock(&tls_layout_lock);
  return 0;
}

static int tls_register(const uint8_t *image,size_t filesz,size_t memsz,
                        size_t align,int is_main,unsigned *id) {
  if(!id||!g_guest_tp||filesz>memsz||(filesz&&!image))return -1;
  if(!align)align=1;
  /* mmap supplies host-page alignment for every TP. Larger alignment
   * cannot be promised for all future worker mappings. */
  if(align>(size_t)sysconf(_SC_PAGESIZE))return -1;
  pthread_mutex_lock(&tls_layout_lock);
  uint64_t offset,next;
  if(tls_layout_frozen||eom_tls_count==EOM_TLS_MAX||
     eom_tls_place(EOM_TLS_VARIANT2,is_main,eom_tls_used,(uintptr_t)image,
                   memsz,align,&offset,&next)) {
    pthread_mutex_unlock(&tls_layout_lock);
    return -1;
  }
  uint8_t *initial=filesz?malloc(filesz):NULL;
  if(filesz&&!initial){pthread_mutex_unlock(&tls_layout_lock);return -1;}
  if(filesz) {
    memcpy(initial,image,filesz);
    memcpy((void *)(g_guest_tp+offset),initial,filesz);
  }
  memset((void *)(g_guest_tp+offset+filesz),0,memsz-filesz);
  eom_tls_mods[eom_tls_count].offset=offset;
  eom_tls_mods[eom_tls_count].size=memsz;
  eom_tls_mods[eom_tls_count].filesz=filesz;
  eom_tls_mods[eom_tls_count].image=initial;
  eom_tls_mods[eom_tls_count].active=1;
  *id=++eom_tls_count;
  eom_tls_used=next;
  pthread_mutex_unlock(&tls_layout_lock);
  return 0;
}

static int relocs(const image_t *im,const dynamic_t *d,uint64_t va,uint64_t bytes,unsigned tls_id){
  if(!bytes)return 0;
  const uint8_t *table=ptr(im,va,bytes,PF_R);
  if(!table||bytes%sizeof(Elf64_Rela))return -1;
  const char *str=ptr(im,d->str,d->strsz,PF_R);
  int arm=im->eh->e_machine==EM_AARCH64;
  uint64_t bias=(uintptr_t)im->base-im->lo;
  for(uint64_t off=0;off<bytes;off+=sizeof(Elf64_Rela)){
    Elf64_Rela r;memcpy(&r,table+off,sizeof(r));
    uint32_t type=ELF64_R_TYPE(r.r_info);
    if(!type)continue;
    if(arm&&type==R_AARCH64_COPY){
      uint64_t idx=ELF64_R_SYM(r.r_info);
      if(!str||d->syment!=sizeof(Elf64_Sym)||
         idx>(UINT64_MAX-d->sym)/sizeof(Elf64_Sym))return -1;
      const void *sp=ptr(im,d->sym+idx*sizeof(Elf64_Sym),
                         sizeof(Elf64_Sym),PF_R);
      if(!sp)return -1;
      Elf64_Sym sym;memcpy(&sym,sp,sizeof(sym));
      if(sym.st_name>=d->strsz||
         !memchr(str+sym.st_name,0,d->strsz-sym.st_name))return -1;
      const char *name=str+sym.st_name;
      uint64_t source=elf_dyn_resolve(name);
      if(!source)source=eom_libc_resolve(name);
      void *dst=ptr(im,r.r_offset,sym.st_size,PF_W);
      if(!dst||!sym.st_size||!source){
        fprintf(stderr,"[-] libc stub: unsupported COPY relocation symbol %s\n",
                name);
        return -1;
      }
      memcpy(dst,(const void *)(uintptr_t)source,sym.st_size);
      /* Globals that the stub keeps updating (getopt state) need the guest's
       * own storage address, not a one-time value copy. */
      eom_libc_note_copy(name,dst);
      continue;
    }
    int tls_desc=type==(arm?R_AARCH64_TLSDESC:R_X86_64_TLSDESC);
    int tls_reloc=tls_desc||type==(arm?R_AARCH64_TLS_DTPMOD64:R_X86_64_DTPMOD64)||
      type==(arm?R_AARCH64_TLS_DTPREL64:R_X86_64_DTPOFF64)||
      type==(arm?R_AARCH64_TLS_TPREL64:R_X86_64_TPOFF64);
    if(tls_reloc) {
      uint64_t idx=ELF64_R_SYM(r.r_info);
      Elf64_Sym sym={0};
      if(idx) {
        if(!str||d->syment!=sizeof(Elf64_Sym)||idx>(UINT64_MAX-d->sym)/sizeof(Elf64_Sym))return -1;
        const void *sp=ptr(im,d->sym+idx*sizeof(Elf64_Sym),sizeof(Elf64_Sym),PF_R);
        if(!sp)return -1;
        memcpy(&sym,sp,sizeof(sym));
        if(sym.st_name>=d->strsz||!memchr(str+sym.st_name,0,d->strsz-sym.st_name)||
           ELF64_ST_TYPE(sym.st_info)!=STT_TLS)return -1;
      }
      void *target=ptr(im,r.r_offset,tls_desc?16:8,PF_W);
      if(!target||eom_tls_relocate(type,target,tls_id,sym.st_value,
         idx?str+sym.st_name:"",!idx||sym.st_shndx!=SHN_UNDEF,(uint64_t)r.r_addend))
        return -1;
      continue;
    }
    void *slot=ptr(im,r.r_offset,8,PF_W);
    if(!slot)return -1;
    uint64_t value=0;
    if(type==(arm?R_AARCH64_RELATIVE:R_X86_64_RELATIVE)){
      value=bias+(uint64_t)r.r_addend;
    }else if(type==(arm?R_AARCH64_ABS64:R_X86_64_64)||
             type==(arm?R_AARCH64_GLOB_DAT:R_X86_64_GLOB_DAT)||
             type==(arm?R_AARCH64_JUMP_SLOT:R_X86_64_JUMP_SLOT)){
      uint64_t idx=ELF64_R_SYM(r.r_info);
      if(!str||d->syment!=sizeof(Elf64_Sym)||idx>(UINT64_MAX-d->sym)/sizeof(Elf64_Sym))return -1;
      const void *p=ptr(im,d->sym+idx*sizeof(Elf64_Sym),sizeof(Elf64_Sym),PF_R);
      if(!p)return -1;
      Elf64_Sym s;memcpy(&s,p,sizeof(s));
      if(s.st_name>=d->strsz||!memchr(str+s.st_name,0,d->strsz-s.st_name))return -1;
      if(ELF64_ST_TYPE(s.st_info)==STT_TLS||ELF64_ST_TYPE(s.st_info)==STT_GNU_IFUNC)return -1;
      if(s.st_shndx==SHN_ABS)value=s.st_value;
      else if(s.st_shndx!=SHN_UNDEF){
        value=(uintptr_t)ptr(im,s.st_value,s.st_size?s.st_size:1,0);
        if(!value)return -1;
      }else{
        /* The process allocator must stay the stub's: a guest library that
         * interposes malloc (gprofng) would otherwise recurse into itself
         * and mix allocators with the stub's own allocations. */
        const char *sname=str+s.st_name;
        int allocator=!strcmp(sname,"malloc")||!strcmp(sname,"free")||
                      !strcmp(sname,"calloc")||!strcmp(sname,"realloc")||
                      !strcmp(sname,"reallocarray")||!strcmp(sname,"memalign")||
                      !strcmp(sname,"posix_memalign")||!strcmp(sname,"aligned_alloc")||
                      !strcmp(sname,"valloc")||!strcmp(sname,"malloc_usable_size")||
                      !strcmp(sname,"mallinfo2");
        /* getopt state must be the stub's: the guest libc's copy is not the
         * one the stub's getopt updates. */
        int getopt_state=!strcmp(sname,"optind")||!strcmp(sname,"optarg")||
                         !strcmp(sname,"opterr")||!strcmp(sname,"optopt");
        value=(allocator||getopt_state)?eom_libc_resolve(sname):0;
        if(!value)value=elf_dyn_resolve(sname);
        if(!value)value=eom_libc_resolve(sname);
        if(!value && ELF64_ST_BIND(s.st_info)!=STB_WEAK){
          fprintf(stderr,"[-] libc stub: unsupported symbol %s\n",str+s.st_name);
          return -1;
        }
      }
      if(arm||type==R_X86_64_64)value+=(uint64_t)r.r_addend;
    }else{
      fprintf(stderr,"[-] libc stub: unsupported relocation %u tls_id=%u base=%p\n",type,tls_id,(void*)im->base);
      return -1;
    }
    memcpy(slot,&value,8);
  }
  return 0;
}
#if defined(__x86_64__)
/* Trusted SysV x86-64 shim resolver subset: no glibc loader state or
 * resolver-to-resolver dependency is supplied. */
static int stub_ifunc_invoke(uintptr_t resolver,uint64_t *result) {
  if(!resolver||!result)return -1;
  *result=((uint64_t (*)(void))resolver)();
  return 0;
}
#elif defined(__aarch64__) || defined(__arm64__)
/* AArch64 resolver contract: the resolver is guest code and receives the
 * Linux HWCAP in x1. Segments are still RW during relocation, so the
 * containing region is flipped to RX for the call and restored afterwards;
 * x18 is switched to the guest ABI around it. */
#include "eom/x18_abi.h"
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
static uint64_t ifunc_hwcap(void) {
  extern const uint64_t *g_guest_auxv;
  if (g_guest_auxv)
    for (size_t i = 0; g_guest_auxv[i]; i += 2)
      if (g_guest_auxv[i] == 16) return g_guest_auxv[i + 1];
  return 0;
}
static int stub_ifunc_invoke(uintptr_t resolver,uint64_t *result) {
  if(!resolver||!result)return -1;
  mach_vm_address_t ra=(mach_vm_address_t)resolver;
  mach_vm_size_t rs=0;
  vm_region_basic_info_data_64_t ri;
  mach_msg_type_number_t rc=VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t ro=MACH_PORT_NULL;
  if(mach_vm_region(mach_task_self(),&ra,&rs,VM_REGION_BASIC_INFO_64,
                    (vm_region_info_t)&ri,&rc,&ro)!=KERN_SUCCESS)
    return -1;
  if(ro!=MACH_PORT_NULL)mach_port_deallocate(mach_task_self(),ro);
  int orig=0;
  if(ri.protection&VM_PROT_READ)orig|=PROT_READ;
  if(ri.protection&VM_PROT_WRITE)orig|=PROT_WRITE;
  if(ri.protection&VM_PROT_EXECUTE)orig|=PROT_EXEC;
  int flipped=!(orig&PROT_EXEC);
  if(flipped&&mprotect((void*)(uintptr_t)ra,(size_t)rs,(orig&~PROT_WRITE)|PROT_EXEC))
    return -1;
  eom_x18_guest_enter();
  register uint64_t reg_x1 __asm__("x1")=ifunc_hwcap();
  uint64_t v=((uint64_t (*)(void))resolver)();
  (void)reg_x1;
  eom_x18_guest_leave();
  if(flipped)(void)mprotect((void*)(uintptr_t)ra,(size_t)rs,orig);
  *result=v;
  return 0;
}
#endif
static int tls_bridge_active(void) { return 1; }
static void tls_bridge_install(void) {
  extern int (*elf_tls_active)(void);
  extern unsigned (*elf_tls_module_add)(const uint8_t *, size_t, size_t, size_t,
                                        const uint8_t *, const uint8_t *, uint64_t,
                                        uint64_t);
  extern int (*elf_tls_relocate)(uint32_t, uint64_t *, unsigned, uint64_t,
                                 const char *, int, uint64_t);
  elf_tls_active = tls_bridge_active;
  elf_tls_module_add = eom_tls_module_add;
  elf_tls_relocate = eom_tls_relocate;
  extern void (*elf_tls_module_remove)(unsigned);
  elf_tls_module_remove = eom_tls_module_remove;
#if defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__)
  if(getenv("EOM_SHIM_IFUNC"))elf_dyn_ifunc_invoke=stub_ifunc_invoke;
#endif
}
static int load_guest_dependency(const char *name, unsigned machine,
                                 const char *origin, char *loaded,
                                 size_t loaded_cap);
/* dlopen bridge: loads a guest shared object into the same table as the
 * DT_NEEDED graph. Returns the object index plus one, or zero on failure. */
static int load_guest_dependency_tree(const char *name, unsigned machine,
                                      const char *origin);
int eom_libc_dlopen(const char *name) {
  if (!name || !*name)
    return 0;
  if (!load_guest_dependency_tree(name, arch_machine(), NULL) ||
      elf_dyn_finalize_ifunc())
    return 0;
  extern int elf_dyn_find_object(const char *name);
  int idx = elf_dyn_find_object(name);
  if (idx >= 0) {
    /* Make the dlopen'd object visible to the crash handler and the
     * module-name lookup (it is loaded after the initial module table). */
    extern void eom_add_module(uintptr_t, size_t, const char *);
    extern uintptr_t elf_dyn_object_base(int), elf_dyn_object_size(int);
    uintptr_t b = elf_dyn_object_base(idx);
    size_t sz = elf_dyn_object_size(idx);
    extern const char *elf_dyn_find_path(const char *);
    if (b && sz)
      eom_add_module(b, sz, name);
  }
  return idx >= 0 ? idx + 1 : 0;
}

/* Loads a dependency and, recursively, its own DT_NEEDED entries: the guest
 * dynamic linker would resolve the whole graph, and the stub has no other
 * place to do it. */
static int load_guest_dependency(const char *name, unsigned machine,
                                 const char *origin, char *loaded,
                                 size_t loaded_cap);
static int load_guest_dependency_tree(const char *name, unsigned machine,
                                      const char *origin) {
  static int depth;
  char loaded[EOM_PATH_CAP] = "";
  if (depth > 16)
    return 0;
  depth++;
  int ok = load_guest_dependency(name, machine, origin, loaded, sizeof(loaded));
  if (ok) {
    /* Dependencies loaded for a dlopen'd object are not in the initial
     * module table: register them too (crash diagnostics, module names). */
    extern int elf_dyn_find_object(const char *);
    extern void eom_add_module(uintptr_t, size_t, const char *);
    extern uintptr_t elf_dyn_object_base(int), elf_dyn_object_size(int);
    int idx = elf_dyn_find_object(loaded);
    if (idx >= 0) {
      uintptr_t b = elf_dyn_object_base(idx);
      size_t sz = elf_dyn_object_size(idx);
      const char *slash = strrchr(loaded, '/');
      if (b && sz)
        eom_add_module(b, sz, slash ? slash + 1 : loaded);
    }
    int n = elf_dyn_needed_count(loaded);
    for (int i = 0; i < n; i++) {
      const char *dep = elf_dyn_needed_name(loaded, i);
      if (dep && !libc_name(dep) && !shimmed_name(dep))
        load_guest_dependency_tree(dep, machine, loaded);
    }
  }
  depth--;
  return ok;
}

/* Loads one DT_NEEDED name from ELFONMAC_LIB_PATH, the requesting object's
 * RUNPATH, or the guest rootfs. Returns 1 when the object is mapped and
 * relocated. */
static int load_guest_dependency(const char *name, unsigned machine,
                                 const char *origin, char *loaded,
                                 size_t loaded_cap) {
  /* dlopen() may receive an explicit path instead of a soname. Linux uses
   * it as-is (no search), so resolve it through the guest root. */
  if (strchr(name, '/')) {
    char host[EOM_PATH_CAP];
    const char *hp = map_guest_path(name, host, sizeof(host));
    if (!hp && name[0] == '/')
      hp = name; /* already a host path */
    if (hp && !elf_dyn_load(hp)) {
      if (loaded) snprintf(loaded, loaded_cap, "%s", hp);
      return 1;
    }
    return 0;
  }
  const char *dir = getenv("ELFONMAC_LIB_PATH");
  char path[EOM_PATH_CAP];
  if (dir && snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path) &&
      !elf_dyn_load(path)) {
    if (loaded) snprintf(loaded, loaded_cap, "%s", path);
    return 1;
  }
  char runpath[EOM_PATH_CAP];
  if (origin && object_runpath(origin, runpath, sizeof(runpath))) {
    char *copy = strdup(runpath);
    for (char *p = copy; p && *p;) {
      char *colon = strchr(p, ':');
      if (colon) *colon = 0;
      char expanded[EOM_PATH_CAP];
      if (!expand_search_dir(p, origin, expanded, sizeof(expanded))) {
        char gp[EOM_PATH_CAP], host[EOM_PATH_CAP];
        int host_path = strstr(p, "$ORIGIN") || strstr(p, "${ORIGIN}");
        if (snprintf(gp, sizeof(gp), "%s/%s", expanded, name) < (int)sizeof(gp)) {
          if (host_path) {
            if (host_elf_exists(gp, machine) && !elf_dyn_load(gp)) {
              if (loaded) snprintf(loaded, loaded_cap, "%s", gp);
              free(copy);
              return 1;
            }
          } else if (library_elf_exists(gp, machine)) {
            const char *hp = map_guest_path(gp, host, sizeof(host));
            if (hp && !elf_dyn_load(hp)) {
              if (loaded) snprintf(loaded, loaded_cap, "%s", hp);
              free(copy);
              return 1;
            }
          }
        }
      }
      if (!colon) break;
      p = colon + 1;
    }
    free(copy);
  }
  const char *dirs[] = {"/lib", "/lib64", "/usr/lib", "/usr/lib64", "/usr/local/lib",
    machine == EM_AARCH64 ? "/lib/aarch64-linux-gnu" : "/lib/x86_64-linux-gnu",
    machine == EM_AARCH64 ? "/usr/lib/aarch64-linux-gnu" : "/usr/lib/x86_64-linux-gnu",
    NULL};
  for (unsigned gi = 0; dirs[gi]; gi++) {
    char gp[EOM_PATH_CAP], host[EOM_PATH_CAP];
    if (snprintf(gp, sizeof(gp), "%s/%s", dirs[gi], name) >= (int)sizeof(gp) ||
        !library_elf_exists(gp, machine))
      continue;
    const char *hp = map_guest_path(gp, host, sizeof(host));
    if (!hp)
      continue;
    if (!elf_dyn_load(hp)) {
      if (loaded) snprintf(loaded, loaded_cap, "%s", hp);
      return 1;
    }
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DYN] guest dependency load failed path=%s errno=%d\n", hp, errno);
  }
  return 0;
}

/* Program headers of the main executable, for dl_iterate_phdr. The image is
 * relocated once; the copy outlives phdrs(). */
static const Elf64_Phdr *g_main_phdr;
static unsigned g_main_phnum;
static uintptr_t g_main_addr;
const void *eom_main_phdr(unsigned *num, uintptr_t *addr) {
  if (num) *num = g_main_phnum;
  if (addr) *addr = g_main_addr;
  return g_main_phdr;
}

int eom_libc_relocate(int fd,const void *header,void *base,uint64_t lo,uint64_t hi){
  image_t im={.eh=header,.base=base,.lo=lo,.hi=hi};
  tls_bridge_install();
  tls_register_synthetic();
  /* R_AARCH64_COPY may initialize the guest's __environ object below. */
  eom_libc_set_env((char **)g_guest_envp);
  if(phdrs(fd,im.eh,&im.ph))return -1;
  if(!g_main_phdr&&im.eh->e_phnum){
    g_main_phdr=malloc((size_t)im.eh->e_phnum*sizeof(Elf64_Phdr));
    if(g_main_phdr){
      memcpy((void *)g_main_phdr,im.ph,(size_t)im.eh->e_phnum*sizeof(Elf64_Phdr));
      g_main_phnum=im.eh->e_phnum;
      g_main_addr=(uintptr_t)base-lo;
    }
  }
  int rc=-1;
  const char *failure="unsupported ELF dynamic metadata";
  dynamic_t d={.syment=sizeof(Elf64_Sym),.relaent=sizeof(Elf64_Rela),.relrent=8};
  Elf64_Phdr *tls_ph=NULL;
  unsigned tls_id=0;
  const uint8_t *dyn=NULL;uint64_t dynsz=0;
  for(unsigned i=0;i<im.eh->e_phnum;i++){
    Elf64_Phdr *p=&im.ph[i];
    if(p->p_type==PT_TLS && p->p_memsz){tls_ph=p;continue;}
    if(p->p_type==PT_DYNAMIC){
      if(dyn||p->p_memsz%sizeof(Elf64_Dyn)){
        failure="invalid or duplicate PT_DYNAMIC";
        goto done;
      }
      dyn=ptr(&im,p->p_vaddr,p->p_memsz,PF_R);dynsz=p->p_memsz;
      if(!dyn){failure="PT_DYNAMIC is outside readable PT_LOAD";goto done;}
    }
  }
  if(tls_ph){
    /* .tbss-only TLS (p_filesz == 0) has no file image and its vaddr may sit
     * exactly past the last PT_LOAD; there is nothing to read in that case. */
    const uint8_t *tls_image=NULL;
    if(tls_ph->p_filesz)
      tls_image=ptr(&im,tls_ph->p_vaddr,tls_ph->p_filesz,PF_R);
    if((tls_ph->p_filesz&&!tls_image) ||
       tls_register(tls_ph->p_filesz?tls_image:(const uint8_t *)(uintptr_t)tls_ph->p_vaddr,
                    tls_ph->p_filesz,tls_ph->p_memsz,tls_ph->p_align,1,&tls_id)){
      failure="unsupported TLS segment";
      goto done;
    }
  }
  if(!dyn){failure="missing PT_DYNAMIC";goto done;}
  int terminated=0;
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));uint64_t v=e.d_un.d_val;
    if(e.d_tag==DT_NULL){terminated=1;break;}
    switch(e.d_tag){
    case DT_SYMTAB:d.sym=v;break;case DT_STRTAB:d.str=v;break;
    case DT_STRSZ:d.strsz=v;break;case DT_SYMENT:d.syment=v;break;
    case DT_HASH:d.hash=v;break;case DT_GNU_HASH:d.gnu_hash=v;break;
    case DT_RELA:d.rela=v;break;case DT_RELASZ:d.relasz=v;break;
    case DT_RELAENT:d.relaent=v;break;case DT_JMPREL:d.plt=v;break;
    case DT_PLTRELSZ:d.pltsz=v;break;case DT_PLTREL:d.pltrel=v;break;
    case DT_INIT:d.init=v;break;case DT_INIT_ARRAY:d.ia=v;break;
    case DT_INIT_ARRAYSZ:d.iasz=v;break;case DT_FINI:d.fini=v;break;
    case DT_FINI_ARRAY:d.fa=v;break;case DT_FINI_ARRAYSZ:d.fasz=v;break;
    case DT_RELR:d.relr=v;break;case DT_RELRSZ:d.relrsz=v;break;
    case DT_RELRENT:d.relrent=v;break;
    case DT_RELSZ:case DT_PREINIT_ARRAYSZ:
      if(v)d.unsupported=1;break;
    }
  }
  /* The main loader's ET_EXEC pointer fixup may already have biased pointer
   * values stored in the writable PT_DYNAMIC table. Convert those entries
   * back to ELF virtual addresses before passing them through ptr(). */
  uint64_t map_bias=(uintptr_t)base-im.lo;
  d.sym=unbias_dynamic(d.sym,im.lo,map_bias);
  d.str=unbias_dynamic(d.str,im.lo,map_bias);
  d.rela=unbias_dynamic(d.rela,im.lo,map_bias);
  d.plt=unbias_dynamic(d.plt,im.lo,map_bias);
  d.init=unbias_dynamic(d.init,im.lo,map_bias);
  d.ia=unbias_dynamic(d.ia,im.lo,map_bias);
  d.fini=unbias_dynamic(d.fini,im.lo,map_bias);
  d.fa=unbias_dynamic(d.fa,im.lo,map_bias);
  d.relr=unbias_dynamic(d.relr,im.lo,map_bias);
  d.hash=unbias_dynamic(d.hash,im.lo,map_bias);
  d.gnu_hash=unbias_dynamic(d.gnu_hash,im.lo,map_bias);
  if(!terminated||d.unsupported||d.relaent!=sizeof(Elf64_Rela)||
     (d.pltsz&&d.pltrel!=DT_RELA)){
    failure="unsupported or unterminated dynamic table";
    goto done;
  }
  const char *str=ptr(&im,d.str,d.strsz,PF_R);
  char retry_names[32][256];
  int retry_count=0;
  if(tls_id&&tls_id<=eom_tls_count){
    /* Never scan the main image's symbol table without a validated count. */
    size_t nsym=0;
    if(d.hash) {
      uint32_t hdr[2];const void *hp=ptr(&im,d.hash,sizeof(hdr),PF_R);
      if(!hp){failure="invalid TLS DT_HASH";goto done;}
      memcpy(hdr,hp,sizeof(hdr));
      if(!hdr[0]||hdr[1]>(1u<<20)||
         !ptr(&im,d.hash,(2ULL+hdr[0]+hdr[1])*4,PF_R)){
        failure="invalid TLS DT_HASH";goto done;
      }
      nsym=hdr[1];
    } else if(d.gnu_hash) {
      size_t hs=0,ss=0;
      for(unsigned i=0;i<im.eh->e_phnum;i++){
        Elf64_Phdr *p=&im.ph[i];
        if(p->p_type!=PT_LOAD||!(p->p_flags&PF_R))continue;
        if(d.gnu_hash>=p->p_vaddr&&d.gnu_hash-p->p_vaddr<p->p_memsz)
          hs=p->p_memsz-(d.gnu_hash-p->p_vaddr);
        if(d.sym>=p->p_vaddr&&d.sym-p->p_vaddr<p->p_memsz)
          ss=p->p_memsz-(d.sym-p->p_vaddr);
      }
      const void *hp=ptr(&im,d.gnu_hash,hs,PF_R);
      if(!hp||eom_gnu_hash_count(hp,hs,ss/sizeof(Elf64_Sym),&nsym)){
        failure="invalid TLS DT_GNU_HASH";goto done;
      }
    }
    if(nsym) {
      const void *sym=ptr(&im,d.sym,nsym*sizeof(Elf64_Sym),PF_R);
      if(!sym||!str||d.syment!=sizeof(Elf64_Sym)){
        failure="invalid TLS symbol table";goto done;
      }
      eom_tls_mods[tls_id-1].sym=sym;
      eom_tls_mods[tls_id-1].str=(const uint8_t *)str;
      eom_tls_mods[tls_id-1].strsz=d.strsz;
      eom_tls_mods[tls_id-1].nsym=nsym;
    }
  }
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));
    if(e.d_tag==DT_NULL)break;
    if(e.d_tag!=DT_NEEDED)continue;
    uint64_t k=e.d_un.d_val;
    if(!str||k>=d.strsz||!memchr(str+k,0,d.strsz-k)){
      fprintf(stderr,"[-] libc stub: bad DT_NEEDED string table=%p va=%#llx size=%#llx offset=%#llx\n",
              (const void *)str,(unsigned long long)d.str,
              (unsigned long long)d.strsz,(unsigned long long)k);
      failure="invalid DT_STRTAB/DT_NEEDED";
      goto done;
    }
    const char *name=str+k;
    if(libc_name(name))continue;
    if(shimmed_name(name))continue;
    if(eom_openal_soname(name)) {
      if(eom_openal_available())continue;
      fprintf(stderr,"[-] OpenAL: no usable host backend for %s\n",name);
      failure="OpenAL backend unavailable";
      goto done;
    }
    if((im.eh->e_machine==EM_X86_64 || im.eh->e_machine==EM_AARCH64) &&
       !strchr(name,'/')){
      if(load_guest_dependency_tree(name, im.eh->e_machine, g_guest_elf))
        continue;
      /* A dependency can reference symbols of a later DT_NEEDED entry
       * (libzip needs libzstd): retry it once everything else is loaded. */
      if(retry_count < 32){
        snprintf(retry_names[retry_count], sizeof(retry_names[0]), "%s", name);
        retry_count++;
        continue;
      }
    }
    fprintf(stderr,"[-] libc stub: unsupported dependency %s\n",name);
    failure="unsupported dependency";
    goto done;
  }
  /* Retry until no progress: dependencies can reference each other in any
   * DT_NEEDED order (libcurl -> libcrypto -> ...). */
  for(int pass=0;retry_count&&pass<32;pass++){
    char next[32][256];
    int nnext=0;
    for(int ri=0;ri<retry_count;ri++)
      if(!load_guest_dependency_tree(retry_names[ri], im.eh->e_machine, g_guest_elf))
        snprintf(next[nnext++],sizeof(next[0]),"%s",retry_names[ri]);
    int before=retry_count;
    memcpy(retry_names,next,sizeof(next[0])*(size_t)nnext);
    retry_count=nnext;
    if(!retry_count)break;
    if(nnext==before)break;
  }
  if(retry_count){
    fprintf(stderr,"[-] libc stub: unsupported dependency %s\n",retry_names[0]);
    failure="unsupported dependency";
    goto done;
  }
  {
    /* Everything is mapped now: fill the deferred relocations. */
    extern int elf_dyn_resolve_pending(void);
    extern const char *elf_dyn_pending_name(void);
    if(elf_dyn_ifunc_invoke) {
      extern void arch_register_tp(uintptr_t);
      arch_register_tp(g_guest_tp);
    }
    if(elf_dyn_finalize_ifunc()){
      fprintf(stderr,"[-] libc stub: unresolved symbol %s\n",
              elf_dyn_pending_name()?elf_dyn_pending_name():"?");
      failure="unresolved dependency symbol";
      goto done;
    }
  }

  {
    /* Stub-loaded objects are host mappings: expose them to the crash
     * handler's module table so fault pcs get a module+offset. */
    extern int elf_dyn_object_count(void);
    extern int elf_dyn_object_span(int, uintptr_t *, size_t *, const char **);
    int objects=elf_dyn_object_count();
    for(int oi=0;oi<objects;oi++){
      uintptr_t obase=0;size_t osize=0;const char *oname=0;
      if(!elf_dyn_object_span(oi,&obase,&osize,&oname)&&obase&&osize)
        eom_add_module(obase,osize,oname?oname:"?");
    }
  }
  if(d.relrsz&&(!d.relr||d.relrent!=8||
     eom_relr_apply(ptr(&im,d.relr,d.relrsz,PF_R),d.relrsz,d.relr,
                     (uintptr_t)base-lo,stub_relr_slot,&im))){
    failure="unsupported or invalid RELR relocations";
    goto done;
  }
  if(relocs(&im,&d,d.rela,d.relasz,tls_id)||relocs(&im,&d,d.plt,d.pltsz,tls_id)){
    failure="unsupported symbol or relocation";
    goto done;
  }
  {
    /* musl runs dependency constructors before the application's init
     * array; the stub is the only one who can do it here. */
    extern int elf_dyn_object_count(void);
    extern int elf_dyn_object_init(int, uint64_t *, uint64_t *, uint64_t *);
    int objects = elf_dyn_object_count();
    /* Dependency constructors run before arch_enter(), which is what
     * normally registers the main thread's guest TP: register it now so x18
     * shadow accesses in constructors find their slot. */
    {
      extern void arch_register_tp(uintptr_t);
      extern uintptr_t g_guest_tp;
      if (g_guest_tp)
        arch_register_tp(g_guest_tp);
    }
    for (int oi = objects - 1; oi >= 0; oi--) {
      uint64_t init = 0, ia = 0, ic = 0;
      if (elf_dyn_object_init(oi, &init, &ia, &ic))
        continue;
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[CTOR] object %d init=%#llx array=%#llx count=%llu\n",
                oi, (unsigned long long)init, (unsigned long long)ia,
                (unsigned long long)ic);
      if (init) {
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[CTORCALL] object %d init=%#llx\n", oi,
                  (unsigned long long)init);
        ((void (*)(int, char **, char **))init)(0, NULL, NULL);
      }
      for (uint64_t k = 0; k < ic; k++) {
        uint64_t fn = 0;
        memcpy(&fn, (const void *)(uintptr_t)(ia + k * 8), 8);
        if (fn) {
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[CTORCALL] object %d array[%llu]=%#llx\n", oi,
                    (unsigned long long)k, (unsigned long long)fn);
          ((void (*)(void))fn)();
        }
      }
    }
  }
  uint64_t init=d.init?(uintptr_t)ptr(&im,d.init,1,PF_X):0;
  uint64_t fini=d.fini?(uintptr_t)ptr(&im,d.fini,1,PF_X):0;
  uint64_t ia=d.iasz?(uintptr_t)ptr(&im,d.ia,d.iasz,PF_R):0;
  uint64_t fa=d.fasz?(uintptr_t)ptr(&im,d.fa,d.fasz,PF_R):0;
  if((d.init&&!init)||(d.fini&&!fini)||(d.iasz&&!ia)||(d.fasz&&!fa)||
     (d.iasz%8)||(d.fasz%8)){
    failure="invalid init/fini array";
    goto done;
  }
  /* Array entries must refer to executable guest code after relocation. */
  uint64_t bias=(uintptr_t)base-lo;
  for(unsigned t=0;t<2;t++){
    uint64_t array=t?fa:ia,count=(t?d.fasz:d.iasz)/8;
    for(uint64_t i=0;i<count;i++){
      uint64_t addr;memcpy(&addr,(void *)(uintptr_t)(array+i*8),8);
      if(addr && !ptr(&im,addr-bias,1,PF_X)){
        failure="init/fini array entry is not executable";
        goto done;
      }
    }
  }
  eom_libc_set_startup(init,ia,d.iasz/8,fini,fa,d.fasz/8,
                       (char **)g_guest_envp);
  rc=0;
done:
  if(rc&&tls_id)eom_tls_module_remove(tls_id);
  free(im.ph);
  if(rc)fprintf(stderr,"[-] libc stub: cannot link this ELF (%s); install its Linux runtime or use a supported subset\n",failure);
  return rc;
}
