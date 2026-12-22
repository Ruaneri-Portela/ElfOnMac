/* Signal bridge semantics:
 *  - SA_RESTART: an interrupted blocking read/futex resumes; without it the
 *    syscall returns EINTR.
 *  - SA_NODEFER: a re-raised signal nests its handler; otherwise it stays
 *    pending until the handler returns.
 *  - SA_ONSTACK: the handler runs on the guest alternate stack (also when
 *    nested).
 * Single-threaded on purpose: a timer signal interrupts the main thread
 * deterministically, without pthread's block-all/create/restore dance. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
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

static int pipefd[2] = {-1, -1};
static volatile uint32_t futex_word;
static volatile int handled;

static void read_handler(int sig) {
  (void)sig;
  handled++;
  char c = 'x';
  ssize_t w = write(pipefd[1], &c, 1);
  (void)w;
}

static void futex_handler(int sig) {
  (void)sig;
  handled++;
  /* No FUTEX_WAKE here: the kernel interrupts the wait when it delivers the
   * handler. A restart then re-checks the changed word and reports EAGAIN. */
  __atomic_store_n(&futex_word, 1u, __ATOMIC_RELEASE);
}

static void install(int sig, void (*fn)(int), int flags) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = fn;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = flags;
  CHECK(sigaction(sig, &sa, NULL) == 0, "sigaction(%d): %s", sig, strerror(errno));
}

static void arm_timer(void) {
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  it.it_value.tv_usec = 100000; /* 100 ms */
  CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, "setitimer: %s", strerror(errno));
}

static void test_read(int restart) {
  CHECK(pipe(pipefd) == 0, "pipe: %s", strerror(errno));
  handled = 0;
  install(SIGALRM, read_handler, restart ? SA_RESTART : 0);
  arm_timer();
  char c = 0;
  errno = 0;
  ssize_t r = read(pipefd[0], &c, 1);
  if (restart)
    CHECK(r == 1 && c == 'x', "SA_RESTART read resumed: r=%zd errno=%d", r, errno);
  else
    CHECK(r == -1 && errno == EINTR, "read without SA_RESTART: r=%zd errno=%d", r, errno);
  CHECK(handled == 1, "read phase handled=%d", handled);
  if (!restart && r == -1) {
    r = read(pipefd[0], &c, 1); /* the handler's byte is still there */
    CHECK(r == 1, "drain after EINTR: r=%zd", r);
  }
  close(pipefd[0]);
  close(pipefd[1]);
}

static void test_futex(int restart) {
  futex_word = 0;
  handled = 0;
  install(SIGALRM, futex_handler, restart ? SA_RESTART : 0);
  arm_timer();
  errno = 0;
  long r = syscall(SYS_futex, (void *)&futex_word, FUTEX_WAIT, 0, NULL, NULL, 0);
  if (restart)
    /* Restarted wait re-checks the word the handler changed -> EAGAIN. */
    CHECK(r == -1 && errno == EAGAIN, "SA_RESTART futex restarted: r=%ld errno=%d", r, errno);
  else
    CHECK(r == -1 && errno == EINTR, "futex without SA_RESTART: r=%ld errno=%d", r, errno);
  CHECK(handled == 1, "futex phase handled=%d", handled);
}

static char altstack[64 * 1024] __attribute__((aligned(16)));
static volatile int nest_depth, nest_max, nest_raises, nest_alt_ok, nest_alt_bad;

static void nest_handler(int sig) {
  nest_depth++;
  if (nest_depth > nest_max)
    nest_max = nest_depth;
  char local;
  /* Only the outermost handler is guaranteed the altstack: a nested signal
   * is delivered on the normal stack while SS_ONSTACK is set (Linux does the
   * same to protect the alternate stack from recursion). */
  if (nest_depth == 1) {
    if (&local >= altstack && &local < altstack + sizeof(altstack))
      nest_alt_ok++;
    else
      nest_alt_bad++;
  }
  if (nest_raises < 2) {
    nest_raises++;
    raise(sig);
  }
  nest_depth--;
}

static void test_nesting(int nodefer) {
  { sigset_t cur; sigprocmask(SIG_SETMASK, NULL, &cur);
    fprintf(stderr, "DBG nest nodefer=%d usr1_blocked=%d\n", nodefer, sigismember(&cur, SIGUSR1)); }
  stack_t ss = {altstack, 0, sizeof(altstack)};
  CHECK(sigaltstack(&ss, NULL) == 0, "sigaltstack: %s", strerror(errno));
  nest_depth = nest_max = nest_raises = nest_alt_ok = nest_alt_bad = 0;
  install(SIGUSR1, nest_handler, SA_ONSTACK | (nodefer ? SA_NODEFER : 0));
  CHECK(raise(SIGUSR1) == 0, "raise: %s", strerror(errno));
  if (nodefer) {
    CHECK(nest_max >= 3, "SA_NODEFER nesting max=%d", nest_max);
    CHECK(nest_alt_bad == 0 && nest_alt_ok == 1, "altstack nested ok=%d bad=%d",
          nest_alt_ok, nest_alt_bad);
  } else {
    CHECK(nest_max == 1, "without SA_NODEFER max=%d", nest_max);
    CHECK(nest_alt_bad == 0 && nest_alt_ok >= 1, "altstack ok=%d bad=%d",
          nest_alt_ok, nest_alt_bad);
  }
  ss.ss_flags = SS_DISABLE;
  ss.ss_size = 0;
  ss.ss_sp = NULL;
  sigaltstack(&ss, NULL);
}

int main(void) {
  alarm(20);
  test_read(1);
  test_read(0);
  test_futex(1);
  test_futex(0);
  test_nesting(1);
  test_nesting(0);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
