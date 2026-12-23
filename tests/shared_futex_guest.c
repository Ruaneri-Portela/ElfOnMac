/* Process-shared futexes across fork: WAIT/WAKE, WAIT/WAKE_BITSET masks,
 * CMP_REQUEUE (move without wake) and WAKE_OP (atomic op + conditional
 * wake). The words live in a MAP_SHARED mapping so the child sees them. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;

static void fail(const char *m) {
  write(1, "FAIL: ", 6);
  write(1, m, strlen(m));
  write(1, "\n", 1);
  failures++;
}

static long futex(uint32_t *u, int op, uint32_t val, const void *to,
                  uint32_t *u2, uint32_t v3) {
  return syscall(SYS_futex, u, op, val, to, u2, v3);
}
static uint32_t *A, *B;
static void reset(void) {
  __atomic_store_n(A, 0, __ATOMIC_RELEASE);
  __atomic_store_n(B, 0, __ATOMIC_RELEASE);
}
static int reap(pid_t p) {
  int st = 0;
  if (waitpid(p, &st, 0) != p)
    return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void ready(int wr) {
  char c = 'x';
  (void)write(wr, &c, 1);
}
static void wait_ready(int rd) {
  char c;
  (void)read(rd, &c, 1);
}

static void test_wait_wake(void) {
  reset();
  int sync[2];
  pipe(sync);
  pid_t p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    _exit(futex(A, FUTEX_WAIT, 0, &(struct timespec){5, 0}, NULL, 0) == 0 ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  close(sync[0]);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = (int)futex(A, FUTEX_WAKE, 1, NULL, NULL, 0);
    if (!w)
      usleep(1000);
  }
  if (w != 1)
    fail("WAKE did not find the shared waiter");
  if (reap(p) != 0)
    fail("WAIT did not return 0");
}

static void test_bitset(void) {
  reset();
  int sync[2];
  pipe(sync);
  pid_t p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += 200000000;
    if (ts.tv_nsec >= 1000000000L) {
      ts.tv_sec++;
      ts.tv_nsec -= 1000000000L;
    }
    long r = futex(A, FUTEX_WAIT_BITSET, 0, &ts, NULL, 0x2);
    _exit(r == -1 && errno == ETIMEDOUT ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  usleep(50000);
  futex(A, FUTEX_WAKE_BITSET, 1, NULL, NULL, 0x1); /* wrong mask: no wake */
  if (reap(p) != 0)
    fail("WAIT_BITSET was woken by a non-matching mask or did not time out");

  // matching mask
  reset();
  pipe(sync);
  p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += 5; /* WAIT_BITSET takes an absolute deadline */
    _exit(futex(A, FUTEX_WAIT_BITSET, 0, &ts, NULL, 0x2) == 0 ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  close(sync[0]);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = (int)futex(A, FUTEX_WAKE_BITSET, 1, NULL, NULL, 0x2);
    if (!w)
      usleep(1000);
  }
  if (w != 1)
    fail("WAKE_BITSET with the matching mask did not wake");
  if (reap(p) != 0)
    fail("WAIT_BITSET matching wake returned an error");
}

static void test_requeue(void) {
  reset();
  int sync[2];
  pipe(sync);
  pid_t p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    long r = futex(A, FUTEX_WAIT, 0, &(struct timespec){5, 0}, NULL, 0);
    _exit(r == 0 && __atomic_load_n(B, __ATOMIC_ACQUIRE) == 1 ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  close(sync[0]);
  int moved = 0;
  for (int i = 0; i < 2000 && moved != 1; i++) {
    moved = (int)futex(A, FUTEX_CMP_REQUEUE, 0 /* nr_wake */, (void *)1 /* nr_requeue */,
                       B, 0 /* expected A */);
    if (moved != 1)
      usleep(1000);
  }
  if (moved != 1)
    fail("CMP_REQUEUE did not move the waiter");
  __atomic_store_n(B, 1, __ATOMIC_RELEASE);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = (int)futex(B, FUTEX_WAKE, 1, NULL, NULL, 0);
    if (!w)
      usleep(1000);
  }
  if (w != 1)
    fail("WAKE on the requeue target did not wake");
  if (reap(p) != 0)
    fail("requeued waiter did not observe the target word");
}

static void test_wake_op(void) {
  reset();
  int sync[2];
  pipe(sync);
  pid_t p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    long r = futex(A, FUTEX_WAIT, 0, &(struct timespec){5, 0}, NULL, 0);
    _exit(r == 0 && __atomic_load_n(B, __ATOMIC_ACQUIRE) >= 1 ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  close(sync[0]);
  /* FUTEX_OP(ADD, 1, EQ, 0) = 0x10001000 */
  int w = 0;
  for (int i = 0; i < 2000 && w < 1; i++) {
    w = (int)futex(A, FUTEX_WAKE_OP, 1 /* nr_wake */, (void *)1 /* nr_wake2 */,
                   B, 0x10001000u);
    if (w < 1)
      usleep(1000);
  }
  if (w < 1)
    fail("WAKE_OP did not wake the waiter");
  if (__atomic_load_n(B, __ATOMIC_ACQUIRE) == 0)
    fail("WAKE_OP did not apply ADD to the second word");
  if (reap(p) != 0)
    fail("WAKE_OP waiter saw an inconsistent word");
}

/* Two MAP_SHARED views of the same file at different addresses must share
 * the futex key: a WAIT on one alias is woken by a WAKE on the other. */
static void test_file_alias(void) {
  const char *path = "/tmp/eom_sf_alias.dat";
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, 4096)) {
    fail("alias: open/ftruncate");
    if (fd >= 0)
      close(fd);
    return;
  }
  uint32_t *a = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  uint32_t *b = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (a == MAP_FAILED || b == MAP_FAILED || a == b) {
    fail("alias: mmap");
    return;
  }
  fprintf(stderr, "alias addresses a=%p b=%p\n", (void *)a, (void *)b);
  __atomic_store_n(a, 0, __ATOMIC_RELEASE);
  int sync[2];
  pipe(sync);
  pid_t p = fork();
  if (!p) {
    close(sync[0]);
    ready(sync[1]);
    _exit(futex(a, FUTEX_WAIT, 0, &(struct timespec){5, 0}, NULL, 0) == 0 ? 0 : 1);
  }
  close(sync[1]);
  wait_ready(sync[0]);
  close(sync[0]);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = (int)futex(b, FUTEX_WAKE, 1, NULL, NULL, 0);
    if (!w)
      usleep(1000);
  }
  if (w != 1)
    fail("alias: WAKE on the second view did not find the waiter");
  if (reap(p) != 0)
    fail("alias: WAIT on the first view did not return 0");
  munmap(a, 4096);
  munmap(b, 4096);
  unlink(path);
}

int main(void) {
  alarm(30);
  void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  if (m == MAP_FAILED) {
    fail("mmap MAP_SHARED");
    return 1;
  }
  A = (uint32_t *)m;
  B = A + 1;
  test_wait_wake();
  test_bitset();
  test_requeue();
  test_wake_op();
  test_file_alias();
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
