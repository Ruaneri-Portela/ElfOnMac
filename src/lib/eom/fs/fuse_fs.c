#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "eom/fuse_fs.h"
#include "eom/guest_iov.h"
#include "eom/guest_fcntl.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern uint32_t eom_guest_euid(void);
extern uint32_t eom_guest_egid(void);
extern __thread int g_guest_tid;

#define FUSE_MAX_PACKET (128u * 1024u)
#define FUSE_MAX_COMPONENTS 256
#define FUSE_MAX_MOUNTS 32
#define FUSE_DONT_MASK (1u << 6)
#define FUSE_SETXATTR_EXT (1u << 29)
#define FUSE_POSIX_LOCKS (1u << 1)
#define FUSE_LK_FLOCK (1u << 0)
#define FUSE_FLOCK_LOCKS (1u << 10)
#define FUSE_RELEASE_FLOCK_UNLOCK (1u << 1)
#define FUSE_O_NOFOLLOW 0x20000
#define FUSE_O_APPEND 0x400

enum {
  FUSE_LOOKUP = 1,
  FUSE_FORGET = 2,
  FUSE_GETATTR = 3,
  FUSE_SETATTR = 4,
  FUSE_READLINK = 5,
  FUSE_SYMLINK = 6,
  FUSE_MKDIR = 9,
  FUSE_MKNOD = 8,
  FUSE_UNLINK = 10,
  FUSE_RMDIR = 11,
  FUSE_RENAME = 12,
  FUSE_LINK = 13,
  FUSE_OPEN = 14,
  FUSE_READ = 15,
  FUSE_WRITE = 16,
  FUSE_STATFS = 17,
  FUSE_FSYNC = 20,
  FUSE_FLUSH = 25,
  FUSE_RELEASE = 18,
  FUSE_INIT = 26,
  FUSE_OPENDIR = 27,
  FUSE_READDIR = 28,
  FUSE_RELEASEDIR = 29,
  FUSE_FSYNCDIR = 30,
  FUSE_ACCESS = 34,
  FUSE_CREATE = 35,
  FUSE_GETLK = 31,
  FUSE_SETLK = 32,
  FUSE_SETLKW = 33,
  FUSE_SETXATTR = 21,
  FUSE_GETXATTR = 22,
  FUSE_LISTXATTR = 23,
  FUSE_REMOVEXATTR = 24,
  FUSE_FALLOCATE = 43,
  FUSE_RENAME2 = 45,
  FUSE_LSEEK = 46,
  FUSE_SEEK_DATA = 3,
  FUSE_SEEK_HOLE = 4
};

typedef struct {
  uint32_t len, opcode;
  uint64_t unique, nodeid;
  uint32_t uid, gid, pid;
  uint32_t padding;
} fuse_in_header;

typedef struct {
  uint32_t len;
  int32_t error;
  uint64_t unique;
} fuse_out_header;

typedef struct fuse_request {
  uint64_t unique;
  size_t reply_len;
  unsigned char *reply;
  int done;
  pthread_cond_t cv;
  struct fuse_request *next;
} fuse_request;

typedef struct fuse_session {
  int endpoint, peer;
  unsigned fd_refs, handle_refs;
  int mounted, readonly, init_state, dead, dont_mask;
  _Atomic int access_unsupported;
  uint32_t minor, init_flags;
  char target[4096];
  pthread_mutex_t lock;
  pthread_mutex_t append_lock;
  pthread_cond_t init_cv;
  fuse_request *requests;
} fuse_session;

typedef struct fuse_handle {
  fuse_session *session;
  char path[4096];
  uint64_t nodeid, fh;
  uint64_t nodes[FUSE_MAX_COMPONENTS];
  size_t node_count;
  off_t offset;
  int flags, directory;
  int flock_used;
  uint64_t lock_owner;
  unsigned refs;
  pthread_mutex_t lock;
  struct fuse_handle *next;
} fuse_handle;

typedef struct fuse_fd {
  int fd;
  fuse_session *session;
  fuse_handle *handle;
  struct fuse_fd *next;
} fuse_fd;

typedef struct fuse_mount {
  fuse_session *session;
  char target[4096];
} fuse_mount;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static fuse_fd *g_fds;
static fuse_mount g_mounts[FUSE_MAX_MOUNTS];
static char g_cwd[4096] = "/";
static _Atomic unsigned g_guest_umask = 0022;
static _Atomic uint64_t g_unique = 1;
static _Atomic uint64_t g_lock_owner = 1;

static uint32_t guest_pid(void) {
  int tid = g_guest_tid;
  return (uint32_t)(tid ? tid : getpid());
}

typedef struct {
  uint64_t ino, size, blocks, atime, mtime, ctime;
  uint32_t atimensec, mtimensec, ctimensec;
  uint32_t mode, nlink, uid, gid, rdev, blksize, flags;
} fuse_attr;

typedef struct {
  uint64_t nodeid, generation, entry_valid;
  uint64_t attr_valid;
  uint32_t entry_valid_nsec, attr_valid_nsec;
  fuse_attr attr;
} fuse_entry_out;

typedef struct {
  uint64_t attr_valid;
  uint32_t attr_valid_nsec, dummy;
  fuse_attr attr;
} fuse_attr_out;

typedef struct {
  uint32_t major, minor, max_readahead, flags;
} fuse_init_in;

typedef struct {
  uint32_t major, minor, max_readahead, flags;
  uint16_t max_background, congestion_threshold;
  uint32_t max_write, time_gran;
  uint16_t max_pages, map_alignment;
  uint32_t flags2, unused[7];
} fuse_init_out;

typedef struct {
  uint32_t getattr_flags, dummy;
  uint64_t fh;
} fuse_getattr_in;

typedef struct {
  uint32_t valid, padding;
  uint64_t fh, size, lock_owner, atime, mtime, ctime;
  uint32_t atimensec, mtimensec, ctimensec, mode, unused4, uid, gid, unused5;
} fuse_setattr_in;

typedef struct {
  uint32_t flags, open_flags;
} fuse_open_in;

typedef struct {
  uint32_t flags, mode, umask, open_flags;
} fuse_create_in;

typedef struct {
  uint32_t mask, padding;
} fuse_access_in;

typedef struct {
  uint32_t mode, umask;
} fuse_mkdir_in;

typedef struct {
  uint32_t mode, rdev, umask, padding;
} fuse_mknod_in;

typedef struct {
  uint64_t newdir;
} fuse_rename_in;

typedef struct {
  uint64_t newdir;
  uint32_t flags, padding;
} fuse_rename2_in;

typedef struct {
  uint64_t oldnodeid;
} fuse_link_in;

typedef struct {
  uint64_t fh;
  uint32_t open_flags, padding;
} fuse_open_out;

typedef struct {
  uint64_t fh, offset;
  uint32_t size, read_flags;
  uint64_t lock_owner;
  uint32_t flags, padding;
} fuse_read_in;

typedef struct {
  uint64_t fh, offset;
  uint32_t size, write_flags;
  uint64_t lock_owner;
  uint32_t flags, padding;
} fuse_write_in;

typedef struct {
  uint32_t size, padding;
} fuse_write_out;

typedef struct {
  uint64_t fh, offset, length;
  uint32_t mode, padding;
} fuse_fallocate_in;

typedef struct {
  uint64_t fh, offset;
  uint32_t whence, padding;
} fuse_lseek_in;

typedef struct {
  uint64_t start, end;
  uint32_t type, pid;
} fuse_file_lock;

typedef struct {
  uint64_t fh, owner;
  fuse_file_lock lk;
  uint32_t lk_flags, padding;
} fuse_lk_in;

typedef struct {
  fuse_file_lock lk;
} fuse_lk_out;

typedef struct {
  uint64_t offset;
} fuse_lseek_out;

typedef struct {
  uint32_t size, padding;
} fuse_getxattr_in;

typedef struct {
  uint32_t size, padding;
} fuse_getxattr_out;

typedef struct {
  uint32_t size, flags;
} fuse_setxattr_in_legacy;

typedef struct {
  uint32_t size, flags, setxattr_flags, padding;
} fuse_setxattr_in;

typedef struct {
  uint64_t blocks, bfree, bavail, files, ffree;
  uint32_t bsize, namelen, frsize, padding, spare[6];
} fuse_kstatfs;

typedef struct {
  unsigned long f_type, f_bsize;
  unsigned long f_blocks, f_bfree, f_bavail, f_files, f_ffree;
  int f_fsid[2];
  unsigned long f_namelen, f_frsize, f_flags, f_spare[4];
} fuse_linux_statfs;

typedef struct {
  uint64_t nlookup;
} fuse_forget_in;

typedef struct {
  uint64_t fh;
  uint32_t flags, release_flags;
  uint64_t lock_owner;
} fuse_release_in;

typedef struct {
  uint64_t fh;
  uint32_t fsync_flags, padding;
} fuse_fsync_in;

typedef struct {
  uint64_t fh, lock_owner;
  uint32_t flush_flags, padding;
} fuse_flush_in;

typedef struct {
  uint64_t ino, off;
  uint32_t namelen, type;
} fuse_dirent;

static int getattr_node(fuse_session *s, uint64_t nodeid, uint64_t fh,
                        fuse_attr *attr);

struct linux_dirent64 {
  uint64_t ino;
  int64_t off;
  uint16_t reclen;
  uint8_t type;
  char name[];
};

static int copy_string(char *out, size_t cap, const char *in) {
  size_t n = in ? strlen(in) : 0;
  if (!in || !n || n >= cap) {
    errno = in ? ENAMETOOLONG : EFAULT;
    return -1;
  }
  memcpy(out, in, n + 1);
  return 0;
}

static int normalize_path(const char *path, char *out, size_t cap) {
  if (!path || path[0] != '/') {
    errno = EINVAL;
    return -1;
  }
  char input[4096], result[4096] = "/";
  if (copy_string(input, sizeof(input), path))
    return -1;
  char *save = NULL;
  for (char *p = strtok_r(input, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
    if (!strcmp(p, "."))
      continue;
    if (!strcmp(p, "..")) {
      char *slash = strrchr(result, '/');
      if (slash && slash != result)
        *slash = 0;
      else
        result[1] = 0;
      continue;
    }
    size_t n = strlen(result), k = strlen(p);
    if (n + k + 2 > sizeof(result)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (n > 1)
      result[n++] = '/';
    memcpy(result + n, p, k + 1);
  }
  return copy_string(out, cap, result);
}

static fuse_fd *fd_find_locked(int fd) {
  for (fuse_fd *p = g_fds; p; p = p->next)
    if (p->fd == fd)
      return p;
  return NULL;
}

static int fd_add(int fd, fuse_session *session, fuse_handle *handle) {
  fuse_fd *entry = calloc(1, sizeof(*entry));
  if (!entry) {
    errno = ENOMEM;
    return -1;
  }
  entry->fd = fd;
  entry->session = session;
  entry->handle = handle;
  pthread_mutex_lock(&g_lock);
  entry->next = g_fds;
  g_fds = entry;
  if (session)
    session->fd_refs++;
  if (handle) {
    handle->refs++;
    handle->session->handle_refs += handle->refs == 1;
  }
  pthread_mutex_unlock(&g_lock);
  return 0;
}

static void session_destroy_if_unused(fuse_session *s) {
  if (s->mounted || s->fd_refs || s->handle_refs)
    return;
  close(s->peer);
  pthread_mutex_destroy(&s->append_lock);
  pthread_mutex_destroy(&s->lock);
  pthread_cond_destroy(&s->init_cv);
  free(s);
}

int eom_fuse_open_device(int flags) {
  if ((flags & 3) != 2) {
    errno = EINVAL;
    return -1;
  }
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair))
    return -1;
#ifdef SO_NOSIGPIPE
  int no_sigpipe = 1;
  for (int i = 0; i < 2; i++)
    if (setsockopt(pair[i], SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                   sizeof(no_sigpipe))) {
      int saved_errno = errno;
      close(pair[0]);
      close(pair[1]);
      errno = saved_errno;
      return -1;
    }
#endif
  int cloexec = (flags & 0x80000) != 0;
  for (int i = 0; i < 2; i++) {
    int fdflags = fcntl(pair[i], F_GETFD);
    int status = fcntl(pair[i], F_GETFL);
    if (fdflags >= 0)
      (void)fcntl(pair[i], F_SETFD, cloexec ? fdflags | FD_CLOEXEC : fdflags & ~FD_CLOEXEC);
    if (status >= 0)
      (void)fcntl(pair[i], F_SETFL, (flags & 0x800) ? status | O_NONBLOCK : status & ~O_NONBLOCK);
  }
  fuse_session *s = calloc(1, sizeof(*s));
  if (!s) {
    close(pair[0]);
    close(pair[1]);
    errno = ENOMEM;
    return -1;
  }
  s->endpoint = pair[0];
  s->peer = pair[1];
  pthread_mutex_init(&s->lock, NULL);
  pthread_mutex_init(&s->append_lock, NULL);
  pthread_cond_init(&s->init_cv, NULL);
  if (fd_add(pair[0], s, NULL)) {
    close(pair[0]);
    close(pair[1]);
    pthread_cond_destroy(&s->init_cv);
    pthread_mutex_destroy(&s->append_lock);
    pthread_mutex_destroy(&s->lock);
    free(s);
    return -1;
  }
  return pair[0];
}

