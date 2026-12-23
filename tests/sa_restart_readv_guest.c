/* SA_RESTART for a forwarded syscall (readv on a pipe).
 *
 * Without SA_RESTART the handler interrupts the wait (EINTR); with it the
 * host syscall restarts and still returns the writer's data, because the
 * bridge mirrors the guest flags onto the host sigaction.
 *
 * Build/run (AArch64 Linux guest):
 *   zig cc -target aarch64-linux-musl -static -o sa_restart_readv_guest \
 *       tests/sa_restart_readv_guest.c
 *   ./build/ElfOnMac ./sa_restart_readv_guest
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static void h(int s) { (void)s; }

static int probe(int restart, int write_delay_ms) {
  int p[2];
  if (pipe(p))
    return 0;
  pid_t c = fork();
  if (c == 0) {
    usleep((useconds_t)write_delay_ms * 1000);
    if (write(p[1], "xy", 2) != 2)
      _exit(1);
    _exit(0);
  }
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = h;
  if (restart)
    sa.sa_flags = SA_RESTART;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGALRM, &sa, NULL);

  struct itimerval it = {{0, 0}, {0, 100000}};
  setitimer(ITIMER_REAL, &it, NULL);

  char a[1] = {0}, b[1] = {0};
  struct iovec iov[2] = {{a, 1}, {b, 1}};
  errno = 0;
  ssize_t r = readv(p[0], iov, 2);
  int e = errno;
  int st = 0;
  waitpid(c, &st, 0);
  close(p[0]);
  close(p[1]);
  fprintf(stderr, "restart=%d readv=%zd errno=%d data=%c%c\n", restart, r, e, a[0], b[0]);
  return restart ? (r == 2) : (r == -1 && e == EINTR);
}

int main(void) {
  int ok = probe(0, 400);
  ok &= probe(1, 400);
  fprintf(stderr, "%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
