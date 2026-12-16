#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "guest_paths.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { char source[EOM_PATH_CAP], target[EOM_PATH_CAP];
                 char spec[2 * EOM_PATH_CAP + 2]; } binding;
static binding binds[EOM_MAX_BINDS];
static size_t nbind;

static int error(int e) { errno = e; return -1; }
static int copy(char *out, size_t cap, const char *s) {
  size_t n = strlen(s);
  if (n >= cap) return error(ENAMETOOLONG);
  memcpy(out, s, n + 1);
  return 0;
}
static int join(char *out, size_t cap, const char *a, const char *b) {
  int n = snprintf(out, cap, "%s%s%s", a,
                   *b && *b != '/' && *a && a[strlen(a)-1] != '/' ? "/" : "", b);
  return n < 0 || (size_t)n >= cap ? error(ENAMETOOLONG) : 0;
}
static int prefix(const char *path, const char *p) {
  size_t n = strlen(p);
  return n && !strncmp(path, p, n) && ((n == 1 && p[0] == '/') ||
                                          path[n] == 0 || path[n] == '/');
}
static int bind_target_below(const char *path) {
  size_t n = strlen(path);
  for (size_t i = 0; i < nbind; i++) {
    const char *target = binds[i].target;
    if (!strncmp(target, path, n) &&
        ((n == 1 && path[0] == '/') || target[n] == '/'))
      return 1;
  }
  return 0;
}
static void pop_component(char *s) {
  char *p = strrchr(s, '/');
  if (p && p != s) *p = 0;
  else strcpy(s, "/");
}
static int normalize(const char *path, char *out, size_t cap) {
  if (!path || path[0] != '/') return error(EINVAL);
  char buf[EOM_PATH_CAP];
  if (copy(buf, sizeof(buf), path)) return -1;
  char cur[EOM_PATH_CAP] = "/";
  char *save = NULL;
  for (char *p = strtok_r(buf, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
    if (!strcmp(p, ".")) continue;
    if (!strcmp(p, "..")) { pop_component(cur); continue; }
    size_t n = strlen(cur), k = strlen(p);
    if (n + k + 1 >= sizeof(cur)) return error(ENAMETOOLONG);
    if (n > 1) cur[n++] = '/';
    memcpy(cur + n, p, k + 1);
  }
  return copy(out, cap, cur);
}

int eom_bind_add(const char *spec) {
  if (!spec || !*spec) return error(EINVAL);
  if (nbind == EOM_MAX_BINDS) return error(ENOSPC);
  const char *colon = strchr(spec, ':');
  char source[EOM_PATH_CAP];
  size_t n = colon ? (size_t)(colon - spec) : strlen(spec);
  if (!n || n >= sizeof(source)) return error(EINVAL);
  memcpy(source, spec, n); source[n] = 0;
  binding b = {0};
  char *real = realpath(source, NULL);
  if (!real) return -1;
  struct stat st;
  if (stat(real, &st)) { free(real); return -1; }
  if (!S_ISDIR(st.st_mode)) { free(real); return error(ENOTDIR); }
  int rc = copy(b.source, sizeof(b.source), real);
  free(real);
  if (rc || normalize(colon ? colon + 1 : source, b.target, sizeof(b.target)))
    return -1;
  /* Do not shadow synthetic proc or the root itself. */
  if (!strcmp(b.target, "/") || prefix(b.target, "/proc"))
    return error(EINVAL);
  for (size_t i = 0; i < nbind; i++)
    if (!strcmp(binds[i].target, b.target)) return error(EEXIST);
  if (snprintf(b.spec, sizeof(b.spec), "%s:%s", b.source, b.target) >=
      (int)sizeof(b.spec)) return error(ENAMETOOLONG);
  binds[nbind++] = b;
  return 0;
}
size_t eom_bind_count(void) { return nbind; }
const char *eom_bind_spec(size_t i) { return i < nbind ? binds[i].spec : NULL; }
const char *eom_bind_source(size_t i) { return i < nbind ? binds[i].source : NULL; }
const char *eom_bind_target(size_t i) { return i < nbind ? binds[i].target : NULL; }

static int guest_to_host_path(const char *root, const char *proc, const char *guest,
                               char *out, size_t cap) {
  if (proc && *proc && prefix(guest, "/proc"))
    return join(out, cap, proc, guest + 5);
  const binding *best = NULL;
  for (size_t i = 0; i < nbind; i++)
    if (prefix(guest, binds[i].target) &&
        (!best || strlen(binds[i].target) > strlen(best->target)))
      best = &binds[i];
  if (best) return join(out, cap, best->source, guest + strlen(best->target));
  if (!root || !*root || !strcmp(root, "/")) return copy(out, cap, guest);
  return join(out, cap, root, !strcmp(guest, "/") ? "" : guest);
}

int eom_path_reverse(const char *root, const char *proc, const char *host,
                     char *out, size_t cap) {
  if (!host || host[0] != '/') return error(EINVAL);
  if (proc && *proc && prefix(host, proc))
    return join(out, cap, "/proc", host + strlen(proc));
  const binding *best = NULL;
  for (size_t i = 0; i < nbind; i++)
    if (prefix(host, binds[i].source) &&
        (!best || strlen(binds[i].source) > strlen(best->source)))
      best = &binds[i];
  if (best) return join(out, cap, best->target, host + strlen(best->source));
#ifdef __APPLE__
  /* Darwin resolves /tmp through its physical /private/tmp location. Keep
   * guest-visible paths in the conventional Linux namespace. */
  if (prefix(host, "/private/tmp"))
    return join(out, cap, "/tmp", host + strlen("/private/tmp"));
#endif
  if (!root || !*root || !strcmp(root, "/")) return copy(out, cap, host);
  if (!prefix(host, root)) return error(ENOENT);
  const char *rest = host + strlen(root);
  return copy(out, cap, *rest ? rest : "/");
}

static int fd_path(int fd, char *out, size_t cap) {
  if (fd == AT_FDCWD || fd == -100)
    return getcwd(out, cap) ? 0 : -1;
  struct stat st;
  if (fstat(fd, &st)) return -1;
  if (!S_ISDIR(st.st_mode)) return error(ENOTDIR);
#ifdef __APPLE__
  char local[EOM_PATH_CAP];
  if (fcntl(fd, F_GETPATH, local) < 0) return -1;
  return copy(out, cap, local);
#else
  char link[64];
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, out, cap - 1);
  if (n < 0) return -1;
  if ((size_t)n == cap - 1) return error(ENAMETOOLONG);
  out[n] = 0;
  return 0;
#endif
}

