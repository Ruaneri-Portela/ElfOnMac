/* Linux eventfd / epoll / timerfd semantics fixtures. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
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

static long long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void test_eventfd(void) {
  int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  CHECK(fd >= 0, "eventfd: %s", strerror(errno));
  if (fd < 0)
    return;
  uint64_t v = 42, r = 0;
  CHECK(write(fd, &v, sizeof(v)) == sizeof(v), "eventfd write: %s", strerror(errno));
  CHECK(read(fd, &r, sizeof(r)) == sizeof(r) && r == 42, "eventfd read %llu",
        (unsigned long long)r);
  errno = 0;
  CHECK(read(fd, &r, sizeof(r)) == -1 && errno == EAGAIN,
        "empty eventfd read: errno %d", errno);
  struct pollfd p = {fd, POLLIN, 0};
  CHECK(poll(&p, 1, 0) == 0, "empty eventfd must not be readable");
  v = 7;
  CHECK(write(fd, &v, sizeof(v)) == sizeof(v), "eventfd write 2");
  p.revents = 0;
  CHECK(poll(&p, 1, 0) == 1 && (p.revents & POLLIN), "eventfd readiness");

  int sf = eventfd(5, EFD_SEMAPHORE | EFD_NONBLOCK);
  CHECK(sf >= 0, "eventfd semaphore: %s", strerror(errno));
  if (sf >= 0) {
    CHECK(read(sf, &r, sizeof(r)) == 8 && r == 1, "semaphore read %llu",
          (unsigned long long)r);
    CHECK(read(sf, &r, sizeof(r)) == 8 && r == 1, "semaphore read again");
  }

  int of = eventfd(0, EFD_NONBLOCK);
  CHECK(of >= 0, "eventfd overflow: %s", strerror(errno));
  if (of >= 0) {
    uint64_t max = UINT64_MAX - 1;
    CHECK(write(of, &max, sizeof(max)) == 8, "write max-1");
    uint64_t one = 1;
    errno = 0;
    CHECK(write(of, &one, sizeof(one)) == -1 && errno == EAGAIN,
          "overflow write: errno %d", errno);
    close(of);
  }
  errno = 0;
  CHECK(read(fd, &r, 4) == -1 && errno == EINVAL, "short eventfd read: errno %d",
        errno);
  CHECK(read(fd, &r, sizeof(r)) == 8 && r == 7, "drain eventfd before dup test");

  /* dup() shares the file description: one counter, not a copy. */
  int dfd = dup(fd);
  CHECK(dfd >= 0, "dup eventfd: %s", strerror(errno));
  if (dfd >= 0) {
    uint64_t dv = 9;
    CHECK(write(dfd, &dv, sizeof(dv)) == 8, "write through dup");
    CHECK(read(fd, &r, sizeof(r)) == 8 && r == 9, "counter shared by dup %llu",
          (unsigned long long)r);
    close(dfd);
  }

  /* fork() inherits the same file description: writes in the child are
   * visible in the parent and vice versa. */
  int sync[2] = {-1, -1};
  CHECK(pipe(sync) == 0, "fork sync pipe");
  int ff = eventfd(0, 0);
  CHECK(ff >= 0, "fork eventfd: %s", strerror(errno));
  if (ff >= 0 && sync[0] >= 0) {
    pid_t child = fork();
    if (child == 0) {
      uint64_t v = 5, got = 0;
      char b = 'x';
      if (write(ff, &v, sizeof(v)) != 8)
        _exit(2);
      if (write(sync[1], &b, 1) != 1)
        _exit(3);
      /* Wait until the parent has consumed 5 and written 3. */
      if (read(sync[0], &b, 1) != 1)
        _exit(4);
      if (read(ff, &got, sizeof(got)) != 8 || got != 3)
        _exit(5);
      _exit(0);
    }
    char b;
    uint64_t v = 0;
    CHECK(child > 0 && read(sync[0], &b, 1) == 1, "fork sync");
    CHECK(read(ff, &v, sizeof(v)) == 8 && v == 5, "parent sees child write %llu",
          (unsigned long long)v);
    v = 3;
    CHECK(write(ff, &v, sizeof(v)) == 8, "parent write");
    b = 'y';
    CHECK(write(sync[1], &b, 1) == 1, "fork sync back");
    close(sync[1]);
    int status = 0;
    CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0,
          "child sees parent write: status=%d", status);
    close(sync[0]);
    close(ff);
  }
  close(sf);
  close(fd);
}