int eom_fuse_is_device_fd(int fd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd *e = fd_find_locked(fd);
  int yes = e && e->session;
  pthread_mutex_unlock(&g_lock);
  return yes;
}

int eom_fuse_is_file_fd(int fd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd *e = fd_find_locked(fd);
  int yes = e && e->handle;
  pthread_mutex_unlock(&g_lock);
  return yes;
}

static fuse_session *session_for_fd(int fd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd *e = fd_find_locked(fd);
  fuse_session *s = e ? e->session : NULL;
  pthread_mutex_unlock(&g_lock);
  return s;
}

static int session_is_dead(fuse_session *s) {
  pthread_mutex_lock(&s->lock);
  int dead = s->dead;
  pthread_mutex_unlock(&s->lock);
  return dead;
}

static fuse_handle *handle_for_fd(int fd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd *e = fd_find_locked(fd);
  fuse_handle *h = e ? e->handle : NULL;
  pthread_mutex_unlock(&g_lock);
  return h;
}

static int fuse_write_reply(fuse_session *s, const void *buf, size_t count) {
  if (count < sizeof(fuse_out_header)) {
    errno = EINVAL;
    return -1;
  }
  const fuse_out_header *out = buf;
  if (out->len != count || out->len > FUSE_MAX_PACKET ||
      out->error > 0 || out->error < -4095) {
    errno = EINVAL;
    return -1;
  }
  pthread_mutex_lock(&s->lock);
  fuse_request *r;
  for (r = s->requests; r && r->unique != out->unique; r = r->next)
    ;
  if (!r) {
    pthread_mutex_unlock(&s->lock);
    errno = EINVAL;
    return -1;
  }
  if (count > r->reply_len) {
    pthread_mutex_unlock(&s->lock);
    errno = EINVAL;
    return -1;
  }
  memcpy(r->reply, buf, count);
  r->reply_len = count;
  r->done = 1;
  pthread_cond_signal(&r->cv);
  pthread_mutex_unlock(&s->lock);
  return (int)count;
}

long eom_fuse_device_write(int fd, const void *buf, size_t count) {
  fuse_session *s = session_for_fd(fd);
  if (!s)
    return EOM_FUSE_NOT_HANDLED;
  if (!buf && count) {
    errno = EFAULT;
    return -1;
  }
  return fuse_write_reply(s, buf, count);
}

static int fuse_call_raw(fuse_session *s, uint32_t opcode, uint64_t nodeid,
                         const void *payload, size_t payload_len,
                         uint32_t uid, uint32_t gid, void *reply,
                         size_t reply_cap, size_t *reply_len) {
  if (sizeof(fuse_in_header) + payload_len > FUSE_MAX_PACKET) {
    errno = E2BIG;
    return -1;
  }
  unsigned char packet[FUSE_MAX_PACKET];
  fuse_request req = {0};
  req.reply = reply;
  req.reply_len = reply_cap;
  pthread_cond_init(&req.cv, NULL);
  fuse_in_header h = {
      .len = (uint32_t)(sizeof(h) + payload_len),
      .opcode = opcode,
      .nodeid = nodeid,
      .uid = uid,
      .gid = gid,
      .pid = guest_pid(),
  };
  pthread_mutex_lock(&s->lock);
  if (s->dead) {
    pthread_mutex_unlock(&s->lock);
    pthread_cond_destroy(&req.cv);
    errno = ENODEV;
    return -1;
  }
  h.unique = atomic_fetch_add(&g_unique, 1);
  req.unique = h.unique;
  req.next = s->requests;
  s->requests = &req;
  pthread_mutex_unlock(&s->lock);
  memcpy(packet, &h, sizeof(h));
  if (payload_len)
    memcpy(packet + sizeof(h), payload, payload_len);
  ssize_t sent;
  do {
    sent = send(s->peer, packet, h.len,
#ifdef MSG_NOSIGNAL
                MSG_NOSIGNAL
#else
                0
#endif
    );
  } while (sent < 0 && errno == EINTR);
  if (sent != (ssize_t)h.len) {
    int e = sent < 0 ? errno : EIO;
    pthread_mutex_lock(&s->lock);
    fuse_request **p = &s->requests;
    while (*p && *p != &req)
      p = &(*p)->next;
    if (*p)
      *p = req.next;
    pthread_mutex_unlock(&s->lock);
    pthread_cond_destroy(&req.cv);
    errno = e;
    return -1;
  }
  pthread_mutex_lock(&s->lock);
  while (!req.done)
    pthread_cond_wait(&req.cv, &s->lock);
  fuse_request **p = &s->requests;
  while (*p && *p != &req)
    p = &(*p)->next;
  if (*p)
    *p = req.next;
  size_t n = req.reply_len;
  pthread_mutex_unlock(&s->lock);
  pthread_cond_destroy(&req.cv);
  if (n < sizeof(fuse_out_header)) {
    errno = EIO;
    return -1;
  }
  fuse_out_header out;
  memcpy(&out, reply, sizeof(out));
  if (out.len != n) {
    errno = EIO;
    return -1;
  }
  if (reply_len)
    *reply_len = n - sizeof(out);
  if (out.error) {
    errno = (int)-out.error;
    return -1;
  }
  memmove(reply, (unsigned char *)reply + sizeof(out), n - sizeof(out));
  return 0;
}

static int fuse_ready(fuse_session *s) {
  pthread_mutex_lock(&s->lock);
  while (s->init_state == 1)
    pthread_cond_wait(&s->init_cv, &s->lock);
  if (s->init_state == 2) {
    pthread_mutex_unlock(&s->lock);
    return 0;
  }
  if (s->init_state < 0) {
    pthread_mutex_unlock(&s->lock);
    errno = EPROTO;
    return -1;
  }
  s->init_state = 1;
  pthread_mutex_unlock(&s->lock);

  fuse_init_in in = {.major = 7,
                     .minor = 38,
                     .max_readahead = FUSE_MAX_PACKET,
                     .flags = FUSE_POSIX_LOCKS | FUSE_DONT_MASK |
                              FUSE_FLOCK_LOCKS | FUSE_SETXATTR_EXT};
  unsigned char raw[sizeof(fuse_out_header) + sizeof(fuse_init_out)] = {0};
  size_t len = 0;
  uint32_t minor = 0;
  uint32_t init_flags = 0;
  int dont_mask = 0;
  int rc = fuse_call_raw(s, FUSE_INIT, 0, &in, sizeof(in), eom_guest_euid(),
                         eom_guest_egid(), raw, sizeof(raw), &len);
  if (!rc) {
    if (len < 8) {
      errno = EPROTO;
      rc = -1;
    } else {
      fuse_init_out out = {0};
      memcpy(&out, raw, len < sizeof(out) ? len : sizeof(out));
      if (out.major != 7 || out.minor < 6) {
        errno = EPROTONOSUPPORT;
        rc = -1;
      } else {
        minor = out.minor < in.minor ? out.minor : in.minor;
        init_flags = out.flags & in.flags;
        if (minor < 7)
          init_flags &= ~FUSE_POSIX_LOCKS;
        if (minor < 12)
          init_flags &= ~FUSE_DONT_MASK;
        if (minor < 17)
          init_flags &= ~FUSE_FLOCK_LOCKS;
        if (minor < 33)
          init_flags &= ~FUSE_SETXATTR_EXT;
        dont_mask = !!(init_flags & FUSE_DONT_MASK);
      }
    }
  }
  pthread_mutex_lock(&s->lock);
  if (!rc) {
    s->minor = minor;
    s->init_flags = init_flags;
    s->dont_mask = dont_mask;
  }
  s->init_state = rc ? -1 : 2;
  pthread_cond_broadcast(&s->init_cv);
  pthread_mutex_unlock(&s->lock);
  return rc;
}

static int fuse_call_as(fuse_session *s, uint32_t opcode, uint64_t nodeid,
                        const void *payload, size_t payload_len, uint32_t uid,
                        uint32_t gid, void *reply, size_t reply_cap,
                        size_t *reply_len) {
  if (opcode != FUSE_INIT && fuse_ready(s))
    return -1;
  unsigned char raw[FUSE_MAX_PACKET];
  size_t len = 0;
  if (fuse_call_raw(s, opcode, nodeid, payload, payload_len, uid, gid, raw,
                    sizeof(raw), &len))
    return -1;
  if (len > reply_cap) {
    errno = EOVERFLOW;
    return -1;
  }
  if (len && reply)
    memcpy(reply, raw, len);
  if (reply_len)
    *reply_len = len;
  return 0;
}

static int fuse_call(fuse_session *s, uint32_t opcode, uint64_t nodeid,
                     const void *payload, size_t payload_len, void *reply,
                     size_t reply_cap, size_t *reply_len) {
  return fuse_call_as(s, opcode, nodeid, payload, payload_len,
                      eom_guest_euid(), eom_guest_egid(), reply, reply_cap,
                      reply_len);
}

static int fuse_forget(fuse_session *s, uint64_t nodeid) {
  fuse_in_header h = {
      .len = sizeof(h) + sizeof(fuse_forget_in),
      .opcode = FUSE_FORGET,
      .unique = atomic_fetch_add(&g_unique, 1),
      .nodeid = nodeid,
      .uid = eom_guest_euid(),
      .gid = eom_guest_egid(),
      .pid = guest_pid(),
  };
  fuse_forget_in in = {.nlookup = 1};
  unsigned char packet[sizeof(h) + sizeof(in)];
  memcpy(packet, &h, sizeof(h));
  memcpy(packet + sizeof(h), &in, sizeof(in));
  ssize_t n = send(s->peer, packet, sizeof(packet), 0);
  return n == (ssize_t)sizeof(packet) ? 0 : -1;
}

static int mount_index(const char *path) {
  if (!path)
    return -1;
  char normalized[4096];
  if (normalize_path(path, normalized, sizeof(normalized)))
    return -1;
  int found = -1;
  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < FUSE_MAX_MOUNTS; i++) {
    size_t n = strlen(g_mounts[i].target);
    if (n && !strncmp(normalized, g_mounts[i].target, n) &&
        (normalized[n] == 0 || (n == 1 && g_mounts[i].target[0] == '/') ||
         normalized[n] == '/')) {
      if (found < 0 || n > strlen(g_mounts[found].target))
        found = i;
    }
  }
  pthread_mutex_unlock(&g_lock);
  return found;
}

int eom_fuse_path_mounted(const char *path) { return mount_index(path) >= 0; }

