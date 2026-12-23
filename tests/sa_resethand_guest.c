/* SA_RESETHAND: the disposition must be back to SIG_DFL inside the handler,
 * before it returns. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>

static volatile sig_atomic_t calls, was_reset;

static void handler(int sig, siginfo_t *si, void *uc) {
  (void)sig;
  (void)si;
  (void)uc;
  struct sigaction cur;
  calls++;
  if (!sigaction(SIGUSR1, NULL, &cur))
    was_reset = cur.sa_handler == SIG_DFL;
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
  if (sigaction(SIGUSR1, &sa, NULL))
    return 2;
  raise(SIGUSR1);
  printf("calls=%d reset=%d\n", (int)calls, (int)was_reset);
  printf("%s\n", calls == 1 && was_reset ? "PASS" : "FAIL");
  return calls == 1 && was_reset ? 0 : 1;
}
