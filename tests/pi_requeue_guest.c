/* FUTEX_WAIT_REQUEUE_PI / CMP_REQUEUE_PI: the condvar-style path used by
 * pthread_cond_wait on PI mutexes. Raw futex syscalls so the guest libc does
 * not matter. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_LOCK_PI 6
#define FUTEX_UNLOCK_PI 7
#define FUTEX_WAIT_REQUEUE_PI 11
#define FUTEX_CMP_REQUEUE_PI 12

static uint32_t mutex_word, cond_word;
static int go[2], done[2];

static int futex(uint32_t *uaddr, int op, uint32_t val, const struct timespec *timeout,
                 uint32_t *uaddr2, uint32_t val3) {
  int r = (int)syscall(SYS_futex, uaddr, op, val, timeout, uaddr2, val3);
  return r == -1 ? -errno : r;
}

static void *waiter(void *arg) {
  (void)arg;
  char c;
  if (read(go[0], &c, 1) != 1)
    return NULL;
  struct timespec ts = {5, 0};
  int r = futex(&cond_word, FUTEX_WAIT_REQUEUE_PI, 0, &ts, &mutex_word, 0);
  if (r) fprintf(stderr, "waiter: WAIT_REQUEUE_PI -> %d\n", r);
  c = r == 0 ? 'P' : 'F';
  if (r == 0)
    (void)futex(&mutex_word, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
  (void)!write(done[1], &c, 1);
  return NULL;
}

int main(void) {
  alarm(30);
  int ready[2];
  if (pipe(ready) || pipe(go) || pipe(done)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  (void)ready;
  if (futex(&mutex_word, FUTEX_LOCK_PI, 0, NULL, NULL, 0)) {
    printf("FAIL: LOCK_PI\n");
    return 1;
  }
  pthread_t th;
  if (pthread_create(&th, NULL, waiter, NULL)) {
    printf("FAIL: pthread_create\n");
    return 1;
  }
  (void)!write(go[1], "g", 1);
  usleep(200 * 1000); /* waiter is queued on cond_word */

  int n = futex(&cond_word, FUTEX_CMP_REQUEUE_PI, 1 /*nr_wake*/,
                (const struct timespec *)(uintptr_t)1 /*nr_requeue*/,
                &mutex_word, 0 /*expected cond value*/);
  (void)futex(&mutex_word, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
  char c = 0;
  struct pollfd_unused { int x; };
  if (read(done[0], &c, 1) != 1)
    c = 0;
  pthread_join(th, NULL);
  printf("requeue returned %d, waiter %c\n", n, c);
  printf("%s\n", n == 1 && c == 'P' ? "PASS" : "FAIL");
  return n == 1 && c == 'P' ? 0 : 1;
}
