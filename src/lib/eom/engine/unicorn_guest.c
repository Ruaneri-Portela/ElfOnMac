/* Translated ELF i386/PPC/PPC64 kernel-style bootstrap. Guest addresses
 * remain separate from host pointers; the optional explicit root provides
 * read-only files, not a full Linux VFS or security sandbox. */
#include "eom/unicorn_guest.h"
#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/fex_backend.h"
#include "eom/translated_elf.h"
#include "eom/translated_stat.h"
#include "eom/i386_tls.h"
#ifdef __linux__
#include <sys/sysmacros.h>
#endif
#include "eom/guest_paths.h"
#include "mrc/initial_stack.h"
#include "mrc/range_map.h"
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef EOM_UNICORN
#include <unicorn/unicorn.h>
#include <unicorn/ppc.h>
#include <unicorn/x86.h>
#endif
#define LIMIT UINT64_C(0x100000000)
#define STACK UINT64_C(0x70000000)
#define STACK_SIZE UINT64_C(0x800000)
#define MAX_IMAGE UINT64_C(0x10000000)
#define GP UINT64_C(4096)
#define REGION_MAX 128
#define FD_MAX 64
#define TAG_IMAGE 1u
#define TAG_STACK 2u
#define TAG_HEAP 3u
#define TAG_MMAP 4u
#define TAG_INTERP 5u
typedef struct {
  uint8_t *window;
  mrc_range_map_t map;
  uint64_t heap_base, heap_end, heap_limit;
  int fds[FD_MAX];
  unsigned char fd_kind[FD_MAX]; /* 0 inherited, 1 root regular, 2 root dir */
  unsigned char fd_cloexec[FD_MAX];
  const char *execfn;
#ifdef EOM_UNICORN
  uc_engine *uc;
  uint32_t tls_desc[3][3]; /* base, limit, user_desc flags */
  unsigned char tls_used[3];
  uint64_t gdt;
#endif
  uint64_t entry, lo, hi, sp, toc, limit, stack;
  uint64_t elf_entry, phdr, phent, phnum, auxv[40];
  uint64_t interp_bias, interp_lo, interp_hi;
  int elf2;
  const char *root;
  size_t aux_count;
  int machine, wide, big, exited, code, pending, failed;
  uint64_t next;
  uint64_t syscall_number, syscall_args[6];
} guest_t;
static uint64_t get(const uint8_t *p, unsigned n, int be) {
  uint64_t v=0; for(unsigned i=0;i<n;i++) v=(v<<8)|p[be?i:n-1-i]; return v;
}
static void put(uint8_t *p, uint64_t v, unsigned n, int be) {
  for(unsigned i=0;i<n;i++) p[be?n-1-i:i]=(uint8_t)(v>>(8*i));
}
/* Resolve only under an explicitly selected root. The native EOM path
 * resolver handles guest absolute symlinks and dot components. */
static int root_contains(const char *root,const char *host){
  size_t n=strlen(root);
  return !strcmp(root,"/")?host[0]=='/':!strncmp(root,host,n)&&(!host[n]||host[n]=='/');
}
static int root_path(const char *root,const char *path,char out[EOM_PATH_CAP]){
  if(!root||!*root){
    if(strlen(path)>=EOM_PATH_CAP){errno=ENAMETOOLONG;return -1;}
    strcpy(out,path);return 0;
  }
  char absolute[EOM_PATH_CAP];
  if(path[0]!='/'){
    int n=snprintf(absolute,sizeof(absolute),"/%s",path);
    if(n<0||n>=(int)sizeof(absolute)){errno=ENAMETOOLONG;return -1;}
    path=absolute;
  }
  if(eom_path_map(root,NULL,AT_FDCWD,path,1,out,EOM_PATH_CAP))return -1;
  if(!root_contains(root,out)){errno=EACCES;return -1;}
  return 0;
}
int eom_emulated_guest_is_i386_root(const char *path,const char *root){
  char host[EOM_PATH_CAP];
  char *real=root?realpath(root,NULL):NULL;
  if(root&&!real)return 0;
  int bad=root_path(real,path,host);free(real);
  if(bad)return 0;
  uint8_t h[20];int fd=open(host,O_RDONLY|O_NONBLOCK);if(fd<0)return 0;
  ssize_t n=read(fd,h,sizeof(h));close(fd);
  return n==sizeof(h)&&!memcmp(h,"\177ELF",4)&&h[4]==1&&h[5]==1&&get(h+18,2,0)==EM_386;
}
int eom_emulated_guest_is_i386(const char *path){return eom_emulated_guest_is_i386_root(path,NULL);}
static int allowed(guest_t *g,uint64_t p,uint64_t n,unsigned prot){
  return mrc_range_check(&g->map,p,n,prot);
}
static int add(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,unsigned tag){
  if(hi>g->limit)return -1;
  return mrc_range_insert(&g->map,(mrc_range_t){lo,hi,prot,tag});
}
static uint8_t *read_image(const char *root,const char *path,size_t *size){
  char host[EOM_PATH_CAP];if(root_path(root,path,host))return NULL;
  int fd=open(host,O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0)return NULL;
  struct stat st;
  if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<52||st.st_size>MAX_IMAGE){close(fd);errno=ENOEXEC;return NULL;}
  *size=(size_t)st.st_size;uint8_t *data=malloc(*size);
  if(!data){close(fd);return NULL;}
  size_t pos=0;
  while(pos<*size){
    ssize_t n=read(fd,data+pos,*size-pos);
    if(n<0&&errno==EINTR)continue;
    if(n<=0){free(data);close(fd);errno=ENOEXEC;return NULL;}
    pos+=(size_t)n;
  }
  close(fd);return data;
}
/* Shared boundary pages are coalesced with the union of guest permissions.
 * Different objects cannot overlap, even if their permissions match. */
