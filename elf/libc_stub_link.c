/* Minimal eager ELF linker for executables using the built-in libc bridge. */
#define _DARWIN_C_SOURCE
#include "libc_stub.h"
#include "dynload.h"
#include "elf.h"
#include "elfonmac.h"
#include "guest_paths.h"
#include <errno.h>
#include <sys/stat.h>

typedef struct {
  uint64_t sym, str, strsz, syment, rela, relasz, relaent, plt, pltsz, pltrel;
  uint64_t init, ia, iasz, fini, fa, fasz;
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
         !strcmp(s,"linux.so") || !strncmp(s,"libc.musl-",10) ||
         !strncmp(s,"ld-linux",8) || !strncmp(s,"ld-musl",7);
}
static int file_exists(const char *guest) {
  char host[EOM_PATH_CAP];
  const char *p=map_guest_path(guest,host,sizeof(host));
  struct stat st;
  return p && !stat(p,&st) && S_ISREG(st.st_mode);
}
static int library_elf_exists(const char *guest, uint16_t machine) {
  char host[EOM_PATH_CAP];
  const char *p=map_guest_path(guest,host,sizeof(host));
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
    machine==EM_AARCH64?"/usr/lib/aarch64-linux-gnu":"/usr/lib/x86_64-linux-gnu",NULL};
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
  if(interp && !file_exists(interp))return 1;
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
extern void eom_libc_set_startup(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);

static int relocs(const image_t *im,const dynamic_t *d,uint64_t va,uint64_t bytes){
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
        value=elf_dyn_resolve(str+s.st_name);
        if(!value)value=eom_libc_resolve(str+s.st_name);
        if(!value && ELF64_ST_BIND(s.st_info)!=STB_WEAK){
          fprintf(stderr,"[-] libc stub: unsupported symbol %s\n",str+s.st_name);
          return -1;
        }
      }
      if(arm||type==R_X86_64_64)value+=(uint64_t)r.r_addend;
    }else{
      fprintf(stderr,"[-] libc stub: unsupported relocation %u\n",type);
      return -1;
    }
    memcpy(slot,&value,8);
  }
  return 0;
}
int eom_libc_relocate(int fd,const void *header,void *base,uint64_t lo,uint64_t hi){
  image_t im={.eh=header,.base=base,.lo=lo,.hi=hi};
  if(phdrs(fd,im.eh,&im.ph))return -1;
  int rc=-1;
  dynamic_t d={.syment=sizeof(Elf64_Sym),.relaent=sizeof(Elf64_Rela)};
  const uint8_t *dyn=NULL;uint64_t dynsz=0;
  for(unsigned i=0;i<im.eh->e_phnum;i++){
    Elf64_Phdr *p=&im.ph[i];
    if(p->p_type==PT_TLS && p->p_memsz){fprintf(stderr,"[-] libc stub: ELF TLS is not supported\n");goto done;}
    if(p->p_type==PT_DYNAMIC){
      if(dyn||p->p_memsz%sizeof(Elf64_Dyn))goto done;
      dyn=ptr(&im,p->p_vaddr,p->p_memsz,PF_R);dynsz=p->p_memsz;
      if(!dyn)goto done;
    }
  }
  if(!dyn)goto done;
  int terminated=0;
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));uint64_t v=e.d_un.d_val;
    if(e.d_tag==DT_NULL){terminated=1;break;}
    switch(e.d_tag){
    case DT_SYMTAB:d.sym=v;break;case DT_STRTAB:d.str=v;break;
    case DT_STRSZ:d.strsz=v;break;case DT_SYMENT:d.syment=v;break;
    case DT_RELA:d.rela=v;break;case DT_RELASZ:d.relasz=v;break;
    case DT_RELAENT:d.relaent=v;break;case DT_JMPREL:d.plt=v;break;
    case DT_PLTRELSZ:d.pltsz=v;break;case DT_PLTREL:d.pltrel=v;break;
    case DT_INIT:d.init=v;break;case DT_INIT_ARRAY:d.ia=v;break;
    case DT_INIT_ARRAYSZ:d.iasz=v;break;case DT_FINI:d.fini=v;break;
    case DT_FINI_ARRAY:d.fa=v;break;case DT_FINI_ARRAYSZ:d.fasz=v;break;
    case DT_RELSZ:case DT_RELRSZ:case DT_PREINIT_ARRAYSZ:
      if(v)d.unsupported=1;break;
    }
  }
  if(!terminated||d.unsupported||d.relaent!=sizeof(Elf64_Rela)||
     (d.pltsz&&d.pltrel!=DT_RELA))goto done;
  const char *str=ptr(&im,d.str,d.strsz,PF_R);
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));
    if(e.d_tag==DT_NULL)break;
    if(e.d_tag!=DT_NEEDED)continue;
    uint64_t k=e.d_un.d_val;
    if(!str||k>=d.strsz||!memchr(str+k,0,d.strsz-k))goto done;
    const char *name=str+k;
    if(libc_name(name))continue;
    if(im.eh->e_machine==EM_X86_64 && !strchr(name,'/')){
      const char *dir=getenv("ELFONMAC_LIB_PATH");if(!dir)dir="/tmp/elfonmac_lib";
      char path[EOM_PATH_CAP];
      if(snprintf(path,sizeof(path),"%s/%s",dir,name)<(int)sizeof(path)&&!elf_dyn_load(path))continue;
    }
    fprintf(stderr,"[-] libc stub: unsupported dependency %s\n",name);goto done;
  }
  if(relocs(&im,&d,d.rela,d.relasz)||relocs(&im,&d,d.plt,d.pltsz))goto done;
  uint64_t init=d.init?(uintptr_t)ptr(&im,d.init,1,PF_X):0;
  uint64_t fini=d.fini?(uintptr_t)ptr(&im,d.fini,1,PF_X):0;
  uint64_t ia=d.iasz?(uintptr_t)ptr(&im,d.ia,d.iasz,PF_R):0;
  uint64_t fa=d.fasz?(uintptr_t)ptr(&im,d.fa,d.fasz,PF_R):0;
  if((d.init&&!init)||(d.fini&&!fini)||(d.iasz&&!ia)||(d.fasz&&!fa)||
     (d.iasz%8)||(d.fasz%8))goto done;
  /* Array entries must refer to executable guest code after relocation. */
  uint64_t bias=(uintptr_t)base-lo;
  for(unsigned t=0;t<2;t++){
    uint64_t array=t?fa:ia,count=(t?d.fasz:d.iasz)/8;
    for(uint64_t i=0;i<count;i++){
      uint64_t addr;memcpy(&addr,(void *)(uintptr_t)(array+i*8),8);
      if(addr && !ptr(&im,addr-bias,1,PF_X))goto done;
    }
  }
  eom_libc_set_startup(init,ia,d.iasz/8,fini,fa,d.fasz/8);
  rc=0;
