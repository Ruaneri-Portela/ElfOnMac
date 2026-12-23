#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "eom/guest_x86_emit.h"
#include "eom/guest_x86_hook_stack.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
static _Thread_local _Alignas(16) unsigned char host_stack[131072];
static _Atomic int arrived;
static int avx;
/* A real Darwin TLV getter can consume substantial stack before the
 * trampoline has switched to the private hook stack. Exercise this path
 * rather than testing only a leaf getter. */
__attribute__((noinline)) static uintptr_t getter(void){
  volatile unsigned char scratch[576];
  for (size_t i=0;i<sizeof(scratch);i++) scratch[i]=(unsigned char)i;
  if (scratch[575]!=(unsigned char)575) abort();
  return (uintptr_t)(host_stack+sizeof(host_stack));
}
static uint64_t dispatch(uint64_t *r,uint64_t context){
  assert(context==99&&r[17]&&r[7]);
  atomic_fetch_add(&arrived,1);
  while(atomic_load(&arrived)<2){}
  if(avx) __asm__ volatile("vzeroall" ::: "memory");
  return r[5]+r[4]+context;
}
static uint64_t (*entry)(uint64_t,uint64_t);
static void *worker(void *arg){
  uint64_t n=(uintptr_t)arg;
  if (eom_x86_hook_stack_supported())
    eom_x86_hook_stack_set((uintptr_t)(host_stack+sizeof(host_stack)));
  assert(entry(n,7)==n+106);
  eom_x86_hook_stack_unregister();
  return NULL;
}
#ifdef __APPLE__
#define PROBE "_eom_probe"
#define AVX_PROBE "_eom_avx_probe"
#define GUARD_PROBE "_eom_guard_probe"
#else
#define PROBE "eom_probe"
#define AVX_PROBE "eom_avx_probe"
#define GUARD_PROBE "eom_guard_probe"
#endif
extern uint64_t eom_probe(void *fn);
__asm__(".text\n.globl " PROBE "\n" PROBE ":\n"
        "push %r12\nmov %rdi,%r12\nsub $256,%rsp\n"
        "movabs $0x1122334455667788,%r10\n"
        /* CALL consumes eight bytes: fill the entire 128-byte guest red
         * zone relative to the callee RSP, as well as live caller locals. */
        "lea -136(%rsp),%rcx\nmov $16,%r8d\n"
        "3: mov %r10,(%rcx)\nadd $8,%rcx\ndec %r8d\njnz 3b\n"
        "mov %r10,0(%rsp)\nmov %r10,248(%rsp)\n"
        "movq %r10,%xmm0\nmov $10,%edi\nmov $20,%esi\nstc\ncall *%r12\n"
        "setc %dl\nmovq %xmm0,%rcx\ncmp %r10,%rcx\njne 1f\n"
        "movabs $0x1122334455667788,%rcx\ncmp %rcx,%r10\njne 1f\n"
        "cmp %rcx,0(%rsp)\njne 1f\ncmp %rcx,248(%rsp)\njne 1f\n"
        "lea -136(%rsp),%rcx\nmov $16,%r8d\n"
        "4: cmp %r10,(%rcx)\njne 1f\nadd $8,%rcx\ndec %r8d\njnz 4b\n"
        "test %dl,%dl\njz 1f\n"
        "jmp 2f\n1: xor %rax,%rax\n2: add $256,%rsp\npop %r12\nret\n");
extern uint64_t eom_avx_probe(void *fn);
__asm__(".text\n.globl " AVX_PROBE "\n" AVX_PROBE ":\n"
        "push %r12\nmov %rdi,%r12\n"
        "movabs $0x1122334455667788,%r10\nvmovq %r10,%xmm0\n"
        "vinsertf128 $1,%xmm0,%ymm0,%ymm0\n"
        "mov $10,%edi\nmov $20,%esi\ncall *%r12\n"
        "vextractf128 $1,%ymm0,%xmm1\nvmovq %xmm1,%rcx\n"
        "cmp %r10,%rcx\njne 1f\nvmovq %xmm0,%rcx\ncmp %r10,%rcx\nje 2f\n"
        "1: xor %rax,%rax\n2: vzeroupper\npop %r12\nret\n");
