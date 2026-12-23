/* Linux abstract AF_UNIX namespace -> filesystem sockets. See the header. */
#include "eom/abstract_unix.h"

#include "eom/guest_paths.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Darwin's sockaddr_un.sun_path is 104 bytes including the trailing NUL. */
#define EOM_ABSTRACT_SUN_MAX 104
#define ABS_NAME_SUFFIX ".name"
#define ABS_OWNERS 64

static pthread_mutex_t g_abs_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_abs_root[EOM_PATH_CAP]; /* override from a test */
static char g_abs_dir[EOM_PATH_CAP];
static int g_abs_dir_ready;

static const char g_hex[] = "0123456789abcdef";

static size_t hex_encode(const uint8_t *in, size_t n, char *out) {
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = g_hex[in[i] >> 4];
    out[2 * i + 1] = g_hex[in[i] & 15];
  }
  return 2 * n;
}

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

static int hex_decode(const char *in, size_t n, uint8_t *out, size_t cap) {
  if (n % 2 || n / 2 > cap)
    return -1;
  for (size_t i = 0; i < n / 2; i++) {
    int hi = hex_nibble(in[2 * i]), lo = hex_nibble(in[2 * i + 1]);
    if (hi < 0 || lo < 0)
      return -1;
    out[i] = (uint8_t)(hi << 4 | lo);
  }
  return (int)(n / 2);
}

static uint64_t fnv1a(const uint8_t *in, size_t n) {
  uint64_t h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < n; i++)
    h = (h ^ in[i]) * 0x100000001b3ULL;
  return h;
}

/* The namespace directory, created on first use. Held under g_abs_lock. */
static const char *abs_dir_locked(void) {
  if (g_abs_dir_ready)
    return g_abs_dir[0] ? g_abs_dir : NULL;
  const char *root = g_abs_root[0] ? g_abs_root : eom_tmp_root();
  if ((!root || !*root) && eom_tmp_init(NULL) == 0)
    root = eom_tmp_root();
  /* A short directory: sun_path is 104 bytes and the name has to fit after
   * it. The session root is hashed so two sessions never share names. */
  if (root && *root)
    snprintf(g_abs_dir, sizeof(g_abs_dir), "/tmp/eom-abs-%u-%08x", (unsigned)getuid(),
             (unsigned)fnv1a((const uint8_t *)root, strlen(root)));
  else
    snprintf(g_abs_dir, sizeof(g_abs_dir), "/tmp/eom-abs-%u", (unsigned)getuid());
  if (mkdir(g_abs_dir, 0700) && errno != EEXIST)
    g_abs_dir[0] = 0;
  g_abs_dir_ready = 1;
  return g_abs_dir[0] ? g_abs_dir : NULL;
}

void eom_abstract_set_root(const char *dir) {
  pthread_mutex_lock(&g_abs_lock);
  snprintf(g_abs_root, sizeof(g_abs_root), "%s", dir ? dir : "");
  g_abs_dir_ready = 0;
  g_abs_dir[0] = 0;
  pthread_mutex_unlock(&g_abs_lock);
}

int eom_abstract_path(const uint8_t *name, size_t len, char *out, size_t cap) {
  if (!out || !cap)
    return -1;
  pthread_mutex_lock(&g_abs_lock);
  const char *dir = abs_dir_locked();
  int r = -1;
  if (dir) {
    size_t dl = strlen(dir);
    /* sun_path (104 on Darwin) is the real limit, not cap: a hex name that
     * does not fit there would silently degrade to an unusable address. */
    size_t room = EOM_ABSTRACT_SUN_MAX > dl + 2 ? EOM_ABSTRACT_SUN_MAX - dl - 2 : 0;
    if (2 * len <= room && 2 * len + dl + 1 < cap) {
      snprintf(out, cap, "%s/", dir);
      hex_encode(name, len, out + dl + 1);
      out[dl + 1 + 2 * len] = 0;
      r = 0;
    } else { /* too long for hex: hash, with the name kept beside it */
      int n = snprintf(out, cap, "%s/h%016llx", dir, (unsigned long long)fnv1a(name, len));
      if (n > 0 && (size_t)n < EOM_ABSTRACT_SUN_MAX && (size_t)n + sizeof(ABS_NAME_SUFFIX) <= cap) {
        char side[EOM_PATH_CAP];
        snprintf(side, sizeof(side), "%s%s", out, ABS_NAME_SUFFIX);
        int fd = open(side, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
          ssize_t w = write(fd, name, len);
          close(fd);
          if (w == (ssize_t)len)
            r = 0;
        }
      }
    }
  }
  pthread_mutex_unlock(&g_abs_lock);
  return r;
}

