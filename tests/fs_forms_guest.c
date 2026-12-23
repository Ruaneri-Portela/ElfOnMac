/* AMD64 %fs access forms: 64-bit displacement, 32-bit address-size (0x67)
 * and negative displacement. The FS base is pointed at a private buffer so
 * every form can be checked against known contents, then restored.
 *
 * Build/run:
 *   zig cc -target x86_64-linux-musl -static -fno-stack-protector \
 *       -o fs_forms_guest tests/fs_forms_guest.c
 *   ./build-x64/ElfOnMac ./fs_forms_guest      (Rosetta on Apple Silicon)
 */
#define _GNU_SOURCE
#include <asm/prctl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static unsigned char area[0x4000] __attribute__((aligned(4096)));

int main(void) {
  unsigned long long old = 0;
  if (syscall(SYS_arch_prctl, ARCH_GET_FS, &old) != 0) {
    perror("ARCH_GET_FS");
    return 2;
  }
  unsigned char *base = area + 0x2000;
  if (syscall(SYS_arch_prctl, ARCH_SET_FS, base) != 0) {
    perror("ARCH_SET_FS");
    return 2;
  }
  *(volatile uint64_t *)(base + 8) = 0x1122334455667788ULL;
  *(volatile uint64_t *)(base - 8) = 0xaabbccddeeff0011ULL;

  uint64_t a = 0, c = 0;
  uint32_t b = 0, d = 0;
  __asm__ volatile("movq %%fs:8, %0" : "=r"(a));
  __asm__ volatile("addr32 movl %%fs:8, %0" : "=r"(b));
  __asm__ volatile("movq %%fs:-8, %0" : "=r"(c));
  __asm__ volatile("addr32 movl %%fs:-8, %0" : "=r"(d));

  syscall(SYS_arch_prctl, ARCH_SET_FS, old);

  /* A TLS block above 4 GiB must not be truncated to 32 bits. */
  int high_ok = 0, high_tested = 0;
  unsigned char *hi = mmap((void *)(0x100000000ULL + 0x1000000), 0x4000,
                           PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (hi != MAP_FAILED && (uintptr_t)hi > 0xffffffffULL) {
    unsigned long long hold = 0;
    if (syscall(SYS_arch_prctl, ARCH_GET_FS, &hold) == 0 &&
        syscall(SYS_arch_prctl, ARCH_SET_FS, hi + 0x2000) == 0) {
      *(volatile uint64_t *)(hi + 0x2000 + 8) = 0xdeadbeefcafef00dULL;
      uint64_t v = 0;
      __asm__ volatile("movq %%fs:8, %0" : "=r"(v));
      syscall(SYS_arch_prctl, ARCH_SET_FS, hold);
      high_tested = 1;
      high_ok = v == 0xdeadbeefcafef00dULL;
    }
    munmap(hi, 0x4000);
  }

  int ok = a == 0x1122334455667788ULL && b == 0x55667788u &&
           c == 0xaabbccddeeff0011ULL && d == 0xeeff0011u &&
           (!high_tested || high_ok);
  fprintf(stderr, "fs64=%#llx fs32=%#x fsneg=%#llx fsneg32=%#x high=%s\n",
          (unsigned long long)a, b, (unsigned long long)c, d,
          high_tested ? (high_ok ? "PASS" : "FAIL") : "skipped");
  fprintf(stderr, "%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
