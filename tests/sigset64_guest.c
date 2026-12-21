/* rt_sigprocmask must round-trip the real-time part of the 64-bit sigset,
 * which has no Darwin counterpart, together with the standard signals. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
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

#define RT_A 40
#define RT_B 41

static sigset_t current(void) {
  sigset_t got;
  sigemptyset(&got);
  CHECK(sigprocmask(0, NULL, &got) == 0, "query mask: %s", strerror(errno));
  return got;
}

int main(void) {
  alarm(20);
  sigset_t s;
  sigemptyset(&s);
  sigaddset(&s, RT_A);
  CHECK(sigprocmask(SIG_BLOCK, &s, NULL) == 0, "block RT_A: %s", strerror(errno));
  sigset_t got = current();
  CHECK(sigismember(&got, RT_A) == 1, "RT_A not reported as blocked");

  sigemptyset(&s);
  sigaddset(&s, SIGUSR1);
  CHECK(sigprocmask(SIG_BLOCK, &s, NULL) == 0, "block SIGUSR1");
  got = current();
  CHECK(sigismember(&got, SIGUSR1) == 1 && sigismember(&got, RT_A) == 1,
        "both must be blocked");
  CHECK(sigprocmask(SIG_UNBLOCK, &s, NULL) == 0, "unblock SIGUSR1");
  got = current();
  CHECK(sigismember(&got, SIGUSR1) == 0 && sigismember(&got, RT_A) == 1,
        "unblock must keep RT_A");

  /* SETMASK replaces the whole 64-bit set. */
  sigemptyset(&s);
  sigaddset(&s, RT_B);
  CHECK(sigprocmask(SIG_SETMASK, &s, NULL) == 0, "setmask RT_B");
  got = current();
  CHECK(sigismember(&got, RT_B) == 1 && sigismember(&got, RT_A) == 0,
        "SETMASK must clear RT_A");

  /* An old set returned by a changing call also carries the RT bits. */
  sigemptyset(&s);
  sigaddset(&s, RT_A);
  sigset_t old;
  CHECK(sigprocmask(SIG_BLOCK, &s, &old) == 0, "block RT_A with old");
  CHECK(sigismember(&old, RT_B) == 1 && sigismember(&old, RT_A) == 0,
        "old mask must report the previous RT state");

  sigemptyset(&s);
  CHECK(sigprocmask(SIG_SETMASK, &s, NULL) == 0, "restore mask");
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
