/* futex_waitv with a mixed vector: one MAP_SHARED address (broker) and one
 * private address (local queue). The wait must return the index whose value
 * changed, for a wake on either kind, and honour an absolute timeout. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#ifndef SYS_futex_waitv
#define SYS_futex_waitv 449
#endif
#define FUTEX_WAKE 1
#define FUTEX_32 2
#define FUTEX_PRIVATE_FLAG 128

struct futex_waitv {
  uint64_t val;
  uint64_t uaddr;
  uint32_t flags;
  uint32_t reserved;
};

static struct futex_waitv vec[2];

static void *bump(void *arg) {
  uint32_t *w = arg;
  usleep(100 * 1000);
  __atomic_store_n(w, 1, __ATOMIC_RELEASE);
  syscall(SYS_futex, w, FUTEX_WAKE, 1, NULL, NULL, 0);
  return NULL;
}

static int waitv(const struct timespec *timeout, int clkid) {
  return (int)syscall(SYS_futex_waitv, vec, 2, 0, timeout, clkid);
}

int main(void) {
  uint32_t *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  uint32_t *lo = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (sh == MAP_FAILED || lo == MAP_FAILED)
    return 2;
  int fail = 0, r;
  pthread_t t;
  *sh = *lo = 0;
  vec[0] = (struct futex_waitv){0, (uint64_t)(uintptr_t)sh, FUTEX_32, 0};
  vec[1] = (struct futex_waitv){0, (uint64_t)(uintptr_t)lo,
                               FUTEX_32 | FUTEX_PRIVATE_FLAG, 0};

  pthread_create(&t, NULL, bump, sh);
  r = waitv(NULL, 0);
  pthread_join(t, NULL);
  printf("shared wake -> %d %s\n", r, r == 0 ? "PASS" : "FAIL");
  fail |= r != 0;

  *sh = *lo = 0;
  pthread_create(&t, NULL, bump, lo);
  r = waitv(NULL, 0);
  pthread_join(t, NULL);
  printf("local wake -> %d %s\n", r, r == 1 ? "PASS" : "FAIL");
  fail |= r != 1;

  *sh = *lo = 0;
  struct timespec abs;
  clock_gettime(CLOCK_MONOTONIC, &abs);
  abs.tv_nsec += 100 * 1000 * 1000;
  if (abs.tv_nsec >= 1000000000) {
    abs.tv_nsec -= 1000000000;
    abs.tv_sec++;
  }
  errno = 0;
  r = waitv(&abs, 1 /* CLOCK_MONOTONIC */);
  printf("timeout -> %d errno=%d %s\n", r, errno,
         r == -1 && errno == ETIMEDOUT ? "PASS" : "FAIL");
  fail |= !(r == -1 && errno == ETIMEDOUT);

  *lo = 5;
  r = waitv(NULL, 0);
  printf("already-changed -> %d %s\n", r, r == 1 ? "PASS" : "FAIL");
  fail |= r != 1;

  printf("%s\n", fail ? "FAIL" : "PASS");
  return fail ? 1 : 0;
}