static int image_page_add(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,unsigned tag){
  mrc_range_map_t before=g->map;uint64_t at=lo;
  for(size_t i=0;i<before.count&&at<hi;i++){
    mrc_range_t r=before.ranges[i];if(r.hi<=at)continue;if(r.lo>=hi)break;
    if(r.lo>at){if(add(g,at,r.lo,prot,tag))return -1;at=r.lo;}
    if(r.tag!=tag)return -1;
    uint64_t end=r.hi<hi?r.hi:hi;
    if(mrc_range_edit(&g->map,at,end,r.prot|prot,0))return -1;
    at=end;
  }
  return at<hi?add(g,at,hi,prot,tag):0;
}
static int plan_image(guest_t *g,const eom_telf *e,uint64_t bias,unsigned tag){
  if(e->hi-e->lo>MAX_IMAGE||bias>g->stack||e->hi>g->stack-bias||
     e->lo+bias<GP||(bias&(e->align-1)))return -1;
  for(size_t i=0;i<e->count;i++){
    const eom_telf_segment *s=&e->seg[i];
    uint64_t lo=(s->vaddr+bias)&~(GP-1),hi=(s->vaddr+bias+s->memsz+GP-1)&~(GP-1);
    if(image_page_add(g,lo,hi,s->flags,tag))return -1;
  }
  return 0;
}
static void copy_image(guest_t *g,const eom_telf *e,uint64_t bias,const uint8_t *d){
  /* The kernel maps the first file page including its prefix. Never
   * overwrite another segment's initialized bytes with later prefixes. */
  for(size_t i=0;i<e->count;i++){
    const eom_telf_segment *s=&e->seg[i];
    if(s->filesz&&(s->vaddr&~(GP-1))==e->lo){
      uint64_t prefix=s->vaddr&(GP-1);
      if(prefix)memcpy(g->window+bias+s->vaddr-prefix,d+s->offset-prefix,prefix);
    }
  }
  for(size_t i=0;i<e->count;i++){
    const eom_telf_segment *s=&e->seg[i];
    if(s->filesz)memcpy(g->window+bias+s->vaddr,d+s->offset,s->filesz);
  }
}
static int select_entry(guest_t *g,const eom_telf *e,uint64_t bias){
  g->entry=e->entry+bias;g->elf2=e->wide&&e->abi==2;g->toc=0;
  if(e->wide&&!g->elf2){
    if(!allowed(g,g->entry,16,PF_R))return -1;
    uint64_t pc=get(g->window+g->entry,8,1),toc=get(g->window+g->entry+8,8,1);
    if(pc>UINT64_MAX-bias||toc>UINT64_MAX-bias)return -1;
    g->entry=pc+bias;g->toc=toc+bias;
  }
  return allowed(g,g->entry,1,PF_X)?0:-1;
}
static int load(guest_t *g,const uint8_t *d,size_t n,int fex){
  eom_telf e,interp;uint8_t *id=NULL;int rc=-1;size_t in=0;
  if(eom_telf_parse(d,n,&e))return -1;
  if(fex&&(e.pie||e.dynamic||e.interp[0])){fprintf(stderr,"eom: dynamic ELF currently requires Unicorn\n");return -1;}
  g->wide=e.wide;g->big=e.big;g->machine=e.machine;
  g->limit=e.wide?UINT64_C(0x800000000):LIMIT;
  g->stack=e.wide?UINT64_C(0x700000000):STACK;
  uint64_t bias=0,ibias=0;
  if(e.pie){
    uint64_t want=e.wide?UINT64_C(0x100000000):UINT64_C(0x10000000);
    if(e.align>MAX_IMAGE)return -1;
    bias=(want+e.align-1)&~(e.align-1);
  }
  if(plan_image(g,&e,bias,TAG_IMAGE))return -1;
  g->lo=e.lo+bias;g->hi=e.hi+bias;g->elf_entry=e.entry+bias;
  g->phdr=e.phdr?e.phdr+bias:0;g->phent=e.phent;g->phnum=e.phnum;
  if(e.interp[0]){
    if(!g->root){fprintf(stderr,"eom: PT_INTERP requires an explicit --root\n");goto done;}
    id=read_image(g->root,e.interp,&in);
    if(!id||eom_telf_parse(id,in,&interp)||interp.interp[0]||!interp.pie||
       interp.machine!=e.machine||interp.big!=e.big||interp.wide!=e.wide||
       (e.wide&&((e.abi==2)!=(interp.abi==2)))||interp.align>MAX_IMAGE||
       interp.hi-interp.lo>MAX_IMAGE||interp.hi>g->stack-GP){
      fprintf(stderr,"eom: missing or incompatible interpreter %s\n",e.interp);goto done;
    }
    ibias=(g->stack-GP-interp.hi)&~(interp.align-1);
    if(plan_image(g,&interp,ibias,TAG_INTERP))goto done;
    g->interp_bias=ibias;g->interp_lo=interp.lo+ibias;g->interp_hi=interp.hi+ibias;
  }
  if(add(g,g->stack,g->stack+STACK_SIZE,PF_R|PF_W,TAG_STACK))goto done;
  g->heap_base=g->heap_end=g->hi;
  uint64_t ceiling=g->stack;
  if(g->interp_lo>g->hi&&g->interp_lo<ceiling)ceiling=g->interp_lo;
  g->heap_limit=ceiling-g->hi>MAX_IMAGE?g->hi+MAX_IMAGE:ceiling;
  long hp=sysconf(_SC_PAGESIZE);
  if(hp<4096||((uint64_t)hp&((uint64_t)hp-1)))goto done;
  uint64_t align=LIMIT,reserve=g->limit+align;
  void *raw=mmap(NULL,reserve,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
  if(raw==MAP_FAILED)goto done;
  uintptr_t aligned=((uintptr_t)raw+align-1)&~(uintptr_t)(align-1);
  size_t prefix=aligned-(uintptr_t)raw,suffix=reserve-prefix-g->limit;
  if(prefix)munmap(raw,prefix);
  if(suffix)munmap((void*)(aligned+g->limit),suffix);
  g->window=(uint8_t*)aligned;
  for(size_t i=0;i<g->map.count;i++){
    uint64_t lo=g->map.ranges[i].lo&~((uint64_t)hp-1),hi=(g->map.ranges[i].hi+hp-1)&~((uint64_t)hp-1);
    if(mprotect(g->window+lo,hi-lo,PROT_READ|PROT_WRITE))goto done;
  }
  copy_image(g,&e,bias,d);
  if(id)copy_image(g,&interp,ibias,id);
  rc=select_entry(g,id?&interp:&e,id?ibias:bias);
done:free(id);return rc;
}
static int guest_fd(guest_t *g,uint64_t fd) {
  return fd<FD_MAX?g->fds[fd]:-1;
}
static int duplicate_fd(guest_t *g,int source,int target,unsigned kind) {
  if(target<0){for(target=0;target<FD_MAX&&g->fds[target]>=0;target++);}
  if(target>=FD_MAX)return -24; /* EMFILE */
  int fd=dup(source);if(fd<0)return -to_linux_errno(errno);
  if(g->fds[target]>=0)close(g->fds[target]);
  g->fds[target]=fd;g->fd_kind[target]=(unsigned char)kind;g->fd_cloexec[target]=0;return target;
}
static int copy_guest(void *ctx, uint64_t addr, const void *buf, size_t len) {
  guest_t *g=ctx;
  if(!len)return 0;
  if(!allowed(g,addr,len,PF_W))return -1;
  memcpy(g->window+addr,buf,len);return 0;
}
static int guest_string(guest_t *g,uint64_t addr,char out[EOM_PATH_CAP]){
  for(size_t i=0;i<EOM_PATH_CAP;i++){
    if(addr>UINT64_MAX-i||!allowed(g,addr+i,1,PF_R))return 14;
    out[i]=(char)g->window[addr+i];if(!out[i])return 0;
  }
  return 36;
}
static int resolve_guest(guest_t *g,int dir,const char *path,int follow,char out[EOM_PATH_CAP]){
  if(!g->root)return 13;
  if(!*path)return 2;
  if(*path=='/'||dir==-100){
    char absolute[EOM_PATH_CAP];
    if(*path!='/'){
      int n=snprintf(absolute,sizeof(absolute),"/%s",path);
      if(n<0||n>=(int)sizeof(absolute))return 36;
      path=absolute;
    }
    if(eom_path_map(g->root,NULL,AT_FDCWD,path,follow,out,EOM_PATH_CAP))return to_linux_errno(errno);
  }else{
    if(dir<0||dir>=FD_MAX||g->fds[dir]<0)return 9;
    if(g->fd_kind[dir]!=2)return 20;
    if(eom_path_map(g->root,NULL,g->fds[dir],path,follow,out,EOM_PATH_CAP))return to_linux_errno(errno);
  }
  return root_contains(g->root,out)?0:13;
}
static void open_guest(guest_t *g,int dir,uint64_t addr,uint64_t flags,eom_fex_syscall_result_t *out){
  char path[EOM_PATH_CAP],host[EOM_PATH_CAP];int err=guest_string(g,addr,path);
  unsigned directory=g->big?0x4000:0x10000,nofollow=g->big?0x8000:0x20000,large=g->big?0x10000:0x8000;
  uint64_t mask=directory|nofollow|large|0x80000u|0x800u|0x100u;
  if(err){out->error=err;return;}
  if(flags&~mask){out->error=(flags&3)?30:22;return;}
  if((err=resolve_guest(g,dir,path,!(flags&nofollow),host))){out->error=err;return;}
  /* Only regular files and directories from the chosen root. Do not
   * expose devices, sockets, FIFOs or inherited host descriptors. */
  struct stat st;
  if(lstat(host,&st)){out->error=to_linux_errno(errno);return;}
  if(S_ISLNK(st.st_mode)){out->error=40;return;}
  if(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode)){out->error=13;return;}
  int slot;for(slot=0;slot<FD_MAX&&g->fds[slot]>=0;slot++);
  if(slot==FD_MAX){out->error=24;return;}
  int fd=open(host,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW|((flags&directory)?O_DIRECTORY:0));
  if(fd<0){out->error=to_linux_errno(errno);return;}
  if(fstat(fd,&st)){out->error=to_linux_errno(errno);close(fd);return;}
  if(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode)){close(fd);out->error=13;return;}
  g->fds[slot]=fd;g->fd_kind[slot]=S_ISDIR(st.st_mode)?2:1;
  g->fd_cloexec[slot]=!!(flags&0x80000);out->value=slot;
}
static void stat_guest(guest_t *g,int dir,uint64_t addr,uint64_t flags,uint64_t dst,int kind,eom_fex_syscall_result_t *out){
  struct stat st;int rc;
  if(flags&~UINT64_C(0x7900)){out->error=22;return;}
  if(!addr){
    int fd=dir>=0?guest_fd(g,(uint64_t)dir):-1;
    if(fd<0){out->error=9;return;}rc=fstat(fd,&st);
  }else{
    char path[EOM_PATH_CAP],host[EOM_PATH_CAP];int err=guest_string(g,addr,path);
    if(err){out->error=err;return;}
    if(!*path&&(flags&0x1000)){
      int fd=dir>=0?guest_fd(g,(uint64_t)dir):-1;
      if(fd<0){out->error=9;return;}rc=fstat(fd,&st);
    }else{
      err=resolve_guest(g,dir,path,!(flags&0x100),host);
      if(err){out->error=err;return;}
      rc=(flags&0x100)?lstat(host,&st):stat(host,&st);
    }
  }
  if(rc){out->error=to_linux_errno(errno);return;}
  eom_tstat w={.ino=st.st_ino,.size=st.st_size,.blocks=st.st_blocks,
    .dev_major=major(st.st_dev),.dev_minor=minor(st.st_dev),
    .rdev_major=major(st.st_rdev),.rdev_minor=minor(st.st_rdev),
    .mode=st.st_mode,.nlink=st.st_nlink,.uid=st.st_uid,.gid=st.st_gid,.blksize=st.st_blksize};
#ifdef __APPLE__
  struct timespec ts[]={st.st_atimespec,st.st_mtimespec,st.st_ctimespec};
#else
  struct timespec ts[]={st.st_atim,st.st_mtim,st.st_ctim};
#endif
  for(unsigned i=0;i<3;i++){w.sec[i]=ts[i].tv_sec;w.nsec[i]=(uint32_t)ts[i].tv_nsec;}
  uint8_t buf[256];size_t n=eom_tstat_encode(buf,&w,g->wide?EOM_TSTAT_PPC64:g->big?EOM_TSTAT_PPC32:EOM_TSTAT_I386,kind);
  if(!n)out->error=75;else if(copy_guest(g,dst,buf,n))out->error=14;
}
static void readlink_guest(guest_t *g,int dir,uint64_t addr,uint64_t dst,uint64_t len,eom_fex_syscall_result_t *out){
  char path[EOM_PATH_CAP],host[EOM_PATH_CAP],buf[EOM_PATH_CAP];int err=guest_string(g,addr,path);
  if(err){out->error=err;return;}
  if(!len){out->error=22;return;}
  size_t cap=len>sizeof(buf)?sizeof(buf):(size_t)len;ssize_t n;
  if(g->root&&!strcmp(path,"/proc/self/exe")){
    n=(ssize_t)strlen(g->execfn);if((size_t)n>cap)n=(ssize_t)cap;memcpy(buf,g->execfn,(size_t)n);
  }else{
    err=resolve_guest(g,dir,path,0,host);
    if(err){out->error=err;return;}
    n=readlink(host,buf,cap);
  }
  if(n<0)out->error=to_linux_errno(errno);
  else if(copy_guest(g,dst,buf,(size_t)n))out->error=14;
  else out->value=(uint64_t)n;
}
static uint64_t prepare_auxv(guest_t *g,const char *execfn) {
  size_t n=strlen(execfn)+1;
  if(n>EOM_PATH_CAP)return 0;
  uint64_t name=g->stack+STACK_SIZE-64-n;
  memcpy(g->window+name,execfn,n);
  uint64_t random=(name-16)&~UINT64_C(15);
  arc4random_buf(g->window+random,16);
  size_t k=0;
#define AUX(a,b) do {g->auxv[k++]=(a);g->auxv[k++]=(b);} while(0)
  if(g->phdr){AUX(3,g->phdr);AUX(4,g->phent);AUX(5,g->phnum);}
  AUX(6,GP);AUX(7,g->interp_bias);AUX(9,g->elf_entry);
  AUX(11,getuid());AUX(12,geteuid());AUX(13,getgid());AUX(14,getegid());
  AUX(23,0);AUX(25,random);AUX(31,name);AUX(0,0);
#undef AUX
  g->aux_count=k;
  return random;
}
/* Marshal Linux iovec according to guest pointer size and byte order;
 * never pass guest structs directly to Darwin. */
