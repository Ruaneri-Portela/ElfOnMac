#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "guest_shared_futex.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(void) {
  uint32_t *word = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  assert(word != MAP_FAILED);
  uint32_t *word2 = word + 1;
  assert(eom_shared_futex(word, 0, 1, NULL, 0) == -1 && errno == EAGAIN);
  assert(eom_shared_futex(word, 0, 0, &(struct timespec){0, 1000000}, 0) == -1 &&
         errno == ETIMEDOUT);
  /* Broker-backed ops with no waiters succeed with a zero count. */
  struct eom_shared_futex_args rq = {word, 3, 0, (void *)1, word2, 0};
  assert(eom_shared_futex_ex(&rq) == 0);
  assert(eom_shared_futex(word, 10, 1, NULL, 1) == 0);

  int ready[2];
  assert(!pipe(ready));
  pid_t p = fork();
  assert(p >= 0);
  if (!p) {
    close(ready[0]);
    assert(write(ready[1], "x", 1) == 1);
    int rc = eom_shared_futex(word, 0, 0, &(struct timespec){3, 0}, 0);
    _exit(rc ? 1 : 0);
  }
  close(ready[1]);
  char ch;
  assert(read(ready[0], &ch, 1) == 1);
  close(ready[0]);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = eom_shared_futex(word, 1, 1, NULL, 0);
    assert(w >= 0);
    if (!w)
      nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(w == 1);
  int st;
  assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  /* REQUEUE moves a waiter from word to word2 without waking it; a wake on
   * word2 then releases it. */
  int ready2[2];
  assert(!pipe(ready2));
  pid_t q = fork();
  assert(q >= 0);
  if (!q) {
    close(ready2[0]);
    assert(write(ready2[1], "x", 1) == 1);
    int rc = eom_shared_futex(word, 0, 0, &(struct timespec){5, 0}, 0);
    _exit(rc == 0 && __atomic_load_n(word2, __ATOMIC_ACQUIRE) == 1 ? 0 : 1);
  }
  close(ready2[1]);
  assert(read(ready2[0], &ch, 1) == 1);
  close(ready2[0]);
  int moved = 0;
  for (int i = 0; i < 2000 && moved != 1; i++) {
    struct eom_shared_futex_args cmp = {word, 4, 0, (void *)1, word2, 0};
    moved = eom_shared_futex_ex(&cmp);
    if (moved != 1)
      nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(moved == 1);
  __atomic_store_n(word2, 1, __ATOMIC_RELEASE);
  assert(eom_shared_futex(word2, 1, 1, NULL, 0) >= 1);
  assert(waitpid(q, &st, 0) == q && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  munmap(word, 4096);
  puts("shared futex between processes passed");
}
