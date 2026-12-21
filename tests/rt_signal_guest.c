/* Real-time signals 32-64: kill/sigqueue enqueue them, /proc pending shows
 * them, and sigtimedwait/signalfd consume them with the Linux metadata. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/signalfd.h>
#include <time.h>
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

#define RT_A 40
#define RT_B 41

int main(void) {
  alarm(20);
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, RT_A);
  sigaddset(&set, RT_B);
  CHECK(sigprocmask(SIG_BLOCK, &set, NULL) == 0, "block RT: %s", strerror(errno));

  union sigval v;
  v.sival_int = 0x1234;
  CHECK(sigqueue(getpid(), RT_B, v) == 0, "sigqueue B1: %s", strerror(errno));
  v.sival_int = 0x5678;
  CHECK(sigqueue(getpid(), RT_B, v) == 0, "sigqueue B2: %s", strerror(errno));
  v.sival_int = 0x9abc;
  CHECK(sigqueue(getpid(), RT_A, v) == 0, "sigqueue A: %s", strerror(errno));

  sigset_t pend;
  sigpending(&pend);
  CHECK(sigismember(&pend, RT_A) && sigismember(&pend, RT_B), "RT signals not pending");

  /* Lowest signal number first, FIFO within one number. */
  siginfo_t si;
  struct timespec ts = {2, 0};
  memset(&si, 0, sizeof(si));
  int r = sigtimedwait(&set, &si, &ts);
  CHECK(r == RT_A && si.si_value.sival_int == 0x9abc && si.si_pid == getpid(),
        "sigtimedwait A: r=%d value=%d pid=%d", r, si.si_value.sival_int, si.si_pid);
  r = sigtimedwait(&set, &si, &ts);
  CHECK(r == RT_B && si.si_value.sival_int == 0x1234, "sigtimedwait B1: r=%d value=%d", r,
        si.si_value.sival_int);
  r = sigtimedwait(&set, &si, &ts);
  CHECK(r == RT_B && si.si_value.sival_int == 0x5678, "sigtimedwait B2: r=%d value=%d", r,
        si.si_value.sival_int);
  ts.tv_sec = 0;
  ts.tv_nsec = 50 * 1000 * 1000;
  errno = 0;
  r = sigtimedwait(&set, &si, &ts);
  CHECK(r == -1 && errno == EAGAIN, "empty RT queue: r=%d errno=%d", r, errno);

  /* signalfd sees queued RT signals, with the sigval. */
  int sfd = signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC);
  CHECK(sfd >= 0, "signalfd: %s", strerror(errno));
  v.sival_int = 0x77;
  CHECK(sigqueue(getpid(), RT_A, v) == 0, "sigqueue for signalfd");
  struct pollfd p = {sfd, POLLIN, 0};
  CHECK(poll(&p, 1, 2000) == 1, "signalfd not ready for a queued RT signal");
  struct signalfd_siginfo ssi;
  memset(&ssi, 0, sizeof(ssi));
  CHECK(read(sfd, &ssi, sizeof(ssi)) == (ssize_t)sizeof(ssi), "read signalfd RT");
  CHECK(ssi.ssi_signo == RT_A && ssi.ssi_int == 0x77,
        "signalfd RT metadata signo=%u int=%d", ssi.ssi_signo, ssi.ssi_int);
  close(sfd);

  /* kill() also queues RT signals. */
  CHECK(kill(getpid(), RT_B) == 0, "kill RT_B: %s", strerror(errno));
  ts.tv_sec = 2;
  ts.tv_nsec = 0;
  r = sigtimedwait(&set, &si, &ts);
  CHECK(r == RT_B, "kill RT_B delivery: r=%d", r);

  /* Unrelated process is refused rather than silently dropped. */
  errno = 0;
  CHECK(kill(1, RT_A) == -1 && errno == EPERM, "cross-process RT: errno=%d", errno);

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