static void vector_io(guest_t *g,uint64_t n,const uint64_t args[6],eom_fex_syscall_result_t *out) {
  unsigned width=g->wide?8:4;
  int fd=guest_fd(g,args[0]);if(fd<0){out->error=9;return;}
  if(args[2]>1024){out->error=22;return;}
  size_t count=(size_t)args[2];
  if(!count)return;
  if(!allowed(g,args[1],count*2*width,PF_R)){out->error=14;return;}
  struct iovec *iov=calloc(count,sizeof(*iov));
  if(!iov){out->error=12;return;}
  uint64_t total=0;
  for(size_t i=0;i<count;i++){
    const uint8_t *p=g->window+args[1]+i*2*width;
    uint64_t addr=get(p,width,g->big),len=get(p+width,width,g->big);
    if(len>MAX_IMAGE-total){out->error=22;goto done;}
    if(len&&!allowed(g,addr,len,n==145?PF_W:PF_R)){out->error=14;goto done;}
    iov[i].iov_base=len?g->window+addr:NULL; iov[i].iov_len=(size_t)len;total+=len;
  }
  ssize_t rc=n==145?readv(fd,iov,(int)count):writev(fd,iov,(int)count);
  if(rc<0)out->error=to_linux_errno(errno);else out->value=(uint64_t)rc;
done: free(iov);
}
static void time_words(guest_t *g,uint64_t addr,int64_t sec,int64_t sub,
                       unsigned width,eom_fex_syscall_result_t *out) {
  uint8_t buf[16];
  if(width==4&&(sec<INT32_MIN||sec>INT32_MAX)){out->error=75;return;}
  put(buf,(uint64_t)sec,width,g->big);put(buf+width,(uint64_t)sub,width,g->big);
  if(copy_guest(g,addr,buf,2*width))out->error=14;
}
#ifdef EOM_UNICORN
/* Keep the GDT outside the guest mmap arena. Accessed bits are preset,
 * so loading a selector does not require guest write access to the table. */