int eom_fuse_resolve_path(int dirfd, const char *path, char *out, size_t cap) {
  if (!path || !out || !cap) {
    errno = EFAULT;
    return -1;
  }
  char base[4096], joined[8192];
  if (path[0] == '/') {
    if (copy_string(base, sizeof(base), path))
      return -1;
  } else {
    fuse_handle *h = dirfd >= 0 ? handle_for_fd(dirfd) : NULL;
    if (h) {
      if (!h->directory) {
        errno = ENOTDIR;
        return -1;
      }
      if (eom_fuse_fd_path(dirfd, base, sizeof(base)))
        return -1;
    } else {
      pthread_mutex_lock(&g_lock);
      if (dirfd != -100) {
        pthread_mutex_unlock(&g_lock);
        return 0;
      }
      strcpy(base, g_cwd);
      pthread_mutex_unlock(&g_lock);
      if (mount_index(base) < 0)
        return 0;
    }
    if (snprintf(joined, sizeof(joined), "%s/%s", base, path) >= (int)sizeof(joined)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (copy_string(base, sizeof(base), joined))
      return -1;
  }
  if (normalize_path(base, out, cap))
    return -1;
  return mount_index(out) >= 0 ? 1 : 0;
}

static int parse_fd_option(const char *options, int *out_fd) {
  if (!options) {
    errno = EINVAL;
    return -1;
  }
  char copy[1024];
  if (strlen(options) >= sizeof(copy)) {
    errno = E2BIG;
    return -1;
  }
  strcpy(copy, options);
  int found_fd = 0;
  char *save = NULL;
  for (char *p = strtok_r(copy, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
    if (!strncmp(p, "fd=", 3)) {
      char *end;
      long fd = strtol(p + 3, &end, 10);
      if (end == p + 3 || *end || fd < 0 || fd > INT32_MAX || found_fd) {
        errno = EINVAL;
        return -1;
      }
      *out_fd = (int)fd;
      found_fd = 1;
    } else if (strncmp(p, "rootmode=", 9) && strncmp(p, "user_id=", 8) &&
               strncmp(p, "group_id=", 9)) {
      errno = EOPNOTSUPP;
      return -1;
    }
  }
  if (!found_fd) {
    errno = EINVAL;
    return -1;
  }
  return 0;
}

int eom_fuse_mount(int fd, const char *target, const char *type,
                   unsigned long flags, const char *options) {
  if (!type || (strcmp(type, "fuse") && strncmp(type, "fuse.", 5))) {
    errno = ENODEV;
    return -1;
  }
  if (flags & ~((unsigned long)1 | 2 | 4)) {
    errno = EOPNOTSUPP;
    return -1;
  }
  int option_fd = -1;
  if (parse_fd_option(options, &option_fd))
    return -1;
  if (fd < 0)
    fd = option_fd;
  if (option_fd != fd) {
    errno = EINVAL;
    return -1;
  }
  char norm[4096];
  if (normalize_path(target, norm, sizeof(norm)))
    return -1;
  pthread_mutex_lock(&g_lock);
  fuse_fd *entry = fd_find_locked(fd);
  fuse_session *s = entry ? entry->session : NULL;
  if (!s || s->mounted) {
    pthread_mutex_unlock(&g_lock);
    errno = s ? EBUSY : EBADF;
    return -1;
  }
  int slot = -1;
  for (int i = 0; i < FUSE_MAX_MOUNTS; i++) {
    if (g_mounts[i].target[0] && !strcmp(g_mounts[i].target, norm)) {
      pthread_mutex_unlock(&g_lock);
      errno = EBUSY;
      return -1;
    }
    if (!g_mounts[i].target[0] && slot < 0)
      slot = i;
  }
  if (slot < 0) {
    pthread_mutex_unlock(&g_lock);
    errno = ENOSPC;
    return -1;
  }
  strcpy(g_mounts[slot].target, norm);
  g_mounts[slot].session = s;
  s->mounted = 1;
  s->readonly = !!(flags & 1);
  strcpy(s->target, norm);
  pthread_mutex_unlock(&g_lock);
  return 0;
}

int eom_fuse_unmount(const char *target, int flags) {
  if (flags) {
    errno = EOPNOTSUPP;
    return -1;
  }
  char norm[4096];
  if (normalize_path(target, norm, sizeof(norm)))
    return -1;
  pthread_mutex_lock(&g_lock);
  int slot = -1;
  for (int i = 0; i < FUSE_MAX_MOUNTS; i++)
    if (g_mounts[i].target[0] && !strcmp(g_mounts[i].target, norm)) {
      slot = i;
      break;
    }
  if (slot < 0) {
    pthread_mutex_unlock(&g_lock);
    errno = EINVAL;
    return -1;
  }
  fuse_session *s = g_mounts[slot].session;
  memset(&g_mounts[slot], 0, sizeof(g_mounts[slot]));
  s->mounted = 0;
  session_destroy_if_unused(s);
  pthread_mutex_unlock(&g_lock);
  return 0;
}

int eom_fuse_setcwd_path(const char *path);
void eom_fuse_setcwd(const char *path) {
  if (!path || path[0] != '/')
    return;
  char norm[4096];
  if (!normalize_path(path, norm, sizeof(norm))) {
    pthread_mutex_lock(&g_lock);
    strcpy(g_cwd, norm);
    pthread_mutex_unlock(&g_lock);
  }
}

void eom_fuse_set_umask(unsigned mask) {
  atomic_store(&g_guest_umask, mask & 0777);
}

int eom_fuse_fd_path(int fd, char *out, size_t cap) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h || !out || !cap) {
    errno = h ? EFAULT : EBADF;
    return -1;
  }
  size_t n = strlen(h->path);
  if (n >= cap) {
    errno = ENAMETOOLONG;
    return -1;
  }
  memcpy(out, h->path, n + 1);
  return 0;
}

typedef struct {
  fuse_session *session;
  char path[4096];
  uint64_t nodes[FUSE_MAX_COMPONENTS];
  size_t node_count;
  uint64_t nodeid;
  uint32_t mode;
} resolved;

static void forget_resolved(resolved *r);
static int fd_add(int fd, fuse_session *session, fuse_handle *handle);

static int readlink_node(fuse_session *session, uint64_t nodeid, char *target,
                         size_t cap) {
  unsigned char reply[FUSE_MAX_PACKET];
  size_t reply_len = 0;
  if (fuse_call(session, FUSE_READLINK, nodeid, NULL, 0, reply, sizeof(reply),
                &reply_len))
    return -1;
  if (!reply_len) {
    errno = ENOENT;
    return -1;
  }
  if (reply_len >= cap) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (memchr(reply, 0, reply_len)) {
    errno = EPROTO;
    return -1;
  }
  memcpy(target, reply, reply_len);
  target[reply_len] = 0;
  return 0;
}

static int resolve_path_mode(const char *path, resolved *r, int follow_final) {
  char walk_path[4096], original_path[4096];
  if (normalize_path(path, walk_path, sizeof(walk_path)) ||
      copy_string(original_path, sizeof(original_path), walk_path))
    return -1;
  int mi = mount_index(walk_path);
  if (mi < 0)
    return EOM_FUSE_NOT_HANDLED;
  pthread_mutex_lock(&g_lock);
  fuse_mount m = g_mounts[mi];
  pthread_mutex_unlock(&g_lock);
  r->session = m.session;
  strcpy(r->path, original_path);
  unsigned symlink_count = 0;

restart:
  r->nodeid = 1;
  r->node_count = 0;
  r->mode = 0;
  const char *rel = walk_path + strlen(m.target);
  while (*rel == '/')
    rel++;
  while (*rel) {
    const char *slash = strchr(rel, '/');
    size_t len = slash ? (size_t)(slash - rel) : strlen(rel);
    if (!len || len > 255 || r->node_count == FUSE_MAX_COMPONENTS) {
      forget_resolved(r);
      errno = ENAMETOOLONG;
      return -1;
    }
    char name[256];
    memcpy(name, rel, len);
    name[len] = 0;
    unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_entry_out)];
    size_t reply_len = 0;
    if (fuse_call(r->session, FUSE_LOOKUP, r->nodeid, name, len + 1, reply,
                  sizeof(reply), &reply_len)) {
      int saved_errno = errno;
      forget_resolved(r);
      errno = saved_errno;
      return -1;
    }
    if (reply_len < sizeof(fuse_entry_out)) {
      forget_resolved(r);
      errno = EPROTO;
      return -1;
    }
    fuse_entry_out entry;
    memcpy(&entry, reply, sizeof(entry));
    if (!entry.nodeid) {
      forget_resolved(r);
      errno = EPROTO;
      return -1;
    }
    int is_final = !slash;
    if (S_ISLNK(entry.attr.mode) && (!is_final || follow_final)) {
      if (symlink_count >= 40) {
        forget_resolved(r);
        errno = ELOOP;
        return -1;
      }
      r->nodes[r->node_count++] = entry.nodeid;
      char target[4096];
      if (readlink_node(r->session, entry.nodeid, target, sizeof(target))) {
        int saved_errno = errno;
        forget_resolved(r);
        errno = saved_errno;
        return -1;
      }
      if (!*target) {
        forget_resolved(r);
        errno = ENOENT;
        return -1;
      }
      const char *suffix = slash ? slash + 1 : "";
      size_t component_offset = (size_t)(rel - walk_path);
      size_t parent_len = component_offset ? component_offset - 1 : 0;
      char parent[4096];
      if (parent_len >= sizeof(parent)) {
        forget_resolved(r);
        errno = ENAMETOOLONG;
        return -1;
      }
      memcpy(parent, walk_path, parent_len);
      parent[parent_len] = 0;

      char combined[3 * 4096];
      int combined_len;
      if (target[0] == '/') {
        combined_len = snprintf(combined, sizeof(combined), "%s/%s", target,
                                suffix);
      } else {
        combined_len = snprintf(combined, sizeof(combined), "%s/%s/%s", parent,
                                target, suffix);
      }
      if (combined_len < 0 || (size_t)combined_len >= sizeof(combined)) {
        forget_resolved(r);
        errno = ENAMETOOLONG;
        return -1;
      }
      char normalized[4096];
      if (normalize_path(combined, normalized, sizeof(normalized))) {
        int saved_errno = errno;
        forget_resolved(r);
        errno = saved_errno;
        return -1;
      }
      if (mount_index(normalized) != mi) {
        forget_resolved(r);
        errno = EXDEV;
        return -1;
      }
      forget_resolved(r);
      symlink_count++;
      strcpy(walk_path, normalized);
      goto restart;
    }
    r->nodeid = entry.nodeid;
    r->mode = entry.attr.mode;
    r->nodes[r->node_count++] = entry.nodeid;
    rel = slash ? slash + 1 : rel + len;
  }
  if (!r->node_count) {
    fuse_attr attr;
    if (getattr_node(r->session, 1, 0, &attr))
      return -1;
    r->mode = attr.mode;
  }
  return 0;
}

static int resolve_path(const char *path, resolved *r) {
  return resolve_path_mode(path, r, 1);
}

static int resolve_path_nofollow(const char *path, resolved *r) {
  return resolve_path_mode(path, r, 0);
}

static void forget_resolved(resolved *r) {
  for (size_t i = r->node_count; i; i--)
    (void)fuse_forget(r->session, r->nodes[i - 1]);
  r->node_count = 0;
}

static int resolve_parent(const char *path, resolved *parent, char name[256],
                          char normalized[4096]) {
  if (normalize_path(path, normalized, 4096))
    return -1;
  int mi = mount_index(normalized);
  if (mi < 0)
    return EOM_FUSE_NOT_HANDLED;

  pthread_mutex_lock(&g_lock);
  char target[4096];
  strcpy(target, g_mounts[mi].target);
  pthread_mutex_unlock(&g_lock);

  size_t target_len = strlen(target);
  const char *relative = normalized + target_len;
  while (*relative == '/')
    relative++;
  if (!*relative) {
    errno = EISDIR;
    return -1;
  }
  const char *last_slash = strrchr(relative, '/');
  const char *base = last_slash ? last_slash + 1 : relative;
  size_t name_len = strlen(base);
  if (!name_len || name_len > 255) {
    errno = ENAMETOOLONG;
    return -1;
  }
  memcpy(name, base, name_len + 1);

  char parent_path[4096];
  if (last_slash) {
    size_t parent_len = (size_t)(last_slash - relative);
    if (snprintf(parent_path, sizeof(parent_path), "%s/%.*s", target,
                 (int)parent_len, relative) >= (int)sizeof(parent_path)) {
      errno = ENAMETOOLONG;
      return -1;
    }
  } else {
    strcpy(parent_path, target);
  }
  if (mount_index(parent_path) != mi) {
    errno = EXDEV;
    return -1;
  }
  int rc = resolve_path(parent_path, parent);
  if (rc)
    return rc;
  if (!S_ISDIR(parent->mode)) {
    forget_resolved(parent);
    errno = ENOTDIR;
    return -1;
  }
  return 0;
}

