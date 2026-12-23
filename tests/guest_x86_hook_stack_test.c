#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "eom/guest_x86_hook_stack.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static _Atomic unsigned ready;
static void *worker(void *arg) {
  uintptr_t top = (uintptr_t)arg;
  eom_x86_hook_stack_set(top);
  atomic_fetch_add(&ready, 1);
  while (atomic_load(&ready) != 2) {}
  for (unsigned i = 0; i < 1000; ++i) {
    assert(eom_x86_hook_stack_leaf() == top);
    eom_x86_hook_stack_set(top + 16);
    assert(eom_x86_hook_stack_leaf() == top + 16);
    eom_x86_hook_stack_set(top);
  }
  eom_x86_hook_stack_unregister();
  return NULL;
}

int main(void) {
  if (!eom_x86_hook_stack_supported()) {
    puts("native segment identity unsupported");
    return 77;
  }
  eom_x86_hook_stack_set(0x100000);
  assert(eom_x86_hook_stack_leaf() == 0x100000);
  pthread_t a,b;
  assert(!pthread_create(&a,NULL,worker,(void *)0x200000));
  assert(!pthread_create(&b,NULL,worker,(void *)0x300000));
  assert(!pthread_join(a,NULL));
  assert(!pthread_join(b,NULL));
  assert(eom_x86_hook_stack_leaf() == 0x100000);
  pid_t child = fork();
  assert(child >= 0);
  if (!child) {
    eom_x86_hook_stack_after_fork();
    assert(eom_x86_hook_stack_leaf() == 0x100000);
    _exit(0);
  }
  int status;
  assert(waitpid(child,&status,0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  for (unsigned i=0;i<5000;++i) {
    eom_x86_hook_stack_unregister();
    eom_x86_hook_stack_set(0x100000);
    assert(eom_x86_hook_stack_leaf() == 0x100000);
  }
  puts("native x86 hook stack registry passed");
  return 0;
}