static int setup_i386_gdt(guest_t *g){
  g->gdt=g->stack+STACK_SIZE+GP;
  uc_x86_mmr gdtr={.base=g->gdt,.limit=9*8-1};
  return uc_mem_map(g->uc,g->gdt,GP,UC_PROT_READ)!=UC_ERR_OK||
         uc_reg_write(g->uc,UC_X86_REG_GDTR,&gdtr)!=UC_ERR_OK;
}
static void tls_guest(guest_t *g,uint64_t n,uint64_t addr,eom_fex_syscall_result_t *out){
  if(!allowed(g,addr,n==243?16:4,PF_R)||!allowed(g,addr,16,PF_W)){out->error=14;return;}
  uint32_t index=(uint32_t)get(g->window+addr,4,0);
  if(n==244){
    if(index<6||index>8){out->error=22;return;}
    unsigned i=index-6;uint8_t data[16]={0};put(data,index,4,0);
    for(unsigned j=0;j<3;j++)put(data+4+4*j,g->tls_used[i]?g->tls_desc[i][j]:(j==2?0x28u:0u),4,0);
    if(copy_guest(g,addr,data,sizeof(data)))out->error=14;
    return;
  }
  if(index==UINT32_MAX){
    for(index=6;index<=8&&g->tls_used[index-6];index++);
    if(index>8){out->error=3;return;}
  }
  if(index<6||index>8){out->error=22;return;}
  uint32_t base=(uint32_t)get(g->window+addr+4,4,0);
  uint32_t limit=(uint32_t)get(g->window+addr+8,4,0);
  uint32_t flags=(uint32_t)get(g->window+addr+12,4,0);
  uint64_t desc=0;
  if(eom_i386_tls_descriptor(base,limit,flags,&desc)){out->error=22;return;}
  uint8_t data[8];put(data,desc,8,0);
  if(uc_mem_write(g->uc,g->gdt+8*index,data,8)!=UC_ERR_OK){g->failed=1;out->error=5;return;}
  unsigned i=index-6;g->tls_used[i]=desc!=0;
  g->tls_desc[i][0]=base;g->tls_desc[i][1]=limit;g->tls_desc[i][2]=flags;
  put(data,index,4,0);
  if(copy_guest(g,addr,data,4)){g->failed=1;out->error=14;}
}
static unsigned uc_prot(unsigned prot) {
  return (prot&PF_R?UC_PROT_READ:0)|(prot&PF_W?UC_PROT_WRITE:0)|(prot&PF_X?UC_PROT_EXEC:0);
}
static unsigned linux_prot(uint64_t p) {
  return (p&1?PF_R:0)|(p&2?PF_W:0)|(p&4?PF_X:0);
}
static uint64_t dynamic_bytes(guest_t *g) {
  uint64_t n=0;for(size_t i=0;i<g->map.count;i++){
    mrc_range_t r=g->map.ranges[i];if(r.tag==TAG_HEAP||r.tag==TAG_MMAP)n+=r.hi-r.lo;
  }return n;
}
/* Host backing stays reserved. Unicorn owns guest-page permissions even on
 * 16 KiB hosts. Zero every newly mapped byte, including after unmap/remap. */
