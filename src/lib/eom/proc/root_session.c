#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_root_session.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

#define ROOT_SESSION_MAGIC UINT64_C(0x454f4d524f4f5431)
#define ROOT_SESSION_PIDS EOM_ROOT_SESSION_PIDS

typedef struct {
  pid_t pid;
  uint32_t reserved;
  uint64_t start_token;
} root_pid_t;

typedef struct {
  uint64_t magic;
  uint64_t device;
  uint64_t inode;
  uid_t owner;
  uint32_t reserved;
  root_pid_t pids[ROOT_SESSION_PIDS];
} root_session_t;

static root_session_t *root_session;
static int root_session_fd = -1;
static int root_session_lock_fd = -1;
static uint64_t root_device;
static uint64_t root_inode;
static char root_session_path[160];
static int root_cleanup_registered;

static uint64_t process_start_token(pid_t pid) {
#ifdef __APPLE__
  struct proc_bsdinfo info;
  int n = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info));
  if (n != (int)sizeof(info)) return 0;
  return (info.pbi_start_tvsec * UINT64_C(1000000)) + info.pbi_start_tvusec;
#elif defined(__linux__)
  char path[64], buf[4096];
  snprintf(path, sizeof(path), "/proc/%d/stat", pid);
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  buf[n] = 0;
  char *p = strrchr(buf, ')');
  if (!p) return 0;
  p++;
  for (int field = 3; field <= 22; field++) {
    while (*p == ' ') p++;
    if (!*p) return 0;
    char *end = p;
    while (*end && *end != ' ') end++;
    if (field == 22) {
      char saved = *end;
      *end = 0;
      errno = 0;
      unsigned long long token = strtoull(p, NULL, 10);
      *end = saved;
      return errno ? 0 : (uint64_t)token;
    }
    p = end;
  }
  return 0;
#else
  (void)pid;
  return 0;
#endif
}

