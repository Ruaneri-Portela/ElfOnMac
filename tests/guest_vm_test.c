#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "guest_vm.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
int main(void){
  size_t p=(size_t)sysconf(_SC_PAGESIZE);
  assert(!eom_vm_init(8*p,4*p));
  unsigned char *host=mmap(NULL,p,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
  assert(host!=MAP_FAILED);host[0]=77;
  assert(eom_vm_map(host,p,PROT_READ,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==EPERM);
  assert(eom_vm_unmap(host,p)==-1&&errno==EPERM);
  assert(eom_vm_protect(host,p,PROT_NONE)==-1&&errno==EPERM);
  assert(eom_vm_advise(host,p,4)==-1&&errno==EPERM&&host[0]==77);
  assert(eom_vm_map(NULL,5*p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==ENOMEM);
  unsigned char *a=eom_vm_map(NULL,4*p,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0,0);
  assert(a!=MAP_FAILED&&eom_vm_bytes()==4*p);
  a[0]=9;a[p]=10;a[2*p]=11;
  assert(eom_vm_map(a,p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,1)==MAP_FAILED&&errno==EEXIST);
  assert(!eom_vm_protect(a+p,p,PROT_READ));
  assert(!eom_vm_advise(a,2*p,4)&&a[0]==0&&a[p]==0&&a[2*p]==11);
  assert(!eom_vm_unmap(a+p,p)&&eom_vm_bytes()==3*p);
  assert(eom_vm_map(a,3*p,PROT_READ,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==EPERM);
  assert(!eom_vm_unmap(a,p)&&!eom_vm_unmap(a+2*p,2*p));
  assert(eom_vm_bytes()==0);
  unsigned char *b=eom_vm_map(NULL,4*p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,0);
  unsigned char *c=eom_vm_map(NULL,4*p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,0);
  assert(b!=MAP_FAILED&&c!=MAP_FAILED);
  assert(eom_vm_map(NULL,p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==ENOMEM);
  assert(!eom_vm_unmap(b,4*p)&&!eom_vm_unmap(c,4*p));
  assert(!eom_vm_register_image(host,p));
  assert(eom_vm_unmap(host,p)==-1&&errno==EPERM);
  assert(eom_vm_map(host,p,PROT_NONE,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==EPERM);
  assert(host[0]==77);
  munmap(host,p);
  puts("guest VM ownership and resource limits passed");
  return 0;
}
