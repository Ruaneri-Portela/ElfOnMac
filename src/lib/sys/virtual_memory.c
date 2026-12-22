#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "guest_vm.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#include <unistd.h>
#include <execinfo.h>
#define MAX_REGIONS 4096
typedef struct { uintptr_t lo,hi; int image,prot,anonymous,shared,jit; } region;
static region regions[MAX_REGIONS];
static int remap_jit_preserve(uintptr_t addr, size_t size, int prot);
static int rwx_elf_split_locked(uintptr_t addr, size_t size);
/* Desktop guests reserve large address-space pools up front (Chromium's
 * allocator reserves 32 GiB PROT_NONE), so the defaults must not treat the
 * virtual reservation as committed memory. */
static size_t count,used,page,budget=8ULL*1024*1024*1024*1024,single=4ULL*1024*1024*1024*1024;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once=PTHREAD_ONCE_INIT;
/* Optional JIT-overlap probe, installed by the ARM64 JIT. NULL in test
 * binaries that link virtual_memory.c alone. */
int (*eom_jit_range_check)(uintptr_t, uintptr_t);
/* Diagnostics: address range watched by the caller. Every VM operation
 * touching it is logged with the calling thread identity. */
uintptr_t eom_trace_lo, eom_trace_hi;
static void trace_op(const char *op, uintptr_t addr, size_t len, int arg) {
  uintptr_t hi = addr + len;
  if (!eom_trace_lo || hi <= eom_trace_lo || addr >= eom_trace_hi)
    return;
  uintptr_t th;
#if defined(__aarch64__) || defined(__arm64__)
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(th));
#else
  th = (uintptr_t)pthread_self(); /* no guest TP shadow on x86-64 */
#endif
  fprintf(stderr, "[VMTRACE] th=%#lx %s addr=%#lx len=%#zx arg=%d\n", (unsigned long)th, op,
          (unsigned long)addr, len, arg);
}
static void prepare_fork(void){pthread_mutex_lock(&lock);}
static void after_fork(void){pthread_mutex_unlock(&lock);}
static void init_once(void){
  long n=sysconf(_SC_PAGESIZE);
  page=n>0?(size_t)n:4096;
  pthread_atfork(prepare_fork,after_fork,after_fork);
}
static int err(int e){errno=e;return -1;}
/* Bounded wait for the registry lock from a fault context: another thread
 * normally releases it at once, while the interrupted thread may hold it. */
static int lock_try_spin(void) {
  int locked = -1;
  for (int i = 0; i < 200000 && locked; i++) {
    locked = pthread_mutex_trylock(&lock);
    if (locked && (i & 0xfff) == 0)
      sched_yield();
  }
  return locked;
}
static int bounds(void *addr,size_t len,uintptr_t *lo,uintptr_t *hi){
  uintptr_t a=(uintptr_t)addr;
  if(!len || (a&(page-1)) || len>SIZE_MAX-(page-1))return err(EINVAL);
  size_t n=(len+page-1)&~(page-1);
  if(n>UINTPTR_MAX-a)return err(EINVAL);
  *lo=a;*hi=a+n;return 0;
}
static int overlap(uintptr_t lo,uintptr_t hi){
  for(size_t i=0;i<count;i++)if(lo<regions[i].hi&&regions[i].lo<hi)return 1;
  return 0;
}
static int covered(uintptr_t lo,uintptr_t hi,int dynamic,int require,int anonymous){
  uintptr_t cur=lo;
  for(size_t i=0;i<count&&cur<hi;i++){
    region *r=&regions[i];
    if(r->hi<=cur)continue;
    if(r->lo>cur||(dynamic&&r->image)||(anonymous&&!r->anonymous)||
       (require&&(r->prot&require)!=require))return 0;
    cur=r->hi;
  }
  return cur>=hi;
}
static int vmdbg(void){return getenv("EOM_VMDEBUG")!=NULL;}
static int vmcheck(void){
  static int v=-1;
  if(v<0)v=getenv("EOM_VMCHECK")!=NULL;
  return v;
}
/* EOM_VMCHECK: compare registered ranges against the real host mappings after
 * every map/protect/unmap. Besides the operated range, every large region is
 * re-checked: a mapping removed behind the registry's back is usually noticed
 * only on the next operation, and large reservations are the ones that die.
 * The first divergence names the range, the operation that observed it and
 * the host backtrace of that operation. */
static void vm_verify_locked(const char *op, uintptr_t lo, uintptr_t hi) {
  if (!vmcheck())
    return;
  static int reported;
  if (reported >= 6)
    return;
  for (size_t i = 0; i < count; i++) {
    const region *r = &regions[i];
    if (r->hi <= lo || r->lo >= hi) {
      if (r->hi - r->lo < 0x100000)
        continue;
    }
    mach_vm_address_t a = r->lo;
    mach_vm_size_t span = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &a, &span, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&info, &cnt, &obj);
    if (obj != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), obj);
    if (kr == KERN_SUCCESS && a <= r->lo)
      continue;
    reported++;
    fprintf(stderr, "[VM] DIVERGE pid=%d op=%s reg=%#lx-%#lx prot=%d jit=%d host=%s %#lx+%#llx\n",
            (int)getpid(), op, (unsigned long)r->lo, (unsigned long)r->hi, r->prot, r->jit,
            kr == KERN_SUCCESS ? "next" : "none", (unsigned long)a, (unsigned long long)span);
    void *bt[16];
    int n = backtrace(bt, 16);
    backtrace_symbols_fd(bt, n, 2);
    break;
  }
}
static void insert(region r){
  if(vmdbg())fprintf(stderr,"[VM] pid=%d insert %#lx-%#lx prot=%d jit=%d\n",(int)getpid(),(unsigned long)r.lo,(unsigned long)r.hi,r.prot,r.jit);
  if(vmcheck()){
    /* The table feeds every guest address translation: an overlap means two
     * live mappings claim the same pages and the guest heap can corrupt. */
    for(size_t k=0;k<count;k++)
      if(!(r.hi<=regions[k].lo||r.lo>=regions[k].hi))
        fprintf(stderr,"[VM] OVERLAP new=%#lx-%#lx old=%#lx-%#lx count=%zu\n",
                (unsigned long)r.lo,(unsigned long)r.hi,
                (unsigned long)regions[k].lo,(unsigned long)regions[k].hi,count);
    if(count>=MAX_REGIONS)
      fprintf(stderr,"[VM] OVERFLOW count=%zu MAX=%d\n",count,MAX_REGIONS);
  }
  size_t i=0;while(i<count&&regions[i].lo<r.lo)i++;
  memmove(regions+i+1,regions+i,(count-i)*sizeof(region));
  regions[i]=r;count++;
}
static void split(uintptr_t pos){
  if(vmdbg())fprintf(stderr,"[VM] pid=%d split at %#lx\n",(int)getpid(),(unsigned long)pos);
  for(size_t i=0;i<count;i++){
    region r=regions[i];
    if(r.lo<pos&&pos<r.hi){
      regions[i].hi=pos;r.lo=pos;insert(r);return;
    }
  }
}
static void erase(uintptr_t lo,uintptr_t hi){
  if(vmdbg())fprintf(stderr,"[VM] pid=%d erase %#lx-%#lx\n",(int)getpid(),(unsigned long)lo,(unsigned long)hi);
  split(lo);split(hi);
  for(size_t i=0;i<count;){
    region r=regions[i];
    if(r.lo>=lo&&r.hi<=hi){
      if(!r.image)used-=r.hi-r.lo;
      memmove(regions+i,regions+i+1,(count-i-1)*sizeof(region));count--;
    }else i++;
  }
}
static void coalesce(void){
  for(size_t i=1;i<count;){
    region *a=&regions[i-1],*b=&regions[i];
    if(a->hi==b->lo&&a->image==b->image&&a->prot==b->prot&&a->anonymous==b->anonymous&&
       a->shared==b->shared&&a->jit==b->jit){
      a->hi=b->hi;memmove(b,b+1,(count-i-1)*sizeof(region));count--;
    }else i++;
  }
}
int eom_vm_init(size_t max,size_t one){
  pthread_once(&once,init_once);
  if(!max||!one||one>max)return err(EINVAL);
  pthread_mutex_lock(&lock);
  if(count){pthread_mutex_unlock(&lock);return err(EBUSY);}
  budget=max;single=one;pthread_mutex_unlock(&lock);return 0;
}
int eom_vm_register_image(void *addr,size_t len){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  pthread_mutex_lock(&lock);
  int rc=0;
  if(vmdbg())fprintf(stderr,"[VM] register_image %#lx-%#lx\n",(unsigned long)lo,(unsigned long)hi);
  if(count>=MAX_REGIONS||overlap(lo,hi))rc=err(EINVAL);
  /* O intervalo registrado cobre segmentos R-X e R-W da imagem (e a heap):
   * representa memoria possuida pelo convidado, com as permissoes finas
   * aplicadas nos mapeamentos reais. So READ fazia rseq/ptrace-POKE
   * recusarem enderecos estaticos (.bss) validos. */
  else insert((region){lo,hi,1 /*image*/,PROT_READ|PROT_WRITE|PROT_EXEC,0,0,0});
  pthread_mutex_unlock(&lock);return rc;
}
/* Deterministic bump allocator for debugging (EOM_FIXED_LAYOUT=1): mmap at
 * explicit addresses so a debugger can use fixed breakpoint addresses. */
static uintptr_t g_fixed_next;
static int fixed_layout(void){
  static int v=-1;
  if(v<0)v=getenv("EOM_FIXED_LAYOUT")&&getenv("EOM_FIXED_LAYOUT")[0]=='1';
  return v;
}
static void *fixed_alloc(size_t n,int prot,int flags,int fd,off_t off){
  if(!g_fixed_next)g_fixed_next=0x150000000ULL;
  for(int t=0;t<4096;t++){
    uintptr_t hint=g_fixed_next;
    void *p=mmap((void *)hint,n,prot,flags,fd,off);
    if(p==(void *)hint){g_fixed_next=(hint+n+0xffff)&~0xffffULL;return p;}
    if(p!=MAP_FAILED)munmap(p,n);
    g_fixed_next=(hint+n+0xffff)&~0xffffULL;
  }
  errno=ENOMEM;
  return MAP_FAILED;
}

/* True when [addr, addr+len) has no host mapping: the only case where a guest
 * hint can be honoured with MAP_FIXED without replacing anything. */
static int host_range_free(uintptr_t addr,size_t len){
  if (len > UINTPTR_MAX - addr)
    return 0;
  mach_vm_address_t region = addr;
  mach_vm_size_t size = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t object = MACH_PORT_NULL;
  kern_return_t kr = mach_vm_region(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &count, &object);
  if (object != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), object);
  /* The first mapping at or after addr is enough. Advancing past an
   * overlapping mapping can mistake the following gap for a free range. */
  return kr == KERN_INVALID_ADDRESS || (kr == KERN_SUCCESS && region >= addr + len);
}

static void *eom_vm_map_region(void *addr,size_t len,int prot,int flags,int fd,off_t off,int noreplace,
                    size_t padding){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;
  int fixed=!!(flags&MAP_FIXED);
  if(bounds((fixed||noreplace)?addr:NULL,len,&lo,&hi))return MAP_FAILED;
  size_t n=hi-lo;
  if(prot&~(PROT_READ|PROT_WRITE|PROT_EXEC)){errno=EINVAL;return MAP_FAILED;}
  pthread_mutex_lock(&lock);
  void *p=MAP_FAILED;
  if(n>single||count>MAX_REGIONS-3){
    if(vmdbg())fprintf(stderr,"[VM] reject len=%#zx single=%#zx count=%zu\n",n,single,count);
    errno=ENOMEM;goto done;
  }
  int honor_hint=0,fixed_hint=0;
  if(noreplace){
    if(!addr||overlap(lo,hi)){errno=EEXIST;goto done;}
    /* Never use destructive MAP_FIXED for a new address. */
    flags&=~MAP_FIXED;fixed=0;honor_hint=1;
  }else if(!fixed&&addr&&!((uintptr_t)addr%page)&&
           !overlap((uintptr_t)addr,(uintptr_t)addr+n)&&
           host_range_free((uintptr_t)addr,n)){
    /* Honour a plain hint (V8 places its CodeRange relative to the cage and
     * rejects a far address with OOM). Only when the range is free for this
     * guest and unmapped on the host, so MAP_FIXED replaces nothing. */
    flags|=MAP_FIXED;
  }else if(fixed){
    int cov = covered(lo,hi,1,0,0);
    if(getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,"[VM-FIX] pid=%d addr=%#lx len=%#zx prot=%d covered=%d\n",
              (int)getpid(),(unsigned long)lo,(unsigned long)n,prot,cov);
    if(!cov){
      /* MAP_FIXED over a range this guest does not own: never replace an
       * existing mapping, but honour the address when it is free (the
       * Chromium allocator reserves fixed address-space pools). */
      if(overlap(lo,hi)){
        if(getenv("ELFONMAC_DEBUG"))
          fprintf(stderr,"[VM-FIX] pid=%d addr=%#lx len=%#zx EPERM (overlap)\n",
                  (int)getpid(),(unsigned long)lo,(unsigned long)n);
        errno=EPERM;goto done;
      }
      flags&=~MAP_FIXED;fixed=0;honor_hint=1;fixed_hint=1;
    }
    if(getenv("ELFONMAC_DEBUG")){
      for(size_t i=0;i<count;i++){
        region *r=&regions[i];
        if(r->hi<=lo||r->lo>=hi)continue;
        fprintf(stderr,"[VM] fixed %#llx-%#llx replaces %#llx-%#llx prot=%d anon=%d image=%d\n",
                (unsigned long long)lo,(unsigned long long)hi,
                (unsigned long long)r->lo,(unsigned long long)r->hi,
                r->prot,r->anonymous,r->image);
      }
    }
  }
  if(!fixed&&n>budget-used){errno=ENOMEM;goto done;}
  int map_prot = prot;
  if ((prot & PROT_EXEC) && !(flags & MAP_JIT))
    map_prot = (prot & ~PROT_EXEC) | PROT_READ;
  if(!fixed&&!honor_hint&&fixed_layout())
    p=fixed_alloc(n,map_prot,flags,fd,off);
  else if (padding) {
    /* Leave gaps on both sides for ARM64 branch trampolines. One end
     * of a large image can be outside branch range of the other. */
    p = mmap(NULL, n + 2 * padding, map_prot, flags, fd, off);
    if (p != MAP_FAILED) {
      char *image = (char *)p + padding;
      munmap(p, padding);
      munmap(image + n, padding);
      p = image;
    }
  } else
    p=mmap(addr,n,map_prot,flags,fd,off);
  if(p==MAP_FAILED&&map_prot!=prot)
    p=mmap(addr,n,prot,flags,fd,off);
  if(p==MAP_FAILED)goto done;
  if(honor_hint&&p!=addr){
    if(vmdbg())fprintf(stderr,"[VM] hint %#lx not honoured (got %#lx len=%#zx)\n",
                      (unsigned long)addr,(unsigned long)p,n);
    munmap(p,n);p=MAP_FAILED;errno=fixed_hint?EPERM:EEXIST;goto done;
  }
  lo=(uintptr_t)p;hi=lo+n;
  {
    if (eom_jit_range_check && eom_jit_range_check(lo, hi))
      fprintf(stderr, "[VM] CLASH guest map %#lx-%#lx prot=%d flags=%#x\n",
              (unsigned long)lo, (unsigned long)hi, prot, flags);
  }
  if(fixed)erase(lo,hi);
  insert((region){lo,hi,0,prot,!!(flags&MAP_ANON)&&!!(flags&MAP_PRIVATE),
                  !!(flags&MAP_SHARED),!!(flags&MAP_JIT)});
  used+=n;coalesce();
  /* The host refused RWX/RX: the range is mapped without PROT_EXEC and
   * executable pages are moved to MAP_JIT. Writes to RWX pages are replayed
   * by the JIT store handler. */
  if(map_prot!=prot){
    if((prot & PROT_WRITE) && rwx_elf_split_locked(lo,hi)==0) {
      /* split already updated the registry */
    } else {
      int jit = remap_jit_preserve(lo,hi-lo,prot)==0;
      split(lo);split(hi);
      for(size_t i=0;i<count;i++)
        if(regions[i].lo>=lo&&regions[i].hi<=hi){
          if(jit)regions[i].jit=1;
          else regions[i].prot=map_prot;
        }
      coalesce();
    }
  }
done:
  if(vmdbg()&&len>(1ULL<<30))
    fprintf(stderr,"[VM] big map addr=%p len=%#zx prot=%d flags=%#x -> %p errno=%d\n",
            addr,len,prot,flags,p,errno);
  if(getenv("ELFONMAC_DEBUG")&&(fixed||noreplace||len>(1ULL<<30)))
    fprintf(stderr,"[VM-FIX] pid=%d result addr=%p len=%#zx prot=%d flags=%#x -> %p errno=%d\n",
            (int)getpid(),addr,len,prot,flags,p,p==MAP_FAILED?errno:0);
  {int saved=errno;
   if(p!=MAP_FAILED)vm_verify_locked("map",(uintptr_t)p,(uintptr_t)p+n);
   pthread_mutex_unlock(&lock);errno=saved;}
  return p;
}
void *eom_vm_map(void *addr,size_t len,int prot,int flags,int fd,off_t off,int noreplace){
  void *r=eom_vm_map_region(addr,len,prot,flags,fd,off,noreplace,0);
  if(r!=MAP_FAILED)trace_op("map",(uintptr_t)r,len,prot);
  return r;
}

void *eom_vm_map_code_image(size_t len) {
  const size_t padding = 8ULL * 1024 * 1024;
  return eom_vm_map_region(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
                -1, 0, 0, padding);
}
int eom_vm_unmap(void *addr,size_t len){
  trace_op("unmap",(uintptr_t)addr,len,0);
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  pthread_mutex_lock(&lock);int rc;
  if(!covered(lo,hi,1,0,0))rc=err(EPERM);
  else if(count>MAX_REGIONS-2)rc=err(ENOMEM);
  else if(!(rc=munmap(addr,hi-lo)))erase(lo,hi);
  vm_verify_locked("unmap", lo, hi);
  int saved=errno;pthread_mutex_unlock(&lock);errno=saved;return rc;
}

static int map_zeroed_jit(uintptr_t addr, size_t size, int prot) {
  /* MAP_FIXED cannot create a MAP_JIT mapping. Copy a fresh demand-zero JIT
   * mapping over the old one within this task, preserving Darwin's W^X. */
  void *fresh = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (fresh == MAP_FAILED)
    return -1;
  mach_vm_address_t target = addr;
  vm_prot_t current, maximum;
  kern_return_t kr = mach_vm_remap(mach_task_self(), &target, size, 0, VM_FLAGS_OVERWRITE,
                                  mach_task_self(), (mach_vm_address_t)fresh, TRUE, &current,
                                  &maximum, VM_INHERIT_COPY);
  munmap(fresh, size);
  if (kr == KERN_SUCCESS)
    return 0;
  if (kr == KERN_NO_SPACE || kr == KERN_RESOURCE_SHORTAGE)
    return err(ENOMEM);
  return err(kr == KERN_PROTECTION_FAILURE ? EACCES : EINVAL);
}

static int protect_jit(uintptr_t addr, size_t size, int prot) {
  /* Darwin can reject mprotect() on MAP_JIT. Remap the same bytes with
   * narrower permissions; the new maximum must itself obey W^X. */
  mach_vm_address_t target = addr;
  vm_prot_t current = prot, maximum = prot;
  kern_return_t kr = mach_vm_remap_new(mach_task_self(), &target, size, 0, VM_FLAGS_OVERWRITE,
                                      mach_task_self(), addr, TRUE, &current, &maximum,
                                      VM_INHERIT_COPY);
  if (kr == KERN_SUCCESS)
    return 0;
  if (kr == KERN_NO_SPACE || kr == KERN_RESOURCE_SHORTAGE)
    return err(ENOMEM);
  return err(kr == KERN_PROTECTION_FAILURE ? EACCES : EINVAL);
}

/* Turn an RWX request on ordinary anonymous memory into a MAP_JIT mapping
 * that keeps the old contents. The guest then runs with Darwin's per-thread
 * W^X state; writes are replayed by the JIT store fault handler. */
static int remap_jit_preserve(uintptr_t addr, size_t size, int prot) {
  void *fresh = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (fresh == MAP_FAILED)
    return -1;
  int wp = pthread_jit_write_protect_supported_np();
  if (wp)
    pthread_jit_write_protect_np(0);
  memcpy(fresh, (void *)addr, size);
  if (wp)
    pthread_jit_write_protect_np(1);
  mach_vm_address_t target = addr;
  vm_prot_t current = prot, maximum = PROT_READ | PROT_WRITE | PROT_EXEC;
  kern_return_t kr = mach_vm_remap(mach_task_self(), &target, size, 0, VM_FLAGS_OVERWRITE,
                                  mach_task_self(), (mach_vm_address_t)fresh, TRUE, &current,
                                  &maximum, VM_INHERIT_COPY);
  munmap(fresh, size);
  if (kr == KERN_SUCCESS)
    return 0;
  if (kr == KERN_NO_SPACE || kr == KERN_RESOURCE_SHORTAGE)
    return err(ENOMEM);
  return err(kr == KERN_PROTECTION_FAILURE ? EACCES : EINVAL);
}

/* An RWX request on a mapped ELF image is really "text RX, data RW". Split
 * the range by the image's PT_LOAD flags instead of granting RWX: executable
 * pages go to MAP_JIT, writable pages stay ordinary memory. */
static int rwx_elf_split_locked(uintptr_t addr, size_t size) {
  const int dbg = getenv("ELFONMAC_DEBUG") != NULL;
  const unsigned char *img = (const unsigned char *)addr;
  if (size < 64 || memcmp(img, "\177ELF", 4) || img[4] != 2 || img[5] != 1)
    return -1;
  uint64_t phoff;
  uint16_t phentsize, phnum;
  memcpy(&phoff, img + 32, sizeof(phoff));
  memcpy(&phentsize, img + 54, sizeof(phentsize));
  memcpy(&phnum, img + 56, sizeof(phnum));
  if (dbg)
    fprintf(stderr, "[RWX-SPLIT] hdr phoff=%#llx phentsize=%u phnum=%u size=%#zx\n",
            (unsigned long long)phoff, phentsize, phnum, size);
  if (phentsize != 56 || !phnum || phnum > 64 || phoff > size || phoff + (uint64_t)phnum * 56 > size)
    return -1;
  enum { MAX_PAGES = 1024 };
  if (size / page > MAX_PAGES)
    return -1;
  unsigned char want[MAX_PAGES];
  memset(want, 0, size / page);
  int loads = 0;
  for (uint16_t i = 0; i < phnum; i++) {
    const unsigned char *ph = img + phoff + (uint64_t)i * phentsize;
    uint32_t type, flags;
    uint64_t vaddr, memsz;
    memcpy(&type, ph, 4);
    memcpy(&flags, ph + 4, 4);
    memcpy(&vaddr, ph + 16, 8);
    memcpy(&memsz, ph + 40, 8);
    if (type != 1 /* PT_LOAD */ || !memsz)
      continue;
    uintptr_t s = addr + (uintptr_t)(vaddr & ~(uint64_t)(page - 1));
    uintptr_t e = addr + (uintptr_t)((vaddr + memsz + page - 1) & ~(uint64_t)(page - 1));
    if (s < addr)
      s = addr;
    if (e > addr + size)
      e = addr + size;
    if (s >= e)
      continue;
    loads++;
    for (uintptr_t p = s; p < e; p += page)
      want[(p - addr) / page] = (flags & 1 /* PF_X */) ? 2 : 1;
  }
  if (!loads)
    return -1;
  if (dbg)
    fprintf(stderr, "[RWX-SPLIT] loads=%d\n", loads);
  for (size_t i = 0; i < size / page;) {
    unsigned char k = want[i];
    size_t j = i;
    while (j < size / page && want[j] == k)
      j++;
    uintptr_t a = addr + i * page, b = addr + j * page;
    if (dbg)
      fprintf(stderr, "[RWX-SPLIT] run %#lx-%#lx k=%u\n", (unsigned long)a,
              (unsigned long)b, k);
    if (k == 2) {
      if (remap_jit_preserve(a, b - a, PROT_READ | PROT_EXEC))
        return -1;
    } else if (k == 1) {
      if (mprotect((void *)a, b - a, PROT_READ | PROT_WRITE))
        return -1;
    }
    split(a);
    split(b);
    for (size_t r = 0; r < count; r++) {
      if (regions[r].lo >= a && regions[r].hi <= b) {
        /* Text pages run as MAP_JIT RX, but keep the guest's RWX intent in
         * the registry: the JIT store fault handler replays writes. */
        regions[r].prot = k == 2 ? (PROT_READ | PROT_WRITE | PROT_EXEC)
                                 : (PROT_READ | PROT_WRITE);
        regions[r].jit = k == 2;
      }
    }
    i = j;
  }
  coalesce();
  return 0;
}

/* Apply prot to a sub-host-page range. The effective host protection of a
 * page is the union of prot and the protections of the registered ranges
 * outside [lo,hi) that share the page, so a 4 KiB guard (PROT_NONE) never
 * removes access from a neighbouring mapping and a committed 4 KiB never
 * hides a guard. The registry still records the exact guest intent. */
static int protect_subpage(uintptr_t lo, uintptr_t hi, int prot) {
  uintptr_t p = lo & ~(uintptr_t)(page - 1);
  uintptr_t end = (hi + page - 1) & ~(uintptr_t)(page - 1);
  for (; p < end; p += page) {
    int eff = prot;
    for (size_t i = 0; i < count; i++) {
      region *r = &regions[i];
      if (r->hi <= p || r->lo >= p + page)
        continue;
      if (r->lo >= lo && r->hi <= hi)
        continue; /* fully inside the request: represented by prot */
      eff |= r->prot;
    }
    if (mprotect((void *)p, page, eff))
      return -1;
  }
  return 0;
}

int eom_vm_protect(void *addr,size_t len,int prot){
  trace_op("protect",(uintptr_t)addr,len,prot);
  pthread_once(&once,init_once);
  if(!len)return 0;
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  if(prot&~(PROT_READ|PROT_WRITE|PROT_EXEC))return err(EINVAL);
  pthread_mutex_lock(&lock);int rc;
  int jit_ok = 0;
  int split_done = 0;
  int cov = covered(lo,hi,0,0,0);
  /* Darwin maps 16 KiB pages: several 4 KiB guest mappings share one host
   * page. mprotect() only works on whole host pages, so a sub-page request
   * must not take access away from (or give it to) its neighbours. Each
   * host page gets the union of every protection requested inside it. */
  int partial = page > 1 && (((lo | hi) & (page - 1)) != 0);
  /* Watch the latest multi-megabyte commit: later maps/unmaps/protects that
   * touch it are logged with the calling thread to find re-protections. */
  if(len>=0x200000&&getenv("ELFONMAC_DEBUG")){
    eom_trace_lo=lo;eom_trace_hi=hi;
    fprintf(stderr,"[VMTRACE] arm [%#lx,%#lx) prot=%d\n",
            (unsigned long)lo,(unsigned long)hi,prot);
  }
  if(getenv("ELFONMAC_DEBUG"))
    fprintf(stderr,"[VM-PROT] pid=%d addr=%#lx len=%#zx prot=%d covered=%d\n",
            (int)getpid(),(unsigned long)lo,(unsigned long)hi-(unsigned long)lo,prot,cov);
  if(!cov)rc=err(EPERM);
  else if(count>MAX_REGIONS-2)rc=err(ENOMEM);
  else if((rc=partial?protect_subpage(lo,hi,prot):mprotect(addr,hi-lo,prot))){
    /* macOS arm64 refuses to add PROT_EXEC to ordinary anonymous memory
     * (W^X). MAP_JIT memory can be made executable, and a PROT_NONE
     * reservation has no contents to preserve, so replace it in place. This
     * is the pattern V8 uses to commit its CodeRange. */
    if (covered(lo, hi, 1, 0, 1)) {
      int old_none = 1, all_jit = 1;
      for (size_t i = 0; i < count; i++) {
        if (regions[i].hi <= lo || regions[i].lo >= hi)
          continue;
        old_none &= regions[i].prot == PROT_NONE && !regions[i].jit;
        all_jit &= regions[i].jit;
      }
      if ((prot & PROT_EXEC) && old_none) {
        rc = map_zeroed_jit(lo, hi - lo, prot);
        jit_ok = rc == 0;
      } else if (all_jit && prot != PROT_NONE &&
                 (prot & (PROT_WRITE | PROT_EXEC)) != (PROT_WRITE | PROT_EXEC)) {
        rc = protect_jit(lo, hi - lo, prot);
      }
      /* W^X path: adding PROT_EXEC to ordinary anonymous memory becomes
       * MAP_JIT while keeping the contents. RWX requests keep the guest's
       * write intent so the JIT store fault handler can replay writes. */
      if (rc && (prot & PROT_EXEC) && covered(lo, hi, 1, 0, 1)) {
        int readable = covered(lo, hi, 0, PROT_READ, 0);
        if (!readable && mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE) == 0)
          readable = 1;
        if (readable) {
          if ((prot & PROT_WRITE) && rwx_elf_split_locked(lo, hi - lo) == 0) {
            rc = 0;
            split_done = 1;
          } else {
            rc = remap_jit_preserve(lo, hi - lo, prot);
            jit_ok = rc == 0;
          }
        }
      }
    }
    if(rc && getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,"[VM-PROT] pid=%d FAILED addr=%#lx len=%#zx prot=%d errno=%d\n",
              (int)getpid(),(unsigned long)lo,(unsigned long)hi-(unsigned long)lo,prot,errno);
  }
  if(!rc && !split_done){
    split(lo);split(hi);
    for(size_t i = 0; i < count; i++) {
      if (regions[i].lo >= lo && regions[i].hi <= hi) {
        regions[i].prot = prot;
        if (jit_ok)
          regions[i].jit = 1;
      }
    }
    coalesce();
  }
  vm_verify_locked("protect", lo, hi);
  int saved=errno;pthread_mutex_unlock(&lock);errno=saved;return rc;
}

int eom_vm_advise(void *addr,size_t len,int advice){
  trace_op("advise",(uintptr_t)addr,len,advice);
  pthread_once(&once,init_once);
  if(!len)return 0;
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  pthread_mutex_lock(&lock);int rc=0;
  if(!covered(lo,hi,1,0,0))rc=err(EPERM);
  else if(advice==4 && covered(lo,hi,1,0,1)){
    /* Discard anonymous pages without touching every byte. Preserve the
     * individual protection intervals; unlike memset this works on NONE/RO. */
    for(size_t i=0;i<count;i++){
      region r=regions[i];uintptr_t a=r.lo>lo?r.lo:lo,b=r.hi<hi?r.hi:hi;
      if(a>=b)continue;
      if (r.jit)
        rc = map_zeroed_jit(a, b - a, r.prot);
      else if (mmap((void *)a, b - a, r.prot, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) ==
               MAP_FAILED)
        rc = -1;
      if (rc < 0)
        break;
    }
  }else if(advice==4)rc=err(ENOTSUP); /* file-backed discard not emulated */
  else if(advice==0||advice==1||advice==2||advice==3)
    rc=madvise(addr,hi-lo,advice==0?MADV_NORMAL:advice==1?MADV_RANDOM:advice==2?MADV_SEQUENTIAL:MADV_WILLNEED);
  else if(advice==8)rc=0; /* MADV_FREE: lazy no-op */
  else rc=err(EINVAL);
  vm_verify_locked("advise", lo, hi);
  int saved=errno;pthread_mutex_unlock(&lock);errno=saved;return rc;
}
int eom_vm_sync(void *addr,size_t len,int flags){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  if(flags&~7 || (flags&1&&flags&4))return err(EINVAL);
  int mf=(flags&1?MS_ASYNC:0)|(flags&2?MS_INVALIDATE:0)|(flags&4?MS_SYNC:0);
  pthread_mutex_lock(&lock);
  int rc=covered(lo,hi,1,0,0)?msync(addr,hi-lo,mf):err(EPERM);
  int saved=errno;pthread_mutex_unlock(&lock);errno=saved;return rc;
}
int eom_vm_mincore(void *addr,size_t len,unsigned char *vec){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(!vec)return err(EFAULT);
  if(bounds(addr,len,&lo,&hi))return -1;
  pthread_mutex_lock(&lock);
  int rc=covered(lo,hi,0,0,0)?mincore(addr,hi-lo,(void *)vec):err(EPERM);
  int saved=errno;pthread_mutex_unlock(&lock);errno=saved;return rc;
}
/* 1 when [lo,hi) overlaps a registered guest region not contained in the
 * [ex_lo,ex_hi) exception (the loader's own arena). Used before carving JIT
 * pages: a guest stack reserved there must never be re-protected. */
