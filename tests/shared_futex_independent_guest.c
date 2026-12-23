/* Process-shared futex across independent processes: the child is a real
 * exec (EOM_NO_INPROC_EXEC), maps the same file at a different address and
 * waits; the parent wakes through its own mapping. If the key were the
 * virtual address the waiter would never wake.
 *
 * Build/run (AArch64 Linux guest):
 *   zig cc -target aarch64-linux-musl -static -o shared_futex_independent_guest \
 *       tests/shared_futex_independent_guest.c
 *   ./build/ElfOnMac ./shared_futex_independent_guest
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long futex(uint32_t *u, int op, uint32_t val, const void *to, uint32_t *u2,
                  uint32_t v3) {
  return syscall(SYS_futex, u, op, val, to, u2, v3);
}

static uint32_t *map_file(const char *path, uintptr_t hint) {
  int fd = open(path, O_RDWR);
  if (fd < 0)
    return NULL;
  void *m = mmap((void *)hint, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  return m == MAP_FAILED ? NULL : m;
}

int main(int argc, char **argv) {
  if (argc >= 4 && !strcmp(argv[1], "child")) {
    uintptr_t parent = (uintptr_t)strtoull(argv[3], NULL, 0);
    uint32_t *m = map_file(argv[2], parent ^ 0x200000000ULL);
    if (!m) {
      perror("child map");
      return 2;
    }
    fprintf(stderr, "child mapped at %p (parent %#lx)\n", (void *)m, (unsigned long)parent);
    if ((uintptr_t)m == parent)
      return 4; /* same address: the test would not prove key independence */
    __atomic_store_n(m + 1, 1, __ATOMIC_RELEASE); /* ready */
    struct timespec ts = {5, 0};
    long r = futex(m, FUTEX_WAIT, 0, &ts, NULL, 0);
    fprintf(stderr, "child wait r=%ld errno=%d\n", r, errno);
    return r == 0 ? 0 : 1;
  }
  char path[128];
  snprintf(path, sizeof path, "/tmp/eom_sf_indep_%d", (int)getpid());
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, 4096)) {
    perror("open");
    return 2;
  }
  uint32_t *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (m == MAP_FAILED) {
    perror("mmap");
    return 2;
  }
  __atomic_store_n(m, 0, __ATOMIC_RELEASE);
  __atomic_store_n(m + 1, 0, __ATOMIC_RELEASE);
  fprintf(stderr, "parent mapped at %p\n", (void *)m);

  pid_t p = fork();
  if (!p) {
    setenv("EOM_NO_INPROC_EXEC", "1", 1); /* real exec: independent process */
    char addr[32];
    snprintf(addr, sizeof addr, "%#lx", (unsigned long)(uintptr_t)m);
    execl("/proc/self/exe", "indep", "child", path, addr, (char *)NULL);
    perror("execl");
    _exit(3);
  }
  for (int i = 0; i < 3000 && !__atomic_load_n(m + 1, __ATOMIC_ACQUIRE); i++)
    usleep(1000);
  if (!__atomic_load_n(m + 1, __ATOMIC_ACQUIRE)) {
    fprintf(stderr, "child never mapped\n");
    kill(p, SIGKILL);
    waitpid(p, NULL, 0);
    unlink(path);
    return 1;
  }
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = (int)futex(m, FUTEX_WAKE, 1, NULL, NULL, 0);
    if (!w)
      usleep(1000);
  }
  int st = 0;
  waitpid(p, &st, 0);
  int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  int ok = w == 1 && code == 0;
  fprintf(stderr, "parent wake=%d child_status=%d -> %s\n", w, code, ok ? "PASS" : "FAIL");
  unlink(path);
  return ok ? 0 : 1;
}
