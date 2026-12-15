#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "guest_shared_futex.h"
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#if defined(__APPLE__)
extern int __ulock_wait2(uint32_t,void *,uint64_t,uint64_t,uint64_t) __attribute__((weak_import));
extern int __ulock_wake(uint32_t,void *,uint64_t);
#define EOM_UL_SHARED 3u
#define EOM_UL_WAKE_ALL 0x100u
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif
static int fail(int e){errno=e;return -1;}
int eom_shared_futex(uint32_t *addr,int op,uint32_t val,const struct timespec *timeout,int mask){
  if(!addr)return fail(EFAULT);
  if((uintptr_t)addr&3)return fail(EINVAL);
  int base=op&~256;
  if(base!=0&&base!=1&&base!=9&&base!=10)return fail(ENOSYS);
  if((op&256)&&base!=9)return fail(ENOSYS);
  if((base==9||base==10)&&mask!=-1)return fail(mask?ENOSYS:EINVAL);
  int waiting=base==0||base==9;
  if(!waiting){
    if(val>INT_MAX)return fail(EINVAL);
    if(!val)return 0;
    if(val!=1&&val!=INT_MAX)return fail(ENOSYS);
  }else if(timeout&&(timeout->tv_sec<0||timeout->tv_nsec<0||timeout->tv_nsec>=1000000000L))
    return fail(EINVAL);
#if defined(__APPLE__)
  if(waiting){
    if(!__ulock_wait2)return fail(ENOSYS);
    if(__atomic_load_n(addr,__ATOMIC_ACQUIRE)!=val)return fail(EAGAIN);
    uint64_t ns=0;
    if(timeout){
      struct timespec t=*timeout;
      if(base==9){
        struct timespec now;
        if(clock_gettime(op&256?CLOCK_REALTIME:CLOCK_MONOTONIC,&now))return -1;
        if(t.tv_sec<now.tv_sec||(t.tv_sec==now.tv_sec&&t.tv_nsec<=now.tv_nsec))return fail(ETIMEDOUT);
        t.tv_sec-=now.tv_sec;t.tv_nsec-=now.tv_nsec;
        if(t.tv_nsec<0){t.tv_sec--;t.tv_nsec+=1000000000L;}
      }
      if((uint64_t)t.tv_sec>(UINT64_MAX-(uint64_t)t.tv_nsec)/1000000000ULL)return fail(EINVAL);
      ns=(uint64_t)t.tv_sec*1000000000ULL+(uint64_t)t.tv_nsec;
      if(!ns)return fail(ETIMEDOUT);
    }
    int r=__ulock_wait2(EOM_UL_SHARED,addr,val,ns,0);
    return r<0?-1:0;
  }
  int r=__ulock_wake(EOM_UL_SHARED|(val==INT_MAX?EOM_UL_WAKE_ALL:0),addr,0);
  /* XNU reports success rather than a precise number of woken waiters. */
  if(r<0)return errno==ENOENT?0:-1;
  return 1;
#elif defined(__linux__)
  return (int)syscall(SYS_futex,addr,op,val,waiting?timeout:NULL,NULL,mask);
#else
  return fail(ENOSYS);
#endif
}
