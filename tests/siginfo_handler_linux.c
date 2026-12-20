/* HVF SA_SIGINFO payload: siginfo_t and ucontext_t on the guest stack. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

static volatile sig_atomic_t checked;
static volatile sig_atomic_t ok;

static void handler(int sig, siginfo_t *info, void *uctx) {
  ucontext_t *uc = (ucontext_t *)uctx;
  ok = info && info->si_signo == sig && info->si_code == SI_USER && uc &&
       uc->uc_mcontext.pc != 0 && uc->uc_mcontext.sp != 0 &&
       uc->uc_mcontext.regs[30] != 0;
  checked = 1;
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGUSR1, &sa, NULL)) {
    perror("sigaction");
    return 1;
  }
  if (kill(getpid(), SIGUSR1)) {
    perror("kill");
    return 2;
  }
  if (!checked) {
    printf("SA_SIGINFO handler did not run\n");
    return 3;
  }
  if (!ok) {
    printf("SA_SIGINFO payload mismatch\n");
    return 4;
  }
  printf("SA_SIGINFO handler: PASS\n");
  return 0;
}
