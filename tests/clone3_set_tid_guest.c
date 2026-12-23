/* clone3 argument validation around set_tid. Linux requires
 * CAP_CHECKPOINT_RESTORE for set_tid even in the caller's own PID namespace,
 * so an unprivileged guest must get EPERM (never a child with a different
 * tid than requested); an inconsistent set_tid/set_tid_size pair gets EINVAL.
 *
 * Build/run (AArch64 Linux guest):
 *   zig cc -target aarch64-linux-musl -static -o clone3_set_tid_guest \
 *       tests/clone3_set_tid_guest.c
 *   ./build/ElfOnMac ./clone3_set_tid_guest
 */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static int failures;

static void check(const char *what, int ok) {
  if (!ok) {
    fprintf(stderr, "FAIL: %s (errno=%d)\n", what, errno);
    failures++;
  }
}

static long clone3_call(struct clone_args *ca) {
  errno = 0;
  return syscall(SYS_clone3, ca, sizeof(*ca));
}

int main(void) {
  int32_t wanted = 1;
  struct clone_args ca;
  memset(&ca, 0, sizeof ca);
  ca.exit_signal = SIGCHLD;
  ca.set_tid = (uint64_t)(uintptr_t)&wanted;
  ca.set_tid_size = 1;
  long r = clone3_call(&ca);
  if (r == 0) /* a child, if the kernel ever honoured set_tid: leave quietly */
    _exit(0);
  check("set_tid without CAP_CHECKPOINT_RESTORE is EPERM", r == -1 && errno == EPERM);

  memset(&ca, 0, sizeof ca);
  ca.exit_signal = SIGCHLD;
  ca.set_tid_size = 1; /* pointer missing */
  r = clone3_call(&ca);
  if (r == 0)
    _exit(0);
  check("set_tid_size without set_tid is EINVAL", r == -1 && errno == EINVAL);

  memset(&ca, 0, sizeof ca);
  ca.exit_signal = SIGCHLD;
  ca.set_tid = (uint64_t)(uintptr_t)&wanted;
  ca.set_tid_size = 2; /* more entries than the one PID namespace */
  r = clone3_call(&ca);
  if (r == 0)
    _exit(0);
  check("set_tid_size > 1 is EINVAL", r == -1 && errno == EINVAL);

  fprintf(stderr, "%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
