/*
 * Minimal console helpers for freestanding guest probes that are linked
 * against the guest shims with zig -nostdlib. No libc is assumed.
 */
#ifndef EOM_GUEST_PROBE_IO_H
#define EOM_GUEST_PROBE_IO_H

#if defined(__x86_64__)
static long probe_write(int fd, const void *data, unsigned long size) {
  register long rax __asm__("rax") = 1;
  register long rdi __asm__("rdi") = fd;
  register long rsi __asm__("rsi") = (long)data;
  register long rdx __asm__("rdx") = size;
  __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi), "S"(rsi), "d"(rdx)
                   : "rcx", "r11", "memory");
  return rax;
}
__attribute__((noreturn)) static void probe_exit(int status) {
  register long rax __asm__("rax") = 231;
  register long rdi __asm__("rdi") = status;
  __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi) : "rcx", "r11", "memory");
  for (;;) {}
}
#elif defined(__aarch64__)
static long probe_write(int fd, const void *data, unsigned long size) {
  register long x0 __asm__("x0") = fd;
  register long x1 __asm__("x1") = (long)data;
  register long x2 __asm__("x2") = size;
  register long x8 __asm__("x8") = 64;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8)
                   : "memory");
  return x0;
}
__attribute__((noreturn)) static void probe_exit(int status) {
  register long x0 __asm__("x0") = status;
  register long x8 __asm__("x8") = 94;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
  for (;;) {}
}
#else
#error Unsupported guest architecture
#endif

static unsigned long probe_text_len(const char *text) {
  unsigned long n = 0;
  while (text[n]) n++;
  return n;
}

static void probe_print(const char *text) {
  (void)probe_write(2, text, probe_text_len(text));
}

static void probe_print_uint(unsigned value) {
  char digits[16];
  unsigned n = 0;
  do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
  while (n) (void)probe_write(2, &digits[--n], 1);
}

static int probe_failed;
static void probe_check(int ok, const char *what) {
  probe_print(ok ? "PASS " : "FAIL ");
  probe_print(what);
  probe_print("\n");
  if (!ok) probe_failed = 1;
}

#endif
