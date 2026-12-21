#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "host_compat.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>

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

int eom_host_msg_flags(int f) {
  int m = 0;
  if (f & 0x1) m |= MSG_OOB;
  if (f & 0x2) m |= MSG_PEEK;
  if (f & 0x4) m |= MSG_DONTROUTE;
  if (f & 0x8) m |= MSG_CTRUNC;
  if (f & 0x20) m |= MSG_TRUNC;
  if (f & 0x40) m |= MSG_DONTWAIT;
  if (f & 0x80) m |= MSG_EOR;
  if (f & 0x100) m |= MSG_WAITALL;
#ifdef MSG_NOSIGNAL
  if (f & 0x4000) m |= MSG_NOSIGNAL;
#endif
#ifdef MSG_MORE
  if (f & 0x8000) m |= MSG_MORE;
#endif
#ifdef MSG_CMSG_CLOEXEC
  if (f & 0x40000000) m |= MSG_CMSG_CLOEXEC;
#endif
  return m;
}

int eom_guest_msg_flags(int f) {
  int l = 0;
  if (f & MSG_OOB) l |= 0x1;
  if (f & MSG_PEEK) l |= 0x2;
  if (f & MSG_DONTROUTE) l |= 0x4;
  if (f & MSG_CTRUNC) l |= 0x8;
  if (f & MSG_TRUNC) l |= 0x20;
  if (f & MSG_DONTWAIT) l |= 0x40;
  if (f & MSG_EOR) l |= 0x80;
  if (f & MSG_WAITALL) l |= 0x100;
  return l;
}

#define EOM_NS_PER_SECOND UINT64_C(1000000000)

int eom_deadline_from(uint64_t now, const struct timespec *timeout,
                      uint64_t *deadline) {
  if (!timeout || !deadline || timeout->tv_sec < 0 ||
      timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L) {
    errno = EINVAL;
    return -1;
  }
  uint64_t sec = (uint64_t)timeout->tv_sec;
  uint64_t ns = (uint64_t)timeout->tv_nsec;
  if (sec > (UINT64_MAX - ns) / EOM_NS_PER_SECOND) {
    *deadline = UINT64_MAX;
    return 0;
  }
  ns += sec * EOM_NS_PER_SECOND;
  *deadline = ns > UINT64_MAX - now ? UINT64_MAX : now + ns;
  return 0;
}

static int monotonic_ns(uint64_t *now) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
  return eom_deadline_from(0, &ts, now);
}

int eom_deadline_start(const struct timespec *timeout, uint64_t *deadline) {
  uint64_t now;
  if (monotonic_ns(&now) < 0) return -1;
  return eom_deadline_from(now, timeout, deadline);
}

int eom_deadline_remaining(uint64_t deadline, uint64_t *remaining) {
  uint64_t now;
  if (monotonic_ns(&now) < 0) return -1;
  *remaining = deadline > now ? deadline - now : 0;
  return 0;
}

int eom_poll_milliseconds(uint64_t ns) {
  uint64_t ms = ns / UINT64_C(1000000) + (ns % UINT64_C(1000000) != 0);
  return ms > INT_MAX ? INT_MAX : (int)ms;
}

int eom_host_memfd(const char *name, unsigned flags) {
  /* MFD_CLOEXEC (1) is honoured; MFD_ALLOW_SEALING (2) is accepted because
   * the backing file is a plain temp file that cannot be sealed. */
  if (!name) { errno = EFAULT; return -1; }
  if (flags & ~3u) { errno = EINVAL; return -1; }
  if (strnlen(name, 250) == 250) { errno = EINVAL; return -1; }
  /* Keep the guest's memfd name in the path: F_GETPATH then identifies the
   * library in [MOD] logs instead of an opaque eom.memfd.XXXXXX. */
  char safe[64];
  size_t n = 0;
  for (const char *p = name; *p && n < sizeof(safe) - 1; p++)
    safe[n++] = (*p == '/' || *p == ' ') ? '_' : *p;
  safe[n] = 0;
  char path[128];
  {
    static const char head[] = "/tmp/eom.memfd.";
    size_t h = 0;
    while (h < sizeof(head) - 1) { path[h] = head[h]; h++; }
    const char *src = n ? safe : "anon";
    while (*src) path[h++] = *src++;
    static const char tail[] = ".XXXXXX";
    for (size_t k = 0; k < sizeof(tail); k++) path[h++] = tail[k];
  }
  int fd = mkstemp(path);
  if (fd < 0) return -1;
  if (unlink(path) < 0 ||
      ((flags & 1u) && eom_host_fd_flags(fd, O_CLOEXEC) < 0)) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  return fd;
}

