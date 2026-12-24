#include "eom/fuse_fs.h"
#include "eom/guest_fcntl.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#define FUSE_MAX_PACKET (128u * 1024u)

enum {
  FUSE_LOOKUP = 1,
  FUSE_FORGET = 2,
  FUSE_GETATTR = 3,
  FUSE_SETATTR = 4,
  FUSE_READLINK = 5,
  FUSE_SYMLINK = 6,
  FUSE_OPEN = 14,
  FUSE_READ = 15,
  FUSE_WRITE = 16,
  FUSE_STATFS = 17,
  FUSE_FSYNC = 20,
  FUSE_FLUSH = 25,
  FUSE_UNLINK = 10,
  FUSE_MKDIR = 9,
  FUSE_MKNOD = 8,
  FUSE_RMDIR = 11,
  FUSE_RENAME = 12,
  FUSE_LINK = 13,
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
  FUSE_LSEEK = 46
};

#define FUSE_SETXATTR_EXT (1u << 29)
#define FUSE_POSIX_LOCKS (1u << 1)
#define FUSE_DONT_MASK (1u << 6)
#define FUSE_FLOCK_LOCKS (1u << 10)
#define FUSE_LK_FLOCK (1u << 0)
#define FUSE_RELEASE_FLOCK_UNLOCK (1u << 1)

typedef struct {
  uint32_t len, opcode;
  uint64_t unique, nodeid;
  uint32_t uid, gid, pid, padding;
} fuse_in_header;

typedef struct {
  uint32_t len;
  int32_t error;
  uint64_t unique;
} fuse_out_header;

typedef struct {
  uint64_t ino, size, blocks, atime, mtime, ctime;
  uint32_t atimensec, mtimensec, ctimensec;
  uint32_t mode, nlink, uid, gid, rdev, blksize, flags;
} fuse_attr;

typedef struct {
  uint64_t nodeid, generation, entry_valid, attr_valid;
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
  uint64_t fh;
  uint32_t open_flags, padding;
} fuse_open_out;

typedef struct {
  uint32_t flags, mode, umask, open_flags;
} fuse_create_in;

typedef struct {
  uint32_t mask, padding;
} fuse_access_in;

typedef struct {
  uint32_t valid, padding;
  uint64_t fh, size, lock_owner, atime, mtime, ctime;
  uint32_t atimensec, mtimensec, ctimensec, mode, unused4, uid, gid, unused5;
} fuse_setattr_in;

typedef struct {
  uint64_t fh;
  uint32_t fsync_flags, padding;
} fuse_fsync_in;

typedef struct {
  uint64_t fh;
  uint32_t flags, release_flags;
  uint64_t lock_owner;
} fuse_release_in;

typedef struct {
  uint64_t fh, lock_owner;
  uint32_t flush_flags, padding;
} fuse_flush_in;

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
  uint64_t offset;
} fuse_lseek_out;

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
  uint32_t size, flags, setxattr_flags, padding;
} fuse_setxattr_in;

typedef struct {
  uint32_t size, padding;
} fuse_getxattr_in;

typedef struct {
  uint32_t size, padding;
} fuse_getxattr_out;

typedef struct {
  uint64_t blocks, bfree, bavail, files, ffree;
  uint32_t bsize, namelen, frsize, padding, spare[6];
} fuse_kstatfs;

typedef struct {
  unsigned long f_type, f_bsize;
  unsigned long f_blocks, f_bfree, f_bavail, f_files, f_ffree;
  int f_fsid[2];
  unsigned long f_namelen, f_frsize, f_flags, f_spare[4];
} test_linux_statfs;

typedef struct {
  uint64_t ino, off;
  uint32_t namelen, type;
} fuse_dirent;

static int g_device_fd;
static atomic_int g_stop;
static atomic_int g_requests;
static atomic_int g_forgets;
static atomic_int g_creates;
static atomic_int g_mkdirs;
static atomic_int g_mknods;
static atomic_int g_unlinks;
static atomic_int g_rmdirs;
static atomic_int g_renames;
static atomic_int g_links;
static atomic_int g_symlinks;
static atomic_int g_readlinks;
static atomic_int g_accesses;
static atomic_int g_access_enosys;
__thread int g_guest_tid;
static atomic_int g_syncs;
static atomic_int g_flushes;
static atomic_uint_fast64_t g_file_size = 5;
static atomic_uint_fast64_t g_last_write_offset;
static atomic_uint g_file_mode = S_IFREG | 0644;
static atomic_uint g_file_uid;
static atomic_uint g_file_gid;
static atomic_uint_fast64_t g_file_atime;
static atomic_uint_fast64_t g_file_mtime;
static atomic_uint g_file_atimensec;
static atomic_uint g_file_mtimensec;
static atomic_int g_truncates;
static atomic_int g_chmods;
static atomic_int g_chowns;
static atomic_int g_utimens;
static atomic_int g_fallocates;
static atomic_int g_lseeks;
static atomic_int g_flock_releases;
static atomic_uint_fast64_t g_flock_owner;
static atomic_int g_xattr_sets;
static atomic_int g_xattr_gets;
static atomic_int g_xattr_lists;
static atomic_int g_xattr_removes;

uint32_t eom_guest_uid(void) { return (uint32_t)getuid(); }
uint32_t eom_guest_gid(void) { return (uint32_t)getgid(); }
uint32_t eom_guest_euid(void) { return (uint32_t)geteuid(); }
uint32_t eom_guest_egid(void) { return (uint32_t)getegid(); }

