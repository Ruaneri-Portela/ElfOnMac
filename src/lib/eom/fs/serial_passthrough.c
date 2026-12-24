#define _GNU_SOURCE
#include "eom/serial.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EOM_SERIAL_FD_MAX 8192
#define LINUX_O_CLOEXEC 0x80000
#define LINUX_O_NONBLOCK 0x800
#define LINUX_O_NOCTTY 0x100
#define LINUX_O_APPEND 0x400

typedef struct {
  char path[EOM_SERIAL_PATH_CAP];
  unsigned major;
  unsigned minor;
} serial_device;

typedef struct {
  int active;
  int guest_flags;
  unsigned short device_id;
} serial_fd;

static pthread_mutex_t g_serial_lock = PTHREAD_MUTEX_INITIALIZER;
static serial_device g_serial_devices[EOM_SERIAL_DEVICE_MAX];
static serial_fd g_serial_fds[EOM_SERIAL_FD_MAX];
static size_t g_serial_count;
static int g_serial_ready;
static eom_serial_enumerator g_serial_enumerator;

static unsigned serial_major_for_path(const char *path) {
  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;
  char lower[256];
  size_t n = strlen(base);
  if (!n || n >= sizeof(lower))
    return 188;
  for (size_t i = 0; i <= n; ++i)
    lower[i] = (char)tolower((unsigned char)base[i]);
  return strstr(lower, "modem") || strstr(lower, "acm") ? 166 : 188;
}

int eom_serial_guest_index(const char *path, unsigned *major, unsigned *minor) {
  const char *digits;
  unsigned device_major;
  if (!path)
    return 0;
  if (!strncmp(path, "/dev/ttyUSB", 11)) {
    digits = path + 11;
    device_major = 188;
  } else if (!strncmp(path, "/dev/ttyACM", 11)) {
    digits = path + 11;
    device_major = 166;
  } else {
    return 0;
  }
  if (!*digits)
    return 0;
  unsigned value = 0;
  for (const unsigned char *p = (const unsigned char *)digits; *p; ++p) {
    if (!isdigit(*p) ||
        value > (UINT_MAX - (unsigned)(*p - '0')) / 10)
      return 0;
    value = value * 10 + (unsigned)(*p - '0');
  }
  if (major)
    *major = device_major;
  if (minor)
    *minor = value;
  return 1;
}

static int serial_name_candidate(const char *path) {
  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;
  char lower[256];
  size_t n = strlen(base);
  if (!n || n >= sizeof(lower))
    return 0;
  for (size_t i = 0; i <= n; ++i)
    lower[i] = (char)tolower((unsigned char)base[i]);
  return strstr(lower, "usb") || strstr(lower, "serial") ||
         strstr(lower, "modem") || strstr(lower, "uart") ||
         strstr(lower, "ftdi") || strstr(lower, "cp210") ||
         strstr(lower, "wch");
}

static int host_serial_enumerate(
    char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP], size_t capacity,
    size_t *count) {
  glob_t matches;
  memset(&matches, 0, sizeof(matches));
  int rc = glob("/dev/cu.*", 0, NULL, &matches);
  if (rc != 0 && rc != GLOB_NOMATCH) {
    globfree(&matches);
    return -ENOMEM;
  }
  size_t used = 0;
  for (size_t i = 0; i < matches.gl_pathc; ++i) {
    const char *path = matches.gl_pathv[i];
    if (!serial_name_candidate(path))
      continue;
    if (used == capacity) {
      globfree(&matches);
      return -EOVERFLOW;
    }
    if (snprintf(paths[used], EOM_SERIAL_PATH_CAP, "%s", path) >=
        EOM_SERIAL_PATH_CAP) {
      globfree(&matches);
      return -ENAMETOOLONG;
    }
    used++;
  }
  globfree(&matches);
  *count = used;
  return 0;
}

int eom_serial_install_enumerator(eom_serial_enumerator enumerator) {
  pthread_mutex_lock(&g_serial_lock);
  if (g_serial_ready) {
    pthread_mutex_unlock(&g_serial_lock);
    errno = EBUSY;
    return -1;
  }
  g_serial_enumerator = enumerator;
  pthread_mutex_unlock(&g_serial_lock);
  return 0;
}

