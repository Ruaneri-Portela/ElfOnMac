#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_vm.h"
#include "eom/guest_shared_futex.h"
#include <sys/stat.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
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
typedef struct {
  uintptr_t lo,hi;
  int image,prot,anonymous,shared,jit;
  struct eom_sf_key backing;
} region;

static region regions[MAX_REGIONS];
static int remap_jit_preserve(uintptr_t addr, size_t size, int prot);
static int rwx_elf_split_locked(uintptr_t addr, size_t size);
/* Desktop guests reserve large address-space pools up front (Chromium's
 * allocator reserves 32 GiB PROT_NONE), so the defaults must not treat the
 * virtual reservation as committed memory. */
static size_t count,used,page,budget=8ULL*1024*1024*1024*1024,single=4ULL*1024*1024*1024*1024;
/* Recursive so a fault that interrupts our own critical section can re-enter
 * the registry lock from the signal handler; another thread still blocks. */
static pthread_mutex_t lock=PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
/* Depth of registry locks held by this thread. A fault handler that re-enters
 * the recursive mutex sees depth > 0 and must not trust the table: the
 * interrupted code may be halfway through insert()/erase(). */
static __thread int vm_lock_depth;
static void vm_lock(void){pthread_mutex_lock(&lock);vm_lock_depth++;}
static void vm_unlock(void){vm_lock_depth--;pthread_mutex_unlock(&lock);}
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
static void prepare_fork(void){vm_lock();}
static void after_fork_parent(void){vm_unlock();}
static void after_fork_child(void){
  /* The child has no thread that owns the inherited recursive mutex:
   * reinitialize it rather than unlocking from a foreign thread. */
  pthread_mutex_t fresh=PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
  lock=fresh;
  vm_lock_depth=0;
}
static void init_once(void){
  long n=sysconf(_SC_PAGESIZE);
  page=n>0?(size_t)n:4096;
  pthread_atfork(prepare_fork,after_fork_parent,after_fork_child);
}
static int err(int e){errno=e;return -1;}
/* Fault-context callers must not inspect a partially updated registry,
 * recursively acquire its mutex, or wait for another thread. Keep depth
 * accounting identical to vm_lock()/vm_unlock(). This is a best-effort
 * guard, not a claim that pthread mutexes are async-signal-safe. */
static int vm_try_lock(void) {
  if (vm_lock_depth != 0)
    return EBUSY;
  int rc = pthread_mutex_trylock(&lock);
  if (!rc)
    vm_lock_depth++;
  return rc;
}
static int bounds(void *addr,size_t len,uintptr_t *lo,uintptr_t *hi){
  uintptr_t a=(uintptr_t)addr;
  if(!len || (a&(page-1)) || len>SIZE_MAX-(page-1))return err(EINVAL);
  size_t n=(len+page-1)&~(page-1);
  if(n>UINTPTR_MAX-a)return err(EINVAL);
  *lo=a;*hi=a+n;return 0;
}
/* Linux's advertised page size may differ from Darwin's mapping page.
 * Keep the requested interval exact; only expand non-destructive host
 * queries after checking for overflow. */
static int guest_bounds(void *addr,size_t len,size_t gp,uintptr_t *lo,uintptr_t *hi){
  uintptr_t a=(uintptr_t)addr;
  if(gp<4096||gp>65536||(gp&(gp-1))||(a&(gp-1))||
     len>SIZE_MAX-(gp-1))return err(EINVAL);
  size_t n=(len+gp-1)&~(gp-1);
  if(n>UINTPTR_MAX-a)return err(EINVAL);
  *lo=a;*hi=a+n;return 0;
}
static int host_bounds(uintptr_t lo,uintptr_t hi,uintptr_t *a,uintptr_t *b){
  if(hi>UINTPTR_MAX-(page-1))return err(EINVAL);
  *a=lo&~(uintptr_t)(page-1);
  *b=(hi+page-1)&~(uintptr_t)(page-1);
  return 0;
}
static int overlap(uintptr_t lo,uintptr_t hi){
  for(size_t i=0;i<count;i++)if(lo<regions[i].hi&&regions[i].lo<hi)return 1;
  return 0;
}
/* Order-independent fallback: a fault handler can re-enter the registry while
 * the interrupted thread is inside insert()/erase(), so the table may be
 * observed mid-update (unsorted or briefly overlapping). Walk to whatever
 * region covers cur instead of assuming ascending order. */
static int covered_any(uintptr_t lo,uintptr_t hi,int dynamic,int require,int anonymous){
  uintptr_t cur=lo;
  while(cur<hi){
    uintptr_t next=cur;
    for(size_t i=0;i<count;i++){
      region *r=&regions[i];
      if(r->lo<=cur&&r->hi>next&&!(dynamic&&r->image)&&
         !(anonymous&&!r->anonymous)&&(!require||(r->prot&require)==require))
        next=r->hi;
    }
    if(next==cur)return 0;
    cur=next;
  }
  return 1;
}
static int covered(uintptr_t lo,uintptr_t hi,int dynamic,int require,int anonymous){
  uintptr_t cur=lo;
  for(size_t i=0;i<count&&cur<hi;i++){
    region *r=&regions[i];
    if(r->hi<=cur)continue;
    if(r->lo>cur||(dynamic&&r->image)||(anonymous&&!r->anonymous)||
       (require&&(r->prot&require)!=require))
      return covered_any(lo,hi,dynamic,require,anonymous);
    cur=r->hi;
  }
  return cur>=hi?1:covered_any(lo,hi,dynamic,require,anonymous);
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
  /* Multiple page splits can consume more entries than an operation's
   * initial estimate. A full table must never overwrite adjacent globals. */
  if(count>=MAX_REGIONS){
    static const char msg[]="[VM] region registry exhausted\n";
    (void)write(STDERR_FILENO,msg,sizeof(msg)-1);
    _exit(127);
  }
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
      regions[i].hi=pos;
      if(r.backing.kind) r.backing.offset += pos-r.lo;
      r.lo=pos;insert(r);return;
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
       a->shared==b->shared&&a->jit==b->jit&&
       a->backing.kind==b->backing.kind&&a->backing.object==b->backing.object&&
       a->backing.device==b->backing.device&&
       (!a->backing.kind || a->backing.offset+(a->hi-a->lo)==b->backing.offset)){
      a->hi=b->hi;memmove(b,b+1,(count-i-1)*sizeof(region));count--;
    }else i++;
  }
}
int eom_vm_init(size_t max,size_t one){
  pthread_once(&once,init_once);
  if(!max||!one||one>max)return err(EINVAL);
  vm_lock();
  if(count){vm_unlock();return err(EBUSY);}
  budget=max;single=one;vm_unlock();return 0;
}
int eom_vm_register_image(void *addr,size_t len){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  vm_lock();
  int rc=0;
  if(vmdbg())fprintf(stderr,"[VM] register_image %#lx-%#lx\n",(unsigned long)lo,(unsigned long)hi);
  if(count>=MAX_REGIONS||overlap(lo,hi))rc=err(EINVAL);
  /* Loader images and the guest heap are registered while writable.
   * Final segment/RELRO protections must go through eom_vm_protect so
   * ownership and permissions agree with the real mappings. */
  else insert((region){lo,hi,1 /*image*/,PROT_READ|PROT_WRITE,0,0,0});
  vm_unlock();return rc;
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

static void *eom_vm_map_region(void *addr,size_t len,int prot,int flags,int fd,off_t off,int noreplace,
                    size_t padding){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;
  int fixed=!!(flags&MAP_FIXED);
  if(bounds((fixed||noreplace)?addr:NULL,len,&lo,&hi))return MAP_FAILED;
  size_t n=hi-lo;
  if(prot&~(PROT_READ|PROT_WRITE|PROT_EXEC)){errno=EINVAL;return MAP_FAILED;}
  vm_lock();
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
  }else if(fixed){
    /* Only explicitly requested MAP_FIXED over guest-owned memory may
     * replace mappings. A plain hint must remain non-destructive: a host
     * allocation could occupy a previously free range before mmap. */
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
        fprintf(stderr,"[VM] fixed %#llx-%#llx replaces %#llx-%#llx prot=%d jit=%d anon=%d image=%d\n",
                (unsigned long long)lo,(unsigned long long)hi,
                (unsigned long long)r->lo,(unsigned long long)r->hi,
                r->prot,r->jit,r->anonymous,r->image);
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
  region mapped = {lo,hi,0,prot,!!(flags&MAP_ANON)&&!!(flags&MAP_PRIVATE),
                   !!(flags&MAP_SHARED),!!(flags&MAP_JIT),{0}};
  if (mapped.shared) {
    if (flags & MAP_ANON) {
      uint64_t nonce[2];
      arc4random_buf(nonce, sizeof(nonce));
      mapped.backing = (struct eom_sf_key){2, nonce[0], nonce[1], 0};
    } else {
      struct stat st;
      if (fd >= 0 && fstat(fd, &st) == 0)
        mapped.backing = (struct eom_sf_key){1, (uint64_t)st.st_ino,
                                            (uint64_t)st.st_dev, (uint64_t)off};
    }
  }
  insert(mapped);
  used+=n;coalesce();
  /* The host refused RWX/RX: the range is mapped without PROT_EXEC and
   * executable pages are moved to MAP_JIT. Writes to RWX pages are replayed
   * by the JIT store handler. */
  if(map_prot!=prot){
    if((prot & PROT_WRITE) && rwx_elf_split_locked(lo,hi-lo)==0) {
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
   vm_unlock();errno=saved;}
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
  vm_lock();int rc;
  if(!covered(lo,hi,1,0,0))rc=err(EPERM);
  else if(count>MAX_REGIONS-2)rc=err(ENOMEM);
  else if(!(rc=munmap(addr,hi-lo)))erase(lo,hi);
  vm_verify_locked("unmap", lo, hi);
  int saved=errno;vm_unlock();errno=saved;return rc;
}

/* Destructive guest unmap must not silently round a 4 KiB request into
 * a 16 KiB host page. Until logical holes/backing ownership are supported,
 * reject partial host-page unmap without modifying any mapping. */
int eom_vm_unmap_guest(void *addr,size_t len,size_t gp){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;
  if(!len)return err(EINVAL);
  if(guest_bounds(addr,len,gp,&lo,&hi))return -1;
  if((lo|hi)&(page-1))return err(ENOTSUP);
  return eom_vm_unmap(addr,hi-lo);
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
      uintptr_t a = r->lo > p ? r->lo : p;
      uintptr_t b = r->hi < p + page ? r->hi : p + page;
      if (a >= lo && b <= hi)
        continue; /* this page intersection is fully inside the request */
      eff |= r->prot;
    }
    /* A host page cannot be RWX on ordinary memory. Prefer the requested
     * protection over turning the page into MAP_JIT: a MAP_JIT mapping that
     * became RWX can never be mprotect()ed again, and guests (glibc's loader)
     * do mprotect(PROT_NONE) on the gaps right after mapping a library. */
    int degraded = 0;
    if ((eff & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC) && eff != prot) {
      eff = prot;
      degraded = 1;
    }
    if (mprotect((void *)p, page, eff)) {
      if ((eff & (PROT_WRITE | PROT_EXEC)) != (PROT_WRITE | PROT_EXEC)) {
        if (getenv("EOM_DEBUG_MMAP"))
          fprintf(stderr, "[PROT-SUB] p=%#lx lo=%#lx hi=%#lx prot=%d eff=%d FAILED errno=%d\n",
                  (unsigned long)p, (unsigned long)lo, (unsigned long)hi, prot, eff, errno);
        return -1;
      }
      /* The union is RWX, which Darwin refuses on ordinary memory. Turn the
       * whole host page into a MAP_JIT mapping (preserving its contents) so
       * it can stay executable while neighbouring sub-ranges are writable;
       * writes to those sub-ranges are replayed by the JIT store handler.
       * Never remap a sub-page range here: mach_vm_remap rounds to the host
       * page and would shift the contents of its neighbours. */
      if (remap_jit_preserve(p, page, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        if (getenv("EOM_DEBUG_MMAP"))
          fprintf(stderr, "[PROT-SUB] p=%#lx jit remap FAILED errno=%d\n", (unsigned long)p, errno);
        return -1;
      }
      split(p);
      split(p + page);
      for (size_t i = 0; i < count; i++)
        if (regions[i].lo >= p && regions[i].hi <= p + page)
          regions[i].jit = 1;
      if (mprotect((void *)p, page, eff)) {
        if (getenv("EOM_DEBUG_MMAP"))
          fprintf(stderr, "[PROT-SUB] p=%#lx jit mprotect(%d) FAILED errno=%d\n", (unsigned long)p,
                  eff, errno);
        return -1;
      }
      if (getenv("EOM_DEBUG_MMAP"))
        fprintf(stderr, "[PROT-SUB] p=%#lx lo=%#lx hi=%#lx prot=%d eff=%d via MAP_JIT\n",
                (unsigned long)p, (unsigned long)lo, (unsigned long)hi, prot, eff);
    } else {
      if (degraded) {
        /* The page stays ordinary RX, but neighbouring 4 KiB slices keep RW
         * intent in the registry. Mark them JIT-shared so a write fault in
         * those slices is replayed with a temporary mprotect. */
        split(p);
        split(p + page);
        for (size_t i = 0; i < count; i++)
          if (regions[i].lo >= p && regions[i].hi <= p + page)
            regions[i].jit = 1;
      }
      if (getenv("EOM_DEBUG_MMAP") && eff != prot)
        fprintf(stderr, "[PROT-SUB] p=%#lx lo=%#lx hi=%#lx prot=%d eff=%d ok\n",
                (unsigned long)p, (unsigned long)lo, (unsigned long)hi, prot, eff);
    }
  }
  return 0;
}

int eom_vm_protect(void *addr,size_t len,int prot){
  trace_op("protect",(uintptr_t)addr,len,prot);
  pthread_once(&once,init_once);
  if(!len)return 0;
  /* Keep the exact guest range instead of rounding it up to host pages:
   * a 4 KiB guest protection inside a 16 KiB host page must not be widened
   * to the whole page. */
  const size_t gp = page > 4096 ? 4096 : page;
  uintptr_t a = (uintptr_t)addr;
  if((a & (gp - 1)) || len > SIZE_MAX - (page - 1))return err(EINVAL);
  size_t rounded = (len + gp - 1) & ~(size_t)(gp - 1);
  if (rounded > UINTPTR_MAX - a) return err(EINVAL);
  uintptr_t lo = a, hi = a + rounded;
  if(prot&~(PROT_READ|PROT_WRITE|PROT_EXEC))return err(EINVAL);
  vm_lock();int rc;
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
  else if (partial) {
    /* Never fall through to whole-host-page remap helpers with a subpage
     * address: Mach rounds the range and can replace adjacent JIT/data. */
    rc = protect_subpage(lo,hi,prot);
  }
  else if((rc=mprotect(addr,hi-lo,prot))){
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
  int saved=errno;vm_unlock();errno=saved;return rc;
}

int eom_vm_advise_guest(void *addr,size_t len,int advice,size_t gp){
  trace_op("advise",(uintptr_t)addr,len,advice);
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(guest_bounds(addr,len,gp,&lo,&hi))return -1;
  if(!len)return 0;
  vm_lock();int rc=0;
  if(!covered(lo,hi,1,0,0))rc=err(EPERM);
  else if(advice==4 && covered(lo,hi,1,0,1)){
    /* MAP_FIXED and Mach remap round to host pages. Preflight all
     * intersections before modifying anything: a partial writable ordinary
     * page can be zeroed in place; a read-only or JIT partial page cannot
     * safely be discarded without changing its neighbours' protections. */
    for(size_t i=0;i<count;i++){
      region r=regions[i];uintptr_t a=r.lo>lo?r.lo:lo,b=r.hi<hi?r.hi:hi;
      if(a>=b)continue;
      if(((a|b)&(page-1))&&(r.jit||!(r.prot&PROT_WRITE))){
        rc=err(ENOTSUP);break;
      }
    }
    for(size_t i=0;!rc&&i<count;i++){
      region r=regions[i];uintptr_t a=r.lo>lo?r.lo:lo,b=r.hi<hi?r.hi:hi;
      if(a>=b)continue;
      if((a|b)&(page-1)){
        /* Zero only the requested bytes, never replace a neighbouring
         * Linux page sharing this Darwin page. */
        memset((void *)a,0,b-a);
      }else if(r.jit)
        rc=map_zeroed_jit(a,b-a,r.prot);
      else if(mmap((void *)a,b-a,r.prot,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0)==MAP_FAILED)
        rc=-1;
    }
  }else if(advice==4)rc=err(ENOTSUP); /* file-backed discard not emulated */
  else if(advice==0||advice==1||advice==2||advice==3){
    uintptr_t a,b;
    if(host_bounds(lo,hi,&a,&b))rc=-1;
    else if(!covered(a,b,1,0,0))rc=err(EPERM);
    else rc=madvise((void *)a,b-a,advice==0?MADV_NORMAL:advice==1?MADV_RANDOM:advice==2?MADV_SEQUENTIAL:MADV_WILLNEED);
  }
  else if(advice==8)rc=0; /* MADV_FREE: lazy no-op */
  else rc=err(EINVAL);
  vm_verify_locked("advise", lo, hi);
  int saved=errno;vm_unlock();errno=saved;return rc;
}
int eom_vm_advise(void *addr,size_t len,int advice){
  pthread_once(&once,init_once);
  return eom_vm_advise_guest(addr,len,advice,page);
}
int eom_vm_sync(void *addr,size_t len,int flags){
  pthread_once(&once,init_once);
  uintptr_t lo,hi;if(bounds(addr,len,&lo,&hi))return -1;
  if(flags&~7 || (flags&1&&flags&4))return err(EINVAL);
  int mf=(flags&1?MS_ASYNC:0)|(flags&2?MS_INVALIDATE:0)|(flags&4?MS_SYNC:0);
  vm_lock();
  int rc=covered(lo,hi,1,0,0)?msync(addr,hi-lo,mf):err(EPERM);
  int saved=errno;vm_unlock();errno=saved;return rc;
}
int eom_vm_mincore_guest(void *addr,size_t len,unsigned char *vec,size_t gp){
  pthread_once(&once,init_once);
  uintptr_t lo,hi,a,b;
  if(guest_bounds(addr,len,gp,&lo,&hi))return -1;
  if(!len)return 0;
  if(!vec)return err(EFAULT);
  if(host_bounds(lo,hi,&a,&b))return -1;
  size_t n=(b-a)/page;
  unsigned char *hostvec=malloc(n);
  if(!hostvec)return err(ENOMEM);
  vm_lock();
  int rc=covered(lo,hi,0,0,0)&&covered(a,b,0,0,0)?
         mincore((void *)a,b-a,(void *)hostvec):err(ENOMEM);
  if(!rc){
    /* One Linux output byte per advertised guest page. When a guest page
     * spans several host pages, report it resident only if all are resident. */
    size_t i=0;
    for(uintptr_t q=lo;q<hi;q+=gp){
      size_t first=(q-a)/page,last=(q+gp-1-a)/page;
      unsigned char resident=1;
      for(size_t j=first;j<=last;j++)resident&=hostvec[j]&1;
      vec[i++]=resident;
    }
  }
  int saved=errno;vm_unlock();free(hostvec);errno=saved;return rc;
}
int eom_vm_mincore(void *addr,size_t len,unsigned char *vec){
  pthread_once(&once,init_once);
  return eom_vm_mincore_guest(addr,len,vec,page);
}
/* 1 when [lo,hi) overlaps a registered guest region not contained in the
 * [ex_lo,ex_hi) exception (the loader's own arena). Used before carving JIT
 * pages: a guest stack reserved there must never be re-protected. */
int eom_vm_overlaps_registered_except(uintptr_t lo,uintptr_t hi,uintptr_t ex_lo,uintptr_t ex_hi){
  pthread_once(&once,init_once);
  vm_lock();
  int hit=0;
  for(size_t i=0;i<count&&!hit;i++){
    region *r=&regions[i];
    if(r->hi<=lo||r->lo>=hi)continue;
    if(ex_lo<ex_hi&&r->lo>=ex_lo&&r->hi<=ex_hi)continue;
    hit=1;
  }
  vm_unlock();
  return hit;
}
/* Byte-granular access checks must not reject unaligned fields or round
 * across an unrelated protected page. Keep these checks limited to dynamic
 * guest mappings (callers such as mremap depend on that ownership rule). */
static int can_access(void *addr,size_t len,int prot){
  uintptr_t lo=(uintptr_t)addr;
  if(!len)return 1;
  if(len>UINTPTR_MAX-lo)return 0;
  pthread_once(&once,init_once);
  vm_lock();int yes=covered(lo,lo+len,1,prot,0);
  vm_unlock();return yes;
}
int eom_vm_can_read(void *addr,size_t len){return can_access(addr,len,PROT_READ);}
int eom_vm_can_write(void *addr,size_t len){return can_access(addr,len,PROT_WRITE);}

#if defined(__aarch64__) || defined(__arm64__)
/* A plain RW guest range can share its host page with a MAP_JIT sub-range.
 * Darwin's per-thread W^X then makes writes to the RW part fault even though
 * the page's Mach protection is writable: allow the same replay we use for
 * the JIT part itself. */
static int host_page_has_jit(uintptr_t addr) {
  uintptr_t p = addr & ~(uintptr_t)(page - 1);
  for (size_t i = 0; i < count; i++)
    if (regions[i].jit && regions[i].hi > p && regions[i].lo < p + page)
      return 1;
  return 0;
}

/* Authoritative Mach view of the pc page, used only when the registry is
 * observed mid-update from a re-entrant fault handler. */
static int mach_pc_executable(uintptr_t pc) {
  mach_vm_address_t a = pc;
  mach_vm_size_t sz = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t obj = MACH_PORT_NULL;
  kern_return_t kr = mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
  if (obj != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), obj);
  return kr == KERN_SUCCESS && pc >= a && pc < a + sz && (info.protection & VM_PROT_EXECUTE);
}

static int host_page_wx_shared(uintptr_t addr) {
  uintptr_t p = addr & ~(uintptr_t)(page - 1);
  if (!host_page_has_jit(addr))
    return 0;
  mach_vm_address_t a = p;
  mach_vm_size_t sz = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t obj = MACH_PORT_NULL;
  kern_return_t kr = mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
  if (obj != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), obj);
  return kr == KERN_SUCCESS && a <= p && (info.protection & VM_PROT_WRITE);
}