done:
  free(im.ph);
  if(rc)fprintf(stderr,"[-] libc stub: cannot link this ELF; install its Linux runtime or use a supported subset\n");
  return rc;
}
 || n+1>=cap)return -1;
      out[n++]=*p++;
    }
  }
  if(!n){if(cap<2)return -1;out[n++]='.';}
  out[n]=0;return 0;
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
  if (name[0]=='/') return file_exists(name);
  const char *dirs[]={"/lib","/lib64","/usr/lib","/usr/lib64","/usr/local/lib",
    machine==EM_AARCH64?"/lib/aarch64-linux-gnu":"/lib/x86_64-linux-gnu",
    machine==EM_AARCH64?"/usr/lib/aarch64-linux-gnu":"/usr/lib/x86_64-linux-gnu",NULL};
  for(unsigned i=0;dirs[i];i++)
    if(snprintf(path,sizeof(path),"%s/%s",dirs[i],name)<(int)sizeof(path)&&library_elf_exists(path,machine))return 1;
  const char *origins[]={interp,elf_path,NULL};
  for(unsigned i=0;i<2;i++){
    const char *p=origins[i]; if(!p)continue;
    const char *slash=strrchr(p,'/'); if(!slash)continue;
    if(snprintf(path,sizeof(path),"%.*s/%s",(int)(slash-p),p,name)<(int)sizeof(path)&&library_elf_exists(path,machine))return 1;
  }
  const char *env=getenv("LD_LIBRARY_PATH");
  if(env){
    char *copy=strdup(env); if(!copy)return 0;
    char *save=NULL;
    for(char *p=strtok_r(copy,":",&save);p;p=strtok_r(NULL,":",&save)){
      if(snprintf(path,sizeof(path),"%s/%s",p,name)<(int)sizeof(path)&&file_exists(path)){free(copy);return 1;}
    }
    free(copy);
  }
  return 0;
}

