/*
 * Codigo Linux puro (sem libc): diretivas `syscall' x86-64.
 * Compilado com o cross-compiler do MacPorts:
 *     x86_64-elf-gcc -nostdlib -nostartfiles -static -O0 \
 *         -Wl,-T,link.ld -o test_amd64.elf test.c
 */
typedef unsigned long u64;
typedef long s64;

static s64 sys6(s64 n, s64 a0, s64 a1, s64 a2, s64 a3, s64 a4, s64 a5) {
  s64 ret = n;
  register s64 r10 __asm__("r10") = a3;
  register s64 r8 __asm__("r8") = a4;
  register s64 r9 __asm__("r9") = a5;
  /* 3 nops: o JIT sobrescreve 5 bytes (syscall + 3 nops) */
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(ret)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
}

static s64 write(int fd, const void *b, u64 n) { return sys6(1, fd, (s64)b, n, 0, 0, 0); }
static s64 read(int fd, void *b, u64 n) { return sys6(0, fd, (s64)b, n, 0, 0, 0); }
static s64 open(const char *p, int f) { return sys6(2, (s64)p, f, 0, 0, 0, 0); }
static s64 close(int fd) { return sys6(3, fd, 0, 0, 0, 0, 0); }
static s64 mmap(void *a, u64 len, int prot, int flags, int fd, u64 off) {
  return sys6(9, (s64)a, len, prot, flags, fd, off);
}
static s64 mprotect(void *a, u64 len, int prot) { return sys6(10, (s64)a, len, prot, 0, 0, 0); }
static s64 munmap(void *a, u64 len) { return sys6(11, (s64)a, len, 0, 0, 0, 0); }
static void *brk(void *a) { return (void *)sys6(12, (s64)a, 0, 0, 0, 0, 0); }
static s64 getpid(void) { return sys6(39, 0, 0, 0, 0, 0, 0); }
static void exit(int c) { sys6(60, c, 0, 0, 0, 0, 0); __builtin_unreachable(); }

static void puts(const char *s) {
  u64 n = 0;
  while (s[n]) n++;
  write(1, s, n);
}

static int test_fs_sse(void) {
  static u64 tls[4];
  const u64 input[2] = {0x1122334455667788UL, 0x8877665544332211UL};
  u64 direct_output[2];
  u64 output[2];
  if (sys6(158, 0x1002, (s64)tls, 0, 0, 0, 0))
    return 0;
  __asm__ volatile("movups (%[input]), %%xmm0\n\t"
                   "xor %%eax, %%eax\n\t"
                   "movups %%xmm0, %%fs:(%%rax)\n\t"
                   "movups %%fs:(%%rax), %%xmm1\n\t"
                   "movups %%xmm1, (%[direct_output])\n\t"
                   "mov $8, %%eax\n\t"
                   "mov $4, %%ecx\n\t"
                   "movups %%xmm0, %%fs:(%%rax,%%rcx,2)\n\t"
                   "movups %%fs:(%%rax,%%rcx,2), %%xmm1\n\t"
                   "movups %%xmm1, (%[output])"
                   :
                   : [input] "r"(input), [direct_output] "r"(direct_output), [output] "r"(output)
                   : "rax", "rcx", "xmm0", "xmm1", "cc", "memory");
  return tls[0] == input[0] && tls[1] == input[1] &&
         direct_output[0] == input[0] && direct_output[1] == input[1] &&
         output[0] == input[0] && output[1] == input[1];
}

void _start(void) {
  puts("=== ElfOnMac: LOGIN x86_64 (sem libc) ===\n");

  puts("[1] write()\n");

  puts("[2] open/read/close /etc/hosts\n");
  int fd = (int)open("/etc/hosts", 0);
  if (fd >= 0) {
    char buf[64];
    s64 n = read(fd, buf, sizeof(buf));
    if (n > 0) write(1, buf, (u64)n);
    close(fd);
  } else {
    puts("    open falhou\n");
  }

  puts("[3] mmap/mprotect/munmap\n");
  char *p = (char *)mmap(0, 4096, 3, 0x22, -1, 0); /* RW | PRIVATE|ANON */
  if ((s64)p > 0) {
    p[0] = 'O'; p[1] = 'K'; p[2] = '\n';
    write(1, p, 3);
    mprotect(p, 4096, 1);
    munmap(p, 4096);
  }

  puts("[4] brk()\n");
  void *b = brk(0);
  brk((char *)b + 4096);
  void *b2 = brk(0);
  puts(b2 > b ? "    brk OK\n" : "    brk FAIL\n");

  puts("[5] getpid()\n");
  getpid();

  if (!test_fs_sse()) {
    puts("[6] FS-relative SSE load/store FAIL\n");
    exit(1);
  }
  puts("[6] FS-relative SSE load/store PASS\n");

  puts("=== FIM ===\n");
  exit(0);
}
