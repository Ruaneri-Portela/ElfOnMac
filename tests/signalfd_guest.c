/* signalfd delivery: a blocked signal must wake poll() and be readable with
 * the Linux signalfd_siginfo metadata; signals outside the mask must not. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/signalfd.h>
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

int main(void) {
  alarm(20);
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  CHECK(sigprocmask(SIG_BLOCK, &mask, NULL) == 0, "sigprocmask: %s", strerror(errno));

  int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
  CHECK(sfd >= 0, "signalfd: %s", strerror(errno));
  if (sfd < 0)
    return 1;

  struct pollfd p = {sfd, POLLIN, 0};
  struct signalfd_siginfo si;
  CHECK(poll(&p, 1, 0) == 0, "signalfd ready without a pending signal");
  errno = 0;
  CHECK(read(sfd, &si, sizeof(si)) == -1 && errno == EAGAIN,
        "read without a signal: errno %d", errno);

  raise(SIGUSR1); /* blocked: stays pending for the signalfd */
  p.revents = 0;
  CHECK(poll(&p, 1, 2000) == 1 && (p.revents & POLLIN), "signalfd not ready after raise");
  memset(&si, 0, sizeof(si));
  CHECK(read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si), "read signalfd: %s", strerror(errno));
  CHECK(si.ssi_signo == SIGUSR1, "ssi_signo=%u", si.ssi_signo);
  CHECK(si.ssi_pid == (uint32_t)getpid(), "ssi_pid=%u want %d", si.ssi_pid, (int)getpid());

  sigset_t pending;
  sigpending(&pending);
  CHECK(!sigismember(&pending, SIGUSR1), "signal still pending after the signalfd read");

  /* A blocked signal outside the signalfd mask must not make it readable. */
  sigset_t other;
  sigemptyset(&other);
  sigaddset(&other, SIGUSR2);
  CHECK(sigprocmask(SIG_BLOCK, &other, NULL) == 0, "block SIGUSR2");
  raise(SIGUSR2);
  p.revents = 0;
  CHECK(poll(&p, 1, 100) == 0, "unmasked signal woke the signalfd");
  sigpending(&pending);
  CHECK(sigismember(&pending, SIGUSR2), "SIGUSR2 should still be pending");

  /* Updating the mask with signalfd(fd, ...) keeps the same descriptor. */
  sigaddset(&mask, SIGUSR2);
  CHECK(signalfd(sfd, &mask, SFD_NONBLOCK) == sfd, "signalfd mask update");
  p.revents = 0;
  CHECK(poll(&p, 1, 2000) == 1, "SIGUSR2 not readable after adding it to the mask");
  CHECK(read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si) && si.ssi_signo == SIGUSR2,
        "read SIGUSR2");

  /* Real-time signals travel through the queued RT path, not the Darwin
   * pending mask, and carry their sigval in ssi_int. */
  sigemptyset(&mask);
  sigaddset(&mask, 40);
  CHECK(sigprocmask(SIG_BLOCK, &mask, NULL) == 0, "block RT 40: %s",
        strerror(errno));
  CHECK(signalfd(sfd, &mask, SFD_NONBLOCK) == sfd, "signalfd RT mask update");
  union sigval val;
  val.sival_int = 0x1234;
  CHECK(sigqueue(getpid(), 40, val) == 0, "sigqueue RT 40: %s", strerror(errno));
  p.revents = 0;
  CHECK(poll(&p, 1, 2000) == 1 && (p.revents & POLLIN), "RT signalfd readiness");
  memset(&si, 0, sizeof(si));
  CHECK(read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si), "read RT signalfd");
  CHECK(si.ssi_signo == 40, "RT ssi_signo=%u", si.ssi_signo);
  CHECK(si.ssi_int == 0x1234, "RT ssi_int=%d", si.ssi_int);

  close(sfd);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