static int abs_prefix_locked(const char *path, const char **base) {
  const char *dir = abs_dir_locked();
  if (!dir || !path)
    return 0;
  size_t dl = strlen(dir);
  if (strncmp(path, dir, dl) || path[dl] != '/')
    return 0;
  if (base)
    *base = path + dl + 1;
  return 1;
}

int eom_abstract_is_path(const char *path) {
  pthread_mutex_lock(&g_abs_lock);
  int r = abs_prefix_locked(path, NULL);
  pthread_mutex_unlock(&g_abs_lock);
  return r;
}

int eom_abstract_name(const char *path, uint8_t *out, size_t cap) {
  if (!out || !cap)
    return -1;
  pthread_mutex_lock(&g_abs_lock);
  const char *base = NULL;
  int r = -1;
  if (abs_prefix_locked(path, &base) && *base) {
    if (base[0] == 'h') { /* hashed: the raw name is in the sidecar */
      char side[EOM_PATH_CAP];
      int n = snprintf(side, sizeof(side), "%s%s", path, ABS_NAME_SUFFIX);
      int fd = n > 0 ? open(side, O_RDONLY | O_CLOEXEC) : -1;
      if (fd >= 0) {
        ssize_t got = read(fd, out, cap);
        close(fd);
        if (got >= 0)
          r = (int)got;
      }
    } else {
      r = hex_decode(base, strlen(base), out, cap);
    }
  }
  pthread_mutex_unlock(&g_abs_lock);
  return r;
}

/* ---- ownership --------------------------------------------------- */

struct abs_owner {
  int fd; /* -1 when the slot is free */
  char path[EOM_PATH_CAP];
};

static struct abs_owner g_abs_owners[ABS_OWNERS];
static int g_abs_owners_ready;
static int g_abs_atfork;

static void abs_owners_init(void) {
  if (g_abs_owners_ready)
    return;
  for (int i = 0; i < ABS_OWNERS; i++)
    g_abs_owners[i].fd = -1;
  g_abs_owners_ready = 1;
}

static void abs_after_fork_child(void) {
  /* The child inherits the fds but not the right to unlink: the parent may
   * still serve the socket. */
  for (int i = 0; i < ABS_OWNERS; i++)
    g_abs_owners[i].fd = -1;
}

void eom_abstract_owner_add(int fd, const char *path) {
  if (fd < 0 || !path || !*path)
    return;
  pthread_mutex_lock(&g_abs_lock);
  abs_owners_init();
  if (!g_abs_atfork) {
    g_abs_atfork = 1;
    pthread_atfork(NULL, NULL, abs_after_fork_child);
  }
  int slot = -1;
  for (int i = 0; i < ABS_OWNERS; i++)
    if (g_abs_owners[i].fd == fd || (slot < 0 && g_abs_owners[i].fd < 0))
      slot = i;
  if (slot >= 0) {
    g_abs_owners[slot].fd = fd;
    snprintf(g_abs_owners[slot].path, sizeof(g_abs_owners[slot].path), "%s", path);
  }
  pthread_mutex_unlock(&g_abs_lock);
}

void eom_abstract_owner_dup(int oldfd, int newfd) {
  if (oldfd < 0 || newfd < 0 || oldfd == newfd)
    return;
  pthread_mutex_lock(&g_abs_lock);
  abs_owners_init();
  const char *path = NULL;
  for (int i = 0; i < ABS_OWNERS; i++)
    if (g_abs_owners[i].fd == oldfd)
      path = g_abs_owners[i].path;
  if (path)
    for (int i = 0; i < ABS_OWNERS; i++)
      if (g_abs_owners[i].fd < 0) {
        g_abs_owners[i].fd = newfd;
        snprintf(g_abs_owners[i].path, sizeof(g_abs_owners[i].path), "%s", path);
        break;
      }
  pthread_mutex_unlock(&g_abs_lock);
}

void eom_abstract_owner_close(int fd) {
  if (fd < 0)
    return;
  pthread_mutex_lock(&g_abs_lock);
  abs_owners_init();
  char gone[EOM_PATH_CAP] = {0};
  for (int i = 0; i < ABS_OWNERS; i++)
    if (g_abs_owners[i].fd == fd) {
      snprintf(gone, sizeof(gone), "%s", g_abs_owners[i].path);
      g_abs_owners[i].fd = -1;
    }
  if (gone[0]) {
    int still = 0;
    for (int i = 0; i < ABS_OWNERS; i++)
      if (g_abs_owners[i].fd >= 0 && !strcmp(g_abs_owners[i].path, gone))
        still = 1;
    if (!still) {
      char side[EOM_PATH_CAP];
      unlink(gone);
      snprintf(side, sizeof(side), "%s%s", gone, ABS_NAME_SUFFIX);
      unlink(side);
    }
  }
  pthread_mutex_unlock(&g_abs_lock);
}
