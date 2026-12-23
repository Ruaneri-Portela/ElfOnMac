/* Authorized peer channel. See include/peer_channel.h. */
#include "eom/peer_channel.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Track which fds are listeners so close() removes their socket file. */
#define PEER_LISTEN_MAX 64
static struct {
  int fd;
  char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
} g_listeners[PEER_LISTEN_MAX];

static int fill_addr(struct sockaddr_un *un, const char *path) {
  if (!path || strlen(path) >= sizeof(un->sun_path))
    return -1;
  memset(un, 0, sizeof(*un));
  un->sun_family = AF_UNIX;
  snprintf(un->sun_path, sizeof(un->sun_path), "%s", path);
  return 0;
}

int eom_peer_listen(const char *path) {
  struct sockaddr_un un;
  if (fill_addr(&un, path))
    return -1;
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  unlink(path); /* a stale endpoint from a crashed peer */
  if (bind(fd, (struct sockaddr *)&un, sizeof(un)) || listen(fd, 8)) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  if (chmod(path, 0600)) {
    int saved = errno;
    close(fd);
    unlink(path);
    errno = saved;
    return -1;
  }
  for (int i = 0; i < PEER_LISTEN_MAX; i++)
    if (g_listeners[i].fd <= 0) {
      g_listeners[i].fd = fd;
      snprintf(g_listeners[i].path, sizeof(g_listeners[i].path), "%s", path);
      break;
    }
  return fd;
}

int eom_peer_credentials(int fd, pid_t *pid, uid_t *uid) {
  if (pid) {
    pid_t p = -1;
    socklen_t l = sizeof(p);
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &p, &l))
      return -1;
    *pid = p;
  }
  if (uid) {
    uid_t u = (uid_t)-1;
    gid_t g = (gid_t)-1;
    if (getpeereid(fd, &u, &g))
      return -1;
    *uid = u;
  }
  return 0;
}

int eom_peer_accept(int listen_fd, pid_t *peer_pid, uid_t *peer_uid) {
  int fd = accept(listen_fd, NULL, NULL);
  if (fd < 0)
    return -1;
  if (eom_peer_credentials(fd, peer_pid, peer_uid)) {
    close(fd);
    return -1;
  }
  return fd;
}

int eom_peer_connect(const char *path) {
  struct sockaddr_un un;
  if (fill_addr(&un, path))
    return -1;
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  if (connect(fd, (struct sockaddr *)&un, sizeof(un))) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  return fd;
}