extern uint64_t eom_guard_probe(void *fn, void *guest_top);
__asm__(".text\n.globl " GUARD_PROBE "\n" GUARD_PROBE ":\n"
        "push %r12\nmov %rsp,%r12\nmov %rdi,%rax\n"
        "mov %rsi,%rsp\nmov $10,%edi\nmov $20,%esi\n"
        "call *%rax\nmov %r12,%rsp\npop %r12\nret\n");
int main(void){
  avx=eom_x86_avx_enabled();
  long page=sysconf(_SC_PAGESIZE);
  unsigned char *p=mmap(NULL,(size_t)page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
  assert(p!=MAP_FAILED);p[page-1]=0xc3;
  uintptr_t tail;
  size_t n=eom_x86_emit(p,(size_t)page,(uintptr_t)getter,(uintptr_t)dispatch,99,0,
                       (uintptr_t)(p+page-1),NULL,0,&tail);
  assert(n>0&&n<EOM_X86_TRAMP_CAP&&tail>(uintptr_t)p);
  assert(!eom_x86_emit(p,32,(uintptr_t)getter,(uintptr_t)dispatch,99,0,1,NULL,0,NULL));
  const uint8_t tail_code[]={0x48,0x89,0xc8}; /* mov rcx,rax */
  assert(eom_x86_emit(p+1024,(size_t)page-1024,(uintptr_t)getter,(uintptr_t)dispatch,99,2,
                      (uintptr_t)(p+page-1),tail_code,sizeof(tail_code),NULL));
  assert(eom_x86_emit_leaf(p+2048,(size_t)page-2048,(uintptr_t)eom_x86_hook_stack_leaf,
                          (uintptr_t)dispatch,99,0,(uintptr_t)(p+page-1),NULL,0,NULL));
  assert(!mprotect(p,(size_t)page,PROT_READ|PROT_EXEC));
  entry=(void *)p;pthread_t a,b;
  assert(!pthread_create(&a,NULL,worker,(void *)100));
  assert(!pthread_create(&b,NULL,worker,(void *)200));
  assert(!pthread_join(a,NULL)&&!pthread_join(b,NULL));
  assert(entry(1,2)==102);
  assert(eom_probe(p)==129);
  if(avx) assert(eom_avx_probe(p)==129);
  uint64_t (*second)(uint64_t,uint64_t)=(void *)(p+1024);
  assert(second(3,4)==106);
  if (eom_x86_hook_stack_supported()) {
    eom_x86_hook_stack_set((uintptr_t)(host_stack+sizeof(host_stack)));
    entry=(void *)(p+2048);
    atomic_store(&arrived,0);
    assert(!pthread_create(&a,NULL,worker,(void *)100));
    assert(!pthread_create(&b,NULL,worker,(void *)200));
    assert(!pthread_join(a,NULL)&&!pthread_join(b,NULL));
    assert(eom_probe(p+2048)==129);
    if(avx) assert(eom_avx_probe(p+2048)==129);
    unsigned char *guard=mmap(NULL,2*(size_t)page,PROT_NONE,
                              MAP_PRIVATE|MAP_ANON,-1,0);
    assert(guard!=MAP_FAILED);
    assert(!mprotect(guard+page,(size_t)page,PROT_READ|PROT_WRITE));
    /* Only 400 bytes available on guest stack: the old emitter cannot
     * even reserve its FP area here. The leaf pivot must succeed. */
    assert(eom_guard_probe(p+2048,guard+page+400)==129);
    munmap(guard,2*(size_t)page);
    eom_x86_hook_stack_unregister();
  } else {
    puts("native segment identity unsupported; leaf emitter skipped");
  }
  munmap(p,(size_t)page);puts("reentrant x86 emitter passed");
}
