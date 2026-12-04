#ifndef ELFONMAC_LINUXFS_H
#define ELFONMAC_LINUXFS_H

#include <stdint.h>
#include <sys/types.h>

/* struct stat do Linux x86_64 (usada por stat/fstatat/newfstatat) */
typedef struct {
  uint64_t dev, ino, nlink;
  uint32_t mode, uid, gid, pad0;
  uint64_t rdev;
  int64_t size, blksize, blocks;
  int64_t atim[2], mtim[2], ctim[2];
  int64_t unused[3];
} linux_stat_t;

/* Base dos descritores virtuais (/proc e /sys). Nao colide com fds reais. */
#define LFS_FD_BASE 0x40000000

/* Retorna um fd virtual, -1 se o caminho nao e /proc ou /sys. */
int lfs_open(const char *path, int flags);
ssize_t lfs_read(int fd, void *buf, size_t count);
off_t lfs_lseek(int fd, off_t off, int whence);
int lfs_close(int fd);
int lfs_stat(const char *path, linux_stat_t *st);
int lfs_statfs(const char *path, void *buf);
int lfs_readlink(const char *path, char *buf, size_t bufsiz);
long lfs_getdents(int fd, void *buf, long count);

/* Configuracao vinda do loader */
void lfs_set_context(const char *elf_path, const char **argv, int argc,
                     uint64_t image_base, uint64_t image_size);
void lfs_setcwd(const char *path);

#endif
