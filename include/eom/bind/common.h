#ifndef ELFONMAC_MODULE_COMMON_H
#define ELFONMAC_MODULE_COMMON_H
typedef unsigned long u64;
typedef long s64;
typedef unsigned int u32;
typedef unsigned short u16;

__attribute__((always_inline)) static inline s64 mod_sys6(s64 n, s64 a0, s64 a1, s64 a2, s64 a3,
                                                          s64 a4, s64 a5) {
#if defined(__x86_64__)
  s64 ret = n;
  register s64 r10 __asm__("r10") = a3;
  register s64 r8 __asm__("r8") = a4;
  register s64 r9 __asm__("r9") = a5;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(ret)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
#elif defined(__aarch64__)
  register s64 x0 __asm__("x0") = a0;
  register s64 x1 __asm__("x1") = a1;
  register s64 x2 __asm__("x2") = a2;
  register s64 x3 __asm__("x3") = a3;
  register s64 x4 __asm__("x4") = a4;
  register s64 x5 __asm__("x5") = a5;
  register s64 x8 __asm__("x8") = n;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                   : "memory");
  return x0;
#else
#error Unsupported guest architecture
#endif
}
__attribute__((always_inline)) static inline void mod_zero(void *p, u64 n) {
  unsigned char *b = p;
  for (u64 i = 0; i < n; i++)
    b[i] = 0;
}
__attribute__((always_inline)) static inline u64 mod_slen(const char *s) {
  u64 n = 0;
  while (s[n])
    n++;
  return n;
}
__attribute__((always_inline)) static inline s64 mod_writeall(int fd, const void *buf, u64 n) {
  const unsigned char *p = buf;
  u64 d = 0;
  while (d < n) {
    s64 r = mod_sys6(1, fd, (s64)(p + d), n - d, 0, 0, 0);
    if (r <= 0)
      return r;
    d += (u64)r;
  }
  return (s64)d;
}
__attribute__((always_inline)) static inline s64 mod_readall(int fd, void *buf, u64 n) {
  unsigned char *p = buf;
  u64 d = 0;
  while (d < n) {
    s64 r = mod_sys6(0, fd, (s64)(p + d), n - d, 0, 0, 0);
    if (r <= 0)
      return r;
    d += (u64)r;
  }
  return (s64)d;
}
__attribute__((always_inline)) static inline u32 mod_ld32(const unsigned char *p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
__attribute__((always_inline)) static inline u16 mod_ld16(const unsigned char *p) {
  return (u16)p[0] | ((u16)p[1] << 8);
}
__attribute__((always_inline)) static inline void mod_st16(unsigned char *p, u16 v) {
  p[0] = v;
  p[1] = v >> 8;
}
__attribute__((always_inline)) static inline void mod_st32(unsigned char *p, u32 v) {
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}
#endif
