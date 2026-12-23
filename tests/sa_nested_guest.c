/* SA_NODEFER nested delivery: re-raising the same signal inside its handler
 * must enter the handler again before the outer invocation returns. Without
 * SA_NODEFER the signal is blocked and the depth stays 1. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile int depth, max_depth, fired;

static void handler(int sig, siginfo_t *si, void *uc) {
  (void)sig;
  (void)si;
  (void)uc;
  depth++;
  if (depth > max_depth)
    max_depth = depth;
  if (depth == 1 && !fired) {
    fired = 1;
    kill(getpid(), SIGUSR1);
  }
  depth--;
}

static int run(int nodefer) {
  depth = max_depth = fired = 0;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO | (nodefer ? SA_NODEFER : 0);
  if (sigaction(SIGUSR1, &sa, NULL))
    return -1;
  raise(SIGUSR1);
  return max_depth;
}

int main(void) {
  int nested = run(1);
  int blocked = run(0);
  printf("nodepth=%d blocked_depth=%d\n", nested, blocked);
  printf("%s\n", nested == 2 && blocked == 1 ? "PASS" : "FAIL");
  return nested == 2 && blocked == 1 ? 0 : 1;
}
