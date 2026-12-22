/* TFD_TIMER_CANCEL_ON_SET: a guest realtime clock step cancels an armed
 * absolute realtime timer (read reports ECANCELED), while a timer without
 * the flag keeps running. Covers clock_settime and adjtimex(ADJ_SETOFFSET). */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/timex.h>
#include <time.h>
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

static struct timespec step_to;
static volatile int step_rc;

static void *stepper(void *arg) {
  (void)arg;
  usleep(100000);
  step_rc = clock_settime(CLOCK_REALTIME, &step_to);
  return NULL;
}

static void arm(int fd, const struct timespec *base, int cancel) {
  struct itimerspec its;
  memset(&its, 0, sizeof(its));
  its.it_value = *base;
  its.it_value.tv_sec += 10;
  CHECK(timerfd_settime(fd, TFD_TIMER_ABSTIME | (cancel ? TFD_TIMER_CANCEL_ON_SET : 0),
                        &its, NULL) == 0,
        "timerfd_settime: %s", strerror(errno));
}

int main(void) {
  alarm(20);
  struct timespec orig;
  CHECK(clock_gettime(CLOCK_REALTIME, &orig) == 0, "clock_gettime");
  uint64_t exp = 0;

  /* Blocking read canceled by a clock step in another thread. */
  int fd = timerfd_create(CLOCK_REALTIME, 0);
  CHECK(fd >= 0, "timerfd_create: %s", strerror(errno));
  arm(fd, &orig, 1);
  step_to = orig;
  step_to.tv_sec += 1;
  step_rc = -1;
  pthread_t th;
  CHECK(pthread_create(&th, NULL, stepper, NULL) == 0, "pthread_create");
  errno = 0;
  ssize_t r = read(fd, &exp, sizeof(exp));
  pthread_join(th, NULL);
  CHECK(step_rc == 0, "clock_settime in the stepper failed");
  CHECK(r == -1 && errno == ECANCELED, "cancelled read: r=%zd errno=%d", r, errno);
  close(fd);

  /* Without the flag the timer survives the same step. */
  fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
  CHECK(fd >= 0, "timerfd_create nonblock: %s", strerror(errno));
  arm(fd, &orig, 0);
  CHECK(clock_settime(CLOCK_REALTIME, &orig) == 0, "clock_settime restore");
  errno = 0;
  r = read(fd, &exp, sizeof(exp));
  CHECK(r == -1 && errno == EAGAIN, "non-cancel timer after step: r=%zd errno=%d", r,
        errno);
  close(fd);

  /* adjtimex(ADJ_SETOFFSET) is a clock step too. */
  fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
  CHECK(fd >= 0, "timerfd_create adjtimex: %s", strerror(errno));
  arm(fd, &orig, 1);
  struct timex tx;
  memset(&tx, 0, sizeof(tx));
  tx.modes = ADJ_SETOFFSET;
  tx.time.tv_sec = 1;
  CHECK(syscall(SYS_adjtimex, &tx) == 0, "adjtimex: %s", strerror(errno));
  errno = 0;
  r = read(fd, &exp, sizeof(exp));
  CHECK(r == -1 && errno == ECANCELED, "adjtimex cancelled read: r=%zd errno=%d", r,
        errno);
  close(fd);

  CHECK(clock_settime(CLOCK_REALTIME, &orig) == 0, "restore clock");
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
