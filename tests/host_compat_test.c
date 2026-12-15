#include "host_compat.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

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
  puts("host pipe compatibility tests passed");
  return 0;
}
