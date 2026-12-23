/* Host regression for the crash handler's async-signal-safe formatter: its
 * output must match snprintf for the conversions the handler uses. */
#include "eom/crash_output.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void check(const char *fmt, ...) {
  char want[256], got[256];
  va_list ap;
  va_start(ap, fmt);
  int wr = vsnprintf(want, sizeof(want), fmt, ap);
  va_end(ap);
  va_start(ap, fmt);
  int gr = eom_crash_formatv(got, sizeof(got), fmt, ap);
  va_end(ap);
  assert(wr == gr);
  assert(!strcmp(want, got));
}

static void check_cap(const char *fmt, size_t cap, ...) {
  char want[256], got[256];
  memset(got, 0x5a, sizeof(got));
  va_list ap;
  va_start(ap, cap);
  int wr = vsnprintf(want, cap, fmt, ap);
  va_end(ap);
  va_start(ap, cap);
  int gr = eom_crash_formatv(got, cap, fmt, ap);
  va_end(ap);
  assert(wr == gr);
  assert(!strcmp(want, got));
  assert(got[cap] == 0x5a); /* never writes past cap */
}

int main(void) {
  check("%#llx", 0ULL);
  check("%#llx", 0x1234abcdULL);
  check("%llx", 0xdeadbeefcafeULL);
  check("%02x", 5u);
  check("%08x", 0x1234u);
  check("%#x", 0x42u);
  check("%#lx", (unsigned long)0x99);
  check("%x", 0u);
  check("%u", 4000000000u);
  check("%d", -42);
  check("%d", 0);
  check("%d", 2147483647);
  check("%5d", 42);
  check("%-5d|", 42);
  check("%05d", -42);
  check("%s", "hello");
  check("%s", (const char *)NULL);
  check("%10s|", "abc");
  check("%-10s|", "abc");
  check("%c", 'Z');
  check("%p", (void *)0x1234);
  check("%p", (void *)0);
  check("mix %s=%#llx (%d) %02x", "x", 0xabcULL, -7, 3u);
  check("100%% done");
  check_cap("%s", 4, "truncated");
  check_cap("%#llx", 5, 0x123456789ULL);
  check_cap("%d", 1, 123456);
  puts("crash_output ok");
  return 0;
}
