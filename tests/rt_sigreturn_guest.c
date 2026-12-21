/* A guest handler that calls rt_sigreturn explicitly must resume the saved
 * context at the edited PC, never return to the handler. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static void redirect_target(void);

static void handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
#if defined(__aarch64__)
  uc->uc_mcontext.pc = (uintptr_t)redirect_target;
#elif defined(__x86_64__)
  uc->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)redirect_target;
#endif
  syscall(SYS_rt_sigreturn);
  /* A no-op rt_sigreturn falls through to here. */
  printf("FAIL: rt_sigreturn returned to the handler\n");
  fflush(stdout);
}

static void redirect_target(void) {
  printf("PASS: rt_sigreturn resumed at the edited PC\n");
  fflush(stdout);
  _exit(0);
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO;
  if (sigaction(SIGUSR1, &sa, NULL)) {
    printf("FAIL: sigaction\n");
    return 1;
  }
  raise(SIGUSR1);
  printf("FAIL: handler returned normally\n");
  return 1;
}