static fuse_attr file_attr(void) {
  return (fuse_attr){
      .ino = 2,
      .size = atomic_load_explicit(&g_file_size, memory_order_relaxed),
      .blocks = 1,
      .mode = atomic_load_explicit(&g_file_mode, memory_order_relaxed),
      .nlink = 1,
      .uid = atomic_load_explicit(&g_file_uid, memory_order_relaxed),
      .gid = atomic_load_explicit(&g_file_gid, memory_order_relaxed),
      .atime = atomic_load_explicit(&g_file_atime, memory_order_relaxed),
      .mtime = atomic_load_explicit(&g_file_mtime, memory_order_relaxed),
      .atimensec = atomic_load_explicit(&g_file_atimensec, memory_order_relaxed),
      .mtimensec = atomic_load_explicit(&g_file_mtimensec, memory_order_relaxed),
      .blksize = 4096,
  };
}

static fuse_attr created_attr(void) {
  fuse_attr attr = file_attr();
  attr.ino = 3;
  attr.mode = S_IFREG | 0640;
  return attr;
}

static fuse_attr root_attr(void) {
  return (fuse_attr){
      .ino = 1,
      .mode = S_IFDIR | 0755,
      .nlink = 2,
      .uid = (uint32_t)getuid(),
      .gid = (uint32_t)getgid(),
      .blksize = 4096,
  };
}

static size_t make_reply(unsigned char *out, const fuse_in_header *in,
                         const void *payload, size_t payload_len, int error) {
  fuse_out_header h = {
      .len = (uint32_t)(sizeof(h) + payload_len),
      .error = error,
      .unique = in->unique,
  };
  memcpy(out, &h, sizeof(h));
  if (payload_len)
    memcpy(out + sizeof(h), payload, payload_len);
  return sizeof(h) + payload_len;
}