int eom_serial_warm(void) {
  if (!getenv("EOM_SERIAL_ENABLED"))
    return 0;
  pthread_mutex_lock(&g_serial_lock);
  if (g_serial_ready) {
    pthread_mutex_unlock(&g_serial_lock);
    return 0;
  }
  char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP];
  size_t count = 0;
  int (*enumerate)(char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP],
                   size_t, size_t *) =
      g_serial_enumerator ? g_serial_enumerator : host_serial_enumerate;
  int rc = enumerate(paths, EOM_SERIAL_DEVICE_MAX, &count);
  if (rc < 0 || count > EOM_SERIAL_DEVICE_MAX) {
    int error = rc < 0 ? -rc : EOVERFLOW;
    pthread_mutex_unlock(&g_serial_lock);
    errno = error;
    return -1;
  }
  unsigned usb_minor = 0;
  unsigned acm_minor = 0;
  for (size_t i = 0; i < count; ++i) {
    serial_device *device = &g_serial_devices[g_serial_count++];
    snprintf(device->path, sizeof(device->path), "%s", paths[i]);
    device->major = serial_major_for_path(device->path);
    device->minor = device->major == 166 ? acm_minor++ : usb_minor++;
  }
  g_serial_ready = 1;
  pthread_mutex_unlock(&g_serial_lock);
  return 0;
}

int eom_serial_device_name(size_t index, char *out, size_t cap) {
  if (!out || !cap) {
    errno = EINVAL;
    return -1;
  }
  if (eom_serial_warm() < 0)
    return -1;
  pthread_mutex_lock(&g_serial_lock);
  if (index >= g_serial_count) {
    pthread_mutex_unlock(&g_serial_lock);
    return 0;
  }
  const serial_device *device = &g_serial_devices[index];
  int n = snprintf(out, cap, device->major == 166 ? "ttyACM%u" : "ttyUSB%u", device->minor);
  pthread_mutex_unlock(&g_serial_lock);
  if (n < 0 || (size_t)n >= cap) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 1;
}

int eom_serial_path(const char *path) {
  return getenv("EOM_SERIAL_ENABLED") &&
         eom_serial_guest_index(path, NULL, NULL);
}

static int linux_open_flags(int flags) {
  int result;
  switch (flags & 3) {
  case 0: result = O_RDONLY; break;
  case 1: result = O_WRONLY; break;
  case 2: result = O_RDWR; break;
  default: errno = EINVAL; return -1;
  }
  if (flags & LINUX_O_NONBLOCK)
    result |= O_NONBLOCK;
  if (flags & LINUX_O_CLOEXEC)
    result |= O_CLOEXEC;
  if (flags & LINUX_O_NOCTTY)
    result |= O_NOCTTY;
  if (flags & LINUX_O_APPEND)
    result |= O_APPEND;
  return result;
}

static int serial_device_index_for_guest(unsigned major, unsigned minor) {
  for (size_t i = 0; i < g_serial_count; ++i)
    if (g_serial_devices[i].major == major &&
        g_serial_devices[i].minor == minor)
      return (int)i;
  return -1;
}

int eom_serial_open(const char *path, int flags) {
  unsigned major, minor;
  if (!eom_serial_path(path) ||
      !eom_serial_guest_index(path, &major, &minor))
    return -1;
  if (major != 188 && major != 166) {
    errno = ENODEV;
    return -1;
  }
  int host_flags = linux_open_flags(flags);
  if (host_flags < 0)
    return -1;
  if (eom_serial_warm() < 0)
    return -1;
  pthread_mutex_lock(&g_serial_lock);
  int index = serial_device_index_for_guest(major, minor);
  if (index < 0) {
    pthread_mutex_unlock(&g_serial_lock);
    errno = ENOENT;
    return -1;
  }
  char host_path[EOM_SERIAL_PATH_CAP];
  snprintf(host_path, sizeof(host_path), "%s", g_serial_devices[index].path);
  pthread_mutex_unlock(&g_serial_lock);

  int fd = open(host_path, host_flags);
  if (fd < 0)
    return -1;
  if (fd >= EOM_SERIAL_FD_MAX) {
    close(fd);
    errno = EMFILE;
    return -1;
  }
  pthread_mutex_lock(&g_serial_lock);
  g_serial_fds[fd].active = 1;
  g_serial_fds[fd].device_id = (unsigned short)(index + 1);
  g_serial_fds[fd].guest_flags =
      flags & (3 | LINUX_O_NONBLOCK | LINUX_O_APPEND);
  pthread_mutex_unlock(&g_serial_lock);
  return fd;
}

