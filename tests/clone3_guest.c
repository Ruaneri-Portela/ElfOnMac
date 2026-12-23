/* clone3 argument validation: malformed sizes, non-zero extension tail,
 * unreadable argument block and honest refusal of set_tid (pid selection). */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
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

struct clone_args {
  uint64_t flags, pidfd, child_tid, parent_tid, exit_signal;
  uint64_t stack, stack_size, tls, set_tid, set_tid_size, cgroup;
};

static long do_clone3(struct clone_args *args, size_t size) {
  return syscall(SYS_clone3, args, size);
}

int main(void) {
  alarm(20);
  struct clone_args args;
  memset(&args, 0, sizeof(args));

  errno = 0;
  CHECK(do_clone3(&args, 0) == -1 && errno == EINVAL, "size 0: errno %d", errno);
  errno = 0;
  CHECK(do_clone3(&args, 63) == -1 && errno == EINVAL, "size 63: errno %d", errno);
  errno = 0;
  CHECK(do_clone3(&args, 4097) == -1 && errno == E2BIG, "size 4097: errno %d", errno);
  errno = 0;
  CHECK(do_clone3((struct clone_args *)8, sizeof(args)) == -1 && errno == EFAULT,
        "bad pointer: errno %d", errno);

  /* A non-zero tail past the fields this kernel knows is rejected. */
  unsigned char big[sizeof(args) + 8];
  memset(big, 0, sizeof(big));
  big[sizeof(args)] = 1;
  errno = 0;
  CHECK(do_clone3((struct clone_args *)big, sizeof(big)) == -1 && errno == E2BIG,
        "non-zero tail: errno %d", errno);

  /* Choosing the child's pid cannot be honored; do not silently ignore it. */
  int wanted = 12345;
  args.set_tid = (uint64_t)(uintptr_t)&wanted;
  args.set_tid_size = 1;
  errno = 0;
  CHECK(do_clone3(&args, sizeof(args)) == -1 && errno == EPERM,
        "set_tid must be EPERM: errno %d", errno);
  args.set_tid = 8;
  errno = 0;
  CHECK(do_clone3(&args, sizeof(args)) == -1 && errno == EFAULT,
        "set_tid bad pointer: errno %d", errno);
  args.set_tid = (uint64_t)(uintptr_t)&wanted;
  wanted = -1;
  errno = 0;
  CHECK(do_clone3(&args, sizeof(args)) == -1 && errno == EINVAL,
        "negative set_tid: errno %d", errno);
  wanted = 12345;
  args.set_tid_size = 2;
  errno = 0;
  CHECK(do_clone3(&args, sizeof(args)) == -1 && errno == EINVAL,
        "too many PID namespaces: errno %d", errno);
  args.set_tid_size = 1;
  args.set_tid = 0;
  errno = 0;
  CHECK(do_clone3(&args, sizeof(args)) == -1 && errno == EINVAL,
        "set_tid_size without set_tid: errno %d", errno);

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