int eom_path_map(const char *root, const char *proc, int dirfd,
                 const char *path, int follow_final, char *out, size_t cap) {
  if (!path) return error(EFAULT);
  if (!*path) return copy(out, cap, path); /* AT_EMPTY_PATH handled by caller */
  if ((!root || !*root) && !nbind &&
      !(proc && *proc && prefix(path, "/proc")))
    return copy(out, cap, path); /* preserve native relative-dirfd semantics */
  char pending[EOM_PATH_CAP], cur[EOM_PATH_CAP] = "/", host[EOM_PATH_CAP];
  if (*path != '/') {
    if (fd_path(dirfd, host, sizeof(host))) return -1;
    if (eom_path_reverse(root, proc, host, cur, sizeof(cur))) return -1;
  }
  if (copy(pending, sizeof(pending), path)) return -1;
  int links = 0;
  while (*pending) {
    char *p = pending;
    while (*p == '/') p++;
    if (!*p) break;
    char *slash = strchr(p, '/');
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    char part[EOM_PATH_CAP];
    memcpy(part, p, len); part[len] = 0;
    int trailing = slash && slash[1] == 0;
    memmove(pending, slash ? slash + 1 : p + len,
            strlen(slash ? slash + 1 : p + len) + 1);
    if (!strcmp(part, ".")) continue;
    if (!strcmp(part, "..")) { pop_component(cur); continue; }
    char next[EOM_PATH_CAP];
    if (join(next, sizeof(next), cur, part) ||
        guest_to_host_path(root, proc, next, host, sizeof(host))) return -1;
    /* Do not resolve host symlinks in an ancestor of a virtual bind target.
     * For example, macOS /tmp is a symlink to /private/tmp, while the guest
     * mountpoint remains /tmp/<name>. */
    if (bind_target_below(next)) {
      if (copy(cur, sizeof(cur), next)) return -1;
      continue;
    }
    struct stat st;
    if (lstat(host, &st) < 0) {
      if (errno != ENOENT || *pending || trailing) return -1;
      if (copy(cur, sizeof(cur), next)) return -1;
      break;
    }
    if (S_ISLNK(st.st_mode) && (follow_final || *pending || trailing)) {
      if (++links > 40) return error(ELOOP);
      char target[EOM_PATH_CAP], rest[EOM_PATH_CAP];
      ssize_t k = readlink(host, target, sizeof(target) - 1);
      if (k < 0) return -1;
      if ((size_t)k >= sizeof(target) - 1) return error(ENAMETOOLONG);
      target[k] = 0;
      if (target[0] == '/') strcpy(cur, "/");
      if (join(rest, sizeof(rest), target, pending) ||
          copy(pending, sizeof(pending), rest)) return -1;
      continue;
    }
    if ((*pending || trailing) && !S_ISDIR(st.st_mode)) return error(ENOTDIR);
    if (copy(cur, sizeof(cur), next)) return -1;
  }
  return guest_to_host_path(root, proc, cur, out, cap);
}
