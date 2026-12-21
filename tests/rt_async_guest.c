/* Queued real-time signals must reach the guest handler asynchronously,
 * with the Linux siginfo, and only when unblocked. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RT_A 40

static volatile int handler_ran, handler_signo, handler_value, handler_pid;

static void handler(int sig, siginfo_t *si, void *uc) {
  (void)uc;
  handler_ran++;
  handler_signo = sig;
  handler_value = si->si_value.sival_int;
  handler_pid = si->si_pid;
}

static void nap(long ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

int main(void) {
  alarm(20);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = handler;
  sa.sa_flags = SA_SIGINFO;
  if (sigaction(RT_A, &sa, NULL)) {
    printf("FAIL: sigaction RT: %s\n", strerror(errno));
    return 1;
  }
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, RT_A);
  sigprocmask(SIG_BLOCK, &set, NULL);
  union sigval v;
  v.sival_int = 0x42;
  if (sigqueue(getpid(), RT_A, v)) {
    printf("FAIL: sigqueue: %s\n", strerror(errno));
    return 1;
  }
  nap(100);
  int while_blocked = handler_ran;
  sigprocmask(SIG_UNBLOCK, &set, NULL); /* delivery happens here */
  nap(300);
  int failures = 0;
  if (while_blocked) {
    printf("FAIL: handler ran while the signal was blocked\n");
    failures++;
  }
  if (!handler_ran) {
    printf("FAIL: handler never ran after unblocking\n");
    failures++;
  } else {
    if (handler_signo != RT_A) {
      printf("FAIL: handler signo %d\n", handler_signo);
      failures++;
    }
    if (handler_value != 0x42) {
      printf("FAIL: handler si_value %d\n", handler_value);
      failures++;
    }
    if (handler_pid != getpid()) {
      printf("FAIL: handler si_pid %d (want %d)\n", handler_pid, (int)getpid());
      failures++;
    }
  }
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