static int lock_registry(void) {
  int fd = root_session_fd;
  if (fd < 0) {
    fd = open(root_session_path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
      return -1;
  }
  while (flock(fd, LOCK_EX) < 0) {
    if (errno == EINTR)
      continue;
    int saved = errno;
    if (fd != root_session_fd)
      close(fd);
    errno = saved;
    return -1;
  }
  root_session_lock_fd = fd;
  return 0;
}

static void unlock_registry(void) {
  int fd = root_session_lock_fd;
  if (fd < 0)
    return;
  (void)flock(fd, LOCK_UN);
  if (fd != root_session_fd)
    close(fd);
  root_session_lock_fd = -1;
}

static void clear_entry(root_pid_t *entry) {
  __atomic_store_n(&entry->pid, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&entry->start_token, 0, __ATOMIC_RELAXED);
}

static void prune_locked(uint64_t now) {
  for (size_t i = 0; i < ROOT_SESSION_PIDS; i++) {
    root_pid_t *entry = &root_session->pids[i];
    pid_t pid = __atomic_load_n(&entry->pid, __ATOMIC_ACQUIRE);
    if (!pid) continue;
    uint64_t recorded = __atomic_load_n(&entry->start_token, __ATOMIC_ACQUIRE);
    if (pid <= 0 || !recorded || process_start_token(pid) != recorded ||
        (pid == getpid() && recorded != now))
      clear_entry(entry);
  }
}

static int add_locked(pid_t pid, uint64_t start_token) {
  root_pid_t *empty = NULL;
  for (size_t i = 0; i < ROOT_SESSION_PIDS; i++) {
    root_pid_t *entry = &root_session->pids[i];
    pid_t present = __atomic_load_n(&entry->pid, __ATOMIC_ACQUIRE);
    if (present == pid) {
      uint64_t old_token =
          __atomic_load_n(&entry->start_token, __ATOMIC_ACQUIRE);
      if (old_token == start_token) return 0;
      clear_entry(entry);
      present = 0;
    }
    if (!present && !empty) empty = entry;
  }
  if (!empty) {
    errno = EAGAIN;
    return -1;
  }
  __atomic_store_n(&empty->start_token, start_token, __ATOMIC_RELAXED);
  __atomic_store_n(&empty->pid, pid, __ATOMIC_RELEASE);
  return 0;
}

int eom_root_session_open(const char *root) {
  if (!root || !*root) {
    errno = EINVAL;
    return -1;
  }
  struct stat st;
  if (stat(root, &st) < 0)
    return -1;
  if (!S_ISDIR(st.st_mode)) {
    errno = ENOTDIR;
    return -1;
  }
  uint64_t device = (uint64_t)st.st_dev;
  uint64_t inode = (uint64_t)st.st_ino;
  if (root_session && root_device == device && root_inode == inode)
    return eom_root_pid_add(getpid());

  if (root_session)
    eom_root_session_close();

  char path[160];
  snprintf(path, sizeof(path), "/tmp/elfonmac-root-%u-%llx-%llx", (unsigned)getuid(),
           (unsigned long long)device, (unsigned long long)inode);
  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    return -1;
  if (flock(fd, LOCK_EX) < 0) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  struct stat fst;
  if (fstat(fd, &fst) < 0 || !S_ISREG(fst.st_mode) || fst.st_uid != getuid() ||
      (fst.st_mode & 077) != 0) {
    int saved = errno ? errno : EACCES;
    (void)flock(fd, LOCK_UN);
    close(fd);
    errno = saved;
    return -1;
  }
  if (fst.st_size != (off_t)sizeof(root_session_t) &&
      ftruncate(fd, (off_t)sizeof(root_session_t)) < 0) {
    int saved = errno;
    (void)flock(fd, LOCK_UN);
    close(fd);
    errno = saved;
    return -1;
  }
  root_session_t *map = mmap(NULL, sizeof(*map), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    int saved = errno;
    (void)flock(fd, LOCK_UN);
    close(fd);
    errno = saved;
    return -1;
  }
  if (map->magic != ROOT_SESSION_MAGIC || map->device != device || map->inode != inode ||
      map->owner != getuid()) {
    memset(map, 0, sizeof(*map));
    map->device = device;
    map->inode = inode;
    map->owner = getuid();
    __atomic_store_n(&map->magic, ROOT_SESSION_MAGIC, __ATOMIC_RELEASE);
  }
  root_session = map;
  root_session_fd = fd;
  root_session_lock_fd = fd;
  snprintf(root_session_path, sizeof(root_session_path), "%s", path);
  root_device = device;
  root_inode = inode;
  uint64_t own_token = process_start_token(getpid());
  if (!own_token) {
    unlock_registry();
    eom_root_session_close();
    errno = ESRCH;
    return -1;
  }
  prune_locked(own_token);
  int rc = add_locked(getpid(), own_token);
  int saved = errno;
  unlock_registry();
  if (rc < 0) {
    eom_root_session_close();
    errno = saved;
    return -1;
  }
  /* The mapping pins the file. Do not leave an internal low-numbered fd
   * visible to guest close/exec paths after initialization. */
  close(root_session_fd);
  root_session_fd = -1;
  if (!root_cleanup_registered) {
    if (atexit(eom_root_session_close) != 0) {
      eom_root_session_close();
      errno = ENOMEM;
      return -1;
    }
    root_cleanup_registered = 1;
  }
  return 0;
}

int eom_root_pid_add(pid_t pid) {
  if (!root_session || pid <= 0) {
    errno = EINVAL;
    return -1;
  }
  uint64_t token = process_start_token(pid);
  if (!token) {
    errno = ESRCH;
    return -1;
  }
  if (lock_registry() < 0) return -1;
  prune_locked(process_start_token(getpid()));
  int rc = add_locked(pid, token);
  int saved = errno;
  unlock_registry();
  errno = saved;
  return rc;
}

void eom_root_pid_remove(pid_t pid) {
  if (!root_session || pid <= 0 || lock_registry() < 0) return;
  for (size_t i = 0; i < ROOT_SESSION_PIDS; i++) {
    root_pid_t *entry = &root_session->pids[i];
    if (__atomic_load_n(&entry->pid, __ATOMIC_ACQUIRE) == pid)
      clear_entry(entry);
  }
  unlock_registry();
}

int eom_root_pid_visible(pid_t pid) {
  if (!root_session || pid <= 0) return 0;
  uint64_t token = process_start_token(pid);
  if (!token) return 0;
  for (size_t i = 0; i < ROOT_SESSION_PIDS; i++) {
    root_pid_t *entry = &root_session->pids[i];
    if (__atomic_load_n(&entry->pid, __ATOMIC_ACQUIRE) != pid) continue;
    uint64_t recorded =
        __atomic_load_n(&entry->start_token, __ATOMIC_ACQUIRE);
    if (recorded == token) return 1;
    pid_t expected = pid;
    if (__atomic_compare_exchange_n(&entry->pid, &expected, 0, 0,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED))
      __atomic_store_n(&entry->start_token, 0, __ATOMIC_RELAXED);
  }
  return 0;
}

size_t eom_root_pid_list(pid_t *out, size_t max) {
  if (!root_session || !out || !max) return 0;
  size_t n = 0;
  for (size_t i = 0; i < ROOT_SESSION_PIDS && n < max; i++) {
    pid_t pid = __atomic_load_n(&root_session->pids[i].pid, __ATOMIC_ACQUIRE);
    if (pid > 0 && eom_root_pid_visible(pid)) out[n++] = pid;
  }
  return n;
}

/* Signal every live process recorded in one registry file. The start token
 * is revalidated before each signal so a recycled PID is never hit. */
static int kill_registry(const char *path, uint64_t device, uint64_t inode,
                         int sig) {
  int fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    return errno == ENOENT ? 0 : -1;
  while (flock(fd, LOCK_EX) < 0) {
    if (errno == EINTR) continue;
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  struct stat st;
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
      (st.st_mode & 077) != 0 || st.st_size < (off_t)sizeof(root_session_t)) {
    (void)flock(fd, LOCK_UN);
    close(fd);
    return 0;
  }
  root_session_t *map = mmap(NULL, sizeof(*map), PROT_READ | PROT_WRITE,
                             MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    int saved = errno;
    (void)flock(fd, LOCK_UN);
    close(fd);
    errno = saved;
    return -1;
  }
  int killed = 0;
  if (map->magic == ROOT_SESSION_MAGIC && map->owner == getuid() &&
      (!device || (map->device == device && map->inode == inode))) {
    for (size_t i = 0; i < ROOT_SESSION_PIDS; i++) {
      root_pid_t *entry = &map->pids[i];
      pid_t pid = __atomic_load_n(&entry->pid, __ATOMIC_ACQUIRE);
      if (pid <= 0) continue;
      uint64_t recorded =
          __atomic_load_n(&entry->start_token, __ATOMIC_ACQUIRE);
      if (!recorded || process_start_token(pid) != recorded) {
        clear_entry(entry);
        continue;
      }
      if (pid == getpid()) continue;
      if (kill(pid, sig) == 0) {
        killed++;
        if (sig) clear_entry(entry);
      } else if (errno == ESRCH) {
        clear_entry(entry);
      }
    }
  }
  munmap(map, sizeof(*map));
  (void)flock(fd, LOCK_UN);
  close(fd);
  return killed;
}

int eom_root_session_kill(const char *root, int sig) {
  if (sig < 0) {
    errno = EINVAL;
    return -1;
  }
  if (root && *root) {
    struct stat st;
    if (stat(root, &st) < 0) return -1;
    if (!S_ISDIR(st.st_mode)) {
      errno = ENOTDIR;
      return -1;
    }
    char path[160];
    snprintf(path, sizeof(path), "/tmp/elfonmac-root-%u-%llx-%llx",
             (unsigned)getuid(), (unsigned long long)st.st_dev,
             (unsigned long long)st.st_ino);
    return kill_registry(path, (uint64_t)st.st_dev, (uint64_t)st.st_ino, sig);
  }
  DIR *dir = opendir("/tmp");
  if (!dir) return -1;
  char prefix[64];
  int prefix_len = snprintf(prefix, sizeof(prefix), "elfonmac-root-%u-",
                            (unsigned)getuid());
  int total = 0;
  struct dirent *de;
  while ((de = readdir(dir))) {
    if (strncmp(de->d_name, prefix, (size_t)prefix_len)) continue;
    char path[256];
    snprintf(path, sizeof(path), "/tmp/%s", de->d_name);
    int n = kill_registry(path, 0, 0, sig);
    if (n > 0) total += n;
  }
  closedir(dir);
  return total;
}

void eom_root_session_close(void) {
  if (!root_session)
    return;
  eom_root_pid_remove(getpid());
  munmap(root_session, sizeof(*root_session));
  if (root_session_fd >= 0)
    close(root_session_fd);
  root_session = NULL;
  root_session_fd = -1;
  root_session_lock_fd = -1;
  root_session_path[0] = 0;
  root_device = root_inode = 0;
}
