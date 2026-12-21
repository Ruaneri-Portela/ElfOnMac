/* A SA_SIGINFO handler that edits the saved context must control where the
 * interrupted code resumes: the bridge applies gregs/pc like the Linux
 * rt_sigreturn frame would. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void redirect_target(void);

static void handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
#if defined(__x86_64__)
  uc->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)redirect_target;
#elif defined(__aarch64__)
  uc->uc_mcontext.pc = (uintptr_t)redirect_target;
#endif
}

/* Reached only when the edited PC is applied. It runs on the stack of the
 * interrupted call and exits immediately, so no stack unwinding matters. */
static void redirect_target(void) {
#if defined(__x86_64__)
  unsigned long rax = 0;
  __asm__ volatile("mov %%rax, %0" : "=r"(rax));
  (void)rax;
#endif
  printf("PASS: handler PC edit applied\n");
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
  /* On real Linux the edited frame resumes elsewhere; reaching this means
   * the edit was dropped. */
  printf("FAIL: handler PC edit was not applied\n");
  return 1;
}
