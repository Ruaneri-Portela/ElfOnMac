/* Minimal async-signal-safe formatting for the crash handler.
 *
 * Only the conversions used by the handler are implemented: %s %c %d %i %u
 * %x %X %p %%, with the '#', '0', '-' flags, a decimal width and the l/ll/z
 * length modifiers. No stdio, locale, malloc or locks. */
#include "eom/crash_output.h"
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  char *out;
  size_t cap;
  size_t len;
} sink;

static void put(sink *s, char c) {
  if (s->cap && s->len + 1 < s->cap)
    s->out[s->len] = c;
  s->len++;
}
static void putn(sink *s, const char *p, size_t n) {
  while (n--)
    put(s, *p++);
}
static void pad(sink *s, char c, int n) {
  while (n-- > 0)
    put(s, c);
}

static int digits(char *tmp, unsigned long long v, unsigned base, int upper) {
  const char *d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  int n = 0;
  do {
    tmp[n++] = d[v % base];
    v /= base;
  } while (v);
  for (int i = 0; i < n / 2; i++) {
    char t = tmp[i];
    tmp[i] = tmp[n - 1 - i];
    tmp[n - 1 - i] = t;
  }
  return n;
}

static void emit(sink *s, const char *pre, int np, const char *dig, int nd,
                 int width, int zero, int left) {
  int w = width > np + nd ? width - (np + nd) : 0;
  if (!left && !zero)
    pad(s, ' ', w);
  putn(s, pre, (size_t)np);
  if (!left && zero)
    pad(s, '0', w);
  putn(s, dig, (size_t)nd);
  if (left)
    pad(s, ' ', w);
}

static void emit_signed(sink *s, long long v, int width, int zero, int left) {
  char tmp[24], pre[1];
  int np = 0;
  unsigned long long mag;
  if (v < 0) {
    pre[np++] = '-';
    mag = (unsigned long long)(-(v + 1)) + 1; /* LLONG_MIN-safe */
  } else {
    mag = (unsigned long long)v;
  }
  emit(s, pre, np, tmp, digits(tmp, mag, 10, 0), width, zero, left);
}

static void emit_unsigned(sink *s, unsigned long long v, unsigned base,
                          int upper, int alt, int width, int zero, int left) {
  char tmp[24], pre[2];
  int np = 0;
  if (alt && v) {
    pre[np++] = '0';
    pre[np++] = upper ? 'X' : 'x';
  }
  emit(s, pre, np, tmp, digits(tmp, v, base, upper), width, zero, left);
}

int eom_crash_formatv(char *out, size_t cap, const char *fmt, va_list ap) {
  sink s = {out, cap, 0};
  for (const char *p = fmt; *p;) {
    if (*p != '%') {
      put(&s, *p++);
      continue;
    }
    p++;
    if (*p == '%') {
      put(&s, '%');
      p++;
      continue;
    }
    int alt = 0, zero = 0, left = 0;
    while (*p == '#' || *p == '0' || *p == '-' || *p == ' ' || *p == '+') {
      if (*p == '#')
        alt = 1;
      else if (*p == '0')
        zero = 1;
      else if (*p == '-')
        left = 1;
      p++;
    }
    int width = 0;
    while (*p >= '0' && *p <= '9')
      width = width * 10 + (*p++ - '0');
    if (*p == '.') { /* precision: only meaningful for %s here */
      p++;
      while (*p >= '0' && *p <= '9')
        p++;
    }
    int len = 0;
    if (*p == 'l') {
      len = 1;
      p++;
      if (*p == 'l') {
        len = 2;
        p++;
      }
    } else if (*p == 'z') {
      len = 3;
      p++;
    } else if (*p == 'h') {
      len = 4;
      p++;
      if (*p == 'h')
        p++;
    }
    char conv = *p ? *p++ : 0;
    switch (conv) {
    case 'd':
    case 'i': {
      long long v;
      switch (len) {
      case 1: v = va_arg(ap, long); break;
      case 2: v = va_arg(ap, long long); break;
      case 3: v = (long long)va_arg(ap, size_t); break;
      case 4: v = (short)va_arg(ap, int); break;
      default: v = va_arg(ap, int); break;
      }
      emit_signed(&s, v, width, zero, left);
      break;
    }
    case 'u':
    case 'x':
    case 'X': {
      unsigned long long v;
      switch (len) {
      case 1: v = va_arg(ap, unsigned long); break;
      case 2: v = va_arg(ap, unsigned long long); break;
      case 3: v = va_arg(ap, size_t); break;
      case 4: v = (unsigned short)va_arg(ap, unsigned int); break;
      default: v = va_arg(ap, unsigned int); break;
      }
      emit_unsigned(&s, v, conv == 'u' ? 10 : 16, conv == 'X', alt, width,
                    zero, left);
      break;
    }
    case 'p': {
      char tmp[24], pre[2] = {'0', 'x'};
      void *ptr = va_arg(ap, void *);
      int n = digits(tmp, (unsigned long long)(uintptr_t)ptr, 16, 0);
      emit(&s, pre, 2, tmp, n, 0, 0, 0);
      break;
    }
    case 'c': {
      char c = (char)va_arg(ap, int);
      int w = width > 1 ? width - 1 : 0;
      if (!left)
        pad(&s, ' ', w);
      put(&s, c);
      if (left)
        pad(&s, ' ', w);
      break;
    }
    case 's': {
      const char *str = va_arg(ap, const char *);
      if (!str)
        str = "(null)";
      size_t n = strlen(str);
      int w = width > (int)n ? width - (int)n : 0;
      if (!left)
        pad(&s, ' ', w);
      putn(&s, str, n);
      if (left)
        pad(&s, ' ', w);
      break;
    }
    default:
      put(&s, '%');
      if (conv)
        put(&s, conv);
      break;
    }
  }
  if (cap)
    out[s.len < cap ? s.len : cap - 1] = 0;
  return s.len > INT_MAX ? INT_MAX : (int)s.len;
}

int eom_crash_format(char *out, size_t cap, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int n = eom_crash_formatv(out, cap, fmt, ap);
  va_end(ap);
  return n;
}

void eom_crash_write(const char *fmt, ...) {
  char buf[2048];
  va_list ap;
  va_start(ap, fmt);
  int n = eom_crash_formatv(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  size_t len = n <= 0 ? 0 : (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
  if (len) {
    ssize_t ignored = write(STDERR_FILENO, buf, len);
    (void)ignored;
  }
}
