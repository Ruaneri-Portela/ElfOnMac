/* Kernel-side robust futex list: a thread registers a robust list, owns a
 * futex word and exits without unlocking; a waiter must be woken and see
 * FUTEX_OWNER_DIED. Uses the raw ABI so the result does not depend on the
 * guest libc's robust-mutex implementation. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define FUTEX_WAIT 0
#define FUTEX_OWNER_DIED 0x40000000u
#define FUTEX_WAITERS 0x80000000u

/* Linux struct robust_list_head and robust_list. */
struct robust_list {
  struct robust_list *next;
};
struct robust_list_head {
  struct robust_list list;
  long futex_offset;
  struct robust_list *list_op_pending;
};

static struct {
  struct robust_list_head head;
  struct robust_list node;
  uint32_t lock;
} blk;
static int ready_pipe[2], go_pipe[2], exit_pipe[2], result_pipe[2];

static void *owner(void *arg) {
  (void)arg;
  char c = 'a';
  blk.head.list.next = &blk.node;
  blk.head.futex_offset = (char *)&blk.lock - (char *)&blk.node;
  blk.head.list_op_pending = NULL;
  blk.node.next = &blk.head.list;
  if (syscall(SYS_set_robust_list, &blk.head, 3 * sizeof(uint64_t))) {
    (void)!write(result_pipe[1], "S", 1);
    return NULL;
  }
  void *got = NULL;
  size_t glen = 0;
  if (syscall(SYS_get_robust_list, 0, &got, &glen) || got != &blk.head ||
      glen != 3 * sizeof(uint64_t)) {
    (void)!write(result_pipe[1], "G", 1);
    return NULL;
  }
  blk.lock = (uint32_t)syscall(SYS_gettid); /* own it, no waiters yet */
  (void)!write(ready_pipe[1], &c, 1);
  (void)!read(exit_pipe[0], &c, 1);
  /* Exit while owning the futex: the list walk must mark it OWNER_DIED. */
  pthread_exit(NULL);
  return NULL;
}

static void *waiter(void *arg) {
  (void)arg;
  char c;
  if (read(go_pipe[0], &c, 1) != 1)
    return NULL;
  uint32_t v = __atomic_load_n(&blk.lock, __ATOMIC_ACQUIRE);
  while (!(v & FUTEX_OWNER_DIED)) {
    uint32_t expect = v;
    if (!(v & FUTEX_WAITERS)) {
      if (!__atomic_compare_exchange_n(&blk.lock, &expect, v | FUTEX_WAITERS, 0,
                                      __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        v = expect;
        continue;
      }
      v |= FUTEX_WAITERS;
    }
    struct timespec limit = {5, 0}; /* bounded: a lost wake must not hang */
    if (syscall(SYS_futex, &blk.lock, FUTEX_WAIT, v, &limit, NULL, 0) &&
        errno != EAGAIN && errno != EINTR)
      break;
    v = __atomic_load_n(&blk.lock, __ATOMIC_ACQUIRE);
  }
  c = (v & FUTEX_OWNER_DIED) ? 'P' : 'F';
  (void)!write(result_pipe[1], &c, 1);
  return NULL;
}

int main(void) {
  alarm(30); /* last-resort bound; the checks below are timeout-driven */
  if (pipe(ready_pipe) || pipe(go_pipe) || pipe(exit_pipe) || pipe(result_pipe)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  pthread_t a, b;
  if (pthread_create(&a, NULL, owner, NULL) || pthread_create(&b, NULL, waiter, NULL)) {
    printf("FAIL: pthread_create\n");
    return 1;
  }
  char c;
  if (read(ready_pipe[0], &c, 1) != 1) {
    printf("FAIL: owner never registered and locked\n");
    return 1;
  }
  (void)!write(go_pipe[1], "g", 1); /* waiter sets FUTEX_WAITERS and sleeps */
  usleep(200 * 1000);
  (void)!write(exit_pipe[1], "x", 1); /* owner exits without unlocking */

  struct pollfd p = {result_pipe[0], POLLIN, 0};
  int rc = 2;
  if (poll(&p, 1, 10000) == 1 && read(result_pipe[0], &c, 1) == 1) {
    if (c == 'P') {
      printf("PASS: waiter saw FUTEX_OWNER_DIED after the owner exited\n");
      rc = 0;
    } else if (c == 'G') {
      printf("FAIL: get_robust_list did not return the registered head\n");
      rc = 1;
    } else if (c == 'S') {
      printf("FAIL: set_robust_list rejected\n");
      rc = 1;
    } else {
      printf("FAIL: waiter did not observe owner death\n");
      rc = 1;
    }
  } else {
    printf("FAIL: waiter never woke (owner-death wake lost)\n");
  }
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  return rc;
}
