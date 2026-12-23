/* Kernel robust list pending entry: a thread that exits with
 * list_op_pending pointing at a locked futex must have that futex marked
 * FUTEX_OWNER_DIED and its waiter woken, even though the entry is not in the
 * regular list. Uses the raw ABI so the guest libc does not matter. */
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
  struct robust_list pending;
  uint32_t lock;
} blk;
static int ready_pipe[2], go_pipe[2], exit_pipe[2], result_pipe[2];

static void *owner(void *arg) {
  (void)arg;
  char c = 'a';
  blk.head.list.next = &blk.head.list; /* regular list empty */
  blk.head.futex_offset = (char *)&blk.lock - (char *)&blk.pending;
  blk.head.list_op_pending = &blk.pending;
  if (syscall(SYS_set_robust_list, &blk.head, 3 * sizeof(uint64_t))) {
    (void)!write(result_pipe[1], "S", 1);
    return NULL;
  }
  blk.lock = (uint32_t)syscall(SYS_gettid); /* own it */
  (void)!write(ready_pipe[1], &c, 1);
  (void)!read(exit_pipe[0], &c, 1);
  /* Exit with the pending entry still set: the kernel must treat it like a
   * locked robust futex. */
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
  alarm(30);
  if (pipe(ready_pipe) || pipe(go_pipe) || pipe(exit_pipe) || pipe(result_pipe)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  pthread_t a, b;
  if (pthread_create(&a, NULL, owner, NULL) ||
      pthread_create(&b, NULL, waiter, NULL)) {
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
  (void)!write(exit_pipe[1], "x", 1); /* owner exits with pending set */

  struct pollfd p = {result_pipe[0], POLLIN, 0};
  int rc = 2;
  if (poll(&p, 1, 10000) == 1 && read(result_pipe[0], &c, 1) == 1) {
    if (c == 'P') {
      printf("PASS: waiter saw FUTEX_OWNER_DIED from list_op_pending\n");
      rc = 0;
    } else if (c == 'S') {
      printf("FAIL: set_robust_list rejected\n");
      rc = 1;
    } else {
      printf("FAIL: waiter did not observe owner death\n");
      rc = 1;
    }
  } else {
    printf("FAIL: waiter never woke (pending owner-death wake lost)\n");
  }
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  return rc;
}
