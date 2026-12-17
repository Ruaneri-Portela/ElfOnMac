#include "src/lib/bind/libc/stub_alloc.h"
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int main(void){
  assert(!eom_stub_alloc_init(64,32));
  assert(eom_stub_malloc(33)==NULL&&errno==ENOMEM);
  assert(eom_stub_calloc(SIZE_MAX,2)==NULL&&errno==ENOMEM);
  int host=42;
  unsigned char *a=eom_stub_calloc(4,8);
  char *b=eom_stub_malloc(32);
  assert(a&&b&&eom_stub_alloc_bytes()==64);
  assert(eom_stub_malloc_usable_size(a)==32);
  assert(eom_stub_malloc_usable_size(b)==32);
  assert(eom_stub_malloc_usable_size(&host)==0);
  for(int i=0;i<32;i++)assert(a[i]==0);
  a[0]=123;
  assert(eom_stub_malloc(1)==NULL&&errno==ENOMEM);
  assert(eom_stub_realloc(a,33)==NULL&&errno==ENOMEM&&a[0]==123);
  assert(eom_stub_free(&host)==-1&&errno==EINVAL&&host==42);
  assert(eom_stub_realloc(&host,8)==NULL&&errno==EINVAL);
  assert(!eom_stub_free(b));
  a=eom_stub_realloc(a,16);
  assert(a&&a[0]==123&&eom_stub_alloc_bytes()==16);
  assert(eom_stub_malloc_usable_size(a)==16);
  char *s=eom_stub_strdup("abc");
  assert(s&&!strcmp(s,"abc")&&eom_stub_alloc_bytes()==20);
  assert(!eom_stub_free(a)&&!eom_stub_free(s)&&eom_stub_alloc_bytes()==0);
  assert(!eom_stub_malloc_usable_size(NULL));
  assert(!eom_stub_memalign(3,16)&&errno==EINVAL);
  unsigned char *aligned=eom_stub_memalign(64,16);
  assert(aligned&&!( (uintptr_t)aligned&63)&&eom_stub_alloc_bytes()==16);
  aligned[0]=42;
  unsigned char *grown=eom_stub_realloc(aligned,32);
  assert(grown&&grown[0]==42&&eom_stub_alloc_bytes()==32);
  assert(!eom_stub_free(grown)&&eom_stub_alloc_bytes()==0);
  assert(!eom_stub_memalign(64,33)&&errno==ENOMEM);
  puts("bounded libc stub allocator passed");
  return 0;
}
