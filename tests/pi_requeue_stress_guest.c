/* Concurrent FUTEX_CMP_REQUEUE_PI: one PI mutex owner and several waiters
 * parked in WAIT_REQUEUE_PI on a condvar word. One wake plus the requeue must
 * hand the PI mutex through every waiter. Raw futex ABI. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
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

enum { WAITERS = 4 };
static uint32_t mutex_word, cond_word;
static int go[2], done[2];

static int futex(uint32_t *uaddr, int op, uint32_t val,
                 const struct timespec *timeout, uint32_t *uaddr2,
                 uint32_t val3) {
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
  if (r) fprintf(stderr, "waiter r=%d\n", r);
  if (r == 0)
    (void)futex(&mutex_word, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
  c = r == 0 ? 'P' : 'F';
  (void)!write(done[1], &c, 1);
  return NULL;
}

int main(void) {
  alarm(30);
  if (pipe(go) || pipe(done)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  if (futex(&mutex_word, FUTEX_LOCK_PI, 0, NULL, NULL, 0)) {
    printf("FAIL: LOCK_PI\n");
    return 1;
  }
  pthread_t th[WAITERS];
  for (int i = 0; i < WAITERS; i++)
    if (pthread_create(&th[i], NULL, waiter, NULL)) {
      printf("FAIL: pthread_create\n");
      return 1;
    }
  for (int i = 0; i < WAITERS; i++)
    (void)!write(go[1], "g", 1);
  usleep(300 * 1000); /* every waiter is queued on cond_word */

  int n = futex(&cond_word, FUTEX_CMP_REQUEUE_PI, 1 /*nr_wake*/,
                (const struct timespec *)(uintptr_t)(WAITERS - 1) /*nr_requeue*/,
                &mutex_word, 0 /*expected cond value*/);
  (void)futex(&mutex_word, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
  int ok = 0;
  for (int i = 0; i < WAITERS; i++) {
    struct pollfd pf = {done[0], POLLIN, 0};
    char c = 0;
    if (poll(&pf, 1, 10000) == 1 && read(done[0], &c, 1) == 1 && c == 'P')
      ok++;
  }
  for (int i = 0; i < WAITERS; i++)
    pthread_join(th[i], NULL);
  printf("requeue returned %d, waiters acquired %d/%d\n", n, ok, WAITERS);
  printf("%s\n", n == WAITERS && ok == WAITERS ? "PASS" : "FAIL");
  return n == WAITERS && ok == WAITERS ? 0 : 1;
}
