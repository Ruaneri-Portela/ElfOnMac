/* Linux abstract AF_UNIX namespace fixtures: stream, datagram, SCM_RIGHTS,
 * long binary names, rebinding after close and a connecting child process.
 * Runs natively under ElfOnMac on ARM64 and AMD64. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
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

static socklen_t abstract_addr(struct sockaddr_un *a, const void *name, size_t len) {
  memset(a, 0, sizeof(*a));
  a->sun_family = AF_UNIX;
  a->sun_path[0] = 0;
  if (len > sizeof(a->sun_path) - 1)
    len = sizeof(a->sun_path) - 1;
  memcpy(a->sun_path + 1, name, len);
  return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len);
}

/* getsockname must report the full Linux abstract name, leading NUL included. */
static void check_bound_name(int fd, const void *name, size_t len) {
  struct sockaddr_un got;
  socklen_t gl = sizeof(got);
  if (getsockname(fd, (struct sockaddr *)&got, &gl)) {
    CHECK(0, "getsockname: %s", strerror(errno));
    return;
  }
  size_t n = gl > offsetof(struct sockaddr_un, sun_path)
                 ? (size_t)gl - offsetof(struct sockaddr_un, sun_path)
                 : 0;
  CHECK(got.sun_family == AF_UNIX && n == len + 1 && got.sun_path[0] == 0 &&
            !memcmp(got.sun_path + 1, name, len),
        "getsockname name mismatch (len %zu want %zu)", n, len + 1);
}

static void test_stream(void) {
  char name[64];
  snprintf(name, sizeof(name), "eom-stream-%d", getpid());
  size_t nl = strlen(name);
  struct sockaddr_un a;
  socklen_t al = abstract_addr(&a, name, nl);
  int srv = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(srv >= 0, "socket: %s", strerror(errno));
  CHECK(bind(srv, (struct sockaddr *)&a, al) == 0, "abstract bind: %s", strerror(errno));
  check_bound_name(srv, name, nl);
  CHECK(listen(srv, 8) == 0, "listen: %s", strerror(errno));

  int cli = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(connect(cli, (struct sockaddr *)&a, al) == 0, "abstract connect: %s", strerror(errno));
  int acc = accept(srv, NULL, NULL);
  CHECK(acc >= 0, "accept: %s", strerror(errno));
  CHECK(write(cli, "hello", 5) == 5, "write");
  char buf[8] = {0};
  CHECK(read(acc, buf, 5) == 5 && !memcmp(buf, "hello", 5), "stream payload");

  /* A live listener keeps the name busy. */
  int again = socket(AF_UNIX, SOCK_STREAM, 0);
  errno = 0;
  CHECK(bind(again, (struct sockaddr *)&a, al) == -1 && errno == EADDRINUSE,
        "rebind on a live abstract socket: errno %d", errno);
  close(again);

  /* SCM_RIGHTS over the same connection. */
  int fds[2];
  CHECK(pipe(fds) == 0, "pipe");
  char dummy = 'x';
  struct iovec iov = {&dummy, 1};
  char cbuf[CMSG_SPACE(sizeof(int))];
  struct msghdr sm = {0};
  sm.msg_iov = &iov;
  sm.msg_iovlen = 1;
  sm.msg_control = cbuf;
  sm.msg_controllen = sizeof(cbuf);
  struct cmsghdr *cm = CMSG_FIRSTHDR(&sm);
  cm->cmsg_level = SOL_SOCKET;
  cm->cmsg_type = SCM_RIGHTS;
  cm->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(cm), &fds[0], sizeof(int));
  CHECK(sendmsg(cli, &sm, 0) == 1, "sendmsg SCM_RIGHTS: %s", strerror(errno));

  char rbuf[8];
  struct iovec riov = {rbuf, sizeof(rbuf)};
  char rcbuf[CMSG_SPACE(sizeof(int))];
  struct msghdr rm = {0};
  rm.msg_iov = &riov;
  rm.msg_iovlen = 1;
  rm.msg_control = rcbuf;
  rm.msg_controllen = sizeof(rcbuf);
  CHECK(recvmsg(acc, &rm, 0) > 0, "recvmsg: %s", strerror(errno));
  int got = -1;
  struct cmsghdr *rcm = CMSG_FIRSTHDR(&rm);
  CHECK(rcm && rcm->cmsg_level == SOL_SOCKET && rcm->cmsg_type == SCM_RIGHTS,
        "SCM_RIGHTS missing");
  if (rcm)
    memcpy(&got, CMSG_DATA(rcm), sizeof(int));
  CHECK(got >= 0, "received fd");
  CHECK(write(fds[1], "z", 1) == 1, "write pipe: %s", strerror(errno));
  char z = 0;
  CHECK(got >= 0 && read(got, &z, 1) == 1 && z == 'z', "descriptor received over abstract socket (got %d: %s)", got, strerror(errno));
  if (got >= 0)
    close(got);

  close(fds[0]);
  close(fds[1]);
  close(acc);
  close(cli);
  close(srv);

  /* Closing the listener releases the name, as on Linux. */
  int reb = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(bind(reb, (struct sockaddr *)&a, al) == 0, "rebind after close: %s", strerror(errno));
  check_bound_name(reb, name, nl);
  close(reb);
}

