/* Cross-process EPOLLEXCLUSIVE ownership: two processes, each with its own
 * epoll set, watch the same pipe read end exclusively. Only the owner gets
 * the event; after it serves, the other process claims ownership lazily on
 * its next epoll_wait. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/wait.h>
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

static int add(int epfd, int fd, uint64_t data) {
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN | EPOLLEXCLUSIVE;
  ev.data.u64 = data;
  return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}
static int take(int epfd) {
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  return epoll_wait(epfd, &ev, 1, 0);
}

static int child_run(int watch, int rd, int wr) {
  int ep = epoll_create1(0);
  char cmd = 0;
  if (ep < 0)
    return 10;
  if (read(rd, &cmd, 1) != 1 || cmd != 'r')
    return 11;
  if (add(ep, watch, 2))
    return 12;
  if (write(wr, "a", 1) != 1)
    return 13;
  if (read(rd, &cmd, 1) != 1 || cmd != 'w')
    return 14;
  int n = take(ep);
  char reply = n == 0 ? '0' : n == 1 ? '1' : '?';
  if (write(wr, &reply, 1) != 1)
    return 15;
  if (read(rd, &cmd, 1) != 1 || cmd != 'W')
    return 16;
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  n = epoll_wait(ep, &ev, 1, 500);
  reply = n == 1 ? '1' : n == 0 ? '0' : '?';
  if (n == 1) {
    uint64_t v = 0;
    (void)!read(watch, &v, sizeof(v));
  }
  if (write(wr, &reply, 1) != 1)
    return 17;
  close(ep);
  return 0;
}

int main(void) {
  alarm(30);
  int dp[2];
  int p2c[2], c2p[2];
  if (pipe(dp) || pipe(p2c) || pipe(c2p)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  pid_t child = fork();
  if (!child) {
    close(p2c[1]);
    close(c2p[0]);
    close(dp[1]);
    _exit(child_run(dp[0], p2c[0], c2p[1]));
  }
  close(p2c[0]);
  close(c2p[1]);

  int ep = epoll_create1(0);
  CHECK(ep >= 0, "epoll_create1: %s", strerror(errno));
  CHECK(add(ep, dp[0], 1) == 0, "parent ADD: %s", strerror(errno));
  CHECK(write(p2c[1], "r", 1) == 1, "signal child");
  char ack = 0;
  CHECK(read(c2p[0], &ack, 1) == 1 && ack == 'a', "child did not register");

  uint64_t token = 1;
  CHECK(write(dp[1], &token, sizeof(token)) == 8, "write token");
  CHECK(take(ep) == 1, "owner epoll did not get the event");

  uint64_t drain = 0;
  CHECK(read(dp[0], &drain, sizeof(drain)) == 8, "drain token");
  CHECK(write(p2c[1], "w", 1) == 1, "signal child wait");
  char reply = 0;
  CHECK(read(c2p[0], &reply, 1) == 1 && reply == '0',
        "non-owner got the event: reply=%c", reply);

  CHECK(write(dp[1], &token, sizeof(token)) == 8, "write second token");
  CHECK(write(p2c[1], "W", 1) == 1, "signal child second wait");
  CHECK(read(c2p[0], &reply, 1) == 1 && reply == '1',
        "ownership did not move to the child: reply=%c", reply);

  CHECK(take(ep) == 0, "old owner still has the filter after handoff");
  close(ep);
  close(dp[1]);
  close(p2c[1]);
  int st = 0;
  waitpid(child, &st, 0);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child status=%d", st);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
