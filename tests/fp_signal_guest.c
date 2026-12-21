/* The interrupted code's FP/SIMD state must survive a guest signal handler
 * that clobbers it: the Linux kernel restores it at rt_sigreturn, and the
 * bridge restores it when it resumes the guest directly (ARM64).
 * Also checks FPCR/FPSR on ARM64. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

static int failures;
static volatile int handler_ran;

#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                 \
      fputc('\n', stderr);                                                                          \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

#if defined(__x86_64__)
/* fpregs must expose the interrupted FP state in fxsave layout and the
 * handler's edits must be applied on return (Linux sigreturn semantics). */
static volatile int spin_done, fp_missing;
static uint32_t fp_seen;
static void fp_handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
  unsigned char *fp = (unsigned char *)uc->uc_mcontext.fpregs;
  spin_done = 1;
  if (!fp) {
    fp_missing = 1;
    return;
  }
  memcpy(&fp_seen, fp + 160, 4); /* xmm0 */
  uint32_t put = 0xB2B2B2B2u;
  memcpy(fp + 160, &put, 4);
}
#endif

#if defined(__aarch64__)
/* ARM64: the fpsimd_context record in the ucontext reserved area must carry
 * the interrupted q registers, and handler edits must be applied. */
static volatile int fspin_done, fpsimd_missing;
static unsigned char fpsimd_seen[16];
static void fpsimd_handler(int sig, siginfo_t *si, void *uc_) {
  (void)sig;
  (void)si;
  ucontext_t *uc = uc_;
  unsigned char *r = (unsigned char *)uc->uc_mcontext.__reserved;
  uint32_t magic = 0;
  memcpy(&magic, r, 4);
  fspin_done = 1;
  if (magic != 0x46508001u) {
    fpsimd_missing = 1;
    return;
  }
  memcpy(fpsimd_seen, r + 16, 16);
  unsigned char put[16];
  memset(put, 0xBB, sizeof(put));
  memcpy(r + 16, put, 16);
}
#endif

static void handler(int sig) {
  (void)sig;
  handler_ran++;
#if defined(__x86_64__)
  __asm__ volatile("pxor %%xmm0, %%xmm0\n\tpxor %%xmm1, %%xmm1\n\t"
                   "pxor %%xmm2, %%xmm2\n\tpxor %%xmm3, %%xmm3\n\t"
                   "pxor %%xmm4, %%xmm4\n\tpxor %%xmm5, %%xmm5\n\t"
                   "pxor %%xmm6, %%xmm6\n\tpxor %%xmm7, %%xmm7\n\t"
                   "pxor %%xmm8, %%xmm8\n\tpxor %%xmm9, %%xmm9\n\t"
                   "pxor %%xmm10, %%xmm10\n\tpxor %%xmm11, %%xmm11\n\t"
                   "pxor %%xmm12, %%xmm12\n\tpxor %%xmm13, %%xmm13\n\t"
                   "pxor %%xmm14, %%xmm14\n\tpxor %%xmm15, %%xmm15\n\t"
                   "fldz"
                   :
                   :
                   : "st", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6",
                     "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13",
                     "xmm14", "xmm15");
#elif defined(__aarch64__)
  __asm__ volatile("movi v0.16b, #0xff\n\tmovi v1.16b, #0xff\n\t"
                   "movi v2.16b, #0xff\n\tmovi v3.16b, #0xff\n\t"
                   "movi v4.16b, #0xff\n\tmovi v5.16b, #0xff\n\t"
                   "movi v6.16b, #0xff\n\tmovi v7.16b, #0xff\n\t"
                   "movi v8.16b, #0xff\n\tmovi v9.16b, #0xff\n\t"
                   "movi v10.16b, #0xff\n\tmovi v11.16b, #0xff\n\t"
                   "movi v12.16b, #0xff\n\tmovi v13.16b, #0xff\n\t"
                   "movi v14.16b, #0xff\n\tmovi v15.16b, #0xff\n\t"
                   "movi v16.16b, #0xff\n\tmovi v17.16b, #0xff\n\t"
                   "movi v18.16b, #0xff\n\tmovi v19.16b, #0xff\n\t"
                   "movi v20.16b, #0xff\n\tmovi v21.16b, #0xff\n\t"
                   "movi v22.16b, #0xff\n\tmovi v23.16b, #0xff\n\t"
                   "movi v24.16b, #0xff\n\tmovi v25.16b, #0xff\n\t"
                   "movi v26.16b, #0xff\n\tmovi v27.16b, #0xff\n\t"
                   "movi v28.16b, #0xff\n\tmovi v29.16b, #0xff\n\t"
                   "movi v30.16b, #0xff\n\tmovi v31.16b, #0xff\n\t"
                   "msr fpcr, xzr\n\tmsr fpsr, xzr"
                   :
                   :
                   : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9",
                     "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17",
                     "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
                     "v26", "v27", "v28", "v29", "v30", "v31");
#endif
}

static const unsigned char value[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                        0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc,
                                        0xdd, 0xee, 0x0f, 0xf0};

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handler;
  sa.sa_flags = SA_RESTART;
  CHECK(sigaction(SIGUSR1, &sa, NULL) == 0, "sigaction");

  int pid = (int)getpid();
  unsigned char after[16];
  double x87_after = 0;
  (void)pid;
