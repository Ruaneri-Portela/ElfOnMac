#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "stub_alloc.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define SLOTS 16384
typedef struct {void *ptr;size_t size;} allocation;
static allocation live[SLOTS];
static size_t used,budget=256ULL*1024*1024,max_one=128ULL*1024*1024;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once=PTHREAD_ONCE_INIT;
static void before_fork(void){pthread_mutex_lock(&lock);}
static void after_fork(void){pthread_mutex_unlock(&lock);}
static void setup(void){pthread_atfork(before_fork,after_fork,after_fork);}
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
static void *allocate(size_t n,int zero,size_t alignment){
  pthread_once(&once,setup);
  if(!n)n=1;
  pthread_mutex_lock(&lock);
  void *ptr=NULL;
  if(n>max_one||n>budget-used){errno=ENOMEM;goto done;}
  size_t slot=find(NULL);
  if(slot==SLOTS){errno=ENOMEM;goto done;}
  if(alignment){
    int e=posix_memalign(&ptr,alignment,n);
    if(e){errno=e;ptr=NULL;}
  }else ptr=zero?calloc(1,n):malloc(n);
  if(ptr){live[slot]=(allocation){ptr,n};used+=n;}
done:
  {int saved=errno;pthread_mutex_unlock(&lock);errno=saved;}
  return ptr;
}
void *eom_stub_malloc(size_t n){return allocate(n,0,0);}
void *eom_stub_calloc(size_t count,size_t n){
  if(count&&n>SIZE_MAX/count){errno=ENOMEM;return NULL;}
  return allocate(count*n,1,0);
}
void *eom_stub_memalign(size_t alignment,size_t n){
  if(alignment<sizeof(void *)||(alignment&(alignment-1))){
    errno=EINVAL;return NULL;
  }
  return allocate(n,0,alignment);
}
int eom_stub_free(void *ptr){
  if(!ptr)return 0;
  pthread_mutex_lock(&lock);
  size_t i=find(ptr);
  if(i==SLOTS){pthread_mutex_unlock(&lock);errno=EINVAL;return -1;}
  used-=live[i].size;live[i]=(allocation){0};
  free(ptr);
  pthread_mutex_unlock(&lock);return 0;
}
void *eom_stub_realloc(void *ptr,size_t n){
  if(!ptr)return eom_stub_malloc(n);
  if(!n){eom_stub_free(ptr);return NULL;}
  pthread_mutex_lock(&lock);
  size_t i=find(ptr);void *next=NULL;
  if(i==SLOTS){errno=EINVAL;goto done;}
  if(n>max_one||n>budget-used+live[i].size){errno=ENOMEM;goto done;}
  /* POSIX aligned blocks can be freed, but are not guaranteed to be
   * accepted by host realloc. Copy instead, retaining the tracked budget. */
  next=malloc(n);
  if(next){memcpy(next,ptr,n<live[i].size?n:live[i].size);free(ptr);}
  if(next){used=used-live[i].size+n;live[i]=(allocation){next,n};}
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
  if(!ptr)return 0;
  pthread_mutex_lock(&lock);
  size_t i=find((void *)ptr);
  size_t n=i==SLOTS?0:live[i].size;
  pthread_mutex_unlock(&lock);
  return n;
}