static int lookup_child(resolved *parent, const char *name,
                        fuse_entry_out *entry) {
  if (parent->node_count == FUSE_MAX_COMPONENTS) {
    errno = ENAMETOOLONG;
    return -1;
  }
  unsigned char reply[sizeof(fuse_out_header) + sizeof(*entry)];
  size_t reply_len = 0;
  if (fuse_call(parent->session, FUSE_LOOKUP, parent->nodeid, name,
                strlen(name) + 1, reply, sizeof(reply), &reply_len))
    return -1;
  if (reply_len < sizeof(*entry)) {
    errno = EPROTO;
    return -1;
  }
  memcpy(entry, reply, sizeof(*entry));
  if (!entry->nodeid) {
    errno = EPROTO;
    return -1;
  }
  parent->nodeid = entry->nodeid;
  parent->mode = entry->attr.mode;
  parent->nodes[parent->node_count++] = entry->nodeid;
  return 0;
}

static void release_open_handle(fuse_session *session, uint32_t opcode,
                                uint64_t nodeid, uint64_t fh) {
  fuse_release_in in = {.fh = fh, .lock_owner = fh};
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  (void)fuse_call(session, opcode, nodeid, &in, sizeof(in), reply,
                  sizeof(reply), &reply_len);
}

static long make_open_fd(resolved *r, int flags, uint32_t opcode,
                         const fuse_open_out *opened) {
  int hostfd = open("/dev/null", O_RDWR);
  if (hostfd < 0) {
    int saved_errno = errno;
    release_open_handle(r->session,
                        opcode == FUSE_OPENDIR ? FUSE_RELEASEDIR : FUSE_RELEASE,
                        r->nodeid, opened->fh);
    forget_resolved(r);
    errno = saved_errno;
    return -1;
  }
  if (flags & 0x80000)
    (void)fcntl(hostfd, F_SETFD, FD_CLOEXEC);
  fuse_handle *h = calloc(1, sizeof(*h));
  if (!h) {
    close(hostfd);
    release_open_handle(r->session,
                        opcode == FUSE_OPENDIR ? FUSE_RELEASEDIR : FUSE_RELEASE,
                        r->nodeid, opened->fh);
    forget_resolved(r);
    errno = ENOMEM;
    return -1;
  }
  h->session = r->session;
  h->nodeid = r->nodeid;
  h->fh = opened->fh;
  h->flags = flags;
  h->directory = opcode == FUSE_OPENDIR;
  h->lock_owner = atomic_fetch_add_explicit(&g_lock_owner, 1,
                                             memory_order_relaxed);
  h->node_count = r->node_count;
  memcpy(h->nodes, r->nodes, r->node_count * sizeof(r->nodes[0]));
  strcpy(h->path, r->path);
  pthread_mutex_init(&h->lock, NULL);
  if (fd_add(hostfd, NULL, h)) {
    int saved_errno = errno;
    pthread_mutex_destroy(&h->lock);
    free(h);
    close(hostfd);
    release_open_handle(r->session,
                        opcode == FUSE_OPENDIR ? FUSE_RELEASEDIR : FUSE_RELEASE,
                        r->nodeid, opened->fh);
    forget_resolved(r);
    errno = saved_errno;
    return -1;
  }
  r->node_count = 0;
  return hostfd;
}

static int getattr_node(fuse_session *s, uint64_t nodeid, uint64_t fh,
                        fuse_attr *attr) {
  fuse_getattr_in in = {.fh = fh};
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_attr_out)];
  size_t len = 0;
  if (fuse_call(s, FUSE_GETATTR, nodeid, &in, sizeof(in), reply, sizeof(reply), &len))
    return -1;
  if (len < sizeof(fuse_attr_out)) {
    errno = EPROTO;
    return -1;
  }
  fuse_attr_out out;
  memcpy(&out, reply, sizeof(out));
  *attr = out.attr;
  return 0;
}

static int setattr_node(fuse_session *session, uint64_t nodeid,
                        const fuse_setattr_in *in) {
  if (session->readonly) {
    errno = EROFS;
    return -1;
  }
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_attr_out)];
  size_t reply_len = 0;
  if (fuse_call(session, FUSE_SETATTR, nodeid, in, sizeof(*in), reply,
                sizeof(reply), &reply_len))
    return -1;
  if (reply_len < sizeof(fuse_attr_out)) {
    errno = EPROTO;
    return -1;
  }
  return 0;
}

static int truncate_node(fuse_session *session, uint64_t nodeid, uint64_t fh,
                         int64_t length) {
  if (length < 0) {
    errno = EINVAL;
    return -1;
  }
  fuse_setattr_in in = {.valid = 1u << 3, .fh = fh, .size = (uint64_t)length};
  return setattr_node(session, nodeid, &in);
}

static int chmod_node(fuse_session *session, uint64_t nodeid, uint64_t fh,
                      mode_t mode) {
  fuse_setattr_in in = {.valid = 1u, .fh = fh, .mode = (uint32_t)mode & 07777};
  return setattr_node(session, nodeid, &in);
}

static int chown_node(fuse_session *session, uint64_t nodeid, uint64_t fh,
                      int uid, int gid) {
  fuse_setattr_in in = {.fh = fh};
  if (uid != -1) {
    in.valid |= 1u << 1;
    in.uid = (uint32_t)uid;
  }
  if (gid != -1) {
    in.valid |= 1u << 2;
    in.gid = (uint32_t)gid;
  }
  return in.valid ? setattr_node(session, nodeid, &in) : 0;
}

static int utimens_node(fuse_session *session, uint64_t nodeid, uint64_t fh,
                        const struct timespec times[2]) {
  const long utime_now = 1073741823L;
  const long utime_omit = 1073741822L;
  fuse_setattr_in in = {.fh = fh};
  if (!times) {
    in.valid = (1u << 7) | (1u << 8);
    return setattr_node(session, nodeid, &in);
  }
  const struct timespec *values[2] = {&times[0], &times[1]};
  const uint32_t time_bits[2] = {1u << 4, 1u << 5};
  const uint32_t now_bits[2] = {1u << 7, 1u << 8};
  uint64_t *seconds[2] = {&in.atime, &in.mtime};
  uint32_t *nanoseconds[2] = {&in.atimensec, &in.mtimensec};
  for (size_t i = 0; i < 2; i++) {
    if (values[i]->tv_nsec == utime_omit)
      continue;
    if (values[i]->tv_nsec == utime_now) {
      in.valid |= now_bits[i];
      continue;
    }
    if (values[i]->tv_nsec < 0 || values[i]->tv_nsec >= 1000000000L) {
      errno = EINVAL;
      return -1;
    }
    in.valid |= time_bits[i];
    *seconds[i] = (uint64_t)values[i]->tv_sec;
    *nanoseconds[i] = (uint32_t)values[i]->tv_nsec;
  }
  return in.valid ? setattr_node(session, nodeid, &in) : 0;
}

static void attr_to_linux(const fuse_attr *a, linux_stat_t *st) {
  memset(st, 0, sizeof(*st));
  st->ino = a->ino;
  st->mode = a->mode;
  st->nlink = a->nlink;
  st->uid = a->uid;
  st->gid = a->gid;
  st->size = (int64_t)a->size;
  st->blksize = a->blksize ? (int32_t)a->blksize : 4096;
  st->blocks = (int64_t)a->blocks;
  st->atim[0] = (int64_t)a->atime;
  st->atim[1] = a->atimensec;
  st->mtim[0] = (int64_t)a->mtime;
  st->mtim[1] = a->mtimensec;
  st->ctim[0] = (int64_t)a->ctime;
  st->ctim[1] = a->ctimensec;
}

static long stat_path_mode(const char *path, linux_stat_t *st, int nofollow) {
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  resolved r = {0};
  int rc = nofollow ? resolve_path_nofollow(path, &r)
                    : resolve_path(path, &r);
  if (rc)
    return rc;
  fuse_attr attr;
  int err = getattr_node(r.session, r.nodeid, 0, &attr);
  if (!err)
    attr_to_linux(&attr, st);
  forget_resolved(&r);
  return err ? -1 : 0;
}

long eom_fuse_stat_path(const char *path, linux_stat_t *st) {
  return stat_path_mode(path, st, 0);
}

long eom_fuse_lstat_path(const char *path, linux_stat_t *st) {
  return stat_path_mode(path, st, 1);
}

static int statfs_node(fuse_session *session, uint64_t nodeid, void *buf) {
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_kstatfs)];
  size_t reply_len = 0;
  if (fuse_call(session, FUSE_STATFS, nodeid, NULL, 0, reply, sizeof(reply),
                &reply_len))
    return -1;
  if (reply_len < sizeof(fuse_kstatfs)) {
    errno = EPROTO;
    return -1;
  }
  fuse_kstatfs out;
  memcpy(&out, reply, sizeof(out));
  fuse_linux_statfs *st = buf;
  memset(st, 0, sizeof(*st));
  st->f_type = 0x65735546UL;
  st->f_bsize = out.bsize;
  st->f_blocks = (unsigned long)out.blocks;
  st->f_bfree = (unsigned long)out.bfree;
  st->f_bavail = (unsigned long)out.bavail;
  st->f_files = (unsigned long)out.files;
  st->f_ffree = (unsigned long)out.ffree;
  st->f_namelen = out.namelen;
  st->f_frsize = out.frsize ? out.frsize : out.bsize;
  return 0;
}

long eom_fuse_statfs_path(const char *path, void *buf) {
  if (!buf) {
    errno = EFAULT;
    return -1;
  }
  resolved r = {0};
  int rc = resolve_path(path, &r);
  if (rc)
    return rc;
  int result = statfs_node(r.session, r.nodeid, buf);
  forget_resolved(&r);
  return result ? -1 : 0;
}

long eom_fuse_truncate_path(const char *path, int64_t length) {
  resolved r = {0};
  int rc = resolve_path(path, &r);
  if (rc)
    return rc;
  if (r.session->readonly) {
    forget_resolved(&r);
    errno = EROFS;
    return -1;
  }
  if (S_ISDIR(r.mode)) {
    forget_resolved(&r);
    errno = EISDIR;
    return -1;
  }
  if (!S_ISREG(r.mode)) {
    forget_resolved(&r);
    errno = EINVAL;
    return -1;
  }
  int result = truncate_node(r.session, r.nodeid, 0, length);
  int saved_errno = errno;
  forget_resolved(&r);
  errno = saved_errno;
  return result ? -1 : 0;
}

long eom_fuse_access_path(const char *path, int mode, unsigned uid,
                          unsigned gid) {
  if (mode & ~7) {
    errno = EINVAL;
    return -1;
  }
  resolved r = {0};
  int rc = resolve_path(path, &r);
  if (rc)
    return rc;
  if (!mode) {
    forget_resolved(&r);
    return 0;
  }
  if (!atomic_load(&r.session->access_unsupported)) {
    fuse_access_in in = {.mask = (uint32_t)mode};
    unsigned char reply[sizeof(fuse_out_header)];
    size_t reply_len = 0;
    if (!fuse_call_as(r.session, FUSE_ACCESS, r.nodeid, &in, sizeof(in), uid,
                      gid, reply, sizeof(reply), &reply_len)) {
      forget_resolved(&r);
      if (reply_len) {
        errno = EPROTO;
        return -1;
      }
      return 0;
    }
    if (errno != ENOSYS) {
      int saved_errno = errno;
      forget_resolved(&r);
      errno = saved_errno;
      return -1;
    }
    atomic_store(&r.session->access_unsupported, 1);
  }
  fuse_attr attr;
  if (getattr_node(r.session, r.nodeid, 0, &attr)) {
    int saved_errno = errno;
    forget_resolved(&r);
    errno = saved_errno;
    return -1;
  }
  forget_resolved(&r);
  linux_stat_t st;
  attr_to_linux(&attr, &st);
  unsigned bits;
  if (uid == st.uid)
    bits = (st.mode >> 6) & 7;
  else if (gid == st.gid)
    bits = (st.mode >> 3) & 7;
  else
    bits = st.mode & 7;
  if (((unsigned)mode & bits) != (unsigned)mode) {
    errno = EACCES;
    return -1;
  }
  return 0;
}

