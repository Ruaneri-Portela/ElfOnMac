#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "host_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int eom_host_fd_flags(int fd, int flags) {
  if (flags & ~(O_CLOEXEC | O_NONBLOCK)) {
    errno = EINVAL;
    return -1;
  }
  if (flags & O_CLOEXEC) {
    int old = fcntl(fd, F_GETFD);
    if (old < 0 || fcntl(fd, F_SETFD, old | FD_CLOEXEC) < 0)
      return -1;
  }
  if (flags & O_NONBLOCK) {
    int old = fcntl(fd, F_GETFL);
    if (old < 0 || fcntl(fd, F_SETFL, old | O_NONBLOCK) < 0)
      return -1;
  }
  return 0;
}

int eom_host_pipe2(int fds[2], int flags) {
  if (!fds) {
    errno = EFAULT;
    return -1;
  }
  if (flags & ~(O_CLOEXEC | O_NONBLOCK)) {
    errno = EINVAL;
    return -1;
  }
#if defined(EOM_HAVE_PIPE2)
  return pipe2(fds, flags);
#else
  /* Older macOS SDKs do not expose pipe2. Flag setup is not atomic with
   * respect to concurrent fork/exec on this fallback. */
  int p[2];
  if (pipe(p) < 0) return -1;
  for (int i = 0; i < 2; i++)
    if (eom_host_fd_flags(p[i], flags) < 0)
      goto fail;
  fds[0] = p[0];
  fds[1] = p[1];
  return 0;
fail: {
    int saved = errno;
    close(p[0]);
    close(p[1]);
    errno = saved;
    return -1;
  }
#endif
}
