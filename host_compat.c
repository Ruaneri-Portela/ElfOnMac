#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "host_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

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
  for (int i = 0; i < 2; i++) {
    if ((flags & O_CLOEXEC) && fcntl(p[i], F_SETFD, FD_CLOEXEC) < 0)
      goto fail;
    if (flags & O_NONBLOCK) {
      int status = fcntl(p[i], F_GETFL);
      if (status < 0 || fcntl(p[i], F_SETFL, status | O_NONBLOCK) < 0)
        goto fail;
    }
  }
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
