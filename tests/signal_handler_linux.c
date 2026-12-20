/* HVF guest signal-handler dispatch, sa_mask and sigreturn. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t got;
static volatile sig_atomic_t mask_ok;

static void handler(int sig) {
  sigset_t set;
  got = sig;
  if (!sigprocmask(SIG_BLOCK, NULL, &set) && sigismember(&set, SIGUSR2))
    mask_ok = 1;
}

int main(void) {
  struct sigaction sa, old;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handler;
  sigemptyset(&sa.sa_mask);
  sigaddset(&sa.sa_mask, SIGUSR2);
  if (sigaction(SIGUSR1, &sa, &old)) {
    perror("sigaction set");
    return 1;
  }
  if (old.sa_handler != SIG_DFL) {
    printf("old handler not SIG_DFL\n");
    return 2;
  }
  if (kill(getpid(), SIGUSR1)) {
    perror("kill");
    return 3;
  }
  if (got != SIGUSR1) {
    printf("handler did not run: got=%d\n", (int)got);
    return 4;
  }
  if (!mask_ok) {
    printf("sa_mask not applied during handler\n");
    return 5;
  }
  sigset_t now;
  if (!sigprocmask(SIG_BLOCK, NULL, &now) && sigismember(&now, SIGUSR1)) {
    printf("mask not restored after sigreturn\n");
    return 6;
  }
  printf("signal handler dispatch: PASS (got=%d)\n", (int)got);
  return 0;
}
