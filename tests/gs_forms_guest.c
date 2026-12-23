/* AMD64 %gs access forms: 64-bit displacement, 32-bit address-size (0x67)
 * and negative displacement. The GS base is pointed at a private buffer with
 * arch_prctl so every form can be checked against known contents, then
 * restored.
 *
 * Build/run:
 *   zig cc -target x86_64-linux-musl -static -fno-stack-protector \
 *       -o gs_forms_guest tests/gs_forms_guest.c
 *   ./build-x64/ElfOnMac ./gs_forms_guest      (Rosetta on Apple Silicon)
 */
#define _GNU_SOURCE
#include <asm/prctl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

static unsigned char area[0x4000] __attribute__((aligned(4096)));

int main(void) {
  unsigned long long old = 0;
  if (syscall(SYS_arch_prctl, ARCH_GET_GS, &old) != 0) {
    perror("ARCH_GET_GS");
    return 2;
  }
  unsigned char *base = area + 0x2000;
  if (syscall(SYS_arch_prctl, ARCH_SET_GS, base) != 0) {
    perror("ARCH_SET_GS");
    return 2;
  }
  *(volatile uint64_t *)(base + 8) = 0x1122334455667788ULL;
  *(volatile uint64_t *)(base - 8) = 0xaabbccddeeff0011ULL;

  uint64_t a = 0, c = 0;
  uint32_t b = 0, d = 0;
  __asm__ volatile("movq %%gs:8, %0" : "=r"(a));
  __asm__ volatile("addr32 movl %%gs:8, %0" : "=r"(b));
  __asm__ volatile("movq %%gs:-8, %0" : "=r"(c));
  __asm__ volatile("addr32 movl %%gs:-8, %0" : "=r"(d));

  syscall(SYS_arch_prctl, ARCH_SET_GS, old);

  int ok = a == 0x1122334455667788ULL && b == 0x55667788u &&
           c == 0xaabbccddeeff0011ULL && d == 0xeeff0011u;
  fprintf(stderr, "gs64=%#llx gs32=%#x gsneg=%#llx gsneg32=%#x\n",
          (unsigned long long)a, b, (unsigned long long)c, d);
  fprintf(stderr, "%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
