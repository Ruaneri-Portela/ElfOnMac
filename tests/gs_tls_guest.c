/* %gs-based TLS on x86-64 via arch_prctl(ARCH_SET_GS), and the equivalent
 * thread-local value on ARM64 (TPIDR shadow): both must survive a signal
 * handler that touches the same storage. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

static volatile int handler_ran;
static int failures;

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
#define ARCH_SET_GS 0x1001
#define ARCH_GET_GS 0x1004
static struct {
  uint64_t value;
  uint64_t seen_by_handler;
  uint64_t at16; /* reached with an absolute %gs displacement */
} gs_block;

static uint64_t gs_get(void) {
  uint64_t v;
  __asm__ volatile("movq %%gs:0, %0" : "=r"(v));
  return v;
}
static void gs_set(uint64_t v) { __asm__ volatile("movq %0, %%gs:0" ::"r"(v)); }
static uint64_t gs_abs16_get(void) {
  uint64_t v;
  __asm__ volatile("movq %%gs:16, %0" : "=r"(v));
  return v;
}
static void gs_abs16_set(uint64_t v) { __asm__ volatile("movq %0, %%gs:16" ::"r"(v)); }

static void handler(int sig) {
  (void)sig;
  handler_ran++;
  gs_block.seen_by_handler = gs_get();
  gs_set(gs_block.seen_by_handler + 1);
}
#elif defined(__aarch64__)
static __thread uint64_t tls_value;
static void handler(int sig) {
  (void)sig;
  handler_ran++;
  tls_value += 1;
}
#endif

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = handler;
  CHECK(sigaction(SIGUSR1, &sa, NULL) == 0, "sigaction");
#if defined(__x86_64__)
  CHECK(syscall(__NR_arch_prctl, ARCH_SET_GS, &gs_block) == 0, "ARCH_SET_GS: %s", strerror(errno));
  gs_set(0x1122334455667788ULL);
  CHECK(gs_get() == 0x1122334455667788ULL, "%%gs read/write: %#llx", (unsigned long long)gs_get());
  gs_block.seen_by_handler = 0;
  raise(SIGUSR1);
  CHECK(handler_ran == 1, "handler did not run");
  CHECK(gs_block.seen_by_handler == 0x1122334455667788ULL,
        "handler saw %#llx", (unsigned long long)gs_block.seen_by_handler);
  CHECK(gs_get() == 0x1122334455667789ULL, "after handler %%gs:0 = %#llx",
        (unsigned long long)gs_get());
  uint64_t base = 0;
  CHECK(syscall(__NR_arch_prctl, ARCH_GET_GS, &base) == 0 && base == (uint64_t)(uintptr_t)&gs_block,
        "ARCH_GET_GS = %#llx", (unsigned long long)base);
  gs_block.at16 = 0xdeadbeefcafef00dULL;
  CHECK(gs_abs16_get() == 0xdeadbeefcafef00dULL, "absolute %%gs:16 read: %#llx",
        (unsigned long long)gs_abs16_get());
  gs_abs16_set(0x0102030405060708ULL);
  CHECK(gs_block.at16 == 0x0102030405060708ULL, "absolute %%gs:16 write: %#llx",
        (unsigned long long)gs_block.at16);
#elif defined(__aarch64__)
  tls_value = 0x1122334455667788ULL;
  raise(SIGUSR1);
  CHECK(handler_ran == 1, "handler did not run");
  CHECK(tls_value == 0x1122334455667789ULL, "TLS after handler: %#llx",
        (unsigned long long)tls_value);
#endif
  /* Host services must still work: the real %gs/%fs bases are untouched. */
  void *p = malloc(64);
  CHECK(p != NULL, "malloc after the handler");
  free(p);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