int eom_peer_send(int fd, const void *data, size_t len) {
  if (fd < 0 || (!data && len) || len > EOM_PEER_MSG_MAX)
    return -EINVAL;
  const char *p = data;
  while (len) {
    ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -errno;
    }
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

long eom_peer_recv(int fd, void *data, size_t cap, int timeout_ms) {
  if (fd < 0 || !data || !cap || cap > EOM_PEER_MSG_MAX)
    return -EINVAL;
  if (timeout_ms >= 0) {
    struct pollfd p = {fd, POLLIN, 0};
    int pr;
    do {
      pr = poll(&p, 1, timeout_ms);
    } while (pr < 0 && errno == EINTR);
    if (pr == 0)
      return -ETIMEDOUT;
    if (pr < 0)
      return -errno;
  }
  ssize_t n;
  do {
    n = recv(fd, data, cap, 0);
  } while (n < 0 && errno == EINTR);
  return n < 0 ? -errno : n;
}

/* ---- cross-process memory requests --------------------------------- */

static int read_exact(int fd, void *buf, size_t len) {
  char *p = buf;
  while (len) {
    ssize_t n = recv(fd, p, len, 0);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -errno;
    }
    if (!n)
      return -ECONNRESET;
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

static int write_all(int fd, const void *buf, size_t len) {
  const char *p = buf;
  while (len) {
    ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -errno;
    }
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

int eom_peer_authorized(pid_t peer_pid, uid_t peer_uid, uid_t self_uid,
                        int (*in_session)(pid_t pid)) {
  if (peer_pid <= 0 || peer_uid != self_uid || !in_session)
    return 0;
  return in_session(peer_pid) ? 1 : 0;
}

int eom_peer_serve_vm(int fd, int (*range_ok)(uintptr_t addr, size_t len, int write),
                      int (*proc_out)(uint32_t kind, uint32_t arg, char **out,
                                      size_t *len)) {
  if (fd < 0)
    return -EINVAL;
  struct eom_peer_vm_req req;
  if (read_exact(fd, &req, sizeof(req)))
    return -EPROTO;
  int32_t status = EOM_PEER_VM_OK;
  if (req.magic != EOM_PEER_VM_MAGIC || req.version != EOM_PEER_VM_VERSION ||
      req.iov_count > EOM_PEER_IOV_MAX || req.data_len > EOM_PEER_MSG_MAX)
    status = EOM_PEER_VM_EINVAL;
  if (!status && req.kind >= EOM_PEER_KIND_MAPS &&
      req.kind <= EOM_PEER_KIND_FDINFO_DIR) {
    char *data = NULL;
    size_t len = 0;
    int rc = proc_out ? proc_out(req.kind, req.write, &data, &len) : -ENOSYS;
    if (rc)
      status = (rc == -EPERM || rc == -EACCES) ? EOM_PEER_VM_EPERM
                                              : EOM_PEER_VM_EINVAL;
    if (!status && len > EOM_PEER_MAPS_MAX)
      len = EOM_PEER_MAPS_MAX;
    if (write_all(fd, &status, sizeof(status))) {
      free(data);
      return -EPIPE;
    }
    if (status) {
      free(data);
      return status;
    }
    uint32_t n32 = (uint32_t)len;
    if (write_all(fd, &n32, sizeof(n32)) || write_all(fd, data, len)) {
      free(data);
      return -EPIPE;
    }
    free(data);
    return 0;
  }
  if (!status && req.kind != EOM_PEER_KIND_VM)
    status = EOM_PEER_VM_EINVAL;
  if (!status && !range_ok)
    status = EOM_PEER_VM_EINVAL;
  size_t total = 0;
  if (!status)
    for (uint32_t i = 0; i < req.iov_count; i++) {
      size_t len = (size_t)req.iov[i].len;
      if (len > EOM_PEER_MSG_MAX - total ||
          !range_ok((uintptr_t)req.iov[i].addr, len, (int)req.write)) {
        status = len > EOM_PEER_MSG_MAX - total ? EOM_PEER_VM_EINVAL : EOM_PEER_VM_EFAULT;
        break;
      }
      total += len;
    }
  if (!status && req.write && total != req.data_len)
    status = EOM_PEER_VM_EINVAL;
  if (write_all(fd, &status, sizeof(status)))
    return -EPIPE;
  if (status)
    return status;
  if (req.write) {
    for (uint32_t i = 0; i < req.iov_count; i++) {
      if (read_exact(fd, (void *)(uintptr_t)req.iov[i].addr, (size_t)req.iov[i].len))
        return -EPROTO;
    }
    return 0;
  }
  for (uint32_t i = 0; i < req.iov_count; i++)
    if (write_all(fd, (const void *)(uintptr_t)req.iov[i].addr, (size_t)req.iov[i].len))
      return -EPIPE;
  return 0;
}

long eom_peer_vm_read(int fd, uintptr_t addr, void *dst, size_t len) {
  if (fd < 0 || !dst || !len || len > EOM_PEER_MSG_MAX)
    return -EINVAL;
  struct eom_peer_vm_req req;
  memset(&req, 0, sizeof(req));
  req.magic = EOM_PEER_VM_MAGIC;
  req.version = EOM_PEER_VM_VERSION;
  req.iov_count = 1;
  req.iov[0] = (struct eom_peer_vm_iov){addr, len};
  if (write_all(fd, &req, sizeof(req)))
    return -EPIPE;
  int32_t status = 0;
  if (read_exact(fd, &status, sizeof(status)))
    return -EPROTO;
  if (status)
    return status;
  if (read_exact(fd, dst, len))
    return -EPROTO;
  return (long)len;
}

long eom_peer_vm_write(int fd, uintptr_t addr, const void *src, size_t len) {
  if (fd < 0 || !src || !len || len > EOM_PEER_MSG_MAX)
    return -EINVAL;
  struct eom_peer_vm_req req;
  memset(&req, 0, sizeof(req));
  req.magic = EOM_PEER_VM_MAGIC;
  req.version = EOM_PEER_VM_VERSION;
  req.write = 1;
  req.iov_count = 1;
  req.data_len = (uint32_t)len;
  req.iov[0] = (struct eom_peer_vm_iov){addr, len};
  if (write_all(fd, &req, sizeof(req)) || write_all(fd, src, len))
    return -EPIPE;
  int32_t status = 0;
  if (read_exact(fd, &status, sizeof(status)))
    return -EPROTO;
  return status ? status : (long)len;
}

long eom_peer_proc_arg(int fd, uint32_t kind, uint32_t arg, char **out,
                       size_t *out_len) {
  if (fd < 0 || !out || !out_len)
    return -EINVAL;
  struct eom_peer_vm_req req;
  memset(&req, 0, sizeof(req));
  req.magic = EOM_PEER_VM_MAGIC;
  req.version = EOM_PEER_VM_VERSION;
  req.kind = kind;
  req.write = arg; /* request argument for proc kinds */
  if (write_all(fd, &req, sizeof(req)))
    return -EPIPE;
  int32_t status = 0;
  if (read_exact(fd, &status, sizeof(status)))
    return -EPROTO;
  if (status)
    return status;
  uint32_t len = 0;
  if (read_exact(fd, &len, sizeof(len)))
    return -EPROTO;
  if (len > EOM_PEER_MAPS_MAX)
    return -E2BIG;
  char *buf = malloc((size_t)len + 1);
  if (!buf)
    return -ENOMEM;
  if (read_exact(fd, buf, len)) {
    free(buf);
    return -EPROTO;
  }
  buf[len] = 0;
  *out = buf;
  *out_len = len;
  return (long)len;
}
long eom_peer_proc(int fd, uint32_t kind, char **out, size_t *out_len) {
  return eom_peer_proc_arg(fd, kind, 0, out, out_len);
}
long eom_peer_maps(int fd, char **out, size_t *out_len) {
  return eom_peer_proc(fd, EOM_PEER_KIND_MAPS, out, out_len);
}

void eom_peer_close(int fd) {
  if (fd < 0)
    return;
  for (int i = 0; i < PEER_LISTEN_MAX; i++)
    if (g_listeners[i].fd == fd) {
      unlink(g_listeners[i].path);
      g_listeners[i].fd = 0;
    }
  close(fd);
}
