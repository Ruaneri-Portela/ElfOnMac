/* Static ARM64 signal fixture for the HVF backend: normal handler nesting
 * (SA_NODEFER), real-time signal delivery with SA_SIGINFO metadata and mask
 * restoration after the handler.
 *
 * Build and run on an Apple Silicon host:
 *   zig cc -target aarch64-linux-musl -static -O1 -o /tmp/hvf_signal_guest \
 *       tests/hvf_signal_guest.c
 *   ./build/ElfOnMac --backend hvf /tmp/hvf_signal_guest
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                 \
      fputc('\n', stderr);                                                                          \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

static volatile int depth, max_depth;
static void usr1(int sig) {
  depth++;
  if (depth > max_depth)
    max_depth = depth;
  if (depth < 3)
    raise(sig);
  depth--;
}

static volatile int rt_seen, rt_info_ok;
static void rt_handler(int sig, siginfo_t *si, void *uc) {
  (void)uc;
  rt_seen++;
  if (si->si_signo == 40 && si->si_code == SI_TKILL)
    rt_info_ok = 1;
}

/* Alternate signal stack. */
static char altstack[256 * 1024] __attribute__((aligned(16)));
static volatile int alt_ok;
static void alt_handler(int sig) {
  (void)sig;
  char local;
  alt_ok = &local >= altstack && &local < altstack + sizeof(altstack);
}

/* SA_RESTART: a blocking read resumes after the handler; without it the read
 * reports EINTR. A guest thread targets the main thread with SIGALRM and then
 * unblocks the read. */
static int rp[2];
static int main_tid;
static int restart_mode;
static void alarm_handler(int sig) { (void)sig; }
static void *writer(void *arg) {
  (void)arg;
  usleep(100000);
  int tk = (int)syscall(SYS_tgkill, getpid(), main_tid, SIGALRM);
  if (tk)
    fprintf(stderr, "tgkill=%d errno=%d\n", tk, errno);
  if (restart_mode) {
    /* With SA_RESTART the read is resumed by the kernel, so it needs data. */
    usleep(200000);
    char c = 'x';
    (void)!write(rp[1], &c, 1);
  }
  return NULL;
}
static void test_restart(int restart) {
  restart_mode = restart;
  CHECK(pipe(rp) == 0, "pipe");
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = alarm_handler;
  sa.sa_flags = restart ? SA_RESTART : 0;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(SIGALRM, &sa, NULL) == 0, "sigaction ALRM");
  pthread_t th;
  CHECK(pthread_create(&th, NULL, writer, NULL) == 0, "pthread_create");
  char c = 0;
  errno = 0;
  ssize_t r = read(rp[0], &c, 1);
  if (restart)
    CHECK(r == 1, "SA_RESTART read r=%zd errno=%d", r, errno);
  else
    CHECK(r == -1 && errno == EINTR, "read without SA_RESTART r=%zd errno=%d", r,
          errno);
  pthread_join(th, NULL);
  close(rp[0]);
  close(rp[1]);
}

/* setitimer-driven SA_RESTART/EINTR: the host timer sends SIGALRM to the
 * process. Without SA_RESTART the blocked read must report EINTR; with it a
 * writer thread supplies data and the read resumes. */
static void *alarm_writer(void *arg) {
  (void)arg;
  usleep(300000);
  char c = 'x';
  (void)!write(rp[1], &c, 1);
  return NULL;
}
static void test_itimer(int restart) {
  CHECK(pipe(rp) == 0, "pipe");
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = alarm_handler;
  sa.sa_flags = restart ? SA_RESTART : 0;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(SIGALRM, &sa, NULL) == 0, "sigaction ALRM");
  pthread_t th;
  if (restart)
    CHECK(pthread_create(&th, NULL, alarm_writer, NULL) == 0, "pthread_create");
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  it.it_value.tv_usec = 100000;
  CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, "setitimer");
  char c = 0;
  errno = 0;
  ssize_t r = read(rp[0], &c, 1);
  if (restart)
    CHECK(r == 1, "alarm SA_RESTART read r=%zd errno=%d", r, errno);
  else
    CHECK(r == -1 && errno == EINTR, "alarm read r=%zd errno=%d", r, errno);
  struct itimerval off;
  memset(&off, 0, sizeof(off));
  setitimer(ITIMER_REAL, &off, NULL);
  if (restart)
    pthread_join(th, NULL);
  close(rp[0]);
  close(rp[1]);
}

/* sigqueue carries a sigval through rt_sigqueueinfo. */
static volatile int rt_val;
static void val_handler(int sig, siginfo_t *si, void *uc) {
  (void)sig;
  (void)uc;
  rt_val = si->si_value.sival_int;
}

int main(int argc, char **argv) {
  main_tid = (int)syscall(SYS_gettid);
  /* One guest thread per process: a second sequential pthread_create still
   * deadlocks in the HVF thread-list lock. */
  const char *mode = argc > 1 ? argv[1] : NULL;
  if (mode && !strcmp(mode, "restart")) {
    test_restart(1);
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
  }
  if (mode && !strcmp(mode, "eintr")) {
    test_restart(0);
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
  }
  if (mode && !strcmp(mode, "alarm")) {
    test_itimer(1);
    test_itimer(0);
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
  }
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = usr1;
  sa.sa_flags = SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(SIGUSR1, &sa, NULL) == 0, "sigaction USR1");
  CHECK(raise(SIGUSR1) == 0, "raise USR1");
  CHECK(max_depth >= 2, "SA_NODEFER nesting max=%d", max_depth);

  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = rt_handler;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(40, &sa, NULL) == 0, "sigaction RT 40");
  CHECK(raise(40) == 0, "raise RT 40");
  CHECK(rt_seen == 1, "RT handler runs=%d", rt_seen);
  CHECK(rt_info_ok, "RT siginfo is not SI_TKILL for signo 40");

  sigset_t cur;
  sigprocmask(SIG_SETMASK, NULL, &cur);
  CHECK(!sigismember(&cur, 40), "RT signal left blocked after the handler");

  stack_t ss = {altstack, 0, sizeof(altstack)};
  CHECK(sigaltstack(&ss, NULL) == 0, "sigaltstack");
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = alt_handler;
  sa.sa_flags = SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(SIGUSR2, &sa, NULL) == 0, "sigaction USR2");
  CHECK(raise(SIGUSR2) == 0, "raise USR2");
  CHECK(alt_ok, "handler did not run on the alternate stack");

  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = val_handler;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(41, &sa, NULL) == 0, "sigaction RT 41");
  union sigval val;
  val.sival_int = 0x1234;
  CHECK(sigqueue(getpid(), 41, val) == 0, "sigqueue RT 41");
  CHECK(rt_val == 0x1234, "sigqueue sigval=%d", rt_val);

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
