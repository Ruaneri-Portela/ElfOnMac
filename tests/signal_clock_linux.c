/* HVF signal disposition/mask plumbing and clock syscalls. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

int main(void) {
  struct sigaction ign;
  memset(&ign, 0, sizeof(ign));
  ign.sa_handler = SIG_IGN;
  if (sigaction(SIGUSR1, &ign, NULL)) {
    perror("sigaction ignore");
    return 1;
  }
  if (kill(getpid(), SIGUSR1)) {
    perror("kill usr1");
    return 2;
  }
  sigset_t set, pending;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR2);
  if (sigprocmask(SIG_BLOCK, &set, NULL)) {
    perror("block");
    return 3;
  }
  if (kill(getpid(), SIGUSR2)) {
    perror("kill usr2");
    return 4;
  }
  if (sigpending(&pending) || !sigismember(&pending, SIGUSR2)) {
    printf("SIGUSR2 not pending\n");
    return 5;
  }
  if (sigaction(SIGUSR2, &ign, NULL)) {
    perror("sigaction usr2");
    return 6;
  }
  if (sigprocmask(SIG_UNBLOCK, &set, NULL)) {
    perror("unblock");
    return 7;
  }
  struct timespec a, b, req = {0, 50 * 1000 * 1000};
  clock_gettime(CLOCK_MONOTONIC, &a);
  if (nanosleep(&req, NULL)) {
    perror("nanosleep");
    return 8;
  }
  clock_gettime(CLOCK_MONOTONIC, &b);
  long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
  if (ms < 40) {
    printf("nanosleep too short: %ldms\n", ms);
    return 9;
  }
  struct timeval tv;
  if (gettimeofday(&tv, NULL) || tv.tv_sec <= 0) {
    printf("gettimeofday failed\n");
    return 10;
  }
  printf("signals/timers: PASS (sleep=%ldms)\n", ms);
  return 0;
}
