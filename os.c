#include "elfonmac.h"
#include <errno.h>

ssize_t os_write(int fd, const void *buf, size_t sz) {
  ssize_t ret = write(fd, buf, sz);
  if (ret == -1) {
    fprintf(stderr, "write failed: %s\n", strerror(errno));
  }
  return ret;
}

__attribute__((noreturn)) void os_exit(int code) {
  exit(code); // exit nunca falha
}

ssize_t os_read(int fd, void *buf, size_t sz) {
  ssize_t ret = read(fd, buf, sz);
  if (ret == -1) {
    fprintf(stderr, "read failed: %s\n", strerror(errno));
  }
  return ret;
}

int os_open(int dirfd, const char *path, int flags, mode_t mode) {
  int ret = openat(dirfd, path, flags, mode);
  if (ret == -1) {
    fprintf(stderr, "openat(\"%s\") failed: %s\n", path, strerror(errno));
  }
  return ret;
}

int os_close(int fd) {
  int ret = close(fd);
  if (ret == -1) {
    fprintf(stderr, "close(%d) failed: %s\n", fd, strerror(errno));
  }
  return ret;
}

/* --- Sharing types --- */
#define LINUX_MAP_SHARED 0x01  /* Share changes */
#define LINUX_MAP_PRIVATE 0x02 /* Changes are private */
#define LINUX_MAP_SHARED_VALIDATE                                              \
  0x03                           /* Share changes + validate extensions        \
                                  */
#define LINUX_MAP_DROPPABLE 0x08 /* Zero memory under memory pressure */
#define LINUX_MAP_TYPE 0x0f      /* Mask for type of mapping */

/* --- Other flags --- */
#define LINUX_MAP_FIXED 0x10     /* Interpret addr exactly */
#define LINUX_MAP_FILE 0x0       /* Map from file (default) */
#define LINUX_MAP_ANONYMOUS 0x20 /* Don't use a file */
#define LINUX_MAP_ANON LINUX_MAP_ANONYMOUS

/* --- Huge pages --- */
#define LINUX_MAP_HUGE_SHIFT 26
#define LINUX_MAP_HUGE_MASK 0x3f

#define LINUX_MAP_HUGE_16KB (14 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_64KB (16 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_512KB (19 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_1MB (20 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_2MB (21 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_8MB (23 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_16MB (24 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_32MB (25 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_256MB (28 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_512MB (29 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_1GB (30 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_2GB (31 << LINUX_MAP_HUGE_SHIFT)
#define LINUX_MAP_HUGE_16GB (34U << LINUX_MAP_HUGE_SHIFT)

void *os_mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off) {
    int mac_flags = 0;

    // Sharing type
    if (flags & LINUX_MAP_SHARED)
        mac_flags |= MAP_SHARED;
    if (flags & LINUX_MAP_PRIVATE)
        mac_flags |= MAP_PRIVATE;

    // Fixed
    if (flags & LINUX_MAP_FIXED)
        mac_flags |= MAP_FIXED;

    // Anônima
    if (flags & (LINUX_MAP_ANONYMOUS | LINUX_MAP_ANON)) {
        mac_flags |= MAP_ANON;
    }

    // MAP_FILE
    if (flags & LINUX_MAP_FILE)
        mac_flags |= MAP_FILE;

    // Outras flags Linux não suportadas no Mac (ignoradas)
    // LINUX_MAP_DROPPABLE, LINUX_MAP_SHARED_VALIDATE, LINUX_MAP_HUGE_*
    flags = mac_flags;

    void *ret = mmap(addr, len, prot, flags, fildes, off);
    if (ret == MAP_FAILED) {
        fprintf(stderr, "mmap failed: %s\n", strerror(errno));
    }
    return ret;
}


int os_mprotect(void *addr, size_t len, int prot) {
  int ret = mprotect(addr, len, prot);
  if (ret == -1) {
    fprintf(stderr, "mprotect failed: %s\n", strerror(errno));
  }
  return ret;
}

int os_munmap(void *addr, size_t len) {
  int ret = munmap(addr, len);
  if (ret == -1) {
    fprintf(stderr, "munmap failed: %s\n", strerror(errno));
  }
  return ret;
}

void *os_brk(void *addr) {
  void *ret = (void *)brk((intptr_t)addr);
  if (ret == (void *)-1) {
    fprintf(stderr, "brk failed: %s\n", strerror(errno));
  }
  return ret;
}

int os_fcntl(int fd, int cmd, long arg) {
  int ret = fcntl(fd, cmd, arg);
  if (ret == -1) {
    fprintf(stderr, "fcntl(%d, %d) failed: %s\n", fd, cmd, strerror(errno));
  }
  return ret;
}