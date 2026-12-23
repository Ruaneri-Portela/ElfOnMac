#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_vm.h"
#include "eom/guest_shared_futex.h"
#include <fcntl.h>
#include <stdlib.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__aarch64__) || defined(__arm64__)
#include <libkern/OSCacheControl.h>

static void test_jit_discard(size_t page) {
  int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
  unsigned char *jit = eom_vm_map(NULL, 2 * page, PROT_NONE, MAP_PRIVATE | MAP_ANON,
                                  -1, 0, 0);
  assert(jit != MAP_FAILED);
  assert(!eom_vm_protect(jit, 2 * page, prot));
  pthread_jit_write_protect_np(0);
  jit[0] = 42;
  jit[page - 1] = 43;
  jit[page] = 44;
  pthread_jit_write_protect_np(1);

  pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    assert(!eom_vm_advise(jit, page, 4));
    assert(jit[0] == 0 && jit[page - 1] == 0 && jit[page] == 44);
    pthread_jit_write_protect_np(0);
    jit[0] = 45;
    pthread_jit_write_protect_np(1);
    assert(jit[0] == 45);
    _exit(0);
  }
  int status;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  assert(jit[0] == 42 && jit[page - 1] == 43);

  /* A Linux JIT can switch a slice of its code range to RW and then RX. */
  assert(!eom_vm_protect(jit, page, PROT_READ | PROT_WRITE));
  assert(jit[0] == 42 && jit[page - 1] == 43);
  uint32_t *code = (uint32_t *)jit;
  code[0] = 0x52800540; /* mov w0, #42 */
  code[1] = 0xd65f03c0; /* ret */
  sys_icache_invalidate(code, 2 * sizeof(*code));
  assert(!eom_vm_protect(jit, page, PROT_READ | PROT_EXEC));
  int (*entry)(void) = (int (*)(void))jit;
  assert(entry() == 42 && jit[page - 1] == 43 && jit[page] == 44);
  assert(!eom_vm_unmap(jit, 2 * page));
}
#endif

int main(void){
  size_t p=(size_t)sysconf(_SC_PAGESIZE);
  assert(!eom_vm_init(8*p,4*p));
  unsigned char *host=mmap(NULL,p,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
  assert(host!=MAP_FAILED);host[0]=77;
  /* An ordinary hint at an occupied host address may be relocated but
   * must not replace the host page. Exact no-replace must fail. */
  unsigned char *hint=eom_vm_map(host,p,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0,0);
  assert(hint!=MAP_FAILED&&hint!=host&&host[0]==77);
  hint[0]=88;
  assert(host[0]==77);
  assert(!eom_vm_unmap(hint,p));
  assert(eom_vm_map(host,p,PROT_READ,MAP_PRIVATE|MAP_ANON,-1,0,1)==MAP_FAILED&&errno==EEXIST);
  assert(host[0]==77);
  assert(eom_vm_map(host,p,PROT_READ,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==EPERM);
  assert(eom_vm_unmap(host,p)==-1&&errno==EPERM);
  assert(eom_vm_protect(host,p,PROT_NONE)==-1&&errno==EPERM);
  assert(eom_vm_advise(host,p,4)==-1&&errno==EPERM&&host[0]==77);
  assert(eom_vm_map(NULL,5*p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==ENOMEM);
  unsigned char *a=eom_vm_map(NULL,4*p,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0,0);
  assert(a!=MAP_FAILED&&eom_vm_bytes()==4*p);
  a[0]=9;a[p]=10;a[2*p]=11;
  for (int i=0;i<32;i++) {
    uintptr_t lo=0,hi=0;
    int prot=0;
    assert(eom_vm_query_try(a,&lo,&hi,&prot,NULL,NULL));
    assert(lo<=(uintptr_t)a&&hi>(uintptr_t)a&&(prot&PROT_WRITE));
  }
  assert(eom_vm_map(a,p,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0,1)==MAP_FAILED&&errno==EEXIST);
  assert(!eom_vm_protect(a+p,p,PROT_READ));
  assert(eom_vm_can_read(a+7,1));
  assert(eom_vm_can_write(a+p-1,1));
  assert(!eom_vm_can_write(a+p-1,2));
  assert(eom_vm_can_read(a+p-1,2));
  assert(!eom_vm_can_write(a+p+1,1));
  assert(!eom_vm_can_read((void *)(UINTPTR_MAX-1),4));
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
#if defined(__aarch64__) || defined(__arm64__)
  if (pthread_jit_write_protect_supported_np())
    test_jit_discard(p);
#endif
  /* Different virtual addresses for the same shared file must have the
   * same futex identity, including after a protection split. */
  char file[]="/tmp/eom-vm-futex.XXXXXX";
  int fd=mkstemp(file); assert(fd>=0); unlink(file);
  assert(!ftruncate(fd,2*p));
  unsigned char *sa=eom_vm_map(NULL,2*p,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0,0);
  unsigned char *sb=eom_vm_map(NULL,2*p,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0,0);
  assert(sa!=MAP_FAILED&&sb!=MAP_FAILED&&sa!=sb);
  struct eom_sf_key ka,kb;
  assert(eom_vm_futex_key(sa+p,&ka)&&eom_vm_futex_key(sb+p,&kb));
  assert(ka.kind==1&&ka.object==kb.object&&ka.device==kb.device&&ka.offset==kb.offset);
  assert(!eom_vm_protect(sa+p,p,PROT_READ));
  assert(eom_vm_futex_key(sa+p,&ka)&&ka.offset==kb.offset);
  assert(!eom_vm_unmap(sa,2*p)&&!eom_vm_unmap(sb,2*p));
  close(fd);
  assert(!eom_vm_register_image(host,p));
  int image_prot=0;
  assert(eom_vm_query(host,NULL,NULL,&image_prot,NULL,NULL));
  assert(image_prot==(PROT_READ|PROT_WRITE));
  assert(!eom_vm_protect(host,p,PROT_READ));
  assert(eom_vm_query(host,NULL,NULL,&image_prot,NULL,NULL));
  assert(image_prot==PROT_READ);
  assert(eom_vm_unmap(host,p)==-1&&errno==EPERM);
  assert(eom_vm_map(host,p,PROT_NONE,MAP_FIXED|MAP_PRIVATE|MAP_ANON,-1,0,0)==MAP_FAILED&&errno==EPERM);
  assert(host[0]==77);
  munmap(host,p);
  puts("guest VM ownership and resource limits passed");
  return 0;
}