int eom_vm_jit_store(uintptr_t pc, uintptr_t addr, const void *src, size_t size, int release,
                     void (*write_protect)(int)) {
  /* A fault can interrupt VM code that already holds the lock, so never
   * wait forever. Another thread normally releases it within microseconds:
   * spin briefly before giving up. Hold the lock until the store completes
   * so the target cannot be unmapped or replaced after validation. */
  if (size == 0 || size > 1024)
    return 0;
  int locked = vm_try_lock();
  if (locked) {
    if (getenv("EOM_DEBUG_ABORT"))
      fprintf(stderr, "[JITSTORE] vm lock busy pc=%#lx addr=%#lx\n", (unsigned long)pc,
              (unsigned long)addr);
    return 0;
  }
  int done = 0;
  const char *why = "no-region";
  if (getenv("EOM_DEBUG_ABORT")) {
    mach_vm_address_t ma = addr;
    mach_vm_size_t ms = 0;
    vm_region_basic_info_data_64_t mi;
    mach_msg_type_number_t mc = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t mo = MACH_PORT_NULL;
    kern_return_t mk = mach_vm_region(mach_task_self(), &ma, &ms, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&mi, &mc, &mo);
    if (mo != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), mo);
    uintptr_t qlo = 0, qhi = 0;
    int qp = 0, qs = 0, qa = 0;
    int qr = eom_vm_query_try((void *)addr, &qlo, &qhi, &qp, &qs, &qa);
    fprintf(stderr, "[JITSTORE] no-region addr=%#lx pc=%#lx pcexec=%d mach kr=%d %#llx-%#llx prot=%#x reg=%d %#lx-%#lx prot=%#x\n",
            (unsigned long)addr, (unsigned long)pc,
            (int)covered(pc, pc + sizeof(uint32_t), 0, PROT_EXEC, 0), (int)mk,
            (unsigned long long)ma, (unsigned long long)(ma + ms),
            mk == KERN_SUCCESS ? (unsigned)mi.protection : 0u, qr,
            (unsigned long)qlo, (unsigned long)qhi, qp);
    for (size_t i = 0; i < count; i++) {
      const region *r = &regions[i];
      if (r->hi <= addr - 0x1000000 || r->lo >= addr + 0x1000000)
        continue;
      fprintf(stderr, "[JITSTORE]   near %#lx-%#lx prot=%d jit=%d anon=%d img=%d\n",
              (unsigned long)r->lo, (unsigned long)r->hi, r->prot, r->jit, r->anonymous,
              r->image);
    }
    for (size_t i = 0; i < count; i++) {
      const region *r = &regions[i];
      if (pc < r->lo || pc >= r->hi)
        continue;
      fprintf(stderr,
              "[JITSTORE]   pc-in[%zu] %#lx-%#lx prot=%d jit=%d anon=%d img=%d shared=%d\n",
              i, (unsigned long)r->lo, (unsigned long)r->hi, r->prot, r->jit,
              r->anonymous, r->image, r->shared);
    }
    {
      uintptr_t cur = pc;
      for (size_t i = 0; i < count; i++) {
        const region *r = &regions[i];
        if (r->hi <= cur)
          continue;
        if (r->lo > cur) {
          fprintf(stderr,
                  "[JITSTORE]   covered-stop i=%zu cur=%#lx at %#lx-%#lx prot=%d\n",
                  i, (unsigned long)cur, (unsigned long)r->lo, (unsigned long)r->hi,
                  r->prot);
          break;
        }
        cur = r->hi;
      }
    }
    {
      mach_vm_address_t pa = pc;
      mach_vm_size_t psz = 0;
      vm_region_basic_info_data_64_t pinfo;
      mach_msg_type_number_t pcnt = VM_REGION_BASIC_INFO_COUNT_64;
      mach_port_t pobj = MACH_PORT_NULL;
      kern_return_t pkr = mach_vm_region(mach_task_self(), &pa, &psz,
                                         VM_REGION_BASIC_INFO_64,
                                         (vm_region_info_t)&pinfo, &pcnt, &pobj);
      if (pobj != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), pobj);
      fprintf(stderr, "[JITSTORE]   pc-mach kr=%d %#llx-%#llx prot=%#x\n", (int)pkr,
              (unsigned long long)pa, (unsigned long long)(pa + psz),
              pkr == KERN_SUCCESS ? (unsigned)pinfo.protection : 0u);
    }
  }
  int pc_exec = covered(pc, pc + sizeof(uint32_t), 0, PROT_EXEC, 0);
  if (!pc_exec && mach_pc_executable(pc)) {
    pc_exec = 1;
    if (getenv("EOM_DEBUG_ABORT"))
      fprintf(stderr, "[JITSTORE] mach pc fallback pc=%#lx\n", (unsigned long)pc);
  }
  if (pc_exec) {
    for (size_t i = 0; i < count; i++) {
      const region *r = &regions[i];
      if (!r->anonymous || r->image || addr < r->lo || addr >= r->hi ||
          size > r->hi - addr)
        continue;
      /* The JIT writes its own code buffer even when the registry shows it
       * RX (W^X split) and plain RW neighbours share the same host page.
       * Both are replayable when the page is MAP_JIT and Mach-writable. */
      if (!r->jit && !(r->prot & PROT_WRITE))
        continue;
      uintptr_t hp = addr & ~(uintptr_t)(page - 1);
      int temp_rw = 0;
      if (!host_page_wx_shared(addr)) {
        /* protect_subpage() had to degrade this shared host page to the
         * requested RX (Darwin refuses RWX on ordinary memory). The page
         * is still JIT-shared, so drop execute just for the store and
         * restore it after. Never touch the page we are executing from. */
        if (!host_page_has_jit(addr) || (pc >= hp && pc < hp + page))
          continue;
        if (mprotect((void *)hp, page, PROT_READ | PROT_WRITE))
          continue;
        temp_rw = 1;
      }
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
      if (temp_rw)
        mprotect((void *)hp, page, PROT_READ | PROT_EXEC);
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
  if (getenv("EOM_DEBUG_ABORT")) {
    sigset_t now;
    pthread_sigmask(SIG_SETMASK, NULL, &now);
    fprintf(stderr, "[JITSTORE] pc=%#lx addr=%#lx size=%zu -> %s th=%p ill_blocked=%d\n",
            (unsigned long)pc, (unsigned long)addr, size, why, (void *)pthread_self(),
            sigismember(&now, SIGILL));
  }
  vm_unlock();
  return done;
}
#endif

/* In-process exec keeps this address space: the previous image's entries are
 * stale once the new image is mapped and registers itself. Image entries do
 * not count toward the byte budget, so drop them without touching `used`. */
void eom_vm_erase_images(void) {
  pthread_once(&once, init_once);
  vm_lock();
  for (size_t i = 0; i < count;) {
    if (regions[i].image) {
      memmove(regions + i, regions + i + 1, (count - i - 1) * sizeof(region));
      count--;
    } else
      i++;
  }
  coalesce();
  vm_unlock();
}

size_t eom_vm_bytes(void){
  vm_lock();size_t n=used;vm_unlock();return n;
}

/* 1 = readable shared mapping, -1 = shared but inaccessible, 0 = local. */
/* Debug helper: find 8-byte words equal to needle in readable anonymous
 * regions, bounded by budget bytes scanned. */
size_t eom_vm_find_word(uint64_t needle,uintptr_t *out,size_t max,size_t budget){
  size_t n=0,scanned=0;
  pthread_once(&once,init_once);
  vm_lock();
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
  vm_unlock();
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
  vm_lock();
  int r=query_locked((uintptr_t)addr,lo,hi,prot,shared,anon);
  vm_unlock();
  return r;
}

/* Non-blocking query for signal handlers: the interrupted thread may hold
 * the registry lock, so never wait for it. 0 also covers contention. */
int eom_vm_query_try(const void *addr,uintptr_t *lo,uintptr_t *hi,int *prot,int *shared,int *anon){
  pthread_once(&once,init_once);
  if (vm_try_lock())
    return 0;
  int r=query_locked((uintptr_t)addr,lo,hi,prot,shared,anon);
  vm_unlock();
  return r;
}


int eom_vm_futex_shared(const void *addr){
  uintptr_t a=(uintptr_t)addr;
  int result=0;
  vm_lock();
  for(size_t i=0;i<count;i++){
    const region *r=&regions[i];
    if(r->shared&&a>=r->lo&&a<r->hi&&r->hi-a>=4){
      result=(r->prot&PROT_READ)?1:-1;break;
    }
  }
  vm_unlock();
  return result;
}

/* Preserve the backing identity through split/coalesce, protection changes
 * and fork; independent file mappings now rendezvous at the same offset. */
int eom_vm_futex_key(const void *addr, struct eom_sf_key *key) {
  uintptr_t a=(uintptr_t)addr;
  int found=0;
  vm_lock();
  for(size_t i=0;i<count;i++){
    const region *r=&regions[i];
    if(r->shared && r->backing.kind && a>=r->lo && a<r->hi && r->hi-a>=4){
      *key=r->backing;
      key->offset += a-r->lo;
      found=1;
      break;
    }
  }
  vm_unlock();
  return found;
}
