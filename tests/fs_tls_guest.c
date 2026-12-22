/* AMD64 %fs TLS access forms: absolute displacement (positive and
 * negative), register base and a 32-bit destination. The JIT must translate
 * every form against the guest FS base set by arch_prctl.
 *
 * %fs is x86-64 only; on AArch64 the fixture reports success without doing
 * anything so the cross-target runner stays usable. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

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
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#endif

int main(void) {
#if !defined(__x86_64__)
  printf("PASS: %%fs forms are x86-64 only\n");
  return 0;
#else
  alarm(20);
  static unsigned char block[256] __attribute__((aligned(64)));
  memset(block, 0, sizeof(block));
  uint64_t *base = (uint64_t *)(block + 128);
  base[-1] = 0x1122334455667788ULL; /* fs:-8 */
  base[0] = 0x99aabbccddeeff00ULL;  /* fs:0 */
  base[1] = 0x0123456789abcdefULL;  /* fs:+8 */

  unsigned long old = 0;
  CHECK(syscall(SYS_arch_prctl, ARCH_GET_FS, &old) == 0, "ARCH_GET_FS: %s",
        strerror(errno));
  CHECK(syscall(SYS_arch_prctl, ARCH_SET_FS, (unsigned long)base) == 0,
        "ARCH_SET_FS: %s", strerror(errno));

  uint64_t v = 0;
  __asm__ volatile("movq %%fs:0, %0" : "=r"(v));
  CHECK(v == base[0], "fs:0 read %#llx", (unsigned long long)v);
  __asm__ volatile("movq %%fs:8, %0" : "=r"(v));
  CHECK(v == base[1], "fs:+8 read %#llx", (unsigned long long)v);
  __asm__ volatile("movq %%fs:-8, %0" : "=r"(v));
  CHECK(v == base[-1], "fs:-8 read %#llx", (unsigned long long)v);

  int64_t off = -8;
  __asm__ volatile("movq %%fs:(%1), %0" : "=r"(v) : "r"(off));
  CHECK(v == base[-1], "fs:(reg) read %#llx", (unsigned long long)v);

  uint32_t low = 0;
  __asm__ volatile("movl %%fs:-8, %0" : "=r"(low));
  CHECK(low == (uint32_t)base[-1], "fs:-8 32-bit read %#x", low);

  uint64_t w = 0xfeedfacecafebeefULL;
  __asm__ volatile("movq %0, %%fs:-8" ::"r"(w));
  CHECK(base[-1] == w, "fs:-8 write %#llx", (unsigned long long)base[-1]);

  CHECK(syscall(SYS_arch_prctl, ARCH_SET_FS, old) == 0, "restore FS: %s",
        strerror(errno));
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
#endif
}
