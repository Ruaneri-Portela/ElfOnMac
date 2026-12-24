/* SA_RESETHAND: the disposition must be back to SIG_DFL inside the handler,
 * before it returns. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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
  pid_t child = fork();
  if (child < 0)
    return 2;
  if (child == 0) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    if (sigaction(SIGUSR1, &sa, NULL))
      _exit(3);
    raise(SIGUSR1);
    if (calls != 1 || !was_reset)
      _exit(4);
    sigset_t current_mask;
    if (sigprocmask(SIG_SETMASK, NULL, &current_mask))
      _exit(6);
    if (sigismember(&current_mask, SIGUSR1))
      _exit(7);
    raise(SIGUSR1);
    _exit(5);
  }

  int status;
  if (waitpid(child, &status, 0) != child)
    return 6;
  int passed = WIFSIGNALED(status) && WTERMSIG(status) == SIGUSR1;
  if (!passed)
    fprintf(stderr, "child exited=%d code=%d signaled=%d signal=%d\n",
            WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : -1,
            WIFSIGNALED(status), WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  printf("second_delivery_default=%d\n", passed);
  printf("%s\n", passed ? "PASS" : "FAIL");
  return passed ? 0 : 1;
}