int eom_vm_overlaps_registered_except(uintptr_t lo,uintptr_t hi,uintptr_t ex_lo,uintptr_t ex_hi){
  pthread_once(&once,init_once);
  pthread_mutex_lock(&lock);
  int hit=0;
  for(size_t i=0;i<count&&!hit;i++){
    region *r=&regions[i];
    if(r->hi<=lo||r->lo>=hi)continue;
    if(ex_lo<ex_hi&&r->lo>=ex_lo&&r->hi<=ex_hi)continue;
    hit=1;
  }
  pthread_mutex_unlock(&lock);
  return hit;
}
int eom_vm_can_read(void *addr,size_t len){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return 0;
  pthread_mutex_lock(&lock);int yes=covered(lo,hi,1,PROT_READ,0);
  pthread_mutex_unlock(&lock);return yes;
}
int eom_vm_can_write(void *addr,size_t len){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return 0;
  pthread_mutex_lock(&lock);int yes=covered(lo,hi,1,PROT_WRITE,0);
  pthread_mutex_unlock(&lock);return yes;
}

#if defined(__aarch64__) || defined(__arm64__)
int eom_vm_jit_store(uintptr_t pc, uintptr_t addr, const void *src, size_t size, int release,
                     void (*write_protect)(int)) {
  /* A fault can interrupt VM code that already holds the lock, so never
   * wait forever. Another thread normally releases it within microseconds:
   * spin briefly before giving up. Hold the lock until the store completes
   * so the target cannot be unmapped or replaced after validation. */
  if (size == 0 || size > 1024)
    return 0;
  int locked = lock_try_spin();
  if (locked) {
    if (getenv("EOM_DEBUG_ABORT"))
      fprintf(stderr, "[JITSTORE] vm lock busy pc=%#lx addr=%#lx\n", (unsigned long)pc,
              (unsigned long)addr);
    return 0;
  }
  int done = 0;
  const char *why = "no-region";
  if (covered(pc, pc + sizeof(uint32_t), 0, PROT_EXEC, 0)) {
    for (size_t i = 0; i < count; i++) {
      const region *r = &regions[i];
      if (!r->jit || !r->anonymous || r->image || addr < r->lo || addr >= r->hi ||
          size > r->hi - addr ||
          (r->prot & (PROT_WRITE | PROT_EXEC)) != (PROT_WRITE | PROT_EXEC))
        continue;
      int order = release ? __ATOMIC_RELEASE : __ATOMIC_RELAXED;
      uint64_t value = 0;
      memcpy(&value, src, size < 8 ? size : 8);
      write_protect(0);
      if (size > 8 || (addr & (size - 1))) {
        /* Byte loop: memcpy here may carry a fortify check against an
         * unknown destination and abort inside the signal handler. */
        volatile unsigned char *dst = (volatile unsigned char *)addr;
        const unsigned char *from = src;
        for (size_t k = 0; k < size; k++)
          dst[k] = from[k];
      } else {
        switch (size) {
        case 1: __atomic_store_n((uint8_t *)addr, (uint8_t)value, order); break;
        case 2: __atomic_store_n((uint16_t *)addr, (uint16_t)value, order); break;
        case 4: __atomic_store_n((uint32_t *)addr, (uint32_t)value, order); break;
        case 8: __atomic_store_n((uint64_t *)addr, value, order); break;
        }
      }
      if (getenv("EOM_DEBUG_ABORT")) {
        uint64_t pre_a = 0, pre_b = 0;
        memcpy(&pre_a, (const void *)addr, 8);
        if (size >= 16)
          memcpy(&pre_b, (const void *)(addr + 8), 8);
        fprintf(stderr,
                "[JITSTORE] region=%#lx-%#lx prot=%#x jit=%d anon=%d img=%d pre=%#llx %#llx\n",
                (unsigned long)r->lo, (unsigned long)r->hi, r->prot, r->jit, r->anonymous,
                r->image, (unsigned long long)pre_a, (unsigned long long)pre_b);
      }
      write_protect(1);
      if (getenv("EOM_DEBUG_ABORT")) {
        size_t diff = 0;
        for (size_t k = 0; k < size; k++)
          if (((const unsigned char *)addr)[k] != ((const unsigned char *)src)[k])
            diff++;
        uint64_t back = 0, back_b = 0, want = 0;
        memcpy(&back, (const void *)addr, size < 8 ? size : 8);
        if (size >= 16)
          memcpy(&back_b, (const void *)(addr + 8), 8);
        memcpy(&want, src, size < 8 ? size : 8);
        fprintf(stderr,
                "[JITSTORE] verify addr=%#lx want=%#llx now=%#llx b=%#llx size=%zu diffbytes=%zu\n",
                (unsigned long)addr, (unsigned long long)want,
                (unsigned long long)back, (unsigned long long)back_b, size, diff);
      }
      done = 1;
      why = "ok";
      break;
    }
  } else
    why = "pc-not-exec";
  if (getenv("EOM_DEBUG_ABORT"))
    fprintf(stderr, "[JITSTORE] pc=%#lx addr=%#lx size=%zu -> %s\n", (unsigned long)pc,
            (unsigned long)addr, size, why);
  pthread_mutex_unlock(&lock);
  return done;
}
#endif