void eom_serial_close_fd(int fd) {
  if (fd < 0 || fd >= EOM_SERIAL_FD_MAX)
    return;
  pthread_mutex_lock(&g_serial_lock);
  memset(&g_serial_fds[fd], 0, sizeof(g_serial_fds[fd]));
  pthread_mutex_unlock(&g_serial_lock);
}

void eom_serial_dup_fd(int oldfd, int newfd) {
  if (newfd < 0 || newfd >= EOM_SERIAL_FD_MAX || newfd == oldfd)
    return;
  pthread_mutex_lock(&g_serial_lock);
  if (oldfd >= 0 && oldfd < EOM_SERIAL_FD_MAX &&
      g_serial_fds[oldfd].active)
    g_serial_fds[newfd] = g_serial_fds[oldfd];
  else
    memset(&g_serial_fds[newfd], 0, sizeof(g_serial_fds[newfd]));
  pthread_mutex_unlock(&g_serial_lock);
}

int eom_serial_is_fd(int fd) {
  if (fd < 0 || fd >= EOM_SERIAL_FD_MAX)
    return 0;
  pthread_mutex_lock(&g_serial_lock);
  int active = g_serial_fds[fd].active;
  pthread_mutex_unlock(&g_serial_lock);
  return active;
}

long eom_serial_fcntl(int fd, int command, long argument) {
  if (!eom_serial_is_fd(fd))
    return -2;
  if (command == 3) {
    pthread_mutex_lock(&g_serial_lock);
    int flags = g_serial_fds[fd].guest_flags;
    pthread_mutex_unlock(&g_serial_lock);
    return flags;
  }
  if (command != 4)
    return -2;

  int host_flags = fcntl(fd, F_GETFL);
  if (host_flags < 0)
    return -errno;
  host_flags &= ~(O_NONBLOCK | O_APPEND);
  if (argument & LINUX_O_NONBLOCK)
    host_flags |= O_NONBLOCK;
  if (argument & LINUX_O_APPEND)
    host_flags |= O_APPEND;
  if (fcntl(fd, F_SETFL, host_flags) < 0)
    return -errno;

  pthread_mutex_lock(&g_serial_lock);
  g_serial_fds[fd].guest_flags =
      (g_serial_fds[fd].guest_flags & ~(LINUX_O_NONBLOCK | LINUX_O_APPEND)) |
      ((int)argument & (LINUX_O_NONBLOCK | LINUX_O_APPEND));
  pthread_mutex_unlock(&g_serial_lock);
  return 0;
}

int eom_serial_stat(const char *path, linux_stat_t *st) {
  unsigned major, minor;
  if (!eom_serial_path(path) ||
      !eom_serial_guest_index(path, &major, &minor))
    return 0;
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  if (eom_serial_warm() < 0)
    return -1;
  pthread_mutex_lock(&g_serial_lock);
  int index = serial_device_index_for_guest(major, minor);
  if (index < 0) {
    pthread_mutex_unlock(&g_serial_lock);
    errno = ENOENT;
    return -1;
  }
  memset(st, 0, sizeof(*st));
  st->ino = ((uint64_t)major << 32) | minor;
  st->mode = 0020000 | 0660;
  st->nlink = 1;
  st->rdev = ((uint64_t)major << 8) | minor;
  st->blksize = 4096;
  pthread_mutex_unlock(&g_serial_lock);
  return 1;
}

static void serial_device_stat(unsigned index, linux_stat_t *st) {
  const serial_device *device = &g_serial_devices[index];
  memset(st, 0, sizeof(*st));
  st->ino = ((uint64_t)device->major << 32) | device->minor;
  st->mode = 0020000 | 0660;
  st->nlink = 1;
  st->rdev = ((uint64_t)device->major << 8) | device->minor;
  st->blksize = 4096;
}

int eom_serial_fstat(int fd, linux_stat_t *st) {
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  if (fd < 0 || fd >= EOM_SERIAL_FD_MAX)
    return 0;
  pthread_mutex_lock(&g_serial_lock);
  unsigned short device_id = g_serial_fds[fd].device_id;
  if (!device_id || device_id > g_serial_count) {
    pthread_mutex_unlock(&g_serial_lock);
    return 0;
  }
  serial_device_stat(device_id - 1, st);
  pthread_mutex_unlock(&g_serial_lock);
  return 1;
}
