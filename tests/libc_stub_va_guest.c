/* Guest va_list consumption by the optional libc stub: the guest builds its
 * own va_list (AAPCS64 on AArch64, System V on x86-64) and the stub's v*
 * entry points must decode it. Run with ELFONMAC_LIBC_STUB=1.
 *
 * Diagnostics use write(2) with fixed strings: before the fix the very
 * functions under test are the broken ones. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void fail(const char *what) {
  write(1, "FAIL: ", 6);
  write(1, what, strlen(what));
  write(1, "\n", 1);
}

static int fmt(char *out, size_t n, const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  int r = vsnprintf(out, n, f, ap);
  va_end(ap);
  return r;
}

static int scan(const char *in, const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  int r = vsscanf(in, f, ap);
  va_end(ap);
  return r;
}

static int say(const char *f, ...) {
  va_list ap;
  va_start(ap, f);
  int r = vfprintf(stdout, f, ap);
  va_end(ap);
  return r;
}

int main(void) {
  char buf[128] = {0};
  int n = fmt(buf, sizeof(buf), "%d-%s-%x", 42, "abc", 0xbeef);
  if (n != 11 || strcmp(buf, "42-abc-beef")) {
    fail("vsnprintf with integer/string/hex arguments");
    return 1;
  }
  int a = 0;
  unsigned x = 0;
  char s[16] = {0};
  if (scan("7 hello ff", "%d %15s %x", &a, s, &x) != 3 || a != 7 ||
      strcmp(s, "hello") || x != 0xff) {
    fail("vsscanf with integer/string/hex arguments");
    return 1;
  }
  if (say("say %d %s\n", 5, "ok") < 0) {
    fail("vfprintf");
    return 1;
  }

  /* Floating varargs: XMM registers on x86-64, v registers on AArch64. */
  char bf[64] = {0};
  int nf = snprintf(bf, sizeof(bf), "%.2f %g", 3.14159, 2.5);
  if (nf <= 0 || strcmp(bf, "3.14 2.5")) {
    fail("snprintf with floating arguments");
    return 1;
  }
  if (say("say %.1f\n", 1.25) < 0) {
    fail("vfprintf with a floating argument");
    return 1;
  }

  /* Frame-constructed variadics read the argument save frame; eight
   * integers exercise both register and stack arguments. */
  char b2[128] = {0};
  int m = snprintf(b2, sizeof(b2), "%d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8);
  if (m != 15 || strcmp(b2, "1 2 3 4 5 6 7 8")) {
    fail("snprintf with eight integer arguments");
    return 1;
  }
  if (fprintf(stdout, "fprintf %d %s %x\n", 9, "z", 0xabc) < 0) {
    fail("fprintf with register and stack arguments");
    return 1;
  }
  char b3[64] = {0};
  if (sprintf(b3, "%s-%d", "sp", 12) != 5 || strcmp(b3, "sp-12")) {
    fail("sprintf");
    return 1;
  }
  int i1 = 0, i2 = 0, i3 = 0, i4 = 0, i5 = 0, i6 = 0;
  if (sscanf("1 2 3 4 5 6", "%d %d %d %d %d %d", &i1, &i2, &i3, &i4, &i5, &i6) != 6 ||
      i1 != 1 || i6 != 6) {
    fail("sscanf with six integer arguments");
    return 1;
  }
  write(1, "PASS\n", 5);
  return 0;
}
