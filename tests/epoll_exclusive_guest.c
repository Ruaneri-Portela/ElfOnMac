/* EPOLLEXCLUSIVE: flag validation (ADD only, not with EPOLLONESHOT) and
 * wakeup arbitration between two epoll sets watching the same pipe/eventfd.
 * Without the flag both sets must wake; with it exactly one does per event. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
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

static int add(int epfd, int fd, uint32_t events, uint64_t data) {
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = events;
  ev.data.u64 = data;
  return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

static int take(int epfd, uint64_t *data) {
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  int n = epoll_wait(epfd, &ev, 1, 0);
  if (n == 1 && data)
    *data = ev.data.u64;
  return n;
}

/* Two epolls on the same fd; exclusive decides whether one or both wake. */
static void test_pair(int fd, int write_fd, const char *what, int exclusive, int drain_fd) {
  int e1 = epoll_create1(0), e2 = epoll_create1(0);
  CHECK(e1 >= 0 && e2 >= 0, "%s: epoll_create1: %s", what, strerror(errno));
  if (e1 < 0 || e2 < 0)
    return;
  uint32_t ev = EPOLLIN | (exclusive ? EPOLLEXCLUSIVE : 0);
  CHECK(add(e1, fd, ev, 1) == 0, "%s: ADD e1: %s", what, strerror(errno));
  CHECK(add(e2, fd, ev, 2) == 0, "%s: ADD e2: %s", what, strerror(errno));
  for (int round = 0; round < 2; round++) {
    uint64_t one = 1;
    CHECK(write(write_fd, &one, sizeof(one)) == 8, "%s: write: %s", what, strerror(errno));
    uint64_t d1 = 0, d2 = 0, v = 0;
    int n1 = take(e1, &d1);
    if (exclusive && n1 == 1 && read(drain_fd, &v, sizeof(v)) < 0)
      CHECK(0, "%s: drain after e1: %s", what, strerror(errno));
    int n2 = take(e2, &d2);
    if (exclusive) {
      /* The event was consumed after the first wake, so the other epoll
       * must not have been woken for it. */
      CHECK(n1 + n2 == 1, "%s round %d: exclusive woke %d+%d", what, round, n1, n2);
      if (n2 == 1 && read(drain_fd, &v, sizeof(v)) < 0)
        CHECK(0, "%s: drain after e2: %s", what, strerror(errno));
    } else {
      CHECK(n1 == 1 && n2 == 1, "%s round %d: non-exclusive woke %d+%d", what,
            round, n1, n2);
      if (read(drain_fd, &v, sizeof(v)) < 0)
        CHECK(0, "%s: drain: %s", what, strerror(errno));
    }
  }
  close(e1);
  close(e2);
}

static void test_validation(void) {
  int p[2];
  CHECK(pipe(p) == 0, "validation pipe");
  if (p[0] < 0)
    return;
  int ep = epoll_create1(0);
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN | EPOLLEXCLUSIVE;
  CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev) == 0, "exclusive ADD: %s",
        strerror(errno));
  errno = 0;
  CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev) == -1 && errno == EINVAL,
        "exclusive MOD: errno %d", errno);
  ev.events = EPOLLIN | EPOLLEXCLUSIVE | EPOLLONESHOT;
  errno = 0;
  CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[1], &ev) == -1 && errno == EINVAL,
        "exclusive+oneshot: errno %d", errno);
  close(ep);
  close(p[0]);
  close(p[1]);
}

int main(void) {
  alarm(20);
  test_validation();
  int p[2];
  if (pipe(p) == 0) {
    test_pair(p[0], p[1], "pipe exclusive", 1, p[0]);
    test_pair(p[0], p[1], "pipe non-exclusive", 0, p[0]);
    close(p[0]);
    close(p[1]);
  }
  int efd = eventfd(0, 0);
  if (efd >= 0) {
    test_pair(efd, efd, "eventfd exclusive", 1, efd);
    test_pair(efd, efd, "eventfd non-exclusive", 0, efd);
    close(efd);
  }
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
