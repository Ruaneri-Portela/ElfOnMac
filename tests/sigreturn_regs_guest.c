/* rt_sigreturn with an edited SP and register set: the handler points the
 * saved context at a private stack and passes a magic value in the first
 * argument register; the resumed function must observe both. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#define MAGIC 0x1122334455667788ULL
static unsigned char alt_stack[1 << 16] __attribute__((aligned(16)));

static void target(uint64_t magic) {
  uintptr_t sp = 0;
#if defined(__aarch64__)
  __asm__ volatile("mov %0, sp" : "=r"(sp));
#elif defined(__x86_64__)
  __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
#endif
  int in_alt = sp >= (uintptr_t)alt_stack &&
               sp < (uintptr_t)alt_stack + sizeof(alt_stack);
  printf("%s: sp=%#lx in_alt=%d magic=%#llx\n",
         magic == MAGIC && in_alt ? "PASS" : "FAIL", (unsigned long)sp, in_alt,
         (unsigned long long)magic);
  _exit(magic == MAGIC && in_alt ? 0 : 1);
}

static void handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
#if defined(__aarch64__)
  uc->uc_mcontext.pc = (uintptr_t)target;
  uc->uc_mcontext.sp = (uintptr_t)alt_stack + sizeof(alt_stack) - 128;
  uc->uc_mcontext.regs[0] = MAGIC;
#elif defined(__x86_64__)
  uc->uc_mcontext.gregs[REG_RIP] = (uintptr_t)target;
  uc->uc_mcontext.gregs[REG_RSP] = (uintptr_t)alt_stack + sizeof(alt_stack) - 128;
  uc->uc_mcontext.gregs[REG_RDI] = MAGIC;
#endif
  syscall(SYS_rt_sigreturn);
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
  printf("FAIL: rt_sigreturn returned to the handler\n");
  return 1;
}