static void test_datagram(void) {
  char an[40], bn[40];
  snprintf(an, sizeof(an), "eom-dgram-a-%d", getpid());
  snprintf(bn, sizeof(bn), "eom-dgram-b-%d", getpid());
  struct sockaddr_un a, b;
  socklen_t al = abstract_addr(&a, an, strlen(an));
  socklen_t bl = abstract_addr(&b, bn, strlen(bn));
  int ra = socket(AF_UNIX, SOCK_DGRAM, 0), sb = socket(AF_UNIX, SOCK_DGRAM, 0);
  CHECK(bind(ra, (struct sockaddr *)&a, al) == 0, "dgram bind a: %s", strerror(errno));
  CHECK(bind(sb, (struct sockaddr *)&b, bl) == 0, "dgram bind b: %s", strerror(errno));
  CHECK(sendto(sb, "ping", 4, 0, (struct sockaddr *)&a, al) == 4, "sendto: %s", strerror(errno));
  char buf[8] = {0};
  struct sockaddr_un from;
  socklen_t fl = sizeof(from);
  CHECK(recvfrom(ra, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl) == 4 &&
            !memcmp(buf, "ping", 4),
        "recvfrom payload");
  size_t fn = fl > offsetof(struct sockaddr_un, sun_path)
                  ? (size_t)fl - offsetof(struct sockaddr_un, sun_path)
                  : 0;
  CHECK(fn == strlen(bn) + 1 && from.sun_path[0] == 0 &&
            !memcmp(from.sun_path + 1, bn, strlen(bn)),
        "recvfrom sender name (len %zu)", fn);
  close(ra);
  close(sb);
}

static void test_long_name(void) {
  unsigned char name[80];
  for (size_t i = 0; i < sizeof(name); i++)
    name[i] = (unsigned char)(i == 4 ? 0 : 0x80 + i); /* embedded NUL, non-ASCII */
  struct sockaddr_un a;
  socklen_t al = abstract_addr(&a, name, sizeof(name));
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(bind(s, (struct sockaddr *)&a, al) == 0, "long name bind: %s", strerror(errno));
  check_bound_name(s, name, sizeof(name));
  close(s);
}

static void test_fork(void) {
  char name[64];
  snprintf(name, sizeof(name), "eom-fork-%d", getpid());
  size_t nl = strlen(name);
  struct sockaddr_un a;
  socklen_t al = abstract_addr(&a, name, nl);
  int srv = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(bind(srv, (struct sockaddr *)&a, al) == 0 && listen(srv, 4) == 0, "fork bind/listen");
  pid_t child = fork();
  if (child == 0) {
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(c, (struct sockaddr *)&a, al)) {
      fprintf(stderr, "child connect: %s\n", strerror(errno));
      _exit(1);
    }
    if (write(c, "child", 5) != 5)
      _exit(2);
    _exit(0);
  }
  int acc = accept(srv, NULL, NULL);
  char buf[8] = {0};
  CHECK(acc >= 0 && read(acc, buf, 5) == 5 && !memcmp(buf, "child", 5),
        "cross-process abstract connect");
  int status = 0;
  waitpid(child, &status, 0);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child status %d", status);
  if (acc >= 0)
    close(acc);
  close(srv);
}

static void test_pathname(void) {
  char path[128];
  snprintf(path, sizeof(path), "/tmp/eom-path-sock-%d", getpid());
  struct sockaddr_un a;
  memset(&a, 0, sizeof(a));
  a.sun_family = AF_UNIX;
  snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
  socklen_t al = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path) + 1);
  int srv = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(bind(srv, (struct sockaddr *)&a, al) == 0, "pathname bind: %s", strerror(errno));
  CHECK(listen(srv, 4) == 0, "pathname listen: %s", strerror(errno));
  int cli = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(connect(cli, (struct sockaddr *)&a, al) == 0, "pathname connect: %s", strerror(errno));
  close(cli);
  close(srv);
  unlink(path);
}

int main(void) {
  test_stream();
  test_datagram();
  test_long_name();
  test_fork();
  test_pathname();
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