long eom_fuse_chmod_path(const char *path, mode_t mode) {
  return eom_fuse_chmod_path_flags(path, mode, 0);
}

long eom_fuse_chmod_path_flags(const char *path, mode_t mode, int nofollow) {
  resolved r = {0};
  int rc = nofollow ? resolve_path_nofollow(path, &r)
                    : resolve_path(path, &r);
  if (rc)
    return rc;
  if (r.session->readonly) {
    forget_resolved(&r);
    errno = EROFS;
    return -1;
  }
  if (nofollow && S_ISLNK(r.mode)) {
    forget_resolved(&r);
    errno = EOPNOTSUPP;
    return -1;
  }
  int result = chmod_node(r.session, r.nodeid, 0, mode);
  int saved_errno = errno;
  forget_resolved(&r);
  errno = saved_errno;
  return result ? -1 : 0;
}

long eom_fuse_chown_path(const char *path, int uid, int gid, int nofollow) {
  resolved r = {0};
  int rc = nofollow ? resolve_path_nofollow(path, &r)
                    : resolve_path(path, &r);
  if (rc)
    return rc;
  int result = chown_node(r.session, r.nodeid, 0, uid, gid);
  int saved_errno = errno;
  forget_resolved(&r);
  errno = saved_errno;
  return result ? -1 : 0;
}

long eom_fuse_utimens_path(const char *path, const struct timespec times[2],
                           int nofollow) {
  resolved r = {0};
  int rc = nofollow ? resolve_path_nofollow(path, &r)
                    : resolve_path(path, &r);
  if (rc)
    return rc;
  int result = utimens_node(r.session, r.nodeid, 0, times);
  int saved_errno = errno;
  forget_resolved(&r);
  errno = saved_errno;
  return result ? -1 : 0;
}

long eom_fuse_open_path(const char *path, int flags, int mode) {
  int creating = (flags & 0x40) != 0;
  if (flags & 0x4000) {
    errno = EOPNOTSUPP;
    return -1;
  }
  resolved r = {0};
  fuse_open_out out = {0};
  uint32_t op = FUSE_OPEN;
  if (creating) {
    if (flags & 0x10000) {
      errno = EINVAL;
      return -1;
    }
    resolved parent = {0};
    char name[256], normalized[4096];
    int rc = resolve_parent(path, &parent, name, normalized);
    if (rc)
      return rc;
    fuse_entry_out entry = {0};
    if (lookup_child(&parent, name, &entry) == 0) {
      if (flags & 0x80) {
        forget_resolved(&parent);
        errno = EEXIST;
        return -1;
      }
      if ((flags & 0x200) && parent.session->readonly) {
        forget_resolved(&parent);
        errno = EROFS;
        return -1;
      }
      if (S_ISLNK(entry.attr.mode)) {
        forget_resolved(&parent);
        int resolve_rc =
            resolve_path_mode(path, &r, !(flags & FUSE_O_NOFOLLOW));
        if (resolve_rc)
          return resolve_rc;
      } else {
        r = parent;
      }
    } else if (errno == ENOENT) {
      if (parent.session->readonly) {
        forget_resolved(&parent);
        errno = EROFS;
        return -1;
      }
      unsigned guest_umask = atomic_load(&g_guest_umask);
      fuse_create_in create = {
          .flags = (uint32_t)(flags & ~(0x40 | FUSE_O_NOFOLLOW)),
          .mode = (uint32_t)mode & 07777,
      };
      size_t create_in_len = offsetof(fuse_create_in, umask);
      if (parent.session->minor >= 12) {
        create_in_len = sizeof(create);
        if (parent.session->dont_mask)
          create.umask = guest_umask;
        else
          create.mode &= ~guest_umask;
      } else {
        create.mode &= ~guest_umask;
      }
      if (parent.node_count == FUSE_MAX_COMPONENTS) {
        forget_resolved(&parent);
        errno = ENAMETOOLONG;
        return -1;
      }
      unsigned char payload[sizeof(fuse_entry_out) + sizeof(fuse_open_out)];
      unsigned char reply[sizeof(fuse_out_header) + sizeof(payload)];
      unsigned char request[sizeof(create) + 256];
      size_t name_len = strlen(name) + 1;
      memcpy(request, &create, create_in_len);
      memcpy(request + create_in_len, name, name_len);
      size_t reply_len = 0;
      if (fuse_call(parent.session, FUSE_CREATE, parent.nodeid, request,
                    create_in_len + name_len, reply, sizeof(reply),
                    &reply_len)) {
        int saved_errno = errno;
        forget_resolved(&parent);
        errno = saved_errno;
        return -1;
      }
      if (reply_len < sizeof(payload)) {
        forget_resolved(&parent);
        errno = EPROTO;
        return -1;
      }
      memcpy(payload, reply, sizeof(payload));
      memcpy(&entry, payload, sizeof(entry));
      memcpy(&out, payload + sizeof(entry), sizeof(out));
      if (!entry.nodeid) {
        forget_resolved(&parent);
        errno = EPROTO;
        return -1;
      }
      r = parent;
      r.nodeid = entry.nodeid;
      r.mode = entry.attr.mode;
      r.nodes[r.node_count++] = entry.nodeid;
      strcpy(r.path, normalized);
      op = FUSE_OPEN;
      return make_open_fd(&r, flags, op, &out);
    } else {
      int saved_errno = errno;
      forget_resolved(&parent);
      errno = saved_errno;
      return -1;
    }
    strcpy(r.path, normalized);
  } else {
    int rc = (flags & FUSE_O_NOFOLLOW)
                 ? resolve_path_nofollow(path, &r)
                 : resolve_path(path, &r);
    if (rc)
      return rc;
  }
  if (r.session->readonly && (flags & 3)) {
    forget_resolved(&r);
    errno = EROFS;
    return -1;
  }
  if ((flags & 0x10000) && !S_ISDIR(r.mode)) {
    forget_resolved(&r);
    errno = ENOTDIR;
    return -1;
  }
  if (S_ISLNK(r.mode)) {
    forget_resolved(&r);
    errno = (flags & FUSE_O_NOFOLLOW) ? ELOOP : EPROTO;
    return -1;
  }
  if (S_ISDIR(r.mode) && (flags & 3) != 0) {
    forget_resolved(&r);
    errno = EISDIR;
    return -1;
  }
  if (flags & 0x200) {
    if (r.session->readonly) {
      forget_resolved(&r);
      errno = EROFS;
      return -1;
    }
    if (S_ISDIR(r.mode)) {
      forget_resolved(&r);
      errno = EISDIR;
      return -1;
    }
    if (truncate_node(r.session, r.nodeid, 0, 0)) {
      int saved_errno = errno;
      forget_resolved(&r);
      errno = saved_errno;
      return -1;
    }
  }
  fuse_open_in in = {
      .flags = (uint32_t)(flags & ~(0x40 | 0x80 | 0x200 | FUSE_O_NOFOLLOW)),
  };
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_open_out)];
  size_t len = 0;
  op = S_ISDIR(r.mode) ? FUSE_OPENDIR : FUSE_OPEN;
  if (fuse_call(r.session, op, r.nodeid, &in, sizeof(in), reply, sizeof(reply), &len)) {
    forget_resolved(&r);
    return -1;
  }
  if (len < sizeof(fuse_open_out)) {
    forget_resolved(&r);
    errno = EPROTO;
    return -1;
  }
  memcpy(&out, reply, sizeof(out));
  return make_open_fd(&r, flags, op, &out);
}

long eom_fuse_mkdir_path(const char *path, int mode) {
  resolved parent = {0};
  char name[256], normalized[4096];
  int rc = resolve_parent(path, &parent, name, normalized);
  if (rc)
    return rc;
  if (parent.session->readonly) {
    forget_resolved(&parent);
    errno = EROFS;
    return -1;
  }
  if (parent.node_count == FUSE_MAX_COMPONENTS) {
    forget_resolved(&parent);
    errno = ENAMETOOLONG;
    return -1;
  }

  unsigned guest_umask = atomic_load(&g_guest_umask);
  fuse_mkdir_in create = {.mode = (uint32_t)mode & 07777};
  size_t create_in_len = offsetof(fuse_mkdir_in, umask);
  if (parent.session->minor >= 12) {
    create_in_len = sizeof(create);
    if (parent.session->dont_mask)
      create.umask = guest_umask;
    else
      create.mode &= ~guest_umask;
  } else {
    create.mode &= ~guest_umask;
  }
  unsigned char request[sizeof(create) + 256];
  size_t name_len = strlen(name) + 1;
  memcpy(request, &create, create_in_len);
  memcpy(request + create_in_len, name, name_len);
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_entry_out)];
  size_t reply_len = 0;
  if (fuse_call(parent.session, FUSE_MKDIR, parent.nodeid, request,
                create_in_len + name_len, reply, sizeof(reply), &reply_len)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  if (reply_len < sizeof(fuse_entry_out)) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  fuse_entry_out entry;
  memcpy(&entry, reply, sizeof(entry));
  if (!entry.nodeid) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  (void)fuse_forget(parent.session, entry.nodeid);
  forget_resolved(&parent);
  return 0;
}

long eom_fuse_mknod_path(const char *path, mode_t mode, uint64_t dev) {
  mode_t type = mode & S_IFMT;
  if (type != S_IFREG && type != S_IFCHR && type != S_IFBLK &&
      type != S_IFIFO && type != S_IFSOCK) {
    errno = EINVAL;
    return -1;
  }
  if (dev > UINT32_MAX) {
    errno = EOVERFLOW;
    return -1;
  }
  resolved parent = {0};
  char name[256], normalized[4096];
  int rc = resolve_parent(path, &parent, name, normalized);
  if (rc)
    return rc;
  if (parent.session->readonly) {
    forget_resolved(&parent);
    errno = EROFS;
    return -1;
  }
  if (parent.node_count == FUSE_MAX_COMPONENTS) {
    forget_resolved(&parent);
    errno = ENAMETOOLONG;
    return -1;
  }

  unsigned guest_umask = atomic_load(&g_guest_umask);
  fuse_mknod_in create = {
      .mode = (uint32_t)mode,
      .rdev = (uint32_t)dev,
  };
  size_t create_in_len = offsetof(fuse_mknod_in, umask);
  if (parent.session->minor >= 12) {
    create_in_len = sizeof(create);
    if (parent.session->dont_mask)
      create.umask = guest_umask;
    else
      create.mode &= ~guest_umask;
  } else {
    create.mode &= ~guest_umask;
  }
  unsigned char request[sizeof(create) + 256];
  size_t name_len = strlen(name) + 1;
  memcpy(request, &create, create_in_len);
  memcpy(request + create_in_len, name, name_len);
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_entry_out)];
  size_t reply_len = 0;
  if (fuse_call(parent.session, FUSE_MKNOD, parent.nodeid, request,
                create_in_len + name_len, reply, sizeof(reply), &reply_len)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  if (reply_len < sizeof(fuse_entry_out)) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  fuse_entry_out entry;
  memcpy(&entry, reply, sizeof(entry));
  if (!entry.nodeid) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  (void)fuse_forget(parent.session, entry.nodeid);
  forget_resolved(&parent);
  return 0;
}

