/* Teste ELF Linux x86-64 sem libc: duas threads + futex/mutex/condvar. */
typedef unsigned long u64;
typedef long s64;

static s64 sys6(s64 n, s64 a0, s64 a1, s64 a2, s64 a3, s64 a4, s64 a5) {
  s64 ret = n;
  register s64 r10 __asm__("r10") = a3;
  register s64 r8 __asm__("r8") = a4;
  register s64 r9 __asm__("r9") = a5;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(ret)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
}

static void wr(const char *s, u64 n) { sys6(1, 1, (s64)s, n, 0, 0, 0); }
static void t_exit(s64 c) { sys6(60, c, 0, 0, 0, 0, 0); }
static void g_exit(s64 c) { sys6(231, c, 0, 0, 0, 0, 0); }

#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129
static s64 futex_wait(int *p, int v) {
  return sys6(202, (s64)p, FUTEX_WAIT_PRIVATE, v, 0, 0, 0);
}
static void futex_wake(int *p, int n) {
  sys6(202, (s64)p, FUTEX_WAKE_PRIVATE, n, 0, 0, 0);
}

static int cas(int *p, int oldv, int newv) {
  int prev;
  __asm__ volatile("lock cmpxchg %3,%0"
                   : "+m"(*p), "=a"(prev)
                   : "a"(oldv), "r"(newv) : "memory");
  return prev == oldv;
}
static int xchg(int *p, int v) {
  __asm__ volatile("lock xchg %1,%0" : "+m"(*p), "+r"(v) : : "memory");
  return v;
}

static volatile int mux;
static volatile int cond_gen;
static volatile int shared;

static void mlock(void) {
  if (cas((int *)&mux, 0, 1))
    return;
  if (xchg((int *)&mux, 2) != 0)
    while (mux != 0 && futex_wait((int *)&mux, 2) == 0)
      ;
}
static void munlock(void) {
  if (xchg((int *)&mux, 0) == 2)
    futex_wake((int *)&mux, 1);
}
static void cwait(void) {
  int gen = cond_gen;
  munlock();
  futex_wait((int *)&cond_gen, gen);
  mlock();
}
static void csignal(void) {
  __asm__ volatile("lock addl $1,%0" : "+m"(cond_gen) : : "memory");
  futex_wake((int *)&cond_gen, 1);
}

static char st0[8192], st1[8192];

static void child(void) __attribute__((used));

/* Trampoline de entrada da thread: o filho do clone retoma logo apos o
 * syscall na NOVA pilha, entao nao pode voltar pelo epilogo do wrapper.
 * Chama child() e sai com exit(0). CLONE_VM|FS|FILES|SIGHAND|THREAD. */
__attribute__((naked)) static s64 spawn(char *stack) {
  __asm__(
      "lea 8192(%rdi), %rsi\n\t" /* topo da pilha da thread */
      "mov $0x10F00, %rdi\n\t"
      "mov $56, %rax\n\t"
      "syscall\n\t"
      "test %rax, %rax\n\t"
      "jnz 1f\n\t"
      "and $-16, %rsp\n\t"
      "call child\n\t"
      "mov $60, %rax\n\t"
      "xor %rdi, %rdi\n\t"
      "syscall\n"
      "1:\n\t"
      "ret\n");
}

static void child(void) {
  mlock();
  shared++;
  wr("THREAD-OK\n", 10);
  munlock();
  csignal();
  t_exit(0);
}

__attribute__((force_align_arg_pointer)) void _start(void) {
  mux = 1; /* travado pelo pai */
  spawn(st0); /* o filho entra na trampoline e chama child() */
  spawn(st1);
  munlock();
  mlock();
  while (shared < 2)
    cwait();
  munlock();
  wr("SYNC-OK\n", 8);
  struct { long s, n; } ts = {0, 1000000};
  while (shared < 2)
    sys6(35, (s64)&ts, 0, 0, 0, 0, 0);
  g_exit(0);
}