static void *fake_fuse_daemon(void *unused) {
  (void)unused;
  unsigned char request[FUSE_MAX_PACKET];
  unsigned char reply[FUSE_MAX_PACKET];
  while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
    struct pollfd ready = {.fd = g_device_fd, .events = POLLIN};
    int poll_result = poll(&ready, 1, 10);
    if (poll_result < 0 && errno == EINTR)
      continue;
    if (poll_result < 0)
      break;
    if (!poll_result)
      continue;
    ssize_t n = read(g_device_fd, request, sizeof(request));
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
      continue;
    if (n <= 0)
      break;
    assert((size_t)n >= sizeof(fuse_in_header));
    fuse_in_header in;
    memcpy(&in, request, sizeof(in));
    assert(in.len == (uint32_t)n);
    if (in.opcode == FUSE_ACCESS) {
      assert(in.uid == 1234 && in.gid == 5678);
    } else {
      assert(in.uid == (uint32_t)geteuid());
      assert(in.gid == (uint32_t)getegid());
    }
    atomic_fetch_add_explicit(&g_requests, 1, memory_order_relaxed);
    if (in.opcode == FUSE_FORGET) {
      atomic_fetch_add_explicit(&g_forgets, 1, memory_order_relaxed);
      continue;
    }

    size_t payload_len = 0;
    int response_error = 0;
    unsigned char payload[512] = {0};
    switch (in.opcode) {
    case FUSE_INIT: {
      fuse_init_in init;
      memcpy(&init, request + sizeof(in), sizeof(init));
      uint32_t lock_and_umask_flags =
          FUSE_POSIX_LOCKS | FUSE_DONT_MASK | FUSE_FLOCK_LOCKS;
      assert((init.flags & (lock_and_umask_flags | FUSE_SETXATTR_EXT)) ==
             (lock_and_umask_flags | FUSE_SETXATTR_EXT));
      fuse_init_out out = {.major = 7,
                           .minor = 38,
                           .flags = FUSE_SETXATTR_EXT | FUSE_POSIX_LOCKS |
                                    FUSE_DONT_MASK | FUSE_FLOCK_LOCKS,
                           .max_write = 65536};
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_LOOKUP: {
      assert(in.nodeid == 1);
      assert(n > (ssize_t)(sizeof(in) + 1));
      const char *name = (char *)request + sizeof(in);
      if (!strcmp(name, "created")) {
        response_error = -ENOENT;
        break;
      }
      if (!strcmp(name, "link")) {
        fuse_entry_out out = {
            .nodeid = 5,
            .generation = 1,
            .entry_valid = 1,
            .attr_valid = 1,
            .attr = {.ino = 5, .mode = S_IFLNK | 0777, .nlink = 1},
        };
        memcpy(payload, &out, sizeof(out));
        payload_len = sizeof(out);
        break;
      }
      if (!strcmp(name, "abslink") || !strcmp(name, "loop")) {
        uint64_t nodeid = !strcmp(name, "abslink") ? 8 : 9;
        fuse_entry_out out = {
            .nodeid = nodeid,
            .generation = 1,
            .entry_valid = 1,
            .attr_valid = 1,
            .attr = {.ino = nodeid, .mode = S_IFLNK | 0777, .nlink = 1},
        };
        memcpy(payload, &out, sizeof(out));
        payload_len = sizeof(out);
        break;
      }
      assert(!strcmp(name, "file"));
      fuse_entry_out out = {
          .nodeid = 2,
          .generation = 1,
          .entry_valid = 1,
          .attr_valid = 1,
          .attr = file_attr(),
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_CREATE: {
      assert(in.nodeid == 1);
      assert(n > (ssize_t)(sizeof(in) + sizeof(fuse_create_in)));
      fuse_create_in create;
      memcpy(&create, request + sizeof(in), sizeof(create));
      assert(create.flags == O_RDWR);
      assert(create.mode == 0666);
      assert(create.umask == 0027);
      assert(!strcmp((char *)request + sizeof(in) + sizeof(create), "created"));
      atomic_fetch_add_explicit(&g_creates, 1, memory_order_relaxed);
      struct {
        fuse_entry_out entry;
        fuse_open_out opened;
      } out = {
          .entry =
              {
                  .nodeid = 3,
                  .generation = 1,
                  .entry_valid = 1,
                  .attr_valid = 1,
                  .attr = created_attr(),
              },
          .opened = {.fh = 99},
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_MKDIR: {
      assert(in.nodeid == 1);
      assert(n > (ssize_t)(sizeof(in) + sizeof(fuse_mkdir_in)));
      fuse_mkdir_in mkdir;
      memcpy(&mkdir, request + sizeof(in), sizeof(mkdir));
      assert(mkdir.mode == 0777);
      assert(mkdir.umask == 0027);
      assert(!strcmp((char *)request + sizeof(in) + sizeof(mkdir), "newdir"));
      atomic_fetch_add_explicit(&g_mkdirs, 1, memory_order_relaxed);
      fuse_entry_out out = {
          .nodeid = 4,
          .generation = 1,
          .entry_valid = 1,
          .attr_valid = 1,
          .attr = {.ino = 4, .mode = S_IFDIR | 0750, .nlink = 2},
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_MKNOD: {
      fuse_mknod_in in_mknod;
      assert(in.nodeid == 1 && n >= (ssize_t)(sizeof(in) + sizeof(in_mknod)));
      memcpy(&in_mknod, request + sizeof(in), sizeof(in_mknod));
      const char *name = (char *)request + sizeof(in) + sizeof(in_mknod);
      assert(!strcmp(name, "devnode"));
      assert(in_mknod.mode == (S_IFCHR | 0666));
      assert(in_mknod.rdev == 0x1234 && in_mknod.umask == 0027);
      fuse_entry_out out = {
          .nodeid = 10,
          .generation = 1,
          .entry_valid = 1,
          .attr_valid = 1,
          .attr = {.ino = 10,
                   .mode = S_IFCHR | 0640,
                   .nlink = 1,
                   .rdev = 0x1234},
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      atomic_fetch_add_explicit(&g_mknods, 1, memory_order_relaxed);
      break;
    }
    case FUSE_UNLINK:
      assert(in.nodeid == 1);
      assert(!strcmp((char *)request + sizeof(in), "file"));
      atomic_fetch_add_explicit(&g_unlinks, 1, memory_order_relaxed);
      break;
    case FUSE_RMDIR:
      assert(in.nodeid == 1);
      assert(!strcmp((char *)request + sizeof(in), "newdir"));
      atomic_fetch_add_explicit(&g_rmdirs, 1, memory_order_relaxed);
      break;
    case FUSE_RENAME: {
      assert(in.nodeid == 1);
      fuse_rename_in rename;
      memcpy(&rename, request + sizeof(in), sizeof(rename));
      assert(rename.newdir == 1);
      const char *old_name = (char *)request + sizeof(in) + sizeof(rename);
      const char *new_name = old_name + strlen(old_name) + 1;
      assert(!strcmp(old_name, "file"));
      assert(!strcmp(new_name, "renamed"));
      atomic_fetch_add_explicit(&g_renames, 1, memory_order_relaxed);
      break;
    }
    case FUSE_RENAME2: {
      assert(in.nodeid == 1);
      fuse_rename2_in rename;
      memcpy(&rename, request + sizeof(in), sizeof(rename));
      assert(rename.newdir == 1 && rename.flags == 1);
      const char *old_name =
          (char *)request + sizeof(in) + sizeof(rename);
      const char *new_name = old_name + strlen(old_name) + 1;
      assert(!strcmp(old_name, "file"));
      assert(!strcmp(new_name, "renamed"));
      atomic_fetch_add_explicit(&g_renames, 1, memory_order_relaxed);
      break;
    }
    case FUSE_LINK: {
      assert(in.nodeid == 1);
      fuse_link_in link;
      memcpy(&link, request + sizeof(in), sizeof(link));
      assert(link.oldnodeid == 2);
      assert(!strcmp((char *)request + sizeof(in) + sizeof(link), "hardlink"));
      atomic_fetch_add_explicit(&g_links, 1, memory_order_relaxed);
      fuse_entry_out out = {
          .nodeid = 2,
          .generation = 1,
          .entry_valid = 1,
          .attr_valid = 1,
          .attr = file_attr(),
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_SYMLINK: {
      assert(in.nodeid == 1);
      const char *name = (char *)request + sizeof(in);
      const char *target = name + strlen(name) + 1;
      assert(!strcmp(name, "newlink"));
      assert(!strcmp(target, "file"));
      atomic_fetch_add_explicit(&g_symlinks, 1, memory_order_relaxed);
      fuse_entry_out out = {
          .nodeid = 6,
          .generation = 1,
          .entry_valid = 1,
          .attr_valid = 1,
          .attr = {.ino = 6, .mode = S_IFLNK | 0777, .nlink = 1},
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_READLINK: {
      const char *target = in.nodeid == 5   ? "file"
                           : in.nodeid == 8 ? "/mnt/fuse/file"
                                            : "loop";
      assert(in.nodeid == 5 || in.nodeid == 8 || in.nodeid == 9);
      payload_len = strlen(target);
      memcpy(payload, target, payload_len);
      atomic_fetch_add_explicit(&g_readlinks, 1, memory_order_relaxed);
      break;
    }
    case FUSE_GETATTR: {
      fuse_attr_out out = {
          .attr_valid = 1,
          .attr = in.nodeid == 1
                      ? root_attr()
                      : (in.nodeid == 3
                             ? created_attr()
                             : (in.nodeid == 5 || in.nodeid == 8 ||
                                        in.nodeid == 9
                                    ? (fuse_attr){.ino = in.nodeid,
                                                  .mode = S_IFLNK | 0777,
                                                  .nlink = 1}
                                    : file_attr())),
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_SETATTR: {
      assert(in.nodeid == 2);
      assert(n == (ssize_t)(sizeof(in) + sizeof(fuse_setattr_in)));
      fuse_setattr_in setattr;
      memcpy(&setattr, request + sizeof(in), sizeof(setattr));
      assert(setattr.fh == 0 || setattr.fh == 77);
      if (setattr.valid == (1u << 3)) {
        atomic_store_explicit(&g_file_size, setattr.size, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_truncates, 1, memory_order_relaxed);
      } else if (setattr.valid == 1u) {
        assert(setattr.mode == 0600 || setattr.mode == 0640);
        atomic_store_explicit(&g_file_mode, S_IFREG | setattr.mode,
                              memory_order_relaxed);
        atomic_fetch_add_explicit(&g_chmods, 1, memory_order_relaxed);
      } else if (setattr.valid == ((1u << 1) | (1u << 2)) ||
                 setattr.valid == (1u << 2)) {
        if (setattr.valid & (1u << 1))
          atomic_store_explicit(&g_file_uid, setattr.uid, memory_order_relaxed);
        if (setattr.valid & (1u << 2))
          atomic_store_explicit(&g_file_gid, setattr.gid, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_chowns, 1, memory_order_relaxed);
      } else {
        assert(setattr.valid == (1u << 4) ||
               setattr.valid == ((1u << 7) | (1u << 8)));
        if (setattr.valid == (1u << 4)) {
          atomic_store_explicit(&g_file_atime, setattr.atime, memory_order_relaxed);
          atomic_store_explicit(&g_file_atimensec, setattr.atimensec,
                                memory_order_relaxed);
        }
        atomic_fetch_add_explicit(&g_utimens, 1, memory_order_relaxed);
      }
      fuse_attr_out out = {.attr_valid = 1, .attr = file_attr()};
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_STATFS: {
      fuse_kstatfs out = {
          .blocks = 1000,
          .bfree = 250,
          .bavail = 200,
          .files = 100,
          .ffree = 50,
          .bsize = 4096,
          .namelen = 255,
          .frsize = 1024,
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_ACCESS: {
      assert(n == (ssize_t)(sizeof(in) + sizeof(fuse_access_in)));
      fuse_access_in access;
      memcpy(&access, request + sizeof(in), sizeof(access));
      atomic_fetch_add_explicit(&g_accesses, 1, memory_order_relaxed);
      if (atomic_exchange_explicit(&g_access_enosys, 0, memory_order_relaxed))
        response_error = -ENOSYS;
      else if (access.mask == W_OK)
        response_error = -EACCES;
      else
        assert(access.mask == R_OK || access.mask == X_OK);
      break;
    }
    case FUSE_FSYNC:
    case FUSE_FSYNCDIR: {
      assert(n == (ssize_t)(sizeof(in) + sizeof(fuse_fsync_in)));
      fuse_fsync_in sync;
      memcpy(&sync, request + sizeof(in), sizeof(sync));
      assert((sync.fh == 77 || sync.fh == 88) &&
             (sync.fsync_flags == 0 || sync.fsync_flags == 1));
      atomic_fetch_add_explicit(&g_syncs, 1, memory_order_relaxed);
      break;
    }
    case FUSE_FLUSH: {
      assert(n == (ssize_t)(sizeof(in) + sizeof(fuse_flush_in)));
      fuse_flush_in flush;
      memcpy(&flush, request + sizeof(in), sizeof(flush));
      assert((flush.fh == 77 || flush.fh == 99) && flush.flush_flags == 0);
      assert(flush.lock_owner == (uint64_t)getpid());
      atomic_fetch_add_explicit(&g_flushes, 1, memory_order_relaxed);
      break;
    }
    case FUSE_OPEN: {
      fuse_open_out out = {.fh = in.nodeid == 3 ? 99 : 77};
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_OPENDIR: {
      fuse_open_out out = {.fh = 88};
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_READ: {
      fuse_read_in in_read;
      memcpy(&in_read, request + sizeof(in), sizeof(in_read));
      assert(in_read.fh == 77 && in_read.size <= 5);
      if (in_read.offset < 5) {
        payload_len = in_read.size;
        if (payload_len > 5 - (size_t)in_read.offset)
          payload_len = 5 - (size_t)in_read.offset;
        const char content[] = "fused";
        memcpy(payload, content + (size_t)in_read.offset, payload_len);
      }
      break;
    }
    case FUSE_WRITE: {
      fuse_write_in in_write;
      memcpy(&in_write, request + sizeof(in), sizeof(in_write));
      assert(in_write.fh == 77 || in_write.fh == 99);
      assert(in.len == sizeof(in) + sizeof(in_write) + in_write.size);
      atomic_store_explicit(&g_last_write_offset, in_write.offset,
                            memory_order_relaxed);
      uint64_t file_size =
          atomic_load_explicit(&g_file_size, memory_order_relaxed);
      uint64_t end = in_write.offset + in_write.size;
      if (end > file_size)
        atomic_store_explicit(&g_file_size, end, memory_order_relaxed);
      fuse_write_out out = {.size = in_write.size};
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_FALLOCATE: {
      fuse_fallocate_in in_fallocate;
      assert(n == (ssize_t)(sizeof(in) + sizeof(in_fallocate)));
      memcpy(&in_fallocate, request + sizeof(in), sizeof(in_fallocate));
      assert(in.nodeid == 2 && in_fallocate.fh == 77);
      assert(in_fallocate.offset == 4 && in_fallocate.length == 4096);
      assert(in_fallocate.mode == 0x10);
      atomic_fetch_add_explicit(&g_fallocates, 1, memory_order_relaxed);
      break;
    }
    case FUSE_LSEEK: {
      fuse_lseek_in in_lseek;
      assert(n == (ssize_t)(sizeof(in) + sizeof(in_lseek)));
      memcpy(&in_lseek, request + sizeof(in), sizeof(in_lseek));
      assert(in.nodeid == 2 && in_lseek.fh == 77 && in_lseek.offset == 1);
      assert(in_lseek.whence == 3 || in_lseek.whence == 4);
      fuse_lseek_out out = {
          .offset = in_lseek.offset + (in_lseek.whence == 3 ? 2 : 5),
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      atomic_fetch_add_explicit(&g_lseeks, 1, memory_order_relaxed);
      break;
    }
    case FUSE_GETLK: {
      fuse_lk_in in_lock;
      assert(n == (ssize_t)(sizeof(in) + sizeof(in_lock)));
      memcpy(&in_lock, request + sizeof(in), sizeof(in_lock));
      assert(in.pid == 123);
      assert(in.nodeid == 2 && in_lock.fh == 77 &&
             in_lock.owner == (uint64_t)getpid());
      assert(in_lock.lk.start == 2 && in_lock.lk.end == 5 &&
             in_lock.lk.type == 1 && in_lock.lk.pid == (uint32_t)getpid() &&
             in_lock.lk_flags == 0);
      fuse_lk_out out = {
          .lk = {.start = 3, .end = 7, .type = 1, .pid = 42},
      };
      memcpy(payload, &out, sizeof(out));
      payload_len = sizeof(out);
      break;
    }
    case FUSE_SETLK:
    case FUSE_SETLKW: {
      fuse_lk_in in_lock;
      assert(n == (ssize_t)(sizeof(in) + sizeof(in_lock)));
      memcpy(&in_lock, request + sizeof(in), sizeof(in_lock));
      assert(in.nodeid == 2 && in_lock.fh == 77);
      if (in_lock.lk_flags == FUSE_LK_FLOCK) {
        assert(in_lock.owner != 0 && in.opcode == FUSE_SETLK &&
               in_lock.lk.start == 0 &&
               in_lock.lk.end == UINT64_MAX && in_lock.lk.type == 1);
        atomic_store_explicit(&g_flock_owner, in_lock.owner,
                              memory_order_relaxed);
      } else {
        assert(in_lock.owner == (uint64_t)getpid() &&
               in_lock.lk.pid == (uint32_t)getpid());
        if (in_lock.lk.start == 4) {
          assert(in.opcode == FUSE_SETLK && in_lock.lk.end == UINT64_MAX &&
                 in_lock.lk.type == 1);
        } else if (in_lock.lk.start == 3) {
          assert(in.opcode == FUSE_SETLK && in_lock.lk.end == 4 &&
                 in_lock.lk.type == 1);
        } else {
          assert(in_lock.lk_flags == 0 && in_lock.lk.start == 2 &&
                 in_lock.lk.end == 5 && in_lock.lk.type == 1);
        }
      }
      break;
    }
    case FUSE_SETXATTR: {
      fuse_setxattr_in in_xattr;
      assert(in.nodeid == 2 && n >= (ssize_t)(sizeof(in) + sizeof(in_xattr)));
      memcpy(&in_xattr, request + sizeof(in), sizeof(in_xattr));
      const char *name = (char *)request + sizeof(in) + sizeof(in_xattr);
      const char *value = name + strlen(name) + 1;
      assert(in_xattr.size == 3 && in_xattr.flags == 1);
      assert(!strcmp(name, "user.test") && !memcmp(value, "xyz", 3));
      atomic_fetch_add_explicit(&g_xattr_sets, 1, memory_order_relaxed);
      break;
    }
    case FUSE_GETXATTR: {
      fuse_getxattr_in in_xattr;
      assert(in.nodeid == 2 && n > (ssize_t)(sizeof(in) + sizeof(in_xattr)));
      memcpy(&in_xattr, request + sizeof(in), sizeof(in_xattr));
      const char *name = (char *)request + sizeof(in) + sizeof(in_xattr);
      assert(!strcmp(name, "user.test"));
      if (!in_xattr.size) {
        fuse_getxattr_out out = {.size = 3};
        memcpy(payload, &out, sizeof(out));
        payload_len = sizeof(out);
      } else if (in_xattr.size < 3) {
        response_error = -ERANGE;
      } else {
        memcpy(payload, "xyz", 3);
        payload_len = 3;
      }
      atomic_fetch_add_explicit(&g_xattr_gets, 1, memory_order_relaxed);
      break;
    }
    case FUSE_LISTXATTR: {
      fuse_getxattr_in in_xattr;
      assert(in.nodeid == 2 && n == (ssize_t)(sizeof(in) + sizeof(in_xattr)));
      memcpy(&in_xattr, request + sizeof(in), sizeof(in_xattr));
      if (!in_xattr.size) {
        fuse_getxattr_out out = {.size = 10};
        memcpy(payload, &out, sizeof(out));
        payload_len = sizeof(out);
      } else {
        assert(in_xattr.size >= 10);
        memcpy(payload, "user.test", 10);
        payload_len = 10;
      }
      atomic_fetch_add_explicit(&g_xattr_lists, 1, memory_order_relaxed);
      break;
    }
    case FUSE_REMOVEXATTR: {
      const char *name = (char *)request + sizeof(in);
      assert(in.nodeid == 2 && !strcmp(name, "user.test"));
      atomic_fetch_add_explicit(&g_xattr_removes, 1, memory_order_relaxed);
      break;
    }
    case FUSE_READDIR: {
      fuse_dirent entry = {.ino = 2, .off = 1, .namelen = 4, .type = 8};
      memcpy(payload, &entry, sizeof(entry));
      memcpy(payload + sizeof(entry), "file", 4);
      payload_len = (sizeof(entry) + 4 + 7) & ~(size_t)7;
      break;
    }
    case FUSE_RELEASE: {
      fuse_release_in release;
      assert(n == (ssize_t)(sizeof(in) + sizeof(release)));
      memcpy(&release, request + sizeof(in), sizeof(release));
      assert((release.fh == 77 || release.fh == 99) &&
             (release.release_flags == 0 ||
              release.release_flags == FUSE_RELEASE_FLOCK_UNLOCK));
      if (release.release_flags == FUSE_RELEASE_FLOCK_UNLOCK) {
        assert(release.lock_owner != 0 &&
               release.lock_owner == atomic_load_explicit(
                                         &g_flock_owner, memory_order_relaxed));
        atomic_fetch_add_explicit(&g_flock_releases, 1, memory_order_relaxed);
      } else {
        assert(release.lock_owner == 0);
      }
      break;
    }
    case FUSE_RELEASEDIR:
      break;
    default:
      assert(!"unexpected FUSE opcode");
    }
    size_t reply_len =
        make_reply(reply, &in, payload, payload_len, response_error);
    assert(eom_fuse_device_write(g_device_fd, reply, reply_len) ==
           (long)reply_len);
  }
  return NULL;
}

int main(void) {
  atomic_store_explicit(&g_file_uid, (uint32_t)getuid(), memory_order_relaxed);
  atomic_store_explicit(&g_file_gid, (uint32_t)getgid(), memory_order_relaxed);
  g_device_fd = eom_fuse_open_device(O_RDWR | O_NONBLOCK);
  assert(g_device_fd >= 0);
  fuse_out_header malformed = {
      .len = sizeof(fuse_out_header),
      .error = -4096,
  };
  errno = 0;
  assert(eom_fuse_device_write(g_device_fd, &malformed, sizeof(malformed)) == -1);
  assert(errno == EINVAL);

  pthread_t daemon;
  assert(pthread_create(&daemon, NULL, fake_fuse_daemon, NULL) == 0);

  char options[128];
  snprintf(options, sizeof(options), "fd=%d,rootmode=40000,user_id=%u,group_id=%u",
           g_device_fd, (unsigned)getuid(), (unsigned)getgid());
  assert(eom_fuse_mount(g_device_fd, "/mnt/fuse", "fuse", 0, options) == 0);
  assert(eom_fuse_path_mounted("/mnt/fuse/file"));

  test_linux_statfs fs = {0};
  assert(eom_fuse_statfs_path("/mnt/fuse", &fs) == 0);
  assert(fs.f_type == 0x65735546UL && fs.f_blocks == 1000 && fs.f_bfree == 250);
  assert(fs.f_bavail == 200 && fs.f_files == 100 && fs.f_ffree == 50);
  assert(fs.f_bsize == 4096 && fs.f_frsize == 1024 && fs.f_namelen == 255);

  linux_stat_t st;
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == 0);
  assert(st.ino == 2 && st.size == 5 && S_ISREG(st.mode));
  assert(eom_fuse_stat_path("/mnt/fuse/link", &st) == 0);
  assert(st.ino == 2 && S_ISREG(st.mode));
  assert(eom_fuse_stat_path("/mnt/fuse/abslink", &st) == 0);
  assert(st.ino == 2 && S_ISREG(st.mode));
  errno = 0;
  assert(eom_fuse_stat_path("/mnt/fuse/loop", &st) == -1);
  assert(errno == ELOOP);
  assert(eom_fuse_lstat_path("/mnt/fuse/link", &st) == 0);
  assert(st.ino == 5 && S_ISLNK(st.mode));
  errno = 0;
  assert(eom_fuse_chmod_path_flags("/mnt/fuse/link", 0600, 1) == -1);
  assert(errno == EOPNOTSUPP);
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_SET,
                        "user.test", "xyz", 3, 1, 0) == 0);
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_GET,
                        "user.test", NULL, 0, 0, 0) == 3);
  char xattr_value[4] = {0};
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_GET,
                        "user.test", xattr_value, 3, 0, 0) == 3);
  assert(!memcmp(xattr_value, "xyz", 3));
  assert(eom_fuse_xattr(-1, "/mnt/fuse/link", EOM_FUSE_XATTR_GET,
                        "user.test", xattr_value, 3, 0, 0) == 3);
  errno = 0;
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_GET,
                        "user.test", xattr_value, 2, 0, 0) == -1);
  assert(errno == ERANGE);
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_LIST, NULL,
                        NULL, 0, 0, 0) == 10);
  char xattr_list[10] = {0};
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_LIST, NULL,
                        xattr_list, sizeof(xattr_list), 0, 0) == 10);
  assert(!memcmp(xattr_list, "user.test", 10));
  assert(eom_fuse_xattr(-1, "/mnt/fuse/file", EOM_FUSE_XATTR_REMOVE,
                        "user.test", NULL, 0, 0, 0) == 0);
  char link_target[8] = {0};
  assert(eom_fuse_readlink_path("/mnt/fuse/link", link_target,
                                sizeof(link_target)) == 4);
  assert(!memcmp(link_target, "file", 4));
  assert(eom_fuse_readlink_path("/mnt/fuse/link", link_target, 2) == 2);
  assert(!memcmp(link_target, "fi", 2));
  errno = 0;
  assert(eom_fuse_readlink_path("/mnt/fuse/file", link_target,
                                sizeof(link_target)) == -1);
  assert(errno == EINVAL);
  assert(eom_fuse_symlink_path("file", "/mnt/fuse/newlink") == 0);
  assert(eom_fuse_rename_path("/mnt/fuse/file", "/mnt/fuse/renamed", 0) == 0);
  assert(eom_fuse_rename_path("/mnt/fuse/file", "/mnt/fuse/renamed", 1) == 0);
  assert(eom_fuse_link_path("/mnt/fuse/file", "/mnt/fuse/hardlink", 0) == 0);
  errno = 0;
  assert(eom_fuse_link_path("/mnt/fuse/file", "/mnt/fuse/hardlink2", 0x8000) ==
         -1);
  assert(errno == EINVAL);
  errno = 0;
  assert(eom_fuse_link_path("/mnt/fuse/file", "/mnt/fuse/hardlink2", 0x400) ==
         -1);
  assert(errno == EOPNOTSUPP);
  assert(eom_fuse_access_path("/mnt/fuse/file", R_OK, 1234, 5678) == 0);
  errno = 0;
  assert(eom_fuse_access_path("/mnt/fuse/file", W_OK, 1234, 5678) == -1);
  assert(errno == EACCES);
  atomic_store_explicit(&g_access_enosys, 1, memory_order_relaxed);
  errno = 0;
  assert(eom_fuse_access_path("/mnt/fuse/file", X_OK, 1234, 5678) == -1);
  assert(errno == EACCES);
  assert(eom_fuse_chmod_path("/mnt/fuse/file", 0600) == 0);
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == 0 &&
         st.mode == (S_IFREG | 0600));
  assert(eom_fuse_chown_path("/mnt/fuse/file", 123, 456, 0) == 0);
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == 0 &&
         st.uid == 123 && st.gid == 456);
  struct timespec times[2] = {{.tv_sec = 12, .tv_nsec = 345},
                              {.tv_sec = 13, .tv_nsec = 1073741822L}};
  assert(eom_fuse_utimens_path("/mnt/fuse/file", times, 0) == 0);
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == 0 &&
         st.atim[0] == 12 && st.atim[1] == 345);

  errno = 0;
  assert(eom_fuse_open_path("/mnt/fuse/file", 0x40 | 0x80 | O_RDWR, 0666) ==
         -1);
  assert(errno == EEXIST);

  int existing_create =
      (int)eom_fuse_open_path("/mnt/fuse/file", 0x40 | O_RDWR, 0666);
  assert(existing_create >= 0);
  assert(eom_fuse_close_fd(existing_create) == 0);
  errno = 0;
  assert(eom_fuse_open_path("/mnt/fuse/link", O_RDONLY | 0x20000, 0) == -1);
  assert(errno == ELOOP);
  int linked = (int)eom_fuse_open_path("/mnt/fuse/link", O_RDONLY, 0);
  assert(linked >= 0 && eom_fuse_close_fd(linked) == 0);

  eom_fuse_set_umask(0027);
  int created =
      (int)eom_fuse_open_path("/mnt/fuse/created", 0x40 | O_RDWR, 0666);
  assert(created >= 0);
  assert(eom_fuse_fstat(created, &st) == 0 && st.ino == 3 &&
         st.mode == (S_IFREG | 0640));
  assert(eom_fuse_close_fd(created) == 0);
  assert(eom_fuse_mkdir_path("/mnt/fuse/newdir", 0777) == 0);
  assert(eom_fuse_mknod_path("/mnt/fuse/devnode", S_IFCHR | 0666, 0x1234) ==
         0);
  errno = 0;
  assert(eom_fuse_mknod_path("/mnt/fuse/badnode", S_IFDIR | 0755, 0) == -1);
  assert(errno == EINVAL);
  eom_fuse_set_umask(0022);

  int fd = (int)eom_fuse_open_path("/mnt/fuse/file", O_RDWR, 0);
  assert(fd >= 0 && eom_fuse_is_file_fd(fd));
  eom_flock record_lock = {
      .type = 1, .whence = SEEK_SET, .start = 2, .len = 4, .pid = 0};
  g_guest_tid = 123;
  assert(eom_fuse_fcntl(fd, 5, (long)(uintptr_t)&record_lock) == 0);
  g_guest_tid = 0;
  assert(record_lock.type == 1 && record_lock.whence == SEEK_SET &&
         record_lock.start == 3 && record_lock.len == 5 &&
         record_lock.pid == 42);
  record_lock.type = 2;
  errno = 0;
  assert(eom_fuse_fcntl(fd, 5, (long)(uintptr_t)&record_lock) == -1);
  assert(errno == EINVAL);
  record_lock = (eom_flock){
      .type = 1, .whence = SEEK_SET, .start = 2, .len = 4, .pid = 0};
  assert(eom_fuse_fcntl(fd, 6, (long)(uintptr_t)&record_lock) == 0);
  assert(eom_fuse_fcntl(fd, 7, (long)(uintptr_t)&record_lock) == 0);
  assert(eom_fuse_flock(fd, LOCK_EX | LOCK_NB) == 0);
  record_lock = (eom_flock){
      .type = 1, .whence = SEEK_END, .start = -1, .len = 0};
  assert(eom_fuse_fcntl(fd, 6, (long)(uintptr_t)&record_lock) == 0);
  record_lock = (eom_flock){
      .type = 1, .whence = SEEK_SET, .start = 5, .len = -2};
  assert(eom_fuse_fcntl(fd, 6, (long)(uintptr_t)&record_lock) == 0);
  record_lock = (eom_flock){
      .type = 1, .whence = SEEK_SET, .start = 0, .len = -1};
  errno = 0;
  assert(eom_fuse_fcntl(fd, 6, (long)(uintptr_t)&record_lock) == -1);
  assert(errno == EINVAL);
  memset(xattr_value, 0, sizeof(xattr_value));
  assert(eom_fuse_xattr(fd, NULL, EOM_FUSE_XATTR_GET, "user.test",
                        xattr_value, 3, 0, 0) == 3);
  assert(!memcmp(xattr_value, "xyz", 3));
  assert(eom_fuse_fstat(fd, &st) == 0 && st.ino == 2);
  assert(eom_fuse_fchmod(fd, 0640) == 0);
  assert(eom_fuse_fstat(fd, &st) == 0 && st.mode == (S_IFREG | 0640));
  assert(eom_fuse_fchown(fd, -1, 789) == 0);
  assert(eom_fuse_fstat(fd, &st) == 0 && st.gid == 789);
  assert(eom_fuse_futimens(fd, NULL) == 0);
  memset(&fs, 0, sizeof(fs));
  assert(eom_fuse_fstatfs(fd, &fs) == 0 && fs.f_blocks == 1000);
  char data[8] = {0};
  assert(eom_fuse_read(fd, data, 5) == 5);
  assert(!memcmp(data, "fused", 5));
  assert(eom_fuse_pread(fd, data, 3, 1) == 3);
  assert(!memcmp(data, "use", 3));
  char first[2] = {0}, second[3] = {0};
  struct iovec read_iov[] = {{.iov_base = first, .iov_len = sizeof(first)},
                             {.iov_base = second, .iov_len = sizeof(second)}};
  assert(eom_fuse_preadv(fd, read_iov, 2, 0) == 5);
  assert(!memcmp(first, "fu", 2) && !memcmp(second, "sed", 3));
  const char write_first[] = "xy";
  const char write_second[] = "z";
  struct iovec write_iov[] = {
      {.iov_base = (void *)write_first, .iov_len = 2},
      {.iov_base = (void *)write_second, .iov_len = 1},
  };
  assert(eom_fuse_pwritev(fd, write_iov, 2, 1) == 3);
  assert(eom_fuse_write(fd, "ok", 2) == 2);
  assert(eom_fuse_lseek(fd, 1, 3) == 3);
  assert(eom_fuse_lseek(fd, 1, 4) == 6);
  assert(eom_fuse_fsync(fd, 0) == 0);
  assert(eom_fuse_fsync(fd, 1) == 0);
  assert(eom_fuse_lseek(fd, 0, SEEK_END) == 7);
  assert(eom_fuse_ftruncate(fd, 3) == 0);
  assert(eom_fuse_fstat(fd, &st) == 0 && st.size == 3);
  assert(eom_fuse_fallocate(fd, 0x10, 4, 4096) == 0);
  assert(atomic_load_explicit(&g_fallocates, memory_order_relaxed) == 1);
  errno = 0;
  assert(eom_fuse_fallocate(fd, 0, -1, 1) == -1 && errno == EINVAL);
  assert(eom_fuse_close_fd(fd) == 0);
  assert(!eom_fuse_is_file_fd(fd));

  int append_fd =
      (int)eom_fuse_open_path("/mnt/fuse/file", O_WRONLY | 0x400, 0);
  assert(append_fd >= 0);
  assert(eom_fuse_write(append_fd, "a", 1) == 1);
  assert(atomic_load_explicit(&g_last_write_offset, memory_order_relaxed) == 3);
  assert(eom_fuse_lseek(append_fd, 0, SEEK_CUR) == 4);
  assert(eom_fuse_close_fd(append_fd) == 0);

  int read_only = (int)eom_fuse_open_path("/mnt/fuse/file", O_RDONLY, 0);
  assert(read_only >= 0);
  record_lock = (eom_flock){
      .type = 1, .whence = SEEK_SET, .start = 0, .len = 1};
  errno = 0;
  assert(eom_fuse_fcntl(read_only, 6, (long)(uintptr_t)&record_lock) == -1);
  assert(errno == EBADF);
  errno = 0;
  assert(eom_fuse_fallocate(read_only, 0, 0, 1) == -1 && errno == EBADF);
  assert(eom_fuse_close_fd(read_only) == 0);

  int truncated = (int)eom_fuse_open_path("/mnt/fuse/file", O_RDWR | 0x200, 0);
  assert(truncated >= 0);
  assert(eom_fuse_fstat(truncated, &st) == 0 && st.size == 0);
  assert(eom_fuse_close_fd(truncated) == 0);
  assert(eom_fuse_truncate_path("/mnt/fuse/file", 2) == 0);
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == 0 && st.size == 2);

  int dir = (int)eom_fuse_open_path("/mnt/fuse", O_RDONLY | O_DIRECTORY, 0);
  assert(dir >= 0 && eom_fuse_is_file_fd(dir));
  unsigned char dentries[128] = {0};
  long dentries_len = eom_fuse_getdents(dir, dentries, sizeof(dentries));
  assert(dentries_len > 0);
  assert(strstr((char *)dentries + offsetof(struct {
                  uint64_t ino;
                  int64_t off;
                  uint16_t reclen;
                  uint8_t type;
                  char name[];
                }, name), "file"));
  assert(eom_fuse_fsync(dir, 0) == 0);
  assert(eom_fuse_close_fd(dir) == 0);
  assert(eom_fuse_unlink_path("/mnt/fuse/file", 0) == 0);
  assert(eom_fuse_unlink_path("/mnt/fuse/newdir", 0x200) == 0);

  assert(eom_fuse_close_fd(g_device_fd) == 0);
  errno = 0;
  assert(eom_fuse_stat_path("/mnt/fuse/file", &st) == -1);
  assert(errno == ENODEV);
  assert(eom_fuse_unmount("/mnt/fuse", 0) == 0);
  assert(!eom_fuse_path_mounted("/mnt/fuse/file"));
  atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
  assert(pthread_join(daemon, NULL) == 0);
  assert(atomic_load_explicit(&g_requests, memory_order_relaxed) >= 8);
  assert(atomic_load_explicit(&g_forgets, memory_order_relaxed) >= 1);
  assert(atomic_load_explicit(&g_flock_releases, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_creates, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_mkdirs, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_mknods, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_unlinks, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_rmdirs, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_renames, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_links, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_symlinks, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_readlinks, memory_order_relaxed) == 46);
  assert(atomic_load_explicit(&g_accesses, memory_order_relaxed) == 3);
  assert(atomic_load_explicit(&g_syncs, memory_order_relaxed) == 3);
  assert(atomic_load_explicit(&g_flushes, memory_order_relaxed) == 7);
  assert(atomic_load_explicit(&g_truncates, memory_order_relaxed) == 3);
  assert(atomic_load_explicit(&g_chmods, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_chowns, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_utimens, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_lseeks, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_xattr_sets, memory_order_relaxed) == 1);
  assert(atomic_load_explicit(&g_xattr_gets, memory_order_relaxed) == 5);
  assert(atomic_load_explicit(&g_xattr_lists, memory_order_relaxed) == 2);
  assert(atomic_load_explicit(&g_xattr_removes, memory_order_relaxed) == 1);
  puts("guest FUSE protocol regression: ok");
  return 0;
}