long eom_fuse_unlink_path(const char *path, int flags) {
  if (flags & ~0x200) {
    errno = EINVAL;
    return -1;
  }
  resolved parent = {0};
  char name[256], normalized[4096];
  int rc = resolve_parent(path, &parent, name, normalized);
  if (rc)
    return rc;
  if (parent.session->readonly) {
    forget_resolved(&parent);
    errno = EROFS;
    return -1;
  }
  uint32_t opcode = (flags & 0x200) ? FUSE_RMDIR : FUSE_UNLINK;
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  if (fuse_call(parent.session, opcode, parent.nodeid, name, strlen(name) + 1,
                reply, sizeof(reply), &reply_len)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  forget_resolved(&parent);
  return 0;
}

long eom_fuse_rename_path(const char *oldpath, const char *newpath,
                          unsigned flags) {
  if ((flags & ~7u) || (flags & 3u) == 3u) {
    errno = EINVAL;
    return -1;
  }
  if (flags & 4u) {
    errno = EOPNOTSUPP;
    return -1;
  }
  resolved old_parent = {0}, new_parent = {0};
  char old_name[256], new_name[256], old_normalized[4096], new_normalized[4096];
  int rc = resolve_parent(oldpath, &old_parent, old_name, old_normalized);
  if (rc)
    return rc;
  rc = resolve_parent(newpath, &new_parent, new_name, new_normalized);
  if (rc) {
    int saved_errno = errno;
    forget_resolved(&old_parent);
    errno = saved_errno;
    return rc;
  }
  int old_mount = mount_index(old_normalized);
  int new_mount = mount_index(new_normalized);
  if (old_mount != new_mount || old_parent.session != new_parent.session) {
    forget_resolved(&old_parent);
    forget_resolved(&new_parent);
    errno = EXDEV;
    return -1;
  }
  if (old_parent.session->readonly) {
    forget_resolved(&old_parent);
    forget_resolved(&new_parent);
    errno = EROFS;
    return -1;
  }
  if (flags && old_parent.session->minor < 23) {
    forget_resolved(&old_parent);
    forget_resolved(&new_parent);
    errno = EOPNOTSUPP;
    return -1;
  }
  size_t old_len = strlen(old_name) + 1;
  size_t new_len = strlen(new_name) + 1;
  if (sizeof(fuse_rename_in) + old_len + new_len >
      FUSE_MAX_PACKET - sizeof(fuse_in_header)) {
    forget_resolved(&old_parent);
    forget_resolved(&new_parent);
    errno = E2BIG;
    return -1;
  }
  unsigned char request[sizeof(fuse_rename2_in) + 512];
  uint32_t opcode = FUSE_RENAME;
  size_t prefix_len = sizeof(fuse_rename_in);
  fuse_rename_in in = {.newdir = new_parent.nodeid};
  memcpy(request, &in, prefix_len);
  if (flags) {
    fuse_rename2_in in2 = {.newdir = new_parent.nodeid, .flags = flags};
    memcpy(request, &in2, sizeof(in2));
    opcode = FUSE_RENAME2;
    prefix_len = sizeof(in2);
  }
  memcpy(request + prefix_len, old_name, old_len);
  memcpy(request + prefix_len + old_len, new_name, new_len);
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  int result = fuse_call(old_parent.session, opcode, old_parent.nodeid, request,
                         prefix_len + old_len + new_len, reply,
                         sizeof(reply), &reply_len);
  int saved_errno = errno;
  forget_resolved(&old_parent);
  forget_resolved(&new_parent);
  if (result) {
    errno = saved_errno;
    return -1;
  }
  if (reply_len) {
    errno = EPROTO;
    return -1;
  }
  return 0;
}

long eom_fuse_link_path(const char *oldpath, const char *newpath, int flags) {
  if (flags & ~(0x400 | 0x1000)) {
    errno = EINVAL;
    return -1;
  }
  if (flags) {
    errno = EOPNOTSUPP;
    return -1;
  }
  resolved source = {0}, parent = {0};
  char name[256], new_normalized[4096];
  int rc = resolve_path_nofollow(oldpath, &source);
  if (rc)
    return rc;
  if (S_ISDIR(source.mode)) {
    forget_resolved(&source);
    errno = EPERM;
    return -1;
  }
  rc = resolve_parent(newpath, &parent, name, new_normalized);
  if (rc) {
    int saved_errno = errno;
    forget_resolved(&source);
    errno = saved_errno;
    return rc;
  }
  if (mount_index(source.path) != mount_index(new_normalized) ||
      source.session != parent.session) {
    forget_resolved(&source);
    forget_resolved(&parent);
    errno = EXDEV;
    return -1;
  }
  if (source.session->readonly) {
    forget_resolved(&source);
    forget_resolved(&parent);
    errno = EROFS;
    return -1;
  }
  fuse_session *session = source.session;
  unsigned char request[sizeof(fuse_link_in) + 256];
  fuse_link_in in = {.oldnodeid = source.nodeid};
  size_t name_len = strlen(name) + 1;
  memcpy(request, &in, sizeof(in));
  memcpy(request + sizeof(in), name, name_len);
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_entry_out)];
  size_t reply_len = 0;
  int result = fuse_call(session, FUSE_LINK, parent.nodeid, request,
                         sizeof(in) + name_len, reply, sizeof(reply),
                         &reply_len);
  int saved_errno = errno;
  forget_resolved(&source);
  forget_resolved(&parent);
  if (result) {
    errno = saved_errno;
    return -1;
  }
  if (reply_len < sizeof(fuse_entry_out)) {
    errno = EPROTO;
    return -1;
  }
  fuse_entry_out entry;
  memcpy(&entry, reply, sizeof(entry));
  if (!entry.nodeid) {
    errno = EPROTO;
    return -1;
  }
  (void)fuse_forget(session, entry.nodeid);
  return 0;
}

long eom_fuse_symlink_path(const char *target, const char *path) {
  if (!target) {
    errno = EFAULT;
    return -1;
  }
  resolved parent = {0};
  char name[256], normalized[4096];
  int rc = resolve_parent(path, &parent, name, normalized);
  if (rc)
    return rc;
  if (parent.session->readonly) {
    forget_resolved(&parent);
    errno = EROFS;
    return -1;
  }
  size_t name_len = strlen(name) + 1;
  size_t target_len = strlen(target) + 1;
  if (name_len + target_len > FUSE_MAX_PACKET - sizeof(fuse_in_header)) {
    forget_resolved(&parent);
    errno = ENAMETOOLONG;
    return -1;
  }
  unsigned char request[FUSE_MAX_PACKET];
  memcpy(request, name, name_len);
  memcpy(request + name_len, target, target_len);
  unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_entry_out)];
  size_t reply_len = 0;
  if (fuse_call(parent.session, FUSE_SYMLINK, parent.nodeid, request,
                name_len + target_len, reply, sizeof(reply), &reply_len)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  if (reply_len < sizeof(fuse_entry_out)) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  fuse_entry_out entry;
  memcpy(&entry, reply, sizeof(entry));
  if (!entry.nodeid) {
    forget_resolved(&parent);
    errno = EPROTO;
    return -1;
  }
  (void)fuse_forget(parent.session, entry.nodeid);
  forget_resolved(&parent);
  return 0;
}

long eom_fuse_readlink_path(const char *path, char *buf, size_t bufsiz) {
  resolved parent = {0};
  char name[256], normalized[4096];
  int rc = resolve_parent(path, &parent, name, normalized);
  if (rc)
    return rc;
  fuse_entry_out entry = {0};
  if (lookup_child(&parent, name, &entry)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  if (!S_ISLNK(entry.attr.mode)) {
    forget_resolved(&parent);
    errno = EINVAL;
    return -1;
  }
  unsigned char reply[FUSE_MAX_PACKET];
  size_t reply_len = 0;
  if (fuse_call(parent.session, FUSE_READLINK, parent.nodeid, NULL, 0, reply,
                sizeof(reply), &reply_len)) {
    int saved_errno = errno;
    forget_resolved(&parent);
    errno = saved_errno;
    return -1;
  }
  if (bufsiz && !buf) {
    forget_resolved(&parent);
    errno = EFAULT;
    return -1;
  }
  size_t copied = reply_len < bufsiz ? reply_len : bufsiz;
  if (copied)
    memcpy(buf, reply, copied);
  forget_resolved(&parent);
  return (long)copied;
}

long eom_fuse_xattr(int fd, const char *path, int op, const char *name,
                    void *value, size_t size, int flags, int nofollow) {
  fuse_handle *h = fd >= 0 ? handle_for_fd(fd) : NULL;
  resolved r = {0};
  fuse_session *session;
  uint64_t nodeid;
  if (fd >= 0) {
    if (!h)
      return EOM_FUSE_NOT_HANDLED;
    session = h->session;
    nodeid = h->nodeid;
  } else {
    if (!path) {
      errno = EFAULT;
      return -1;
    }
    int rc = nofollow ? resolve_path_nofollow(path, &r)
                      : resolve_path(path, &r);
    if (rc)
      return rc;
    session = r.session;
    nodeid = r.nodeid;
  }
  if (session->minor < 8) {
    errno = EOPNOTSUPP;
    goto fail;
  }
  if ((op == EOM_FUSE_XATTR_SET || op == EOM_FUSE_XATTR_REMOVE) &&
      session->readonly) {
    errno = EROFS;
    goto fail;
  }
  if ((op == EOM_FUSE_XATTR_SET || op == EOM_FUSE_XATTR_GET ||
       op == EOM_FUSE_XATTR_REMOVE) &&
      (!name || !*name)) {
    errno = EINVAL;
    goto fail;
  }
  if (op == EOM_FUSE_XATTR_LIST && name) {
    errno = EINVAL;
    goto fail;
  }
  if (size > UINT32_MAX || (size && !value)) {
    errno = size > UINT32_MAX ? E2BIG : EFAULT;
    goto fail;
  }

  unsigned char request[FUSE_MAX_PACKET];
  size_t request_len = 0;
  uint32_t opcode;
  switch (op) {
  case EOM_FUSE_XATTR_SET: {
    size_t name_len = strlen(name) + 1;
    int extended = !!(session->init_flags & FUSE_SETXATTR_EXT);
    size_t input_len = extended ? sizeof(fuse_setxattr_in)
                                : sizeof(fuse_setxattr_in_legacy);
    if (name_len + size > sizeof(request) - input_len) {
      errno = E2BIG;
      goto fail;
    }
    if (extended) {
      fuse_setxattr_in in = {
          .size = (uint32_t)size,
          .flags = (uint32_t)flags,
      };
      memcpy(request, &in, sizeof(in));
    } else {
      fuse_setxattr_in_legacy in = {
          .size = (uint32_t)size,
          .flags = (uint32_t)flags,
      };
      memcpy(request, &in, sizeof(in));
    }
    memcpy(request + input_len, name, name_len);
    if (size)
      memcpy(request + input_len + name_len, value, size);
    request_len = input_len + name_len + size;
    opcode = FUSE_SETXATTR;
    break;
  }
  case EOM_FUSE_XATTR_GET:
  case EOM_FUSE_XATTR_LIST: {
    fuse_getxattr_in in = {.size = (uint32_t)size};
    memcpy(request, &in, sizeof(in));
    request_len = sizeof(in);
    opcode = op == EOM_FUSE_XATTR_GET ? FUSE_GETXATTR : FUSE_LISTXATTR;
    if (op == EOM_FUSE_XATTR_GET) {
      size_t name_len = strlen(name) + 1;
      if (name_len > sizeof(request) - request_len) {
        errno = E2BIG;
        goto fail;
      }
      memcpy(request + request_len, name, name_len);
      request_len += name_len;
    }
    break;
  }
  case EOM_FUSE_XATTR_REMOVE: {
    size_t name_len = strlen(name) + 1;
    if (name_len > sizeof(request)) {
      errno = E2BIG;
      goto fail;
    }
    memcpy(request, name, name_len);
    request_len = name_len;
    opcode = FUSE_REMOVEXATTR;
    break;
  }
  default:
    errno = EINVAL;
    goto fail;
  }

  unsigned char reply[FUSE_MAX_PACKET];
  size_t reply_len = 0;
  if (fuse_call(session, opcode, nodeid, request, request_len, reply,
                sizeof(reply), &reply_len))
    goto fail;
  if (op == EOM_FUSE_XATTR_SET || op == EOM_FUSE_XATTR_REMOVE) {
    if (reply_len) {
      errno = EPROTO;
      goto fail;
    }
    forget_resolved(&r);
    return 0;
  }
  if (!size) {
    if (reply_len != sizeof(fuse_getxattr_out)) {
      errno = EPROTO;
      goto fail;
    }
    fuse_getxattr_out out;
    memcpy(&out, reply, sizeof(out));
    forget_resolved(&r);
    return out.size;
  }
  if (reply_len > size) {
    errno = ERANGE;
    goto fail;
  }
  if (reply_len)
    memcpy(value, reply, reply_len);
  forget_resolved(&r);
  return (long)reply_len;

fail:
  {
    int saved_errno = errno;
    forget_resolved(&r);
    errno = saved_errno;
  }
  return -1;
}

long eom_fuse_fstat(int fd, linux_stat_t *st) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  pthread_mutex_lock(&h->lock);
  fuse_attr attr;
  int rc = getattr_node(h->session, h->nodeid, h->fh, &attr);
  if (!rc)
    attr_to_linux(&attr, st);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

long eom_fuse_fstatfs(int fd, void *buf) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (!buf) {
    errno = EFAULT;
    return -1;
  }
  pthread_mutex_lock(&h->lock);
  int rc = statfs_node(h->session, h->nodeid, buf);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

long eom_fuse_fsync(int fd, int datasync) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  pthread_mutex_lock(&h->lock);
  fuse_fsync_in in = {.fh = h->fh, .fsync_flags = datasync ? 1u : 0u};
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  uint32_t opcode = h->directory ? FUSE_FSYNCDIR : FUSE_FSYNC;
  int rc = fuse_call(h->session, opcode, h->nodeid, &in, sizeof(in), reply,
                     sizeof(reply), &reply_len);
  pthread_mutex_unlock(&h->lock);
  if (rc)
    return -1;
  if (reply_len) {
    errno = EPROTO;
    return -1;
  }
  return 0;
}