/* Return 1 for an explicitly forced stub or a missing loader/libc; 0 for
 * static or native dynamic guests. RPATH/RUNPATH are deliberately left
 * to native ld.so when present (avoid overriding its search policy). */
int eom_libc_missing(int fd,const void *header,const char *interp,const char *elf_path){
  const Elf64_Ehdr *eh=header;
  const char *mode=getenv("ELFONMAC_LIBC_STUB");
  if(mode && !strcmp(mode,"0"))return 0;
  if(interp && !file_exists(interp))return 1;
  Elf64_Phdr *ph=NULL; if(phdrs(fd,eh,&ph))return 0;
  int use=0;
  for(unsigned i=0;i<eh->e_phnum;i++){
    if(ph[i].p_type!=PT_DYNAMIC || ph[i].p_filesz>16*1024*1024 ||
       ph[i].p_filesz%sizeof(Elf64_Dyn))continue;
    size_t n=ph[i].p_filesz/sizeof(Elf64_Dyn);
    Elf64_Dyn *d=malloc(ph[i].p_filesz);
    if(!d)break;
    if(pread(fd,d,ph[i].p_filesz,ph[i].p_offset)!=(ssize_t)ph[i].p_filesz){free(d);break;}
    uint64_t str=0,sz=0,off=0; int custom=0,needed=0;
    for(size_t j=0;j<n&&d[j].d_tag!=DT_NULL;j++){
      if(d[j].d_tag==DT_STRTAB)str=d[j].d_un.d_ptr;
      if(d[j].d_tag==DT_STRSZ)sz=d[j].d_un.d_val;
      if(d[j].d_tag==DT_RPATH||d[j].d_tag==DT_RUNPATH)custom=1;
      if(d[j].d_tag==DT_NEEDED)needed=1;
    }
    if(mode && !strcmp(mode,"1") && (interp||needed))use=1;
    if(str && sz && sz<=16*1024*1024 && !file_offset(eh,ph,str,sz,&off)){
      char *strings=malloc(sz);
      if(strings && pread(fd,strings,sz,off)==(ssize_t)sz){
        for(size_t j=0;j<n&&d[j].d_tag!=DT_NULL;j++)if(d[j].d_tag==DT_NEEDED){
          uint64_t k=d[j].d_un.d_val;
          if(k>=sz||!memchr(strings+k,0,sz-k))continue;
          if(libc_name(strings+k) && (!interp || (!custom && !library_exists(strings+k,interp,elf_path,eh->e_machine))))use=1;
        }
      }
      free(strings);
    }
    free(d);break;
  }
  free(ph);return use;
}
extern void eom_libc_set_startup(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);

