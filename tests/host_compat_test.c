#include "host_compat.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>

int main(void) {
  int p[2] = {-1, -1};
  assert(eom_host_pipe2(NULL, 0) == -1 && errno == EFAULT);
  assert(eom_host_pipe2(p, O_WRONLY) == -1 && errno == EINVAL);
  assert(p[0] == -1 && p[1] == -1);
  assert(eom_host_pipe2(p, O_CLOEXEC | O_NONBLOCK) == 0);
  for (int i = 0; i < 2; i++) {
    assert(fcntl(p[i], F_GETFD) & FD_CLOEXEC);
    assert(fcntl(p[i], F_GETFL) & O_NONBLOCK);
  }
  char c;
  assert(read(p[0], &c, 1) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
  assert(write(p[1], "X", 1) == 1);
  assert(read(p[0], &c, 1) == 1 && c == 'X');
  assert(close(p[0]) == 0 && close(p[1]) == 0);
  assert(eom_host_pipe2(p, 0) == 0);
  for (int i = 0; i < 2; i++) {
    assert(!(fcntl(p[i], F_GETFD) & FD_CLOEXEC));
    assert(!(fcntl(p[i], F_GETFL) & O_NONBLOCK));
    assert(close(p[i]) == 0);
  }
  assert(eom_host_fd_flags(-1, O_NONBLOCK) == -1 && errno == EBADF);
  assert(eom_host_fd_flags(-1, O_WRONLY) == -1 && errno == EINVAL);
  assert(pipe(p) == 0);
  assert(eom_host_fd_flags(p[0], O_NONBLOCK) == 0);
  assert(eom_host_fd_flags(p[0], O_CLOEXEC) == 0);
  assert(fcntl(p[0], F_GETFL) & O_NONBLOCK);
  assert(fcntl(p[0], F_GETFD) & FD_CLOEXEC);
  assert(close(p[0]) == 0 && close(p[1]) == 0);
  assert(eom_host_msg_flags(0x40) == MSG_DONTWAIT);
  assert(eom_host_msg_flags(0x100) == MSG_WAITALL);
  assert(eom_host_msg_flags(0x22) == (MSG_PEEK | MSG_TRUNC));
  assert(eom_guest_msg_flags(MSG_CTRUNC | MSG_EOR) == (0x8 | 0x80));
  assert(eom_guest_msg_flags(eom_host_msg_flags(0x1ef)) == 0x1ef);
  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  assert(recv(sv[0], &c, 1, eom_host_msg_flags(0x40)) == -1 &&
         (errno == EAGAIN || errno == EWOULDBLOCK));
  assert(send(sv[1], "Y", 1, eom_host_msg_flags(0)) == 1);
  assert(recv(sv[0], &c, 1, eom_host_msg_flags(0x2)) == 1 && c == 'Y');
  assert(recv(sv[0], &c, 1, 0) == 1 && c == 'Y');
  close(sv[0]); close(sv[1]);
  uint64_t deadline, rem;
  struct timespec t = {1, 1};
  assert(eom_deadline_from(10, &t, &deadline) == 0 && deadline == UINT64_C(1000000011));
  assert(eom_deadline_from(UINT64_MAX - 1, &t, &deadline) == 0 && deadline == UINT64_MAX);
  t.tv_nsec = 1000000000L;
  assert(eom_deadline_from(0, &t, &deadline) == -1 && errno == EINVAL);
  t.tv_nsec = 0; t.tv_sec = -1;
  assert(eom_deadline_from(0, &t, &deadline) == -1 && errno == EINVAL);
  t.tv_sec = 0;
  assert(eom_deadline_start(&t, &deadline) == 0);
  assert(eom_deadline_remaining(deadline, &rem) == 0 && rem == 0);
  assert(eom_poll_milliseconds(0) == 0);
  assert(eom_poll_milliseconds(1) == 1);
  assert(eom_poll_milliseconds(1000000) == 1);
  assert(eom_poll_milliseconds(1000001) == 2);
  assert(eom_poll_milliseconds(UINT64_MAX) == INT_MAX);
  assert(eom_host_memfd(NULL, 0) == -1 && errno == EFAULT);
  assert(eom_host_memfd("unsupported", 4) == -1 && errno == EINVAL);
  /* MFD_ALLOW_SEALING (2) is accepted; only unknown flag bits fail. */
  int sealing = eom_host_memfd("sealing", 3);
  assert(sealing >= 0 && (fcntl(sealing, F_GETFD) & FD_CLOEXEC));
  close(sealing);
  int mem = eom_host_memfd("test", 1);
  assert(mem >= 0 && (fcntl(mem, F_GETFD) & FD_CLOEXEC));
  assert(write(mem, "M", 1) == 1 && lseek(mem, 0, SEEK_SET) == 0);
  assert(read(mem, &c, 1) == 1 && c == 'M');
  close(mem);
  mem = eom_host_memfd("test", 0);
  assert(mem >= 0 && !(fcntl(mem, F_GETFD) & FD_CLOEXEC));
  close(mem);
  puts("host pipe, descriptor, message flag, deadline and memfd tests passed");
  return 0;
}
