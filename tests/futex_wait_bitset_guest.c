/* FUTEX_WAIT_BITSET takes an absolute deadline. A signal restart must reuse
 * that deadline, not restart the full timeout.
 *
 * Expectation: the first wait is interrupted by SIGALRM after ~100 ms
 * (EINTR), and the retry with the same deadline times out ~400 ms later
 * (ETIMEDOUT for a 500 ms deadline), not 500 ms after the retry.
 *
 * Build/run (AArch64 Linux guest):
 *   zig cc -target aarch64-linux-musl -static -o wait_bitset_guest \
 *       tests/futex_wait_bitset_guest.c
 *   ./build/ElfOnMac ./wait_bitset_guest
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_WAIT_BITSET 9

static volatile int hits;
static void h(int s) { (void)s; hits++; }

static uint64_t ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static long wait_bitset(uint32_t *u, uint32_t v, const struct timespec *t, uint32_t bits) {
  return syscall(SYS_futex, u, FUTEX_WAIT_BITSET, v, t, NULL, bits);
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = h;
  sigemptyset(&sa.sa_mask); /* no SA_RESTART: the wait must report EINTR */
  sigaction(SIGALRM, &sa, NULL);

  uint32_t word = 0;
  struct timespec dl;
  clock_gettime(CLOCK_MONOTONIC, &dl);
  dl.tv_nsec += 500000000;
  if (dl.tv_nsec >= 1000000000) {
    dl.tv_sec++;
    dl.tv_nsec -= 1000000000;
  }
  struct itimerval it = {{0, 0}, {0, 100000}};
  setitimer(ITIMER_REAL, &it, NULL);

  uint64_t t0 = ms();
  long r1 = wait_bitset(&word, 0, &dl, 1);
  int e1 = errno;
  uint64_t t1 = ms();
  long r2 = wait_bitset(&word, 0, &dl, 1);
  int e2 = errno;
  uint64_t t2 = ms();

  fprintf(stderr, "r1=%ld e1=%d dt1=%llu | r2=%ld e2=%d dt2=%llu hits=%d\n", r1, e1,
          (unsigned long long)(t1 - t0), r2, e2, (unsigned long long)(t2 - t1), hits);
  int ok = r1 == -1 && e1 == EINTR && r2 == -1 && e2 == ETIMEDOUT && (t2 - t1) < 450;
  fprintf(stderr, "%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
