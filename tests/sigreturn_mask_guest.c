/* A handler that edits uc_sigmask and calls rt_sigreturn explicitly: the
 * edited mask must be the one in effect after the handler, as on Linux. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

static void handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
  sigemptyset(&uc->uc_sigmask);
  sigaddset(&uc->uc_sigmask, SIGUSR2);
  syscall(SYS_rt_sigreturn);
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO;
  if (sigaction(SIGUSR1, &sa, NULL))
    return 2;
  raise(SIGUSR1);
  sigset_t cur;
  sigemptyset(&cur);
  if (sigprocmask(SIG_SETMASK, NULL, &cur))
    return 3;
  int blocked = sigismember(&cur, SIGUSR2);
  printf("SIGUSR2 blocked after edited rt_sigreturn: %d\n", blocked);
  printf("%s\n", blocked ? "PASS" : "FAIL");
  return blocked ? 0 : 1;
}
