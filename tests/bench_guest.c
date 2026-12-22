/* Guest microbenchmarks for docs/ELFTRANS_PARITY.md section 7.
 * Usage: bench_guest {syscall|tls|futex|dlopen|exec|all} [dlopen-path]
 * Prints one "name value" line per metric, value in ns per operation. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#define SYS_N 200000
static void bench_syscall(void) {
  int devnull = open("/dev/null", O_WRONLY);
  int zero = open("/dev/zero", O_RDONLY);
  char b[8] = {0};
  uint64_t t0, t1;
  t0 = now_ns();
  for (int i = 0; i < SYS_N; i++)
    (void)syscall(SYS_getpid);
  t1 = now_ns();
  printf("getpid_ns %.2f\n", (double)(t1 - t0) / SYS_N);
  if (devnull >= 0) {
    t0 = now_ns();
    for (int i = 0; i < SYS_N; i++)
      (void)syscall(SYS_write, devnull, b, sizeof(b));
    t1 = now_ns();
    printf("write_ns %.2f\n", (double)(t1 - t0) / SYS_N);
    close(devnull);
  }
  if (zero >= 0) {
    t0 = now_ns();
    for (int i = 0; i < SYS_N; i++)
      (void)syscall(SYS_read, zero, b, sizeof(b));
    t1 = now_ns();
    printf("read_ns %.2f\n", (double)(t1 - t0) / SYS_N);
    close(zero);
  }
}

#define TLS_N 2000000
static __thread volatile uint64_t tls_var; /* volatile: measure the TLS access */
static void bench_tls(void) {
  uint64_t acc = 0;
  uint64_t t0 = now_ns();
  for (int i = 0; i < TLS_N; i++) {
    tls_var += (uint64_t)i;
    acc += tls_var;
  }
  uint64_t t1 = now_ns();
  printf("tls_ns %.2f %llu\n", (double)(t1 - t0) / TLS_N,
         (unsigned long long)acc);
}

#define FUTEX_N 10000
static uint32_t seq_a, seq_b;
static void *pong_thread(void *arg) {
  (void)arg;
  for (int i = 0; i < FUTEX_N; i++) {
    while (__atomic_load_n(&seq_a, __ATOMIC_ACQUIRE) <= (uint32_t)i)
      syscall(SYS_futex, &seq_a, FUTEX_WAIT_PRIVATE, i, NULL, NULL, 0);
    __atomic_store_n(&seq_b, (uint32_t)i + 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &seq_b, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
  }
  return NULL;
}
static void bench_futex(void) {
  seq_a = seq_b = 0;
  pthread_t th;
  if (pthread_create(&th, NULL, pong_thread, NULL)) {
    printf("futex_ns 0\n");
    return;
  }
  uint64_t t0 = now_ns();
  for (int i = 0; i < FUTEX_N; i++) {
    __atomic_store_n(&seq_a, (uint32_t)i + 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &seq_a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    while (__atomic_load_n(&seq_b, __ATOMIC_ACQUIRE) <= (uint32_t)i)
      syscall(SYS_futex, &seq_b, FUTEX_WAIT_PRIVATE, i, NULL, NULL, 0);
  }
  uint64_t t1 = now_ns();
  pthread_join(th, NULL);
  printf("futex_ns %.2f\n", (double)(t1 - t0) / (2.0 * FUTEX_N));
}

static void bench_dlopen(const char *lib) {
  if (!lib)
    lib = "/usr/lib/libz.so.1";
  int n = 50;
  uint64_t t0 = now_ns();
  for (int i = 0; i < n; i++) {
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
      printf("dlopen_ns -1\n");
      return;
    }
    (void)dlsym(h, "zlibVersion");
    dlclose(h);
  }
  uint64_t t1 = now_ns();
  printf("dlopen_ns %.0f\n", (double)(t1 - t0) / n);
}

static void bench_exec(void) {
  int n = 10;
  uint64_t t0 = now_ns();
  for (int i = 0; i < n; i++) {
    pid_t p = fork();
    if (!p) {
      execl("/bin/true", "true", NULL);
      _exit(127);
    }
    int st = 0;
    waitpid(p, &st, 0);
  }
  uint64_t t1 = now_ns();
  printf("exec_ns %.0f\n", (double)(t1 - t0) / n);
}

int main(int argc, char **argv) {
  const char *what = argc > 1 ? argv[1] : "all";
  if (!strcmp(what, "syscall") || !strcmp(what, "all"))
    bench_syscall();
  if (!strcmp(what, "tls") || !strcmp(what, "all"))
    bench_tls();
  if (!strcmp(what, "futex") || !strcmp(what, "all"))
    bench_futex();
  if (!strcmp(what, "dlopen") || !strcmp(what, "all"))
    bench_dlopen(argc > 2 ? argv[2] : NULL);
  if (!strcmp(what, "exec") || !strcmp(what, "all"))
    bench_exec();
  return 0;
}