/* In-process exec keeps this address space: the previous image's entries are
 * stale once the new image is mapped and registers itself. Image entries do
 * not count toward the byte budget, so drop them without touching `used`. */
void eom_vm_erase_images(void) {
  pthread_once(&once, init_once);
  pthread_mutex_lock(&lock);
  for (size_t i = 0; i < count;) {
    if (regions[i].image) {
      memmove(regions + i, regions + i + 1, (count - i - 1) * sizeof(region));
      count--;
    } else
      i++;
  }
  coalesce();
  pthread_mutex_unlock(&lock);
}

size_t eom_vm_bytes(void){
  pthread_mutex_lock(&lock);size_t n=used;pthread_mutex_unlock(&lock);return n;
}

/* 1 = readable shared mapping, -1 = shared but inaccessible, 0 = local. */
/* Debug helper: find 8-byte words equal to needle in readable anonymous
 * regions, bounded by budget bytes scanned. */
size_t eom_vm_find_word(uint64_t needle,uintptr_t *out,size_t max,size_t budget){
  size_t n=0,scanned=0;
  pthread_once(&once,init_once);
  pthread_mutex_lock(&lock);
  for(size_t i=0;i<count&&n<max&&scanned<budget;i++){
    region *r=&regions[i];
    if(!(r->prot&PROT_READ))continue;
    for(uintptr_t a=r->lo;a+8<=r->hi&&n<max&&scanned<budget;a+=4096){
      size_t chunk=r->hi-a<4096?r->hi-a:4096;
      unsigned char buf[4096];
      /* The registry can be more optimistic than the real mapping (a
       * file-backed page past EOF raises SIGBUS on a plain read). */
      mach_vm_size_t got=0;
      if(mach_vm_read_overwrite(mach_task_self(),(mach_vm_address_t)a,
                                (mach_vm_size_t)chunk,
                                (mach_vm_address_t)(uintptr_t)buf,&got)!=KERN_SUCCESS||
         got!=chunk){scanned+=chunk;continue;}
      for(size_t o=0;o+8<=chunk;o+=8)
        if(*(uint64_t *)(buf+o)==needle&&n<max)out[n++]=a+o;
      scanned+=chunk;
    }
  }
  pthread_mutex_unlock(&lock);
  if(getenv("ELFONMAC_DEBUG"))
    fprintf(stderr,"[DBG]   find_word scanned=%zu bytes\n",scanned);
  return n;
}

/* Debug helper: describe the registered region containing addr. */
static int query_locked(uintptr_t a, uintptr_t *lo, uintptr_t *hi, int *prot, int *shared,
                        int *anon) {
  /* Registros podem se sobrepor (arena PROT_NONE reservada + imagem
   * montada dentro dela). Prefira a maior protecao e, em empate, a regiao
   * mais especifica, em vez da primeira na ordem de endereco. */
  int best=-1;
  uintptr_t bestspan=~0;
  for(size_t i=0;i<count;i++)if(a>=regions[i].lo&&a<regions[i].hi){
    uintptr_t span=regions[i].hi-regions[i].lo;
    if(best<0||regions[i].prot>regions[best].prot||
       (regions[i].prot==regions[best].prot&&span<bestspan)){
      best=(int)i;bestspan=span;
    }
  }
  if(best<0)return 0;
  if(lo)*lo=regions[best].lo;if(hi)*hi=regions[best].hi;
  if(prot)*prot=regions[best].prot;if(shared)*shared=regions[best].shared;
  if(anon)*anon=regions[best].anonymous;
  return 1;
}
int eom_vm_query(const void *addr,uintptr_t *lo,uintptr_t *hi,int *prot,int *shared,int *anon){
  pthread_once(&once,init_once);
  pthread_mutex_lock(&lock);
  int r=query_locked((uintptr_t)addr,lo,hi,prot,shared,anon);
  pthread_mutex_unlock(&lock);
  return r;
}

/* Non-blocking query for signal handlers: the interrupted thread may hold
 * the registry lock, so never wait for it. 0 also covers contention. */
int eom_vm_query_try(const void *addr,uintptr_t *lo,uintptr_t *hi,int *prot,int *shared,int *anon){
  pthread_once(&once,init_once);
  if (lock_try_spin())
    return 0;
  int r=query_locked((uintptr_t)addr,lo,hi,prot,shared,anon);
  pthread_mutex_unlock(&lock);
  return r;
}


int eom_vm_futex_shared(const void *addr){
  uintptr_t a=(uintptr_t)addr;
  int result=0;
  pthread_mutex_lock(&lock);
  for(size_t i=0;i<count;i++){
    const region *r=&regions[i];
    if(r->shared&&a>=r->lo&&a<r->hi&&r->hi-a>=4){
      result=(r->prot&PROT_READ)?1:-1;break;
    }
  }
  pthread_mutex_unlock(&lock);
  return result;
}