#if defined(__x86_64__)
  __asm__ volatile("fldpi\n\t"
                   "movdqa %[val], %%xmm0\n\t"
                   "mov %[pid], %%edi\n\t"
                   "mov $10, %%esi\n\t"     /* SIGUSR1 */
                   "mov $62, %%eax\n\t"     /* kill */
                   "syscall\n\t"
                   "movdqa %%xmm0, %[out]\n\t"
                   "fstpl %[x87]\n\t"
                   : [out] "=m"(after), [x87] "=m"(x87_after)
                   : [val] "m"(value), [pid] "r"(pid)
                   : "xmm0", "rax", "rdi", "rsi", "rcx", "r11", "memory");
#elif defined(__aarch64__)
  unsigned long fpcr_before = 0, fpsr_before = 0;
  __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(fpcr_before), "=r"(fpsr_before));
  __asm__ volatile("ldr q0, %2\n\t"
                   "mov x0, %3\n\t"
                   "mov x1, #10\n\t"        /* SIGUSR1 */
                   "mov x8, #129\n\t"       /* kill */
                   "svc #0\n\t"
                   "str q0, %0\n\t"
                   : "=m"(after)
                   : "m"(value), "m"(value), "r"(pid)
                   : "x0", "x1", "x8", "v0", "memory");
#endif
  CHECK(handler_ran == 1, "the guest handler did not run (%d)", handler_ran);
#if defined(__x86_64__)
  CHECK(x87_after > 3.14 && x87_after < 3.15, "x87 st0 not restored: %f", x87_after);
#endif
  CHECK(!memcmp(after, value, sizeof(value)),
        "FP/SIMD state clobbered by the handler: %02x%02x%02x%02x != %02x%02x%02x%02x",
        after[0], after[1], after[2], after[3], value[0], value[1], value[2], value[3]);
#if defined(__aarch64__)
  unsigned long fpcr_after = 0, fpsr_after = 0;
  __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(fpcr_after), "=r"(fpsr_after));
  CHECK(fpcr_after == fpcr_before, "FPCR changed: %#lx -> %#lx", fpcr_before, fpcr_after);
  CHECK(fpsr_after == fpsr_before, "FPSR changed: %#lx -> %#lx", fpsr_before, fpsr_after);
#endif
#if defined(__x86_64__)
  /* Asynchronous signal while the guest spins: no syscall trampoline is in
   * flight, so the interrupted FP state is the one this code set. */
  struct sigaction fa;
  memset(&fa, 0, sizeof(fa));
  fa.sa_sigaction = fp_handler;
  fa.sa_flags = SA_SIGINFO;
  CHECK(sigaction(SIGALRM, &fa, NULL) == 0, "sigaction SIGALRM");
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  it.it_value.tv_usec = 50 * 1000;
  CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, "setitimer");
  __asm__ volatile("movd %0, %%xmm0" ::"r"(0xA1A1A1A1u) : "xmm0");
  while (!spin_done)
    ;
  uint32_t after_fp = 0;
  __asm__ volatile("movd %%xmm0, %0" : "=r"(after_fp));
  CHECK(!fp_missing, "uc_mcontext.fpregs is NULL");
  CHECK(fp_seen == 0xA1A1A1A1u, "handler saw xmm0=%#x", fp_seen);
  CHECK(after_fp == 0xB2B2B2B2u, "handler edit not applied: xmm0=%#x", after_fp);
#endif
#if defined(__aarch64__)
  /* Asynchronous alarm while the guest spins with a known q0. */
  struct sigaction fsa;
  memset(&fsa, 0, sizeof(fsa));
  fsa.sa_sigaction = fpsimd_handler;
  fsa.sa_flags = SA_SIGINFO;
  CHECK(sigaction(SIGALRM, &fsa, NULL) == 0, "sigaction SIGALRM");
  struct itimerval fit;
  memset(&fit, 0, sizeof(fit));
  fit.it_value.tv_usec = 50 * 1000;
  CHECK(setitimer(ITIMER_REAL, &fit, NULL) == 0, "setitimer");
  /* The spin lives in one asm block so the compiler cannot reuse q0. */
  __asm__ volatile("movi v0.16b, #0x11\n\t"
                   "1:\n\t"
                   "ldr w1, %0\n\t"
                   "cbz w1, 1b"
                   :
                   : "m"(fspin_done)
                   : "v0", "w1", "memory");
  unsigned char q0_after[16];
  __asm__ volatile("str q0, %0" : "=m"(q0_after) :: "v0");
  CHECK(!fpsimd_missing, "fpsimd_context missing in the ucontext reserved area");
  int seen_ok = 1, after_ok = 1;
  for (int i = 0; i < 16; i++) {
    if (fpsimd_seen[i] != 0x11)
      seen_ok = 0;
    if (q0_after[i] != 0xBB)
      after_ok = 0;
  }
  CHECK(seen_ok, "handler saw unexpected q0");
  CHECK(after_ok, "handler q0 edit not applied");
#endif
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
