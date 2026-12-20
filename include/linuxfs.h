#ifndef ELFONMAC_LINUXFS_H
#define ELFONMAC_LINUXFS_H

#include <stdint.h>
#include <sys/types.h>

/* struct stat do Linux (usada por stat/fstatat/newfstatat).
 * x86_64 e arm64 (asm-generic) tem layouts DIFERENTES: mode@24 vs mode@16.
 * O host e sempre da mesma arch do convidado neste projeto. */
#if defined(__aarch64__) || defined(__arm64__)
typedef struct {
  uint64_t dev, ino;
  uint32_t mode, nlink, uid, gid;
  uint64_t rdev, pad0;
  int64_t size;
  int32_t blksize, pad1;
  int64_t blocks;
  int64_t atim[2], mtim[2], ctim[2];
  int32_t unused[2];
} linux_stat_t;
#else
typedef struct {
  uint64_t dev, ino, nlink;
  uint32_t mode, uid, gid, pad0;
  uint64_t rdev;
  int64_t size, blksize, blocks;
  int64_t atim[2], mtim[2], ctim[2];
  int64_t unused[3];
} linux_stat_t;
#endif

/* Base dos descritores virtuais (/proc e /sys). Nao colide com fds reais. */
#define LFS_FD_BASE 0x40000000

struct ifaddrs;
/* Snapshot unico de interfaces (getifaddrs roda uma vez, no inicio). */
struct ifaddrs *lfs_ifaddrs(void);
void lfs_ifaddrs_warm(void);
/* --net: "all", "none" ou lista separada por virgula. Sem configuracao, o
 * chroot nao expoe interface nenhuma e o modo host expoe todas. */
int lfs_net_config(const char *spec);
int lfs_iface_allowed(const char *name);
/* Especificacao canonica para reentrada do loader via execve (NULL = padrao). */
const char *lfs_net_spec(void);
/* Estado efetivo do filtro: 1 = todas permitidas, N = lista com N nomes. */
int lfs_net_all(void);
int lfs_net_count(void);
const char *lfs_net_iface(int i);

/* Retorna um fd virtual, -1 se o caminho nao e /proc ou /sys. */
int lfs_open(const char *path, int flags);
ssize_t lfs_read(int fd, void *buf, size_t count);
off_t lfs_lseek(int fd, off_t off, int whence);
int lfs_close(int fd);
int lfs_stat(const char *path, linux_stat_t *st);
int lfs_fd_path(int fd, char *out, size_t cap);
int lfs_statfs(const char *path, void *buf);
int lfs_readlink(const char *path, char *buf, size_t bufsiz);
long lfs_getdents(int fd, void *buf, long count);

/* Gera conteudo dinamico de um caminho virtual (0=ok, -1=nao suportado).
 * Usado tambem para renovar os arquivos da arvore /proc temporaria. */
int lfs_guest_is_applet(const char *name);
int lfs_generate(const char *path, char **out, size_t *len, int *is_dir);
int lfs_fstat(int fd, linux_stat_t *st);
int lfs_fstatfs(int fd, void *buf);
/* Configuracao vinda do loader */
void lfs_set_context(const char *elf_path, const char **argv, int argc,
                     uint64_t image_base, uint64_t image_size);
void lfs_setcwd(const char *path);
/* Conteudo de /proc/sysvipc/<kind> (shm/msg/sem) para o ipcs. */
int eom_ipc_dump(const char *kind, char *buf, size_t cap);

#endif
