#ifndef ELFONMAC_FUSE_FS_H
#define ELFONMAC_FUSE_FS_H

#include "eom/linuxfs.h"
#include <stddef.h>
#include <time.h>
#include <sys/types.h>
#include <sys/uio.h>

#define EOM_FUSE_NOT_HANDLED (-2)

enum {
  EOM_FUSE_XATTR_SET,
  EOM_FUSE_XATTR_GET,
  EOM_FUSE_XATTR_LIST,
  EOM_FUSE_XATTR_REMOVE
};

int eom_fuse_open_device(int flags);
int eom_fuse_is_device_fd(int fd);
int eom_fuse_is_file_fd(int fd);
int eom_fuse_mount(int fd, const char *target, const char *type,
                   unsigned long flags, const char *options);
int eom_fuse_unmount(const char *target, int flags);
int eom_fuse_path_mounted(const char *path);
int eom_fuse_resolve_path(int dirfd, const char *path, char *out,
                          size_t cap);
int eom_fuse_fd_path(int fd, char *out, size_t cap);
long eom_fuse_open_path(const char *path, int flags, int mode);
long eom_fuse_mkdir_path(const char *path, int mode);
long eom_fuse_mknod_path(const char *path, mode_t mode, uint64_t dev);
long eom_fuse_unlink_path(const char *path, int flags);
long eom_fuse_rename_path(const char *oldpath, const char *newpath,
                          unsigned flags);
long eom_fuse_link_path(const char *oldpath, const char *newpath, int flags);
long eom_fuse_symlink_path(const char *target, const char *path);
long eom_fuse_readlink_path(const char *path, char *buf, size_t bufsiz);
long eom_fuse_xattr(int fd, const char *path, int op, const char *name,
                    void *value, size_t size, int flags, int nofollow);
long eom_fuse_statfs_path(const char *path, void *buf);
long eom_fuse_fsync(int fd, int datasync);
long eom_fuse_fcntl(int fd, int command, long argument);
long eom_fuse_flock(int fd, int operation);
long eom_fuse_truncate_path(const char *path, int64_t length);
long eom_fuse_ftruncate(int fd, int64_t length);
long eom_fuse_fallocate(int fd, int mode, int64_t offset, int64_t length);
long eom_fuse_stat_path(const char *path, linux_stat_t *st);
long eom_fuse_lstat_path(const char *path, linux_stat_t *st);
long eom_fuse_access_path(const char *path, int mode, unsigned uid,
                          unsigned gid);
long eom_fuse_chmod_path(const char *path, mode_t mode);
long eom_fuse_chmod_path_flags(const char *path, mode_t mode, int nofollow);
long eom_fuse_chown_path(const char *path, int uid, int gid, int nofollow);
long eom_fuse_utimens_path(const char *path, const struct timespec times[2],
                           int nofollow);
long eom_fuse_fstat(int fd, linux_stat_t *st);
long eom_fuse_fstatfs(int fd, void *buf);
long eom_fuse_fchmod(int fd, mode_t mode);
long eom_fuse_fchown(int fd, int uid, int gid);
long eom_fuse_futimens(int fd, const struct timespec times[2]);
ssize_t eom_fuse_read(int fd, void *buf, size_t count);
ssize_t eom_fuse_pread(int fd, void *buf, size_t count, off_t offset);
ssize_t eom_fuse_write(int fd, const void *buf, size_t count);
ssize_t eom_fuse_pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t eom_fuse_preadv(int fd, const struct iovec *iov, int iovcnt,
                        off_t offset);
ssize_t eom_fuse_pwritev(int fd, const struct iovec *iov, int iovcnt,
                         off_t offset);
long eom_fuse_lseek(int fd, off_t offset, int whence);
long eom_fuse_getdents(int fd, void *buf, size_t count);
long eom_fuse_close_fd(int fd);
void eom_fuse_dup_fd(int oldfd, int newfd);
void eom_fuse_replace_fd(int fd);
long eom_fuse_device_write(int fd, const void *buf, size_t count);
void eom_fuse_setcwd(const char *path);
void eom_fuse_set_umask(unsigned mask);

#endif