static int vm_map(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,unsigned tag,const uint8_t *data) {
  if(hi<=lo||hi>g->stack||hi-lo>MAX_IMAGE-dynamic_bytes(g))return 12;
  mrc_range_map_t next=g->map;
  if(mrc_range_insert(&next,(mrc_range_t){lo,hi,prot,tag}))return 12;
  uint64_t hp=(uint64_t)sysconf(_SC_PAGESIZE);
  uint64_t start=lo&~(hp-1),end=(hi+hp-1)&~(hp-1);
  if(mprotect(g->window+start,end-start,PROT_READ|PROT_WRITE))return to_linux_errno(errno);
  if(data)memcpy(g->window+lo,data,hi-lo);else memset(g->window+lo,0,hi-lo);
  if(uc_mem_map_ptr(g->uc,lo,hi-lo,uc_prot(prot),g->window+lo)!=UC_ERR_OK)return 12;
  g->map=next;return 0;
}
static int vm_edit(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,int remove) {
  mrc_range_map_t next=g->map;
  if(!remove&&!allowed(g,lo,hi-lo,0))return 12;
  if(mrc_range_edit(&next,lo,hi,prot,remove))return 12;
  /* Intersect each mapped interval: Unicorn unmap must not cross holes.
   * On a backend failure stop the guest instead of continuing with
   * inconsistent mapping metadata. */
  for(size_t i=0;i<g->map.count;i++){
    mrc_range_t r=g->map.ranges[i];
    uint64_t a=r.lo>lo?r.lo:lo,b=r.hi<hi?r.hi:hi;
    if(a>=b)continue;
    uc_err err=remove?uc_mem_unmap(g->uc,a,b-a):uc_mem_protect(g->uc,a,b-a,uc_prot(prot));
    if(err!=UC_ERR_OK){g->failed=1;return 5;}
  }
  g->map=next;
  if(remove){
    uint64_t hp=(uint64_t)sysconf(_SC_PAGESIZE);
    for(uint64_t a=lo&~(hp-1);a<hi;a+=hp){
      int live=0;
      for(size_t i=0;i<g->map.count;i++)if(g->map.ranges[i].lo<a+hp&&g->map.ranges[i].hi>a){live=1;break;}
      if(!live){(void)madvise(g->window+a,hp,MADV_DONTNEED);(void)mprotect(g->window+a,hp,PROT_NONE);}
    }
  }
  return 0;
}
/* Snapshot a regular rootfs file into private guest pages. EOF tails are
 * zero-filled; shared writeback and Linux SIGBUS beyond EOF are not modeled. */
static uint8_t *file_pages(guest_t *g,uint64_t fd,uint64_t off,size_t len,int *err){
  int host=guest_fd(g,fd);
  if(host<0){*err=9;return NULL;}
  if(g->fd_kind[fd]!=1){*err=13;return NULL;}
  if(off>INT64_MAX||len>INT64_MAX-off){*err=75;return NULL;}
  uint8_t *data=calloc(1,len);if(!data){*err=12;return NULL;}
  size_t pos=0;
  while(pos<len){
    ssize_t n=pread(host,data+pos,len-pos,(off_t)(off+pos));
    if(n<0&&errno==EINTR)continue;
    if(n<0){*err=to_linux_errno(errno);free(data);return NULL;}
    if(!n)break;
    pos+=(size_t)n;
  }
  return data;
}
static void vm_syscall(guest_t *g,uint64_t n,const uint64_t args[6],eom_fex_syscall_result_t *out) {
  uint64_t a=args[0],len=args[1];
  if(n==45){
    out->value=g->heap_end;
    if(!a||a<g->heap_base||a>g->heap_limit)return;
    uint64_t old=(g->heap_end+GP-1)&~(GP-1),end=(a+GP-1)&~(GP-1);
    int err=end>old?vm_map(g,old,end,PF_R|PF_W,TAG_HEAP,NULL):
            end<old?vm_edit(g,end,old,0,1):0;
    if(!err)out->value=g->heap_end=a;
    return;
  }
  uint64_t p=args[2],flags=args[3],fd=args[4],off=args[5];
  if(n==90&&g->machine==EM_386){
    if(!allowed(g,a,24,PF_R)){out->error=14;return;}
    const uint8_t *v=g->window+a;
    a=get(v,4,0);len=get(v+4,4,0);p=get(v+8,4,0);
    flags=get(v+12,4,0);fd=get(v+16,4,0);off=get(v+20,4,0);
  }
  if(!len||len>MAX_IMAGE||len>UINT64_MAX-(GP-1)){out->error=22;return;}
  len=(len+GP-1)&~(GP-1);
  if(n==90||n==192){
    int fixed=!!(flags&0x10),noreplace=!!(flags&0x100000),anon=!!(flags&0x20);
    /* PRIVATE, FIXED, ANON, DENYWRITE, EXECUTABLE, NOREPLACE only. */
    if((flags&~UINT64_C(0x101832))||(flags&3)!=2||p>7||(fixed&&noreplace)){out->error=22;return;}
    if(anon){if(off){out->error=22;return;}}
    else if(n==192){
      if(off>UINT64_MAX/GP){out->error=75;return;}off*=GP;
    }
    if(!anon&&(off&(GP-1))){out->error=22;return;}
    if((fixed||noreplace)&&(!a||(a&(GP-1)))){out->error=22;return;}
    a&=~(GP-1);
    uint64_t found=0;
    if(a>=g->heap_limit&&a<g->stack&&len<=g->stack-a){
      if(fixed){
        found=a;
        for(size_t i=0;i<g->map.count;i++){
          mrc_range_t r=g->map.ranges[i];if(r.lo<a+len&&r.hi>a&&r.tag!=TAG_MMAP){out->error=22;return;}
        }
      }else if(mrc_range_gap(&g->map,a,a+len,len)==a)found=a;
    }
    if((fixed||noreplace)&&!found){out->error=noreplace?17:22;return;}
    if(!found)found=mrc_range_gap(&g->map,g->heap_limit,g->stack,len);
    if(!found){out->error=12;return;}
    uint8_t *data=NULL;
    if(!anon){data=file_pages(g,fd,off,(size_t)len,&out->error);if(!data)return;}
    if(fixed)out->error=vm_edit(g,found,found+len,0,1);
    if(!out->error)out->error=vm_map(g,found,found+len,linux_prot(p),TAG_MMAP,data);
    free(data);
    if(!out->error)out->value=found;
    return;
  }
  if(a&(GP-1)||a>=g->limit||len>g->limit-a){out->error=22;return;}
  if(n==91){
    if(a<g->heap_limit||a+len>g->stack){out->error=22;return;}
    for(size_t i=0;i<g->map.count;i++){
      mrc_range_t r=g->map.ranges[i];if(r.lo<a+len&&r.hi>a&&r.tag!=TAG_MMAP){out->error=22;return;}
    }
    out->error=vm_edit(g,a,a+len,0,1);
  }else{
    if(p>7){out->error=22;return;}
    out->error=vm_edit(g,a,a+len,linux_prot(p),0);
  }
}
#endif
static uint64_t dispatch(void *ctx,uint64_t n,const uint64_t args[6],eom_fex_syscall_result_t *out){
  guest_t *g=ctx; memset(out,0,sizeof(*out));
  if(n==1||(g->machine==EM_386?n==252:n==234)){g->exited=out->exited=1;g->code=out->exit_code=(int)(args[0]&255);return 0;}
  if(n==3||n==4){
    int fd=guest_fd(g,args[0]);if(fd<0){out->error=9;return 0;}
    if(args[2]>MAX_IMAGE||!allowed(g,args[1],args[2],n==3?PF_W:PF_R)){out->error=14;return 0;}
    if(!args[2])return 0;
    ssize_t r=n==3?read(fd,g->window+args[1],args[2]):write(fd,g->window+args[1],args[2]);
    if(r<0)out->error=to_linux_errno(errno);else out->value=r;
  }else if(n==6){
    int fd=guest_fd(g,args[0]);if(fd<0)out->error=9;
    else {g->fds[args[0]]=-1;g->fd_kind[args[0]]=0;g->fd_cloexec[args[0]]=0;if(close(fd))out->error=to_linux_errno(errno);}
  }else if(n==41||n==63){
    int fd=guest_fd(g,args[0]);
    if(fd<0||(n==63&&args[1]>=FD_MAX))out->error=9;
    else if(n==63&&args[0]==args[1])out->value=args[1];
    else {int r=duplicate_fd(g,fd,n==63?(int)args[1]:-1,g->fd_kind[args[0]]);
      if(r<0)out->error=-r;else out->value=(uint64_t)r;}
  }else if(n==5||n==(g->big?286:295)){
    if(n==5)open_guest(g,-100,args[0],args[1],out);
    else open_guest(g,(int32_t)args[0],args[1],args[2],out);
  }else if(n==106||n==107||n==108||(!g->wide&&n>=195&&n<=197)){
    int fd=n==108||n==197,kind=n>=195?1:0;
    if(fd)stat_guest(g,(int32_t)args[0],0,0,args[1],kind,out);
    else if(!args[0])out->error=14;
    else stat_guest(g,-100,args[0],(n==107||n==196)?0x100:0,args[1],kind,out);
  }else if(n==(g->big?291:300)||n==383){
    if(!args[1])out->error=14;
    else if(n==383)stat_guest(g,(int32_t)args[0],args[1],args[2],args[4],2,out);
    else stat_guest(g,(int32_t)args[0],args[1],args[3],args[2],g->wide?0:1,out);
  }else if(n==85||n==(g->big?296:305)){
    if(n==85)readlink_guest(g,-100,args[0],args[1],args[2],out);
    else readlink_guest(g,(int32_t)args[0],args[1],args[2],args[3],out);
  }else if(n==33||n==(g->big?298:307)||n==439){
    int at=n!=33,dir=at?(int32_t)args[0]:-100;
    uint64_t mode=args[at?2:1];char path[EOM_PATH_CAP],host[EOM_PATH_CAP];
    int err=guest_string(g,args[at?1:0],path);
    if(!err&&mode>7)err=22;
    if(!err&&(mode&2))err=30;
    if(!err&&n==439&&args[3])err=22;
    if(!err)err=resolve_guest(g,dir,path,1,host);
    if(!err&&access(host,(int)mode))err=to_linux_errno(errno);
    out->error=err;
  }else if(n==(g->big?179:180)){
    int fd=guest_fd(g,args[0]);uint64_t off=g->wide?args[3]:g->big?((uint64_t)(uint32_t)args[4]<<32)|(uint32_t)args[5]:((uint64_t)(uint32_t)args[4]<<32)|(uint32_t)args[3];
    if(fd<0)out->error=9;
    else if(off>INT64_MAX||args[2]>MAX_IMAGE)out->error=22;
    else if(!allowed(g,args[1],args[2],PF_W))out->error=14;
    else if(args[2]){
      ssize_t r=pread(fd,g->window+args[1],(size_t)args[2],(off_t)off);
      if(r<0)out->error=to_linux_errno(errno);else out->value=r;
    }
  }else if(n==(g->big?182:183)){
    if(!g->root)out->error=38;
    else if(args[1]<2)out->error=34;
    else if(copy_guest(g,args[0],"/",2))out->error=14;
    else out->value=2;
  }else if(n==55||(!g->wide&&n==(g->big?204:221))){
    int fd=guest_fd(g,args[0]);
    if(fd<0)out->error=9;
    else if(args[1]==1)out->value=g->fd_cloexec[args[0]];
    else if(args[1]==2&&args[2]<=1)g->fd_cloexec[args[0]]=(unsigned char)args[2];
    else if(args[1]==0||args[1]==1030){
      if(args[2]>=FD_MAX){out->error=22;return 0;}
      int target=(int)args[2];while(target<FD_MAX&&g->fds[target]>=0)target++;
      if(target==FD_MAX){out->error=24;return 0;}
      int r=duplicate_fd(g,fd,target,g->fd_kind[args[0]]);
      if(r<0)out->error=-r;else {g->fd_cloexec[r]=args[1]==1030;out->value=(uint64_t)r;}
    }
    else if(args[1]==3){int fl=fcntl(fd,F_GETFL);if(fl<0)out->error=to_linux_errno(errno);
      else out->value=(fl&O_ACCMODE)|(fl&O_NONBLOCK?0x800:0)|(fl&O_APPEND?0x400:0);}
    else out->error=22;
  }else if(n==(g->big?232:258)){
    /* Single-threaded guest; no clone/futex teardown yet. */
    if(args[0]&&!allowed(g,args[0],4,PF_W))out->error=14;
    else out->value=getpid();
  }else if(n==(g->big?205:219)){
    if(!allowed(g,args[0],args[1],0))out->error=12;
    else if(args[2]>4)out->error=22; /* advisory hints only */
  }else if(n==19){
    int fd=guest_fd(g,args[0]);
    if(fd<0)out->error=9;
    else if(args[2]>2)out->error=22;
    else {
      off_t r=lseek(fd,g->wide?(int64_t)args[1]:(int32_t)args[1],(int)args[2]);
      if(r<0)out->error=to_linux_errno(errno);
      else if(!g->wide&&r>INT32_MAX)out->error=75;
      else out->value=(uint64_t)r;
    }
  }else if(n==(g->machine==EM_386?355:359)){
    if(args[2]>1)out->error=22;
    else if(args[1]>MAX_IMAGE)out->error=22;
    else if(!allowed(g,args[0],args[1],PF_W))out->error=14;
    else if(args[1]){arc4random_buf(g->window+args[0],(size_t)args[1]);out->value=args[1];}
  }else if(g->machine==EM_386&&(n==243||n==244)){
#ifdef EOM_UNICORN
    if(g->uc)tls_guest(g,n,args[0],out);else
#endif
    out->error=38;
  }else if(n==45||n==90||n==91||n==125||(!g->wide&&n==192)){
#ifdef EOM_UNICORN
    if(g->uc)vm_syscall(g,n,args,out);
    else
#endif
    if(n==45)out->value=g->heap_end;
    else out->error=38;
  }else if(n==145||n==146)vector_io(g,n,args,out);
  else if(n==20||n==(g->machine==EM_386?224:207))out->value=getpid();
  else if(n==64)out->value=getppid();
  else if(n==24||n==47||n==49||n==50||(g->machine==EM_386&&n>=199&&n<=202)){
    uint64_t v=n==24||n==199?getuid():n==47||n==200?getgid():n==49||n==201?geteuid():getegid();
    out->value=(g->machine==EM_386&&n<199&&v>65535)?65534:v;
  }else if(n==122){
    /* Linux new_utsname is six 65-byte character arrays on all these ISAs. */
    char u[6][65]={{0}};
    snprintf(u[0],65,"Linux");snprintf(u[1],65,"elfonmac");
    snprintf(u[2],65,"6.1.0-eom");snprintf(u[3],65,"#1 EOM");
    snprintf(u[4],65,"%s",g->machine==EM_386?"i686":g->wide?"ppc64":"ppc");
    snprintf(u[5],65,"(none)");
    if(copy_guest(g,args[0],u,sizeof(u)))out->error=14;
  }else if(n==78){
    struct timeval tv;
    if(args[1]&&!allowed(g,args[1],8,PF_W)){out->error=14;return 0;}
    if(gettimeofday(&tv,NULL))out->error=to_linux_errno(errno);
    else {
      if(args[0])time_words(g,args[0],tv.tv_sec,tv.tv_usec,g->wide?8:4,out);
      if(!out->error&&args[1]){uint8_t z[8]={0};if(copy_guest(g,args[1],z,sizeof(z)))out->error=14;}
    }
  }else if(n==(g->machine==EM_386?265:246)||(!g->wide&&n==403)){
    struct timespec ts;clockid_t id;
    switch(args[0]){
    case 0:id=CLOCK_REALTIME;break;
    case 1:id=CLOCK_MONOTONIC;break;
    case 2:id=CLOCK_PROCESS_CPUTIME_ID;break;
    case 3:id=CLOCK_THREAD_CPUTIME_ID;break;
    default:out->error=22;return 0;
    }
    if(clock_gettime(id,&ts))out->error=to_linux_errno(errno);
    else time_words(g,args[1],ts.tv_sec,ts.tv_nsec,(g->wide||n==403)?8:4,out);
  }else out->error=38;
  return out->value;
}
#ifdef EOM_UNICORN
static uc_err reg_read(uc_engine *u,guest_t *g,int id,uint64_t *v){
  uint32_t x=0;if(g->wide)return uc_reg_read(u,id,v);uc_err r=uc_reg_read(u,id,&x);*v=x;return r;
}
static uc_err reg_write(uc_engine *u,guest_t *g,int id,uint64_t v){
  uint32_t x=(uint32_t)v;return uc_reg_write(u,id,g->wide?(void*)&v:(void*)&x);
}
static void sc(uc_engine *u,uint64_t addr,uint32_t size,void *ctx){
  guest_t *g=ctx; uint8_t bytes[4];int x=g->machine==EM_386;
  if(size!=(x?2:4)||uc_mem_read(u,addr,bytes,size))return;
  if(x?memcmp(bytes,"\xcd\x80",2):memcmp(bytes,"\x44\0\0\2",4))return;
  uint64_t n=0,args[6]={0};const int xregs[]={UC_X86_REG_EBX,UC_X86_REG_ECX,UC_X86_REG_EDX,UC_X86_REG_ESI,UC_X86_REG_EDI,UC_X86_REG_EBP};
  if(reg_read(u,g,x?UC_X86_REG_EAX:UC_PPC_REG_0,&n))goto fail;
  for(int i=0;i<6;i++)if(reg_read(u,g,x?xregs[i]:UC_PPC_REG_3+i,&args[i]))goto fail;
  g->syscall_number=n;memcpy(g->syscall_args,args,sizeof(args));
  g->pending=1;g->next=addr+size;uc_emu_stop(u);return;
fail:g->failed=1;uc_emu_stop(u);
}
/* Mapping changes are made only after uc_emu_start has returned. */
static int finish_syscall(uc_engine *u,guest_t *g,int x){
  eom_fex_syscall_result_t result;
  dispatch(g,g->syscall_number,g->syscall_args,&result);
  if(g->failed)return -1;
  if(reg_write(u,g,x?UC_X86_REG_EAX:UC_PPC_REG_3,result.error?(x?(uint64_t)-(int64_t)result.error:(uint64_t)result.error):result.value))return -1;
  if(!x){uint32_t cr=0;if(uc_reg_read(u,UC_PPC_REG_CR,&cr))return -1;cr=(cr&~0x10000000u)|(result.error?0x10000000u:0);if(uc_reg_write(u,UC_PPC_REG_CR,&cr))return -1;}
  return 0;
}
static int run_uc(guest_t *g,int argc,const char *const *argv){
  uc_engine *u=NULL;int x=g->machine==EM_386;unsigned width=g->wide?8:4;
  uc_err err=uc_open(x?UC_ARCH_X86:UC_ARCH_PPC,x?UC_MODE_32:((g->wide?UC_MODE_PPC64:UC_MODE_PPC32)|UC_MODE_BIG_ENDIAN),&u);
  if(err){fprintf(stderr,"eom: Unicorn open: %s\n",uc_strerror(err));return 1;}
  int fail=0;
  g->uc=u;
  for(size_t i=0;i<g->map.count&&!fail;i++){mrc_range_t *r=&g->map.ranges[i];fail=uc_mem_map_ptr(u,r->lo,r->hi-r->lo,uc_prot(r->prot),g->window+r->lo)!=UC_ERR_OK;}
  if(!fail&&x)fail=setup_i386_gdt(g);
  uint64_t sp=0, top=prepare_auxv(g,argv[0]);
  if(!top)fail=1;
  mrc_initial_stack_t stack={.low=g->stack,.top=top,.word_size=width,
    .big_endian=g->big,.argc=(size_t)argc,.argv=argv,.tail=g->auxv,
    .tail_count=g->aux_count,.write=copy_guest,.context=g};
  if(!fail)fail=mrc_initial_stack_build(&stack,&sp)!=0;
  uc_hook hook;
  if(!fail)fail=uc_hook_add(u,&hook,UC_HOOK_CODE,sc,g,1,0)||reg_write(u,g,x?UC_X86_REG_ESP:UC_PPC_REG_1,sp);
  if(!fail&&!x&&g->wide)fail=reg_write(u,g,g->elf2?UC_PPC_REG_12:UC_PPC_REG_2,g->elf2?g->entry:g->toc);
  g->next=g->entry;
  while(!fail&&!g->exited){
    g->pending=0;err=uc_emu_start(u,g->next,UINT64_MAX,0,0);
    if(err||g->failed||!g->pending){fprintf(stderr,"eom: Unicorn guest stopped at %#llx: %s\n",(unsigned long long)g->next,uc_strerror(err));fail=1;}
    else fail=finish_syscall(u,g,x)!=0;
  }
  g->uc=NULL;uc_close(u);return fail?1:g->code;
}
#endif
static int run_fex(guest_t *g,int argc,const char *const *argv){
  if(g->machine!=EM_386)return 2;
  eom_fex_backend_t *backend=NULL;
  if(eom_fex_backend_open(NULL,&backend)||eom_fex_backend_abi(backend)!=EOM_FEX_ABI_VERSION){eom_fex_backend_close(backend);fprintf(stderr,"eom: FEX i386 adapter unavailable\n");return 2;}
  int rc=1,exit_code=1;
  uint64_t top=prepare_auxv(g,argv[0]);
  if(!top){eom_fex_backend_close(backend);return 2;}
  eom_fex_config_t c={.abi_version=EOM_FEX_ABI_VERSION,.guest_32bit=1,.entry=g->entry,.guest_entry=g->entry,
    .stack_base=(uint64_t)(uintptr_t)(g->window+STACK),.stack_size=STACK_SIZE,
    .stack_pointer=(uint64_t)(uintptr_t)(g->window+top),
    .image_base=(uint64_t)(uintptr_t)(g->window+g->lo),.image_guest_base=g->lo,.image_size=g->hi-g->lo,
    .needs_rebase=1,.rebase=(uint64_t)(uintptr_t)g->window,.guest_argc=argc,.guest_argv=argv,
    .guest_auxv=g->auxv,.guest_auxv_words=(uint32_t)g->aux_count,
    .exit_status=&exit_code,.dispatch_syscall=dispatch,.syscall_context=g};
  /* FEX uses a rebased flat 32-bit memory window. */
  rc=eom_fex_backend_run(backend,&c);eom_fex_backend_close(backend);return rc||!g->exited?1:exit_code;
}
int eom_emulated_guest_run_root(int argc,const char *const *argv,int fex,const char *root){
  if(argc<1||!argv||!argv[0])return 2;
  guest_t g={0};g.execfn=argv[0];char *real=NULL;
  if(root){
    struct stat st;real=realpath(root,NULL);
    if(!real||stat(real,&st)||!S_ISDIR(st.st_mode)){free(real);fprintf(stderr,"eom: invalid translated rootfs\n");return 2;}
    g.root=real;
  }
  size_t n=0;uint8_t *d=read_image(g.root,argv[0],&n);int rc=2;
  for(int i=0;i<FD_MAX;i++)g.fds[i]=i<3?dup(i):-1;
  if(d&&!load(&g,d,n,fex)){
    if(fex)rc=run_fex(&g,argc,argv);
#ifdef EOM_UNICORN
    else rc=run_uc(&g,argc,argv);
#else
    else fprintf(stderr,"eom: rebuild with EOM_UNICORN_ROOT\n");
#endif
  }else fprintf(stderr,"eom: unsupported or malformed translated ELF, or missing rootfs image\n");
  for(int i=0;i<FD_MAX;i++)if(g.fds[i]>=0)close(g.fds[i]);
  free(d);free(real);if(g.window)munmap(g.window,g.limit);return rc;
}
int eom_emulated_guest_run(int argc,const char *const *argv,int fex){return eom_emulated_guest_run_root(argc,argv,fex,NULL);}
