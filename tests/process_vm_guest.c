/* process_vm_readv/writev: self and same-process-thread copies, argument
 * validation and honest refusals for unrelated pids. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                 \
      fputc('\n', stderr);                                                                          \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

static long vm_read(int pid, struct iovec *l, unsigned long ln, struct iovec *r,
                    unsigned long rn, unsigned long flags) {
  long rc = syscall(SYS_process_vm_readv, pid, l, ln, r, rn, flags);
  return rc == -1 ? -errno : rc;
}
static long vm_write(int pid, struct iovec *l, unsigned long ln, struct iovec *r,
                     unsigned long rn, unsigned long flags) {
  long rc = syscall(SYS_process_vm_writev, pid, l, ln, r, rn, flags);
  return rc == -1 ? -errno : rc;
}

static volatile int peer_tid;

static void *peer(void *arg) {
  (void)arg;
  peer_tid = (int)syscall(SYS_gettid);
  for (volatile int i = 0; i < 200000; i++) {
  }
  return NULL;
}

int main(void) {
  alarm(20);
  char src[32] = "abcdefghijklmnopqrstuvwxyz012345";
  char dst[32] = {0};
  struct iovec l = {dst, 8}, r = {src, 8};
  CHECK(vm_read(0, &l, 1, &r, 1, 0) == 8 && !memcmp(dst, src, 8), "self read");

  /* two iovecs on each side */
  struct iovec lv[2] = {{dst + 8, 4}, {dst + 12, 4}};
  struct iovec rv[2] = {{src + 8, 4}, {src + 12, 4}};
  CHECK(vm_read(getpid(), lv, 2, rv, 2, 0) == 8 && !memcmp(dst + 8, src + 8, 8),
        "self multi-iovec read");

  char w[8] = "1234567";
  struct iovec wl = {w, 8}, wr = {dst + 16, 8};
  CHECK(vm_write(0, &wl, 1, &wr, 1, 0) == 8 && !memcmp(dst + 16, w, 8), "self write");

  CHECK(vm_read(0, &l, 1, &r, 1, 1) == -EINVAL, "flags must be EINVAL");
  CHECK(vm_read(0, &l, 1, &r, 1, 0) == 8, "self read after EINVAL");

  struct iovec bad = {(void *)8, 4};
  CHECK(vm_read(0, &bad, 1, &r, 1, 0) == -EFAULT, "bad local pointer");
  CHECK(vm_read(0, &l, 1, &bad, 1, 0) == -EFAULT, "bad remote pointer");

  CHECK(vm_read(0, &l, 0, &r, 1, 0) == 0, "zero iovec count");
  static struct iovec many[1025];
  CHECK(vm_read(0, many, 1025, &r, 1, 0) == -EINVAL, "iovec count over 1024");

  /* Another thread of this process shares the address space. */
  pthread_t th;
  CHECK(pthread_create(&th, NULL, peer, NULL) == 0, "pthread_create");
  while (!peer_tid)
    ;
  char tsrc[8] = "thread!";
  char tdst[8] = {0};
  struct iovec tl = {tdst, 8}, tr = {tsrc, 8};
  CHECK(vm_read(peer_tid, &tl, 1, &tr, 1, 0) == 8 && !memcmp(tdst, tsrc, 8),
        "peer thread read tid=%d", peer_tid);
  pthread_join(th, NULL);

  /* An unrelated process is refused, not silently served. */
  CHECK(vm_read(1, &l, 1, &r, 1, 0) == -EPERM, "unrelated pid must be EPERM");

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