static void test_epoll(void) {
  int efd = epoll_create1(EPOLL_CLOEXEC);
  CHECK(efd >= 0, "epoll_create1: %s", strerror(errno));
  if (efd < 0)
    return;
  int p[2];
  CHECK(pipe(p) == 0, "pipe");
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.u64 = 0x1234abcdULL;
  CHECK(epoll_ctl(efd, EPOLL_CTL_ADD, p[0], &ev) == 0, "epoll ADD: %s",
        strerror(errno));
  errno = 0;
  CHECK(epoll_ctl(efd, EPOLL_CTL_ADD, p[0], &ev) == -1 && errno == EEXIST,
        "duplicate ADD: errno %d", errno);
  CHECK(epoll_ctl(efd, EPOLL_CTL_DEL, p[0], NULL) == 0, "epoll DEL: %s",
        strerror(errno));
  errno = 0;
  CHECK(epoll_ctl(efd, EPOLL_CTL_DEL, p[0], NULL) == -1 && errno == ENOENT,
        "DEL unregistered: errno %d", errno);
  CHECK(epoll_ctl(efd, EPOLL_CTL_ADD, p[0], &ev) == 0, "epoll re-ADD");

  struct epoll_event out[4];
  long long t0 = now_ms();
  int n = epoll_wait(efd, out, 4, 50);
  long long dt = now_ms() - t0;
  CHECK(n == 0, "empty epoll_wait -> %d", n);
  CHECK(dt >= 40 && dt < 2000, "epoll timeout took %lld ms", dt);

  /* level-triggered: reported until drained */
  CHECK(write(p[1], "x", 1) == 1, "pipe write");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1 && out[0].data.u64 == 0x1234abcdULL && (out[0].events & EPOLLIN),
        "LT first wait n=%d data=%#llx events=%#x", n,
        (unsigned long long)(n > 0 ? out[0].data.u64 : 0), n > 0 ? out[0].events : 0);
  n = epoll_wait(efd, out, 4, 0);
  CHECK(n == 1, "LT must report while readable (n=%d)", n);
  char c;
  CHECK(read(p[0], &c, 1) == 1, "drain");
  n = epoll_wait(efd, out, 4, 50);
  CHECK(n == 0, "drained epoll_wait -> %d", n);

  /* edge-triggered: one report per new edge */
  ev.events = EPOLLIN | EPOLLET;
  CHECK(epoll_ctl(efd, EPOLL_CTL_MOD, p[0], &ev) == 0, "MOD to ET");
  CHECK(write(p[1], "y", 1) == 1, "write y");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1, "ET first wait -> %d", n);
  n = epoll_wait(efd, out, 4, 0);
  CHECK(n == 0, "ET must not repeat without a new edge (n=%d)", n);
  CHECK(read(p[0], &c, 1) == 1, "drain y");
  CHECK(write(p[1], "z", 1) == 1, "write z");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1, "ET new edge -> %d", n);
  CHECK(read(p[0], &c, 1) == 1, "drain z");

  /* one-shot: disarmed after one report, rearmed by MOD */
  ev.events = EPOLLIN | EPOLLONESHOT;
  CHECK(epoll_ctl(efd, EPOLL_CTL_MOD, p[0], &ev) == 0, "MOD to ONESHOT");
  CHECK(write(p[1], "w", 1) == 1, "write w");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1, "ONESHOT first wait -> %d", n);
  n = epoll_wait(efd, out, 4, 50);
  CHECK(n == 0, "ONESHOT must disarm (n=%d)", n);
  CHECK(epoll_ctl(efd, EPOLL_CTL_MOD, p[0], &ev) == 0, "ONESHOT rearm");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1, "ONESHOT rearmed -> %d", n);
  CHECK(read(p[0], &c, 1) == 1, "drain w");

  /* EPOLLOUT on the write end */
  ev.events = EPOLLOUT;
  ev.data.u64 = 0x55;
  CHECK(epoll_ctl(efd, EPOLL_CTL_ADD, p[1], &ev) == 0, "ADD write end");
  n = epoll_wait(efd, out, 4, 1000);
  CHECK(n == 1 && (out[0].events & EPOLLOUT) && out[0].data.u64 == 0x55,
        "EPOLLOUT n=%d events=%#x", n, n > 0 ? out[0].events : 0);

  /* async-io arms a poller source with EPOLLONESHOT only (no data
   * filter) and arms it with MOD afterwards; Linux remembers the fd. */
  int efd2 = epoll_create1(0);
  CHECK(efd2 >= 0, "epoll_create1 empty-interest: %s", strerror(errno));
  ev.events = EPOLLONESHOT;
  ev.data.u64 = 0x77;
  CHECK(epoll_ctl(efd2, EPOLL_CTL_ADD, p[0], &ev) == 0, "ADD ONESHOT-only: %s",
        strerror(errno));
  ev.events = EPOLLIN | EPOLLONESHOT;
  CHECK(epoll_ctl(efd2, EPOLL_CTL_MOD, p[0], &ev) == 0,
        "MOD after ONESHOT-only ADD: %s", strerror(errno));
  CHECK(epoll_ctl(efd2, EPOLL_CTL_DEL, p[0], NULL) == 0,
        "DEL after ONESHOT-only ADD: %s", strerror(errno));
  close(efd2);

  close(p[0]);
  close(p[1]);
  close(efd);
}