static int lock_range_to_fuse(fuse_handle *h, eom_flock *lock,
                              fuse_file_lock *out) {
  if (lock->type < 0 || lock->type > 2 || lock->whence < SEEK_SET ||
      lock->whence > SEEK_END) {
    errno = EINVAL;
    return -1;
  }
  int64_t base = 0;
  if (lock->whence == SEEK_CUR) {
    base = h->offset;
  } else if (lock->whence == SEEK_END) {
    fuse_attr attr;
    if (getattr_node(h->session, h->nodeid, h->fh, &attr))
      return -1;
    if (attr.size > INT64_MAX) {
      errno = EOVERFLOW;
      return -1;
    }
    base = (int64_t)attr.size;
  }
  int64_t start;
  if (__builtin_add_overflow(base, lock->start, &start) || start < 0) {
    errno = EOVERFLOW;
    return -1;
  }
  int64_t end;
  if (lock->len == 0) {
    out->end = UINT64_MAX;
  } else if (lock->len > 0) {
    if (__builtin_add_overflow(start, lock->len - 1, &end)) {
      errno = EOVERFLOW;
      return -1;
    }
    out->end = (uint64_t)end;
  } else {
    if (start == 0 || __builtin_add_overflow(start, lock->len, &end) ||
        end < 0) {
      errno = EINVAL;
      return -1;
    }
    out->end = (uint64_t)(start - 1);
    start = end;
  }
  out->start = (uint64_t)start;
  out->type = (uint32_t)lock->type;
  out->pid = (uint32_t)getpid();
  return 0;
}

long eom_fuse_fcntl(int fd, int command, long argument) {
  if (command != 5 && command != 6 && command != 7)
    return EOM_FUSE_NOT_HANDLED;
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  eom_flock *lock = (eom_flock *)(uintptr_t)argument;
  if (!lock) {
    errno = EFAULT;
    return -1;
  }
  if (command == 5 && lock->type == 2) {
    errno = EINVAL;
    return -1;
  }
  int access_mode = h->flags & 3;
  if ((lock->type == 0 && access_mode == O_WRONLY) ||
      (lock->type == 1 && access_mode == O_RDONLY)) {
    errno = EBADF;
    return -1;
  }
  if (!(h->session->init_flags & FUSE_POSIX_LOCKS)) {
    errno = EOPNOTSUPP;
    return -1;
  }
  pthread_mutex_lock(&h->lock);
  fuse_lk_in in = {.fh = h->fh, .owner = (uint64_t)getpid()};
  if (lock_range_to_fuse(h, lock, &in.lk)) {
    pthread_mutex_unlock(&h->lock);
    return -1;
  }
  unsigned char reply[sizeof(fuse_lk_out)];
  size_t reply_len = 0;
  uint32_t opcode = command == 5 ? FUSE_GETLK
                                 : (command == 6 ? FUSE_SETLK : FUSE_SETLKW);
  int rc = fuse_call(h->session, opcode, h->nodeid, &in, sizeof(in), reply,
                     sizeof(reply), &reply_len);
  pthread_mutex_unlock(&h->lock);
  if (rc)
    return -1;
  if (command != 5) {
    if (reply_len) {
      errno = EPROTO;
      return -1;
    }
    return 0;
  }
  if (reply_len != sizeof(fuse_lk_out)) {
    errno = EPROTO;
    return -1;
  }
  fuse_lk_out out;
  memcpy(&out, reply, sizeof(out));
  if (out.lk.type > 2) {
    errno = EPROTO;
    return -1;
  }
  lock->type = (int16_t)out.lk.type;
  if (out.lk.type != 2) {
    if (out.lk.end < out.lk.start) {
      errno = EPROTO;
      return -1;
    }
    uint64_t length = out.lk.end == UINT64_MAX
                          ? 0
                          : out.lk.end - out.lk.start + 1;
    if (out.lk.start > INT64_MAX || length > INT64_MAX) {
      errno = EOVERFLOW;
      return -1;
    }
    lock->whence = SEEK_SET;
    lock->start = (int64_t)out.lk.start;
    lock->len = (int64_t)length;
    lock->pid = (int32_t)out.lk.pid;
  }
  return 0;
}

long eom_fuse_flock(int fd, int operation) {
  if (operation & ~(1 | 2 | 4 | 8)) {
    errno = EINVAL;
    return -1;
  }
  int op = operation & ~4;
  uint32_t type;
  switch (op) {
  case 1: type = 0; break;
  case 2: type = 1; break;
  case 8: type = 2; break;
  default:
    errno = EINVAL;
    return -1;
  }
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (!(h->session->init_flags & FUSE_FLOCK_LOCKS)) {
    errno = EOPNOTSUPP;
    return -1;
  }
  fuse_lk_in in = {
      .fh = h->fh,
      .owner = h->lock_owner,
      .lk = {.start = 0,
             .end = UINT64_MAX,
             .type = type,
             .pid = (uint32_t)getpid()},
      .lk_flags = FUSE_LK_FLOCK,
  };
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  uint32_t opcode = (operation & 4) ? FUSE_SETLK : FUSE_SETLKW;
  pthread_mutex_lock(&h->lock);
  int rc = fuse_call(h->session, opcode, h->nodeid, &in, sizeof(in), reply,
                     sizeof(reply), &reply_len);
  if (!rc && reply_len) {
    errno = EPROTO;
    rc = -1;
  }
  if (!rc)
    h->flock_used = 1;
  pthread_mutex_unlock(&h->lock);
  if (rc)
    return -1;
  return 0;
}

long eom_fuse_ftruncate(int fd, int64_t length) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (h->directory) {
    errno = EISDIR;
    return -1;
  }
  if ((h->flags & 3) == 0) {
    errno = EBADF;
    return -1;
  }
  if (h->session->readonly) {
    errno = EROFS;
    return -1;
  }
  pthread_mutex_lock(&h->lock);
  int rc = truncate_node(h->session, h->nodeid, h->fh, length);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

long eom_fuse_fallocate(int fd, int mode, int64_t offset, int64_t length) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (offset < 0 || length <= 0 || offset > INT64_MAX - length) {
    errno = EINVAL;
    return -1;
  }
  if (h->directory) {
    errno = EISDIR;
    return -1;
  }
  if ((h->flags & 3) == 0) {
    errno = EBADF;
    return -1;
  }
  if (h->session->readonly) {
    errno = EROFS;
    return -1;
  }
  if (h->session->minor < 19) {
    errno = EOPNOTSUPP;
    return -1;
  }
  fuse_fallocate_in in = {
      .fh = h->fh,
      .offset = (uint64_t)offset,
      .length = (uint64_t)length,
      .mode = (uint32_t)mode,
  };
  unsigned char reply[sizeof(fuse_out_header)];
  size_t reply_len = 0;
  pthread_mutex_lock(&h->lock);
  int rc = fuse_call(h->session, FUSE_FALLOCATE, h->nodeid, &in, sizeof(in),
                     reply, sizeof(reply), &reply_len);
  pthread_mutex_unlock(&h->lock);
  if (rc)
    return -1;
  if (reply_len) {
    errno = EPROTO;
    return -1;
  }
  return 0;
}

long eom_fuse_fchmod(int fd, mode_t mode) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (h->session->readonly) {
    errno = EROFS;
    return -1;
  }
  pthread_mutex_lock(&h->lock);
  int rc = chmod_node(h->session, h->nodeid, h->fh, mode);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

long eom_fuse_fchown(int fd, int uid, int gid) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  pthread_mutex_lock(&h->lock);
  int rc = chown_node(h->session, h->nodeid, h->fh, uid, gid);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

long eom_fuse_futimens(int fd, const struct timespec times[2]) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  pthread_mutex_lock(&h->lock);
  int rc = utimens_node(h->session, h->nodeid, h->fh, times);
  pthread_mutex_unlock(&h->lock);
  return rc ? -1 : 0;
}

static ssize_t transfer(fuse_handle *h, int writing, void *buf,
                        size_t count, off_t offset, int explicit_offset) {
  if (!buf && count) {
    errno = EFAULT;
    return -1;
  }
  if (h->directory) {
    errno = EISDIR;
    return -1;
  }
  if (count > FUSE_MAX_PACKET - sizeof(fuse_in_header) - sizeof(fuse_read_in)) {
    errno = EINVAL;
    return -1;
  }
  int append_locked = writing && (h->flags & FUSE_O_APPEND);
  if (append_locked)
    pthread_mutex_lock(&h->session->append_lock);
  pthread_mutex_lock(&h->lock);
  ssize_t result = -1;
  int access_mode = h->flags & 3;
  if ((!writing && access_mode == 1) || (writing && access_mode == 0)) {
    errno = EBADF;
    goto done;
  }
  if (writing && h->session->readonly) {
    errno = EROFS;
    goto done;
  }
  off_t at = explicit_offset ? offset : h->offset;
  if (at < 0) {
    errno = EINVAL;
    goto done;
  }
  if (writing && (h->flags & FUSE_O_APPEND)) {
    fuse_attr attr;
    if (getattr_node(h->session, h->nodeid, h->fh, &attr))
      goto done;
    if (attr.size > INT64_MAX) {
      errno = EOVERFLOW;
      goto done;
    }
    at = (off_t)attr.size;
  }
  if (writing && (uint64_t)count > (uint64_t)(INT64_MAX - at)) {
    errno = EFBIG;
    goto done;
  }
  if (!writing) {
    fuse_read_in in = {.fh = h->fh, .offset = (uint64_t)at, .size = (uint32_t)count};
    unsigned char *reply = malloc(sizeof(fuse_out_header) + count);
    if (!reply) {
      errno = ENOMEM;
      goto done;
    }
    size_t len = 0;
    if (!fuse_call(h->session, FUSE_READ, h->nodeid, &in, sizeof(in), reply,
                   sizeof(fuse_out_header) + count, &len)) {
      if (len > count) {
        errno = EPROTO;
      } else {
        memcpy(buf, reply, len);
        result = (ssize_t)len;
        if (!explicit_offset)
          h->offset += result;
      }
    }
    free(reply);
  } else {
    fuse_write_in in = {.fh = h->fh, .offset = (uint64_t)at, .size = (uint32_t)count};
    unsigned char *request = malloc(sizeof(in) + count);
    unsigned char reply[sizeof(fuse_out_header) + sizeof(fuse_write_out)];
    if (!request) {
      errno = ENOMEM;
      goto done;
    }
    memcpy(request, &in, sizeof(in));
    memcpy(request + sizeof(in), buf, count);
    size_t len = 0;
    if (!fuse_call(h->session, FUSE_WRITE, h->nodeid, request, sizeof(in) + count,
                   reply, sizeof(reply), &len)) {
      fuse_write_out out = {0};
      if (len < sizeof(out))
        errno = EPROTO;
      else {
        memcpy(&out, reply, sizeof(out));
        if (out.size > count)
          errno = EPROTO;
        else {
          result = (ssize_t)out.size;
          if (!explicit_offset || (h->flags & FUSE_O_APPEND))
            h->offset = at + result;
        }
      }
    }
    free(request);
  }
done:
  pthread_mutex_unlock(&h->lock);
  if (append_locked)
    pthread_mutex_unlock(&h->session->append_lock);
  return result;
}

