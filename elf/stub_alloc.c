#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "stub_alloc.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define SLOTS 16384
/* With EOM_ALLOC_CHECK every block ends in a canary. Guest overflows into
 * the host heap are then reported at the next allocator call together with
 * the stub entry point that owns the block. */
#define ALLOC_CANARY UINT64_C(0xE0E0C0FFEE1BAD42)
typedef struct {void *ptr;void *base;size_t size;void *tag;} allocation;
static allocation live[SLOTS];
static size_t used,budget=256ULL*1024*1024,max_one=128ULL*1024*1024;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once=PTHREAD_ONCE_INIT;
static void before_fork(void){pthread_mutex_lock(&lock);}
static void after_fork(void){pthread_mutex_unlock(&lock);}
static void setup(void){pthread_atfork(before_fork,after_fork,after_fork);}
static int check_mode(void){
  static int value=-1;
  if(value<0)value=getenv("EOM_ALLOC_CHECK")?1:0;
  return value;
}
static size_t find(void *ptr){
  for(size_t i=0;i<SLOTS;i++)if(live[i].ptr==ptr)return i;
  return SLOTS;
}
int eom_stub_alloc_init(size_t total,size_t single){
  pthread_once(&once,setup);
  if(!total||!single||single>total){errno=EINVAL;return -1;}
  pthread_mutex_lock(&lock);
  int rc=0;
  if(used){errno=EBUSY;rc=-1;}
  else{budget=total;max_one=single;}
  pthread_mutex_unlock(&lock);return rc;
}
static void write_canary(allocation *slot){
  uint64_t canary=ALLOC_CANARY;
  memcpy((char *)slot->base+slot->size,&canary,sizeof(canary));
}
/* Caller holds the lock. */
static void verify_locked(void){
  if(!check_mode())return;
  for(size_t i=0;i<SLOTS;i++){
    if(!live[i].ptr)continue;
    uint64_t canary=0;
    memcpy(&canary,(char *)live[i].base+live[i].size,sizeof(canary));
    if(canary==ALLOC_CANARY)continue;
    Dl_info info={0};
    dladdr(live[i].tag,&info);
    fprintf(stderr,
            "[ALLOC-CHECK] overflow slot=%zu size=%zu base=%p ptr=%p "
            "canary=%#llx owner=%s\n",
            i,live[i].size,live[i].base,live[i].ptr,
            (unsigned long long)canary,
            info.dli_sname?info.dli_sname:"?");
    _exit(134);
  }
}
static void trace_alloc(const char *what,size_t n,void *tag){
  static int enabled=-1;
  if(enabled<0)enabled=getenv("EOM_TRACE_ALLOC")?1:0;
  if(!enabled)return;
  Dl_info info={0};
  dladdr(tag,&info);
  fprintf(stderr,"[ALLOC] %s(%zu) from %s\n",what,n,
          info.dli_sname?info.dli_sname:"?");
}
static void *allocate(size_t n,int zero){
  pthread_once(&once,setup);
  if(!n)n=1;
  trace_alloc(zero?"calloc":"malloc",n,__builtin_return_address(0));
  pthread_mutex_lock(&lock);
  verify_locked();
  void *ptr=NULL;
  if(n>max_one||n>budget-used){errno=ENOMEM;goto done;}
  size_t slot=find(NULL);
  if(slot==SLOTS){errno=ENOMEM;goto done;}
  size_t bytes=check_mode()?n+16:n;
  ptr=zero?calloc(1,bytes):malloc(bytes);
  if(ptr){
    live[slot]=(allocation){ptr,ptr,n,__builtin_return_address(0)};
    if(check_mode())write_canary(&live[slot]);
    used+=n;
    if(getenv("EOM_TRACE_ALLOC"))fprintf(stderr,"[ALLOC] malloc(%zu) -> %p\n",n,ptr);
  }
done:
  {int saved=errno;pthread_mutex_unlock(&lock);errno=saved;}
  return ptr;
}
void *eom_stub_malloc(size_t n){return allocate(n,0);}
void *eom_stub_aligned_alloc(size_t alignment,size_t n){
  pthread_once(&once,setup);
  trace_alloc("aligned_alloc",n,__builtin_return_address(0));
  if(!alignment||(alignment&(alignment-1))){errno=EINVAL;return NULL;}
  if(!n)n=1;
  size_t total=n+alignment;
  if(total<n){errno=ENOMEM;return NULL;}
  pthread_mutex_lock(&lock);
  verify_locked();
  void *ptr=NULL;
  if(total>max_one||total>budget-used){errno=ENOMEM;goto done;}
  size_t slot=find(NULL);
  if(slot==SLOTS){errno=ENOMEM;goto done;}
  void *raw=malloc(check_mode()?total+16:total);
  if(raw){
    ptr=(void *)(((uintptr_t)raw+alignment-1)&~(uintptr_t)(alignment-1));
    live[slot]=(allocation){ptr,raw,total,__builtin_return_address(0)};
    if(check_mode())write_canary(&live[slot]);
    used+=total;
  }
done:
  {int saved=errno;pthread_mutex_unlock(&lock);errno=saved;}
  return ptr;
}
void *eom_stub_calloc(size_t count,size_t n){
  if(count&&n>SIZE_MAX/count){errno=ENOMEM;return NULL;}
  return allocate(count*n,1);
}
int eom_stub_free(void *ptr){
  if(!ptr)return 0;
  pthread_mutex_lock(&lock);
  verify_locked();
  size_t i=find(ptr);
  if(i==SLOTS){pthread_mutex_unlock(&lock);errno=EINVAL;return -1;}
  used-=live[i].size;void *base=live[i].base;live[i]=(allocation){0};
  free(base);
  pthread_mutex_unlock(&lock);return 0;
}
void *eom_stub_realloc(void *ptr,size_t n){
  if(!ptr)return eom_stub_malloc(n);
  if(!n){eom_stub_free(ptr);return NULL;}
  pthread_mutex_lock(&lock);
  verify_locked();
  size_t i=find(ptr);void *next=NULL;
  if(i==SLOTS){errno=EINVAL;goto done;}
  if(live[i].ptr!=live[i].base){
    /* Aligned allocation: cannot hand the interior pointer to realloc. */
    size_t old_size=live[i].size;
    pthread_mutex_unlock(&lock);
    next=eom_stub_malloc(n);
    if(next){memcpy(next,ptr,old_size<n?old_size:n);eom_stub_free(ptr);}
    return next;
  }
  if(n>max_one||n>budget-used+live[i].size){errno=ENOMEM;goto done;}
  size_t bytes=check_mode()?n+16:n;
  next=realloc(ptr,bytes);
  if(next){
    used=used-live[i].size+n;
    live[i]=(allocation){next,next,n,__builtin_return_address(0)};
    if(check_mode())write_canary(&live[i]);
  }
done:
  {int saved=errno;pthread_mutex_unlock(&lock);errno=saved;}
  return next;
}
char *eom_stub_strdup(const char *s){
  if(!s){errno=EINVAL;return NULL;}
  size_t n=strnlen(s,max_one);
  if(n==max_one){errno=ENOMEM;return NULL;}
  char *p=eom_stub_malloc(n+1);
  if(p)memcpy(p,s,n+1);
  return p;
}
size_t eom_stub_alloc_bytes(void){
  pthread_mutex_lock(&lock);size_t n=used;pthread_mutex_unlock(&lock);return n;
}
size_t eom_stub_malloc_usable_size(const void *ptr){
  pthread_mutex_lock(&lock);
  size_t i=find((void *)ptr);
  size_t n=i==SLOTS?0:live[i].size;
  pthread_mutex_unlock(&lock);
  return n;
}
