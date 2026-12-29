/* Static ELF seed for non-native i386/PPC/PPC64 guests. Deliberately
 * separate from the ELF64 native loader: no host pointer is a guest VA.
 * All syscall buffers are checked; descriptors are limited to inherited
 * stdio and guest duplicates, never arbitrary host file descriptors. */
#include "eom/unicorn_guest.h"
#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/fex_backend.h"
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
typedef struct {
  uint8_t *window;
  mrc_range_map_t map;
  uint64_t heap_base, heap_end, heap_limit;
  int fds[FD_MAX];
#ifdef EOM_UNICORN
  uc_engine *uc;
#endif
  uint64_t entry, lo, hi, sp, toc, limit, stack;
  uint64_t elf_entry, phdr, phent, phnum, auxv[32];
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
static int span(uint64_t p,uint64_t n,uint64_t total) {return p<=total && n<=total-p;}
int eom_emulated_guest_is_i386(const char *path) {
  uint8_t h[20]; int fd=open(path,O_RDONLY); if(fd<0)return 0;
  ssize_t n=read(fd,h,sizeof(h)); close(fd);
  return n==sizeof(h)&&!memcmp(h,"\177ELF",4)&&h[4]==1&&h[5]==1&&get(h+18,2,0)==EM_386;
}
static int allowed(guest_t *g,uint64_t p,uint64_t n,unsigned prot) {
  return mrc_range_check(&g->map,p,n,prot);
}
static int add(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,unsigned tag) {
  if(hi>g->limit)return -1;
  return mrc_range_insert(&g->map,(mrc_range_t){lo,hi,prot,tag});
}
static int load(guest_t *g,const uint8_t *d,size_t n) {
  if(n<52||memcmp(d,"\177ELF",4)|| (d[4]!=1&&d[4]!=2) || (d[5]!=1&&d[5]!=2) || d[6]!=1)return -1;
  g->wide=d[4]==2; g->big=d[5]==2; int b=g->big,w=g->wide;
  if(n<(w?64u:52u)||get(d+(w?52:40),2,b)!=(w?64u:52u))return -1;
  g->machine=(int)get(d+18,2,b);
  if(!((g->machine==EM_386&&!w&&!b)||(g->machine==EM_PPC&&!w&&b)||(g->machine==EM_PPC64&&w&&b)))return -1;
  if(get(d+16,2,b)!=ET_EXEC||get(d+20,4,b)!=1)return -1;
  g->elf_entry=g->entry=get(d+24,w?8:4,b);
  uint64_t ph=get(d+(w?32:28),w?8:4,b), entsz=get(d+(w?54:42),2,b), count=get(d+(w?56:44),2,b);
  if(entsz!=(w?56:32)||!count||count>REGION_MAX-1||!span(ph,entsz*count,n))return -1;
  g->limit = w ? UINT64_C(0x800000000) : LIMIT;
  g->stack = w ? UINT64_C(0x700000000) : STACK;
  g->lo=g->limit;
  g->phent=entsz; g->phnum=count;
  for(uint64_t i=0;i<count;i++){
    const uint8_t *p=d+ph+i*entsz; uint64_t type=get(p,4,b);
    if(type==PT_INTERP||type==PT_DYNAMIC)return -1;
    if(type!=PT_LOAD)continue;
    unsigned flags=(unsigned)get(p+(w?4:24),4,b);
    uint64_t off=get(p+(w?8:4),w?8:4,b), va=get(p+(w?16:8),w?8:4,b);
    uint64_t filesz=get(p+(w?32:16),w?8:4,b), memsz=get(p+(w?40:20),w?8:4,b);
    if(filesz>memsz||!span(off,filesz,n))return -1;
    if(!memsz)continue;
    if(ph>=off && ph-off<=filesz && entsz*count<=filesz-(ph-off))
      g->phdr=va+(ph-off);
    if(va<GP||va>=g->stack||memsz>g->stack-va)return -1;
    uint64_t lo=va&~(GP-1),hi=(va+memsz+GP-1)&~(GP-1);
    if(add(g,lo,hi,flags&7,TAG_IMAGE))return -1;
    if(lo<g->lo)g->lo=lo;if(hi>g->hi)g->hi=hi;
  }
  if(g->hi<=g->lo||g->hi-g->lo>MAX_IMAGE||add(g,g->stack,g->stack+STACK_SIZE,PF_R|PF_W,TAG_STACK))return -1;
  g->heap_base=g->heap_end=g->hi;
  g->heap_limit=g->stack-g->hi>MAX_IMAGE?g->hi+MAX_IMAGE:g->stack;
  long hp=sysconf(_SC_PAGESIZE);
  if(hp<4096||((uint64_t)hp&((uint64_t)hp-1)))return -1;
  /* Reserve a 4-GiB-aligned rebase for FEX's 32-bit mode. */
  uint64_t align=LIMIT, reserve=g->limit+align;
  void *raw=mmap(NULL,reserve,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
  if(raw==MAP_FAILED)return -1;
  uintptr_t aligned=((uintptr_t)raw+align-1)&~(uintptr_t)(align-1);
  size_t prefix=aligned-(uintptr_t)raw, suffix=reserve-prefix-g->limit;
  if(prefix)munmap(raw,prefix);
  if(suffix)munmap((void*)(aligned+g->limit),suffix);
  g->window=(uint8_t*)aligned;
  for(size_t i=0;i<g->map.count;i++){
    uint64_t lo=g->map.ranges[i].lo&~((uint64_t)hp-1),hi=(g->map.ranges[i].hi+hp-1)&~((uint64_t)hp-1);
    if(mprotect(g->window+lo,hi-lo,PROT_READ|PROT_WRITE))return -1;
  }
  for(uint64_t i=0;i<count;i++){
    const uint8_t *p=d+ph+i*entsz;if(get(p,4,b)!=PT_LOAD)continue;
    uint64_t off=get(p+(w?8:4),w?8:4,b),va=get(p+(w?16:8),w?8:4,b),fs=get(p+(w?32:16),w?8:4,b);
    if(fs)memcpy(g->window+va,d+off,fs);
  }
  if(g->machine==EM_PPC64 && (get(d+48,4,b)&3)==1){
    if(!allowed(g,g->entry,16,PF_R))return -1;
    g->toc=get(g->window+g->entry+8,8,b);g->entry=get(g->window+g->entry,8,b);
  }
  return allowed(g,g->entry,1,PF_X)?0:-1;
}
static int guest_fd(guest_t *g,uint64_t fd) {
  return fd<FD_MAX?g->fds[fd]:-1;
}
static int duplicate_fd(guest_t *g,int source,int target) {
  if(target<0){for(target=0;target<FD_MAX&&g->fds[target]>=0;target++);}
  if(target>=FD_MAX)return -24; /* EMFILE */
  int fd=dup(source);if(fd<0)return -to_linux_errno(errno);
  if(g->fds[target]>=0)close(g->fds[target]);
  g->fds[target]=fd;return target;
}
static int copy_guest(void *ctx, uint64_t addr, const void *buf, size_t len) {
  guest_t *g=ctx;
  if(!len)return 0;
  if(!allowed(g,addr,len,PF_W))return -1;
  memcpy(g->window+addr,buf,len);return 0;
}
static uint64_t prepare_auxv(guest_t *g) {
  uint64_t random=g->stack+STACK_SIZE-64-16;
  arc4random_buf(g->window+random,16);
  size_t k=0;
#define AUX(a,b) do {g->auxv[k++]=(a);g->auxv[k++]=(b);} while(0)
  if(g->phdr){AUX(3,g->phdr);AUX(4,g->phent);AUX(5,g->phnum);}
  AUX(6,GP);AUX(7,0);AUX(9,g->elf_entry);
  AUX(11,getuid());AUX(12,geteuid());AUX(13,getgid());AUX(14,getegid());
  AUX(23,0);AUX(25,random);AUX(0,0);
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
static unsigned uc_prot(unsigned prot) {
  return (prot&PF_R?UC_PROT_READ:0)|(prot&PF_W?UC_PROT_WRITE:0)|(prot&PF_X?UC_PROT_EXEC:0);
}
static unsigned linux_prot(uint64_t p) {
  return (p&1?PF_R:0)|(p&2?PF_W:0)|(p&4?PF_X:0);
}
static uint64_t dynamic_bytes(guest_t *g) {
  uint64_t n=0;for(size_t i=0;i<g->map.count;i++){
    mrc_range_t r=g->map.ranges[i];if(r.tag>=TAG_HEAP)n+=r.hi-r.lo;
  }return n;
}
/* Host backing stays reserved. Unicorn owns guest-page permissions even on
 * 16 KiB hosts. Zero every newly mapped byte, including after unmap/remap. */
static int vm_map(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot,unsigned tag) {
  if(hi<=lo||hi>g->stack||hi-lo>MAX_IMAGE-dynamic_bytes(g))return 12;
  mrc_range_map_t next=g->map;
  if(mrc_range_insert(&next,(mrc_range_t){lo,hi,prot,tag}))return 12;
  uint64_t hp=(uint64_t)sysconf(_SC_PAGESIZE);
  uint64_t start=lo&~(hp-1),end=(hi+hp-1)&~(hp-1);
  if(mprotect(g->window+start,end-start,PROT_READ|PROT_WRITE))return to_linux_errno(errno);
  memset(g->window+lo,0,hi-lo);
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
  g->map=next;return 0;
}
static void vm_syscall(guest_t *g,uint64_t n,const uint64_t args[6],eom_fex_syscall_result_t *out) {
  uint64_t a=args[0],len=args[1];
  if(n==45){
    out->value=g->heap_end;
    if(!a||a<g->heap_base||a>g->heap_limit)return;
    uint64_t old=(g->heap_end+GP-1)&~(GP-1),end=(a+GP-1)&~(GP-1);
    int err=end>old?vm_map(g,old,end,PF_R|PF_W,TAG_HEAP):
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
    /* Only private anonymous mappings; never replace a live mapping.
     * Accept MAP_FIXED_NOREPLACE with exact guest address. */
    int fixed=!!(flags&UINT64_C(0x100000));
    if((flags&~UINT64_C(0x100022))||(flags&0x22)!=0x22||p>7||
       (fd!=UINT32_MAX&&fd!=UINT64_MAX)||off){out->error=22;return;}
    if(fixed&&(!a||(a&(GP-1)))){out->error=22;return;}
    a&=~(GP-1);
    uint64_t found=0;
    if(a>=g->heap_limit&&a<g->stack&&len<=g->stack-a&&
       mrc_range_gap(&g->map,a,a+len,len)==a)found=a;
    if(fixed&&!found){out->error=17;return;}
    if(!found)found=mrc_range_gap(&g->map,g->heap_limit,g->stack,len);
    if(!found){out->error=12;return;}
    out->error=vm_map(g,found,found+len,linux_prot(p),TAG_MMAP);
    if(!out->error)out->value=found;
    return;
  }
  if(a&(GP-1)||a>=g->limit||len>g->limit-a){out->error=22;return;}
  if(n==91){
    if(a<g->heap_limit||a+len>g->stack){out->error=22;return;}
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
    else {g->fds[args[0]]=-1;if(close(fd))out->error=to_linux_errno(errno);}
  }else if(n==41||n==63){
    int fd=guest_fd(g,args[0]);
    if(fd<0||(n==63&&args[1]>=FD_MAX))out->error=9;
    else if(n==63&&args[0]==args[1])out->value=args[1];
    else {int r=duplicate_fd(g,fd,n==63?(int)args[1]:-1);
      if(r<0)out->error=-r;else out->value=(uint64_t)r;}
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
  uint64_t sp=0, top=prepare_auxv(g);
  mrc_initial_stack_t stack={.low=g->stack,.top=top,.word_size=width,
    .big_endian=g->big,.argc=(size_t)argc,.argv=argv,.tail=g->auxv,
    .tail_count=g->aux_count,.write=copy_guest,.context=g};
  if(!fail)fail=mrc_initial_stack_build(&stack,&sp)!=0;
  uc_hook hook;
  if(!fail)fail=uc_hook_add(u,&hook,UC_HOOK_CODE,sc,g,1,0)||reg_write(u,g,x?UC_X86_REG_ESP:UC_PPC_REG_1,sp);
  if(!fail&&!x&&g->wide)fail=reg_write(u,g,UC_PPC_REG_2,g->toc);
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
  uint64_t top=prepare_auxv(g);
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
int eom_emulated_guest_run(int argc,const char *const *argv,int fex){
  if(argc<1)return 2;
  FILE *fp=fopen(argv[0],"rb");if(!fp){perror(argv[0]);return 1;}
  struct stat st;if(fstat(fileno(fp),&st)||!S_ISREG(st.st_mode)||st.st_size<52||st.st_size>MAX_IMAGE){fclose(fp);return 2;}
  size_t n=(size_t)st.st_size;uint8_t *d=malloc(n);guest_t g={0};int rc=2;
  for(int i=0;i<FD_MAX;i++)g.fds[i]=i<3?dup(i):-1;
  if(d&&fread(d,1,n,fp)==n&&!load(&g,d,n)){
    if(fex)rc=run_fex(&g,argc,argv);
#ifdef EOM_UNICORN
    else rc=run_uc(&g,argc,argv);
#else
    else fprintf(stderr,"eom: rebuild with EOM_UNICORN_ROOT\n");
#endif
  }else fprintf(stderr,"eom: unsupported or malformed static i386/PPC ELF (bounded guest address window)\n");
  for(int i=0;i<FD_MAX;i++)if(g.fds[i]>=0)close(g.fds[i]);
  free(d);fclose(fp);if(g.window)munmap(g.window,g.limit);return rc;
}