ssize_t eom_fuse_read(int fd, void *buf, size_t n) {
  fuse_handle *h = handle_for_fd(fd);
  return h ? transfer(h, 0, buf, n, 0, 0) : EOM_FUSE_NOT_HANDLED;
}

ssize_t eom_fuse_pread(int fd, void *buf, size_t n, off_t off) {
  fuse_handle *h = handle_for_fd(fd);
  return h ? transfer(h, 0, buf, n, off, 1) : EOM_FUSE_NOT_HANDLED;
}

ssize_t eom_fuse_write(int fd, const void *buf, size_t n) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  return transfer(h, 1, (void *)buf, n, 0, 0);
}

ssize_t eom_fuse_pwrite(int fd, const void *buf, size_t n, off_t off) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  return transfer(h, 1, (void *)buf, n, off, 1);
}

static ssize_t transfer_iov(int fd, const struct iovec *iov, int iovcnt,
                            off_t offset, int writing) {
  if (!eom_fuse_is_file_fd(fd))
    return EOM_FUSE_NOT_HANDLED;
  int valid = eom_iov_validate(iov, iovcnt, NULL);
  if (valid < 0) {
    errno = -valid;
    return -1;
  }
  if (offset < 0) {
    errno = EINVAL;
    return -1;
  }
  size_t total = 0;
  const size_t max_transfer =
      FUSE_MAX_PACKET - sizeof(fuse_in_header) - sizeof(fuse_read_in);
  for (int i = 0; i < iovcnt; i++) {
    size_t segment = 0;
    while (segment < iov[i].iov_len) {
      size_t count = iov[i].iov_len - segment;
      if (count > max_transfer)
        count = max_transfer;
      if (total > (size_t)(INT64_MAX - offset)) {
        if (total)
          return (ssize_t)total;
        errno = EINVAL;
        return -1;
      }
      off_t at = offset + (off_t)total;
      ssize_t rc = writing
                       ? eom_fuse_pwrite(fd, (const char *)iov[i].iov_base + segment,
                                         count, at)
                       : eom_fuse_pread(fd, (char *)iov[i].iov_base + segment,
                                        count, at);
      if (rc == EOM_FUSE_NOT_HANDLED) {
        if (total)
          return (ssize_t)total;
        errno = EBADF;
        return -1;
      }
      if (rc < 0)
        return total ? (ssize_t)total : -1;
      if (rc == 0)
        return (ssize_t)total;
      segment += (size_t)rc;
      total += (size_t)rc;
      if ((size_t)rc < count)
        return (ssize_t)total;
    }
  }
  return (ssize_t)total;
}

ssize_t eom_fuse_preadv(int fd, const struct iovec *iov, int iovcnt,
                        off_t offset) {
  return transfer_iov(fd, iov, iovcnt, offset, 0);
}

ssize_t eom_fuse_pwritev(int fd, const struct iovec *iov, int iovcnt,
                         off_t offset) {
  return transfer_iov(fd, iov, iovcnt, offset, 1);
}

long eom_fuse_lseek(int fd, off_t offset, int whence) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  pthread_mutex_lock(&h->lock);
  if (whence == FUSE_SEEK_DATA || whence == FUSE_SEEK_HOLE) {
    if (offset < 0) {
      pthread_mutex_unlock(&h->lock);
      errno = EINVAL;
      return -1;
    }
    if (h->session->minor < 24) {
      pthread_mutex_unlock(&h->lock);
      errno = EOPNOTSUPP;
      return -1;
    }
    fuse_lseek_in in = {
        .fh = h->fh,
        .offset = (uint64_t)offset,
        .whence = (uint32_t)whence,
    };
    fuse_lseek_out out;
    size_t reply_len = 0;
    int rc = fuse_call(h->session, FUSE_LSEEK, h->nodeid, &in, sizeof(in),
                       &out, sizeof(out), &reply_len);
    if (rc) {
      pthread_mutex_unlock(&h->lock);
      return -1;
    }
    if (reply_len != sizeof(out) || out.offset < (uint64_t)offset ||
        out.offset > INT64_MAX) {
      pthread_mutex_unlock(&h->lock);
      errno = EPROTO;
      return -1;
    }
    off_t result = (off_t)out.offset;
    h->offset = result;
    pthread_mutex_unlock(&h->lock);
    return result;
  }
  off_t base = 0, next;
  if (whence == SEEK_CUR)
    base = h->offset;
  else if (whence == SEEK_END) {
    fuse_attr attr;
    if (getattr_node(h->session, h->nodeid, h->fh, &attr)) {
      pthread_mutex_unlock(&h->lock);
      return -1;
    }
    base = (off_t)attr.size;
  } else if (whence != SEEK_SET) {
    pthread_mutex_unlock(&h->lock);
    errno = EINVAL;
    return -1;
  }
  if (__builtin_add_overflow(base, offset, &next) || next < 0) {
    pthread_mutex_unlock(&h->lock);
    errno = EINVAL;
    return -1;
  }
  h->offset = next;
  pthread_mutex_unlock(&h->lock);
  return next;
}

long eom_fuse_getdents(int fd, void *buf, size_t count) {
  fuse_handle *h = handle_for_fd(fd);
  if (!h)
    return EOM_FUSE_NOT_HANDLED;
  if (!h->directory) {
    errno = ENOTDIR;
    return -1;
  }
  if (!buf && count) {
    errno = EFAULT;
    return -1;
  }
  if (!count)
    return 0;
  size_t want = count;
  if (want > FUSE_MAX_PACKET - sizeof(fuse_in_header) - sizeof(fuse_read_in))
    want = FUSE_MAX_PACKET - sizeof(fuse_in_header) - sizeof(fuse_read_in);
  pthread_mutex_lock(&h->lock);
  fuse_read_in in = {.fh = h->fh, .offset = (uint64_t)h->offset, .size = (uint32_t)want};
  unsigned char *reply = malloc(sizeof(fuse_out_header) + want);
  if (!reply) {
    pthread_mutex_unlock(&h->lock);
    errno = ENOMEM;
    return -1;
  }
  size_t reply_len = 0;
  if (fuse_call(h->session, FUSE_READDIR, h->nodeid, &in, sizeof(in), reply,
                sizeof(fuse_out_header) + want, &reply_len)) {
    free(reply);
    pthread_mutex_unlock(&h->lock);
    return -1;
  }
  size_t src = 0, used = 0;
  while (src < reply_len) {
    if (reply_len - src < sizeof(fuse_dirent)) {
      errno = EPROTO;
      used = 0;
      break;
    }
    fuse_dirent de;
    memcpy(&de, reply + src, sizeof(de));
    size_t item = (sizeof(de) + de.namelen + 7) & ~(size_t)7;
    size_t reclen = (offsetof(struct linux_dirent64, name) + de.namelen + 1 + 7) & ~(size_t)7;
    if (item > reply_len - src || !de.namelen || de.namelen > 255) {
      errno = EPROTO;
      used = 0;
      break;
    }
    if (used + reclen > count) {
      if (!used) {
        errno = EINVAL;
        used = 0;
      }
      break;
    }
    struct linux_dirent64 *out = (struct linux_dirent64 *)((char *)buf + used);
    out->ino = de.ino;
    out->off = (int64_t)de.off;
    out->reclen = (uint16_t)reclen;
    out->type = (uint8_t)de.type;
    memcpy(out->name, reply + src + sizeof(de), de.namelen);
    out->name[de.namelen] = 0;
    used += reclen;
    h->offset = (off_t)de.off;
    src += item;
  }
  free(reply);
  pthread_mutex_unlock(&h->lock);
  return (long)used;
}

static long close_fuse_mapping(int fd, int close_host_fd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd **p = &g_fds;
  while (*p && (*p)->fd != fd)
    p = &(*p)->next;
  if (!*p) {
    pthread_mutex_unlock(&g_lock);
    return EOM_FUSE_NOT_HANDLED;
  }
  fuse_fd *e = *p;
  *p = e->next;
  fuse_session *s = e->session;
  fuse_handle *h = e->handle;
  if (s)
    s->fd_refs--;
  if (h)
    h->refs--;
  int last_handle = h && !h->refs;
  if (last_handle)
    h->session->handle_refs--;
  int last_session_fd = s && !s->fd_refs;
  if (last_session_fd) {
    pthread_mutex_lock(&s->lock);
    s->dead = 1;
    for (fuse_request *r = s->requests; r; r = r->next) {
      r->done = 1;
      r->reply_len = 0;
      pthread_cond_signal(&r->cv);
    }
    pthread_mutex_unlock(&s->lock);
  }
  pthread_mutex_unlock(&g_lock);
  free(e);
  long rc = 0;
  if (h && !h->directory && !session_is_dead(h->session)) {
    fuse_flush_in in = {.fh = h->fh, .lock_owner = (uint64_t)getpid()};
    unsigned char reply[sizeof(fuse_out_header)];
    pthread_mutex_lock(&h->lock);
    if (fuse_call(h->session, FUSE_FLUSH, h->nodeid, &in, sizeof(in), reply,
                  sizeof(reply), NULL))
      rc = -1;
    pthread_mutex_unlock(&h->lock);
  }
  if (last_handle) {
    fuse_release_in in = {
        .fh = h->fh,
        .flags = (uint32_t)h->flags,
        .release_flags = (h->flock_used &&
                          (h->session->init_flags & FUSE_FLOCK_LOCKS))
                             ? FUSE_RELEASE_FLOCK_UNLOCK
                             : 0,
        .lock_owner = h->flock_used ? h->lock_owner : 0,
    };
    unsigned char reply[sizeof(fuse_out_header)];
    if (!session_is_dead(h->session) &&
        fuse_call(h->session, h->directory ? FUSE_RELEASEDIR : FUSE_RELEASE,
                  h->nodeid, &in, sizeof(in), reply, sizeof(reply), NULL) &&
        rc == 0)
      rc = -1;
    for (size_t i = h->node_count; i; i--)
      (void)fuse_forget(h->session, h->nodes[i - 1]);
    pthread_mutex_destroy(&h->lock);
    free(h);
  }
  if (close_host_fd && close(fd) && rc == 0)
    rc = -1;
  if (s) {
    pthread_mutex_lock(&g_lock);
    session_destroy_if_unused(s);
    pthread_mutex_unlock(&g_lock);
  }
  return rc;
}

long eom_fuse_close_fd(int fd) { return close_fuse_mapping(fd, 1); }

void eom_fuse_replace_fd(int fd) { (void)close_fuse_mapping(fd, 0); }

void eom_fuse_dup_fd(int oldfd, int newfd) {
  pthread_mutex_lock(&g_lock);
  fuse_fd *old = fd_find_locked(oldfd);
  fuse_session *s = old ? old->session : NULL;
  fuse_handle *h = old ? old->handle : NULL;
  pthread_mutex_unlock(&g_lock);
  if (!s && !h)
    return;
  (void)eom_fuse_close_fd(newfd);
  (void)fd_add(newfd, s, h);
}
