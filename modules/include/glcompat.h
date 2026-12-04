#ifndef ELFONMAC_GLCOMPAT_H
#define ELFONMAC_GLCOMPAT_H
/* Substitutos minimos de libc para o glxgears Linux sem libc. */
typedef unsigned long size_t;
typedef struct { int dummy; } FILE;
extern FILE stdout_dummy, stderr_dummy;
#define stdout (&stdout_dummy)
#define stderr (&stderr_dummy)

typedef long time_t;
typedef long suseconds_t;
struct timeval { time_t tv_sec; suseconds_t tv_usec; };
struct timezone { int tz_minuteswest; int tz_dsttime; };

__attribute__((always_inline)) static inline long gc_sys(long n, long a,
    long b, long c) {
  long r = n;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop" : "+a"(r)
                   : "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
  return r;
}
__attribute__((always_inline)) static inline void gc_puts(const char *s) {
  unsigned long n = 0; while (s[n]) n++;
  gc_sys(1, 1, (long)s, (long)n);
}
__attribute__((always_inline)) static inline char *gc_strstr(const char *h,
    const char *n) {
  while (*h) {
    const char *a = h, *b = n;
    while (*a && *b && *a == *b) { a++; b++; }
    if (!*b) return (char *)h;
    h++;
  }
  return (char *)0;
}
__attribute__((always_inline)) static inline double gc_strtod(const char *s, char **e) {
  (void)e; double v = 0; while (*s >= 48 && *s <= 57) { v = v*10 + (*s-48); s++; }
  return v;
}
#define strtod gc_strtod
#define strstr gc_strstr
#define printf(fmt, ...) gc_puts(fmt)
#define fprintf(f, fmt, ...) gc_puts(fmt)
#define fflush(f) ((void)0)
__attribute__((always_inline)) static inline char *getenv(const char *n) {
  (void)n; return (char *)0;
}
__attribute__((always_inline)) static inline int strcmp(const char *a,
    const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return (unsigned char)*a - (unsigned char)*b;
}
__attribute__((always_inline)) static inline size_t strlen(const char *s) {
  size_t n = 0; while (s[n]) n++; return n;
}
__attribute__((always_inline)) static inline void free(void *p) { (void)p; }
__attribute__((noreturn, always_inline)) static inline void exit(int c) {
  gc_sys(231, c, 0, 0);
  for (;;) {}
}
__attribute__((always_inline)) static inline int gettimeofday(
    struct timeval *tv, struct timezone *tz) {
  (void)tz;
  struct { long sec, nsec; } ts;
  if (gc_sys(228, 0, (long)&ts, 0) == 0) {
    tv->tv_sec = ts.sec; tv->tv_usec = ts.nsec / 1000;
  }
  return 0;
}
#define M_PI 3.14159265358979323846
__attribute__((always_inline)) static inline double gc_cos(double x) {
  double r = 1, t = 1;
  for (int i = 1; i < 14; i++) { t *= -x * x / ((2*i-1)*(2*i)); r += t; }
  return r;
}
__attribute__((always_inline)) static inline double gc_sin(double x) {
  double r = x, t = x;
  for (int i = 1; i < 14; i++) { t *= -x * x / ((2*i)*(2*i+1)); r += t; }
  return r;
}
__attribute__((always_inline)) static inline double gc_sqrt(double x) {
  if (x <= 0) return 0;
  double g = x;
  for (int i = 0; i < 40; i++) g = (g + x / g) * 0.5;
  return g;
}
#define cos gc_cos
#define sin gc_sin
#define sqrt gc_sqrt
#endif