static void test_timerfd(void) {
  int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  CHECK(fd >= 0, "timerfd_create: %s", strerror(errno));
  if (fd < 0)
    return;
  struct itimerspec bad;
  memset(&bad, 0, sizeof(bad));
  bad.it_value.tv_nsec = 1;
  errno = 0;
  CHECK(timerfd_settime(fd, 0x4000, &bad, NULL) == -1 && errno == EINVAL,
        "unknown timerfd flag: errno %d", errno);
  errno = 0;
  CHECK(timerfd_settime(fd, TFD_TIMER_CANCEL_ON_SET, &bad, NULL) == -1 &&
            errno == EINVAL,
        "CANCEL_ON_SET without ABSTIME: errno %d", errno);
  errno = 0;
  CHECK(timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &bad,
                        NULL) == -1 &&
            errno == EINVAL,
        "CANCEL_ON_SET on a monotonic timer: errno %d", errno);
  bad.it_value.tv_nsec = 1000000000L;
  errno = 0;
  CHECK(timerfd_settime(fd, 0, &bad, NULL) == -1 && errno == EINVAL,
        "invalid it_value nsec: errno %d", errno);
  int rt = timerfd_create(CLOCK_REALTIME, 0);
  CHECK(rt >= 0, "realtime timerfd_create: %s", strerror(errno));
  if (rt >= 0) {
    bad.it_value.tv_nsec = 1000000;
    CHECK(timerfd_settime(rt, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &bad,
                          NULL) == 0,
          "realtime CANCEL_ON_SET: %s", strerror(errno));
    close(rt);
  }
  struct itimerspec its;
  memset(&its, 0, sizeof(its));
  its.it_value.tv_nsec = 50 * 1000 * 1000; /* 50 ms, one-shot */
  CHECK(timerfd_settime(fd, 0, &its, NULL) == 0, "timerfd_settime: %s",
        strerror(errno));
  struct itimerspec cur;
  CHECK(timerfd_gettime(fd, &cur) == 0 && (cur.it_value.tv_nsec > 0 ||
                                          cur.it_value.tv_sec > 0),
        "timerfd_gettime shows no pending timer");
  uint64_t exp = 0;
  errno = 0;
  CHECK(read(fd, &exp, 8) == -1 && errno == EAGAIN, "read before expiry: errno %d",
        errno);
  usleep(120000);
  CHECK(read(fd, &exp, 8) == 8 && exp == 1, "one-shot expiration %llu",
        (unsigned long long)exp);
  errno = 0;
  CHECK(read(fd, &exp, 8) == -1 && errno == EAGAIN, "one-shot must not repeat");

  /* periodic: several expirations accumulate into one read */
  its.it_value.tv_nsec = 30 * 1000 * 1000;
  its.it_interval.tv_nsec = 30 * 1000 * 1000;
  CHECK(timerfd_settime(fd, 0, &its, NULL) == 0, "periodic settime");
  usleep(110000);
  CHECK(read(fd, &exp, 8) == 8 && exp >= 2, "periodic expirations %llu",
        (unsigned long long)exp);

  memset(&its, 0, sizeof(its));
  CHECK(timerfd_settime(fd, 0, &its, NULL) == 0, "disarm");
  usleep(70000);
  errno = 0;
  CHECK(read(fd, &exp, 8) == -1 && errno == EAGAIN, "disarmed timer fired");

  /* absolute expiry on CLOCK_MONOTONIC */
  struct timespec abst;
  clock_gettime(CLOCK_MONOTONIC, &abst);
  abst.tv_nsec += 40 * 1000 * 1000;
  if (abst.tv_nsec >= 1000000000) {
    abst.tv_sec++;
    abst.tv_nsec -= 1000000000;
  }
  memset(&its, 0, sizeof(its));
  its.it_value = abst;
  CHECK(timerfd_settime(fd, TFD_TIMER_ABSTIME, &its, NULL) == 0, "absolute settime");
  usleep(100000);
  CHECK(read(fd, &exp, 8) == 8 && exp == 1, "absolute expiration %llu",
        (unsigned long long)exp);

  /* timerfd through epoll */
  int efd = epoll_create1(0);
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.fd = fd;
  CHECK(efd >= 0 && epoll_ctl(efd, EPOLL_CTL_ADD, fd, &ev) == 0, "epoll ADD timerfd");
  memset(&its, 0, sizeof(its));
  its.it_value.tv_nsec = 30 * 1000 * 1000;
  CHECK(timerfd_settime(fd, 0, &its, NULL) == 0, "timerfd for epoll");
  struct epoll_event out;
  int n = epoll_wait(efd, &out, 1, 2000);
  CHECK(n == 1 && out.data.fd == fd, "timerfd epoll wait n=%d", n);
  close(efd);

  /* Darwin drops kqueues on fork. The next open can reuse the timer's fd. */
  pid_t child = fork();
  if (child == 0) {
    int file = open("/dev/null", O_RDONLY);
    if (file < 0 || (file != fd && dup2(file, fd) < 0))
      _exit(2);
    _exit(read(fd, &exp, sizeof(exp)) == 0 ? 0 : 1);
  }
  int status = 0;
  CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
            WEXITSTATUS(status) == 0,
        "child read from reused timerfd: status=%d", status);
  close(fd);
}

int main(void) {
  alarm(60);
  test_eventfd();
  test_epoll();
  test_timerfd();
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