short eom_host_poll_events(unsigned short f) {
  short out = 0;
  if (f & 0x1) out |= POLLIN;
  if (f & 0x2) out |= POLLPRI;
  if (f & 0x4) out |= POLLOUT;
  if (f & 0x40) out |= POLLRDNORM;
  if (f & 0x80) out |= POLLRDBAND;
  if (f & 0x100) out |= POLLWRNORM;
  if (f & 0x200) out |= POLLWRBAND;
#ifdef POLLRDHUP
  if (f & 0x2000) out |= POLLRDHUP;
#endif
  return out;
}
short eom_guest_poll_events(short f, short requested) {
  short out = 0;
  if ((f & POLLIN) && (requested & 0x1)) out |= 0x1;
  if ((f & POLLPRI) && (requested & 0x2)) out |= 0x2;
  if ((f & POLLOUT) && (requested & 0x4)) out |= 0x4;
  if (f & POLLERR) out |= 0x8;
  if (f & POLLHUP) out |= 0x10;
  if (f & POLLNVAL) out |= 0x20;
  if ((f & POLLRDNORM) && (requested & 0x40)) out |= 0x40;
  if ((f & POLLRDBAND) && (requested & 0x80)) out |= 0x80;
  if ((f & POLLWRNORM) && (requested & 0x100)) out |= 0x100;
  if ((f & POLLWRBAND) && (requested & 0x200)) out |= 0x200;
#ifdef POLLRDHUP
  if ((f & POLLRDHUP) && (requested & 0x2000)) out |= 0x2000;
#endif
  return out;
}
int eom_host_poll_linux(struct pollfd *fds, nfds_t count, int timeout) {
  _Static_assert(sizeof(struct pollfd) == 8, "Linux pollfd wire layout");
  if (count && !fds) { errno = EFAULT; return -1; }
  if (count > INT_MAX || count > SIZE_MAX / sizeof(*fds)) {
    errno = EINVAL; return -1;
  }
  struct pollfd local[64];
  struct pollfd *host = count <= 64 ? local : malloc((size_t)count * sizeof(*host));
  if (!host) { errno = ENOMEM; return -1; }
  for (nfds_t i = 0; i < count; i++) {
    short events = eom_host_poll_events(fds[i].events);
#ifdef __APPLE__
    /* Darwin reports ordinary pipe data as urgent when requested. Linux
     * pipes have no urgent data; keep normal read readiness and hangups. */
    struct stat st;
    if (fds[i].fd >= 0 && (events & (POLLPRI | POLLRDBAND)) &&
        fstat(fds[i].fd, &st) == 0 && S_ISFIFO(st.st_mode))
      events &= ~(POLLPRI | POLLRDBAND);
#endif
    host[i] = (struct pollfd){fds[i].fd, events, 0};
  }
  int r = poll(host, count, timeout), saved = errno;
  if (r >= 0) {
    r = 0;
    for (nfds_t i = 0; i < count; i++) {
      fds[i].revents = eom_guest_poll_events(host[i].revents, fds[i].events);
      if (fds[i].revents) r++;
    }
  }
  if (host != local) free(host);
  errno = saved;
  return r;
}
int eom_host_seek_whence(int whence) {
  switch (whence) {
  case 0: return SEEK_SET;
  case 1: return SEEK_CUR;
  case 2: return SEEK_END;
#ifdef SEEK_DATA
  case 3: return SEEK_DATA;
#endif
#ifdef SEEK_HOLE
  case 4: return SEEK_HOLE;
#endif
  default: errno = EINVAL; return -1;
  }
}