static int relocs(const image_t *im,const dynamic_t *d,uint64_t va,uint64_t bytes){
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
        value=elf_dyn_resolve(str+s.st_name);
        if(!value)value=eom_libc_resolve(str+s.st_name);
        if(!value && ELF64_ST_BIND(s.st_info)!=STB_WEAK){
          fprintf(stderr,"[-] libc stub: unsupported symbol %s\n",str+s.st_name);
          return -1;
        }
      }
      if(arm||type==R_X86_64_64)value+=(uint64_t)r.r_addend;
    }else{
      fprintf(stderr,"[-] libc stub: unsupported relocation %u\n",type);
      return -1;
    }
    memcpy(slot,&value,8);
  }
  return 0;
}
int eom_libc_relocate(int fd,const void *header,void *base,uint64_t lo,uint64_t hi){
  image_t im={.eh=header,.base=base,.lo=lo,.hi=hi};
  if(phdrs(fd,im.eh,&im.ph))return -1;
  int rc=-1;
  dynamic_t d={.syment=sizeof(Elf64_Sym),.relaent=sizeof(Elf64_Rela)};
  const uint8_t *dyn=NULL;uint64_t dynsz=0;
  for(unsigned i=0;i<im.eh->e_phnum;i++){
    Elf64_Phdr *p=&im.ph[i];
    if(p->p_type==PT_TLS && p->p_memsz){fprintf(stderr,"[-] libc stub: ELF TLS is not supported\n");goto done;}
    if(p->p_type==PT_DYNAMIC){
      if(dyn||p->p_memsz%sizeof(Elf64_Dyn))goto done;
      dyn=ptr(&im,p->p_vaddr,p->p_memsz,PF_R);dynsz=p->p_memsz;
      if(!dyn)goto done;
    }
  }
  if(!dyn)goto done;
  int terminated=0;
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));uint64_t v=e.d_un.d_val;
    if(e.d_tag==DT_NULL){terminated=1;break;}
    switch(e.d_tag){
    case DT_SYMTAB:d.sym=v;break;case DT_STRTAB:d.str=v;break;
    case DT_STRSZ:d.strsz=v;break;case DT_SYMENT:d.syment=v;break;
    case DT_RELA:d.rela=v;break;case DT_RELASZ:d.relasz=v;break;
    case DT_RELAENT:d.relaent=v;break;case DT_JMPREL:d.plt=v;break;
    case DT_PLTRELSZ:d.pltsz=v;break;case DT_PLTREL:d.pltrel=v;break;
    case DT_INIT:d.init=v;break;case DT_INIT_ARRAY:d.ia=v;break;
    case DT_INIT_ARRAYSZ:d.iasz=v;break;case DT_FINI:d.fini=v;break;
    case DT_FINI_ARRAY:d.fa=v;break;case DT_FINI_ARRAYSZ:d.fasz=v;break;
    case DT_RELSZ:case DT_RELRSZ:case DT_PREINIT_ARRAYSZ:
      if(v)d.unsupported=1;break;
    }
  }
  if(!terminated||d.unsupported||d.relaent!=sizeof(Elf64_Rela)||
     (d.pltsz&&d.pltrel!=DT_RELA))goto done;
  const char *str=ptr(&im,d.str,d.strsz,PF_R);
  for(uint64_t off=0;off<dynsz;off+=sizeof(Elf64_Dyn)){
    Elf64_Dyn e;memcpy(&e,dyn+off,sizeof(e));
    if(e.d_tag==DT_NULL)break;
    if(e.d_tag!=DT_NEEDED)continue;
    uint64_t k=e.d_un.d_val;
    if(!str||k>=d.strsz||!memchr(str+k,0,d.strsz-k))goto done;
    const char *name=str+k;
    if(libc_name(name))continue;
    if(im.eh->e_machine==EM_X86_64 && !strchr(name,'/')){
      const char *dir=getenv("ELFONMAC_LIB_PATH");if(!dir)dir="/tmp/elfonmac_lib";
      char path[EOM_PATH_CAP];
      if(snprintf(path,sizeof(path),"%s/%s",dir,name)<(int)sizeof(path)&&!elf_dyn_load(path))continue;
    }
    fprintf(stderr,"[-] libc stub: unsupported dependency %s\n",name);goto done;
  }
  if(relocs(&im,&d,d.rela,d.relasz)||relocs(&im,&d,d.plt,d.pltsz))goto done;
  uint64_t init=d.init?(uintptr_t)ptr(&im,d.init,1,PF_X):0;
  uint64_t fini=d.fini?(uintptr_t)ptr(&im,d.fini,1,PF_X):0;
  uint64_t ia=d.iasz?(uintptr_t)ptr(&im,d.ia,d.iasz,PF_R):0;
  uint64_t fa=d.fasz?(uintptr_t)ptr(&im,d.fa,d.fasz,PF_R):0;
  if((d.init&&!init)||(d.fini&&!fini)||(d.iasz&&!ia)||(d.fasz&&!fa)||
     (d.iasz%8)||(d.fasz%8))goto done;
  /* Array entries must refer to executable guest code after relocation. */
  uint64_t bias=(uintptr_t)base-lo;
  for(unsigned t=0;t<2;t++){
    uint64_t array=t?fa:ia,count=(t?d.fasz:d.iasz)/8;
    for(uint64_t i=0;i<count;i++){
      uint64_t addr;memcpy(&addr,(void *)(uintptr_t)(array+i*8),8);
      if(addr && !ptr(&im,addr-bias,1,PF_X))goto done;
    }
  }
  eom_libc_set_startup(init,ia,d.iasz/8,fini,fa,d.fasz/8);
  rc=0;
done:
  free(im.ph);
  if(rc)fprintf(stderr,"[-] libc stub: cannot link this ELF; install its Linux runtime or use a supported subset\n");
  return rc;
}
