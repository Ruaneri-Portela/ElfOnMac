/* eventfd transferred over SCM_RIGHTS: the received descriptor must be
 * re-identified as the same eventfd, so writes through either fd are read
 * from the other, poll works on the received fd and closing one leaves the
 * other usable. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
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

static int send_fd(int sock, int fd) {
  char c = 'x';
  struct iovec iov = {&c, 1};
  char buf[CMSG_SPACE(sizeof(int))];
  memset(buf, 0, sizeof(buf));
  struct msghdr msg;
  memset(&msg, 0, sizeof(msg));
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = buf;
  msg.msg_controllen = sizeof(buf);
  struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
  cm->cmsg_level = SOL_SOCKET;
  cm->cmsg_type = SCM_RIGHTS;
  cm->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(cm), &fd, sizeof(fd));
  return (int)sendmsg(sock, &msg, 0);
}

static int recv_fd(int sock) {
  char c = 0;
  struct iovec iov = {&c, 1};
  char buf[CMSG_SPACE(sizeof(int))];
  memset(buf, 0, sizeof(buf));
  struct msghdr msg;
  memset(&msg, 0, sizeof(msg));
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = buf;
  msg.msg_controllen = sizeof(buf);
  if (recvmsg(sock, &msg, 0) <= 0)
    return -1;
  struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
  if (!cm || cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
    return -1;
  int fd = -1;
  memcpy(&fd, CMSG_DATA(cm), sizeof(fd));
  return fd;
}

int main(void) {
  alarm(20);
  int sv[2];
  CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0, "socketpair: %s",
        strerror(errno));
  int efd = eventfd(0, EFD_NONBLOCK);
  CHECK(efd >= 0, "eventfd: %s", strerror(errno));
  if (sv[0] < 0 || efd < 0)
    return 1;
  pid_t p = fork();
  if (!p) {
    close(sv[0]);
    int rc = send_fd(sv[1], efd);
    if (rc < 0)
      fprintf(stderr, "send_fd errno=%d (%s)\n", errno, strerror(errno));
    _exit(rc < 0 ? 1 : 0);
  }
  close(sv[1]);
  int st = 0;
  CHECK(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0,
        "sender status=%d", st);
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
    return 1;
  int rfd = recv_fd(sv[0]);
  CHECK(rfd >= 0 && rfd != efd, "received fd=%d original=%d", rfd, efd);
  if (rfd < 0)
    return 1;

  uint64_t v = 7, r = 0;
  CHECK(write(rfd, &v, sizeof(v)) == 8, "write received: %s", strerror(errno));
  CHECK(read(efd, &r, sizeof(r)) == 8 && r == 7, "original read %llu",
        (unsigned long long)r);
  v = 5;
  CHECK(write(efd, &v, sizeof(v)) == 8, "write original: %s", strerror(errno));
  CHECK(read(rfd, &r, sizeof(r)) == 8 && r == 5, "received read %llu",
        (unsigned long long)r);

  struct pollfd pf = {rfd, POLLIN, 0};
  CHECK(poll(&pf, 1, 0) == 0, "empty eventfd reported readable");
  v = 3;
  CHECK(write(rfd, &v, sizeof(v)) == 8, "write before poll");
  pf.revents = 0;
  CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN), "received fd not pollable");
  CHECK(read(rfd, &r, sizeof(r)) == 8 && r == 3, "poll read %llu",
        (unsigned long long)r);

  close(efd);
  v = 4;
  CHECK(write(rfd, &v, sizeof(v)) == 8, "write after peer close: %s",
        strerror(errno));
  CHECK(read(rfd, &r, sizeof(r)) == 8 && r == 4, "read after peer close %llu",
        (unsigned long long)r);
  close(rfd);
  close(sv[0]);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
