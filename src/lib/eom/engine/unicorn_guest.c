/* Static ELF seed for non-native i386/PPC/PPC64 guests. Deliberately
 * separate from the ELF64 native loader: no host pointer is a guest VA.
 * All syscall buffers are checked and only inherited stdio is exposed. */
#include "eom/unicorn_guest.h"
#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/fex_backend.h"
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
typedef struct { uint64_t lo, hi; unsigned prot; } region_t;
typedef struct {
  uint8_t *window;
  region_t ranges[REGION_MAX]; size_t count;
  uint64_t entry, lo, hi, sp, toc, limit, stack;
  int machine, wide, big, exited, code, pending, failed;
  uint64_t next;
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
  for(size_t i=0;i<g->count;i++) {
    region_t *r=&g->ranges[i];
    if(p>=r->lo&&p<=r->hi&&n<=r->hi-p&&(r->prot&prot)==prot)return 1;
  }
  return !n;
}
static int add(guest_t *g,uint64_t lo,uint64_t hi,unsigned prot) {
  if(lo>=hi||hi>g->limit||g->count==REGION_MAX)return -1;
  for(size_t i=0;i<g->count;i++)if(lo<g->ranges[i].hi&&hi>g->ranges[i].lo)return -1;
  g->ranges[g->count++]=(region_t){lo,hi,prot}; return 0;
}
static int load(guest_t *g,const uint8_t *d,size_t n) {
  if(n<64||memcmp(d,"\177ELF",4)|| (d[4]!=1&&d[4]!=2) || (d[5]!=1&&d[5]!=2) || d[6]!=1)return -1;
  g->wide=d[4]==2; g->big=d[5]==2; int b=g->big,w=g->wide;
  g->machine=(int)get(d+18,2,b);
  if(!((g->machine==EM_386&&!w&&!b)||(g->machine==EM_PPC&&!w&&b)||(g->machine==EM_PPC64&&w&&b)))return -1;
  if(get(d+16,2,b)!=ET_EXEC||get(d+20,4,b)!=1)return -1;
  g->entry=get(d+24,w?8:4,b);
  uint64_t ph=get(d+(w?32:28),w?8:4,b), entsz=get(d+(w?54:42),2,b), count=get(d+(w?56:44),2,b);
  if(entsz!=(w?56:32)||!count||count>REGION_MAX-1||!span(ph,entsz*count,n))return -1;
  g->limit = w ? UINT64_C(0x800000000) : LIMIT;
  g->stack = w ? UINT64_C(0x700000000) : STACK;
  g->lo=g->limit;
  for(uint64_t i=0;i<count;i++){
    const uint8_t *p=d+ph+i*entsz; uint64_t type=get(p,4,b);
    if(type==PT_INTERP||type==PT_DYNAMIC)return -1;
    if(type!=PT_LOAD)continue;
    unsigned flags=(unsigned)get(p+(w?4:24),4,b);
    uint64_t off=get(p+(w?8:4),w?8:4,b), va=get(p+(w?16:8),w?8:4,b);
    uint64_t filesz=get(p+(w?32:16),w?8:4,b), memsz=get(p+(w?40:20),w?8:4,b);
    if(filesz>memsz||!span(off,filesz,n))return -1;
    if(!memsz)continue;
    if(va<GP||va>=g->stack||memsz>g->stack-va)return -1;
    uint64_t lo=va&~(GP-1),hi=(va+memsz+GP-1)&~(GP-1);
    if(add(g,lo,hi,flags&7))return -1;
    if(lo<g->lo)g->lo=lo;if(hi>g->hi)g->hi=hi;
  }
  if(g->hi<=g->lo||g->hi-g->lo>MAX_IMAGE||add(g,g->stack,g->stack+STACK_SIZE,PF_R|PF_W))return -1;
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
  for(size_t i=0;i<g->count;i++){
    uint64_t lo=g->ranges[i].lo&~((uint64_t)hp-1),hi=(g->ranges[i].hi+hp-1)&~((uint64_t)hp-1);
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
static uint64_t dispatch(void *ctx,uint64_t n,const uint64_t args[6],eom_fex_syscall_result_t *out){
  guest_t *g=ctx; memset(out,0,sizeof(*out));
  if(n==1||(g->machine==EM_386?n==252:n==234)){g->exited=out->exited=1;g->code=out->exit_code=(int)(args[0]&255);return 0;}
  if(n==3||n==4){
    if((n==3&&args[0]!=0)||(n==4&&args[0]!=1&&args[0]!=2)){out->error=9;return 0;}
    if(args[2]>MAX_IMAGE||!allowed(g,args[1],args[2],n==3?PF_W:PF_R)){out->error=14;return 0;}
    ssize_t r=n==3?read(0,g->window+args[1],args[2]):write((int)args[0],g->window+args[1],args[2]);
    if(r<0)out->error=to_linux_errno(errno);else out->value=r;
  }else if(n==20)out->value=getpid();else if(n==24)out->value=getuid();else if(n==47)out->value=getgid();else out->error=38;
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
  eom_fex_syscall_result_t result;dispatch(g,n,args,&result);
  if(reg_write(u,g,x?UC_X86_REG_EAX:UC_PPC_REG_3,result.error?(x?(uint64_t)-(int64_t)result.error:(uint64_t)result.error):result.value))goto fail;
  if(!x){uint32_t cr=0;if(uc_reg_read(u,UC_PPC_REG_CR,&cr))goto fail;cr=(cr&~0x10000000u)|(result.error?0x10000000u:0);if(uc_reg_write(u,UC_PPC_REG_CR,&cr))goto fail;}
  g->pending=1;g->next=addr+size;uc_emu_stop(u);return;
fail:g->failed=1;uc_emu_stop(u);
}
static int run_uc(guest_t *g,int argc,const char *const *argv){
  uc_engine *u=NULL;int x=g->machine==EM_386;unsigned width=g->wide?8:4;
  uc_err err=uc_open(x?UC_ARCH_X86:UC_ARCH_PPC,x?UC_MODE_32:((g->wide?UC_MODE_PPC64:UC_MODE_PPC32)|UC_MODE_BIG_ENDIAN),&u);
  if(err){fprintf(stderr,"eom: Unicorn open: %s\n",uc_strerror(err));return 1;}
  int fail=0;
  for(size_t i=0;i<g->count&&!fail;i++){region_t *r=&g->ranges[i];unsigned prot=(r->prot&PF_R?UC_PROT_READ:0)|(r->prot&PF_W?UC_PROT_WRITE:0)|(r->prot&PF_X?UC_PROT_EXEC:0);fail=uc_mem_map_ptr(u,r->lo,r->hi-r->lo,prot,g->window+r->lo)!=UC_ERR_OK;}
  uint64_t sp=g->stack+STACK_SIZE-64, words[264]={0};words[0]=argc;
  if(argc<1||argc>256)fail=1;
  for(int i=0;i<argc&&!fail;i++){size_t n=strlen(argv[i])+1;if(n>sp-g->stack-4096){fail=1;break;}sp-=n;memcpy(g->window+sp,argv[i],n);words[i+1]=sp;}
  size_t count=(size_t)argc+5;
  if(!fail){sp=(sp-count*width)&~UINT64_C(15);for(size_t i=0;i<count;i++)put(g->window+sp+i*width,words[i],width,g->big);}
  uc_hook hook;
  if(!fail)fail=uc_hook_add(u,&hook,UC_HOOK_CODE,sc,g,1,0)||reg_write(u,g,x?UC_X86_REG_ESP:UC_PPC_REG_1,sp);
  if(!fail&&!x&&g->wide)fail=reg_write(u,g,UC_PPC_REG_2,g->toc);
  g->next=g->entry;
  while(!fail&&!g->exited){g->pending=0;err=uc_emu_start(u,g->next,UINT64_MAX,0,0);if(err||g->failed||(!g->pending&&!g->exited)){fprintf(stderr,"eom: Unicorn guest stopped: %s\n",uc_strerror(err));fail=1;}}
  uc_close(u);return fail?1:g->code;
}
#endif
static int run_fex(guest_t *g,int argc,const char *const *argv){
  if(g->machine!=EM_386)return 2;
  eom_fex_backend_t *backend=NULL;
  if(eom_fex_backend_open(NULL,&backend)||eom_fex_backend_abi(backend)!=EOM_FEX_ABI_VERSION){eom_fex_backend_close(backend);fprintf(stderr,"eom: FEX i386 adapter unavailable\n");return 2;}
  int rc=1,exit_code=1;
  eom_fex_config_t c={.abi_version=EOM_FEX_ABI_VERSION,.guest_32bit=1,.entry=g->entry,.guest_entry=g->entry,
    .stack_base=(uint64_t)(uintptr_t)(g->window+STACK),.stack_size=STACK_SIZE,
    .stack_pointer=(uint64_t)(uintptr_t)(g->window+STACK+STACK_SIZE-64),
    .image_base=(uint64_t)(uintptr_t)(g->window+g->lo),.image_guest_base=g->lo,.image_size=g->hi-g->lo,
    .needs_rebase=1,.rebase=(uint64_t)(uintptr_t)g->window,.guest_argc=argc,.guest_argv=argv,
    .exit_status=&exit_code,.dispatch_syscall=dispatch,.syscall_context=g};
  /* FEX uses a rebased flat 32-bit memory window. */
  rc=eom_fex_backend_run(backend,&c);eom_fex_backend_close(backend);return rc||!g->exited?1:exit_code;
}
int eom_emulated_guest_run(int argc,const char *const *argv,int fex){
  if(argc<1)return 2;
  FILE *fp=fopen(argv[0],"rb");if(!fp){perror(argv[0]);return 1;}
  struct stat st;if(fstat(fileno(fp),&st)||!S_ISREG(st.st_mode)||st.st_size<64||st.st_size>MAX_IMAGE){fclose(fp);return 2;}
  size_t n=(size_t)st.st_size;uint8_t *d=malloc(n);guest_t g={0};int rc=2;
  if(d&&fread(d,1,n,fp)==n&&!load(&g,d,n)){
    if(fex)rc=run_fex(&g,argc,argv);
#ifdef EOM_UNICORN
    else rc=run_uc(&g,argc,argv);
#else
    else fprintf(stderr,"eom: rebuild with EOM_UNICORN_ROOT\n");
#endif
  }else fprintf(stderr,"eom: unsupported or malformed static i386/PPC ELF (bounded guest address window)\n");
  free(d);fclose(fp);if(g.window)munmap(g.window,g.limit);return rc;
}
