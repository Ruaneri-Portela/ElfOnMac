#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "eom/guest_paths.h"
#include "eom/guest_drm.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
extern int chroot(const char *);

typedef struct {
  char source[EOM_PATH_CAP], target[EOM_PATH_CAP];
  char spec[2 * EOM_PATH_CAP + 2];
} binding;
static binding binds[EOM_MAX_BINDS];
static size_t nbind;
static char g_x11_socket[EOM_PATH_CAP];
/* Short DISPLAY (:N) for guests whose libxcb cannot parse a socket path. */
static char g_x11_display[32];
static char g_pulse_socket[EOM_PATH_CAP];
static char g_pulse_host_socket[EOM_PATH_CAP];
static char g_wayland_socket[EOM_PATH_CAP];
static char g_wayland_host_socket[EOM_PATH_CAP];

/* Forwarded service files (X11 socket/Xauthority, PulseAudio socket/cookie/
 * client.conf) are masked into the VFS by guest path: the guest neither sees
 * a host path nor a symlink, and no extra mount appears in /proc/mounts. */
#define EOM_MAX_MASKS 32
typedef struct {
  char guest[EOM_PATH_CAP];
  char host[EOM_PATH_CAP];
} mask_entry;
static mask_entry g_masks[EOM_MAX_MASKS];
static size_t g_nmask;

static int error(int e) {
  errno = e;
  return -1;
}
static int copy(char *out, size_t cap, const char *s) {
  size_t n = strlen(s);
  if (n >= cap)
    return error(ENAMETOOLONG);
  memcpy(out, s, n + 1);
  return 0;
}
static int join(char *out, size_t cap, const char *a, const char *b) {
  int n = snprintf(out, cap, "%s%s%s", a,
                   *b && *b != '/' && *a && a[strlen(a) - 1] != '/' ? "/" : "", b);
  return n < 0 || (size_t)n >= cap ? error(ENAMETOOLONG) : 0;
}
static int prefix(const char *path, const char *p) {
  size_t n = strlen(p);
  return n && !strncmp(path, p, n) && ((n == 1 && p[0] == '/') || path[n] == 0 || path[n] == '/');
}
static int bind_target_below(const char *path) {
  size_t n = strlen(path);
  for (size_t i = 0; i < nbind; i++) {
    const char *target = binds[i].target;
    if (!strncmp(target, path, n) && ((n == 1 && path[0] == '/') || target[n] == '/'))
      return 1;
  }
  return 0;
}
static void pop_component(char *s) {
  char *p = strrchr(s, '/');
  if (p && p != s)
    *p = 0;
  else
    strcpy(s, "/");
}
static int normalize(const char *path, char *out, size_t cap) {
  if (!path || path[0] != '/')
    return error(EINVAL);
  char buf[EOM_PATH_CAP];
  if (copy(buf, sizeof(buf), path))
    return -1;
  char cur[EOM_PATH_CAP] = "/";
  char *save = NULL;
  for (char *p = strtok_r(buf, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
    if (!strcmp(p, "."))
      continue;
    if (!strcmp(p, "..")) {
      pop_component(cur);
      continue;
    }
    size_t n = strlen(cur), k = strlen(p);
    if (n + k + 1 >= sizeof(cur))
      return error(ENAMETOOLONG);
    if (n > 1)
      cur[n++] = '/';
    memcpy(cur + n, p, k + 1);
  }
  return copy(out, cap, cur);
}

int eom_bind_add(const char *spec) {
  if (!spec || !*spec)
    return error(EINVAL);
  if (nbind == EOM_MAX_BINDS)
    return error(ENOSPC);
  const char *colon = strchr(spec, ':');
  char source[EOM_PATH_CAP];
  size_t n = colon ? (size_t)(colon - spec) : strlen(spec);
  if (!n || n >= sizeof(source))
    return error(EINVAL);
  memcpy(source, spec, n);
  source[n] = 0;
  binding b = {0};
  char *real = realpath(source, NULL);
  if (!real)
    return -1;
  struct stat st;
  if (stat(real, &st)) {
    free(real);
    return -1;
  }
  if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode) && !S_ISSOCK(st.st_mode)) {
    free(real);
    return error(ENOTDIR);
  }
  int rc = copy(b.source, sizeof(b.source), real);
  free(real);
  if (rc || normalize(colon ? colon + 1 : source, b.target, sizeof(b.target)))
    return -1;
  /* Do not shadow synthetic proc or the root itself. */
  if (!strcmp(b.target, "/") || prefix(b.target, "/proc"))
    return error(EINVAL);
  for (size_t i = 0; i < nbind; i++)
    if (!strcmp(binds[i].target, b.target))
      return error(EEXIST);
  if (snprintf(b.spec, sizeof(b.spec), "%s:%s", b.source, b.target) >= (int)sizeof(b.spec))
    return error(ENAMETOOLONG);
  binds[nbind++] = b;
  return 0;
}
static int mask_add(const char *guest, const char *host) {
  char norm[EOM_PATH_CAP], real[EOM_PATH_CAP];
  if (!guest || !host || !*host)
    return error(EINVAL);
  if (normalize(guest, norm, sizeof(norm)) || !realpath(host, real))
    return -1;
  for (size_t i = 0; i < g_nmask; i++)
    if (!strcmp(g_masks[i].guest, norm))
      return copy(g_masks[i].host, sizeof(g_masks[i].host), real);
  if (g_nmask == EOM_MAX_MASKS)
    return error(ENOSPC);
  if (copy(g_masks[g_nmask].guest, EOM_PATH_CAP, norm) ||
      copy(g_masks[g_nmask].host, EOM_PATH_CAP, real))
    return -1;
  g_nmask++;
  return 0;
}
static const char *mask_find(const char *guest) {
  for (size_t i = 0; i < g_nmask; i++)
    if (!strcmp(g_masks[i].guest, guest))
      return g_masks[i].host;
  return NULL;
}
int eom_mask_dir_list(const char *dir, char *out, size_t cap) {
  char norm[EOM_PATH_CAP];
  if (!out || !cap)
    return error(EINVAL);
  out[0] = 0;
  if (!dir || normalize(dir, norm, sizeof(norm)))
    return -1;
  size_t n = strlen(norm), used = 0;
  for (size_t i = 0; i < g_nmask; i++) {
    const char *guest = g_masks[i].guest;
    if (strncmp(guest, norm, n) || guest[n] != '/')
      continue;
    const char *name = guest + n + 1;
    if (!*name || strchr(name, '/'))
      continue;
    int len = snprintf(out + used, cap - used, "%s\n", name);
    if (len < 0 || (size_t)len >= cap - used)
      return error(ENAMETOOLONG);
    used += (size_t)len;
  }
  return used ? 0 : error(ENOENT);
}

/* Older libxcb (Debian bookworm) only understands the conventional
 * /tmp/.X11-unix/XN display form, so the socket is also exposed there and
 * DISPLAY can be the short :N. The /dev/x11 masks stay: XAUTHORITY and
 * scripts reference them. */
static int x11_expose_standard(const char *guest_name, const char *socket_path) {
  const char *colon = strrchr(guest_name, ':');
  int number = colon && colon[1] ? atoi(colon + 1) : 0;
  char std_guest[EOM_PATH_CAP];
  if (snprintf(std_guest, sizeof(std_guest), "/tmp/.X11-unix/X%d", number) >=
      (int)sizeof(std_guest))
    return -1;
  /* Socket paths in connect() go through the same mask table, so the
   * conventional path works even when the guest has no /tmp/.X11-unix. */
  if (mask_add(std_guest, socket_path))
    return -1;
  snprintf(g_x11_display, sizeof(g_x11_display), ":%d", number);
  setenv("EOM_X11_DISPLAY", g_x11_display, 1);
  return 0;
}

int eom_x11_enable(void) {
  const char *display = getenv("DISPLAY");
  if (!display || !*display)
    return error(ENOENT);

  char socket_path[EOM_PATH_CAP];
  if (display[0] == '/') {
    if (copy(socket_path, sizeof(socket_path), display))
      return -1;
  } else {
    /* A local :N display conventionally uses /tmp/.X11-unix/XN. */
    const char *number;
    if (display[0] == ':')
      number = display + 1;
    else if (!strncmp(display, "unix:", 5))
      number = display + 5;
    else if (!strncmp(display, "unix/:", 6))
      number = display + 6;
    else
      return 0; /* TCP displays use the existing network policy. */
    const char *end = number;
    while (*end >= '0' && *end <= '9')
      end++;
    if (end == number || (end[0] && end[0] != '.'))
      return error(EINVAL);
    char display_number[16];
    size_t n = (size_t)(end - number);
    if (n >= sizeof(display_number))
      return error(EINVAL);
    memcpy(display_number, number, n);
    display_number[n] = 0;
    if (snprintf(socket_path, sizeof(socket_path), "/tmp/.X11-unix/X%s",
                 display_number) >= (int)sizeof(socket_path))
      return error(ENAMETOOLONG);
  }

  struct stat st;
  if (stat(socket_path, &st))
    return -1;
  if (!S_ISSOCK(st.st_mode))
    return error(ENOTSOCK);
  const char *slash = strrchr(socket_path, '/');
  if (!slash || slash == socket_path)
    return error(EINVAL);
  char socket_name[256];
  if (copy(socket_name, sizeof(socket_name), slash + 1))
    return -1;

  /* Xlib only sends the MIT cookie when the name carries a :N display
   * suffix. */
  char guest_name[300];
  const char *suffix = strrchr(socket_name, ':');
  if (suffix && suffix[1]) {
    if (snprintf(guest_name, sizeof(guest_name), "%s", socket_name) >=
        (int)sizeof(guest_name))
      return error(ENAMETOOLONG);
  } else {
    char number[16] = "0";
    const char *colon = strrchr(display, ':');
    if (colon && colon[1]) {
      size_t n = 0;
      while (colon[1 + n] >= '0' && colon[1 + n] <= '9' && n + 1 < sizeof(number))
        n++;
      if (n) {
        memcpy(number, colon + 1, n);
        number[n] = 0;
      }
    }
    if (snprintf(guest_name, sizeof(guest_name), "%s:%s", socket_name, number) >=
        (int)sizeof(guest_name))
      return error(ENAMETOOLONG);
  }

  char guest_path[EOM_PATH_CAP];
  if (snprintf(guest_path, sizeof(guest_path), "/dev/x11/%s", guest_name) >=
          (int)sizeof(guest_path) ||
      mask_add(guest_path, socket_path))
    return -1;
  /* Host Xlib strips the :N display suffix before connecting, while the
   * guest xcb tries the full name: expose the socket under both. */
  char bare[300];
  if (copy(bare, sizeof(bare), guest_name))
    return -1;
  char *colon = strrchr(bare, ':');
  if (colon && colon[1]) {
    *colon = 0;
    char bare_path[EOM_PATH_CAP];
    if (snprintf(bare_path, sizeof(bare_path), "/dev/x11/%s", bare) >=
            (int)sizeof(bare_path) ||
        mask_add(bare_path, socket_path))
      return -1;
  }
  /* Saved for eom_forwarded_replay() in an exec'd loader. */
  setenv("EOM_X11_HOST_SOCKET", socket_path, 1);
  setenv("EOM_X11_GUEST_NAME", guest_name, 1);
  (void)x11_expose_standard(guest_name, socket_path);
  return copy(g_x11_socket, sizeof(g_x11_socket), guest_path);
}
const char *eom_x11_socket(void) { return g_x11_socket; }
const char *eom_x11_display(void) { return g_x11_display; }
int eom_x11_authority(const char *host_path) {
  if (!host_path || !*host_path)
    return error(ENOENT);
  setenv("EOM_X11_HOST_AUTHORITY", host_path, 1);
  return mask_add("/dev/x11/Xauthority", host_path);
}

static int pulse_socket_candidate(const char *path) {
  struct stat st;
  return path && *path && !stat(path, &st) && S_ISSOCK(st.st_mode);
}
static int find_pulse_socket(char *out, size_t cap) {
  const char *server = getenv("PULSE_SERVER");
  if (server && !strncmp(server, "unix:", 5) && pulse_socket_candidate(server + 5))
    return copy(out, cap, server + 5);
  char cand[EOM_PATH_CAP];
  const char *rt = getenv("PULSE_RUNTIME_PATH");
  if (rt && *rt) {
    snprintf(cand, sizeof(cand), "%s/native", rt);
    if (pulse_socket_candidate(cand))
      return copy(out, cap, cand);
  }
  const char *xr = getenv("XDG_RUNTIME_DIR");
  if (xr && *xr) {
    snprintf(cand, sizeof(cand), "%s/pulse/native", xr);
    if (pulse_socket_candidate(cand))
      return copy(out, cap, cand);
  }
  const char *home = getenv("HOME");
  if (home) {
    char dir[EOM_PATH_CAP];
    snprintf(dir, sizeof(dir), "%s/.config/pulse", home);
    DIR *d = opendir(dir);
    if (d) {
      struct dirent *ent;
      while ((ent = readdir(d))) {
        size_t n = strlen(ent->d_name);
        if (n < 8 || strcmp(ent->d_name + n - 8, "-runtime"))
          continue;
        snprintf(cand, sizeof(cand), "%s/%s/native", dir, ent->d_name);
        if (pulse_socket_candidate(cand)) {
          closedir(d);
          return copy(out, cap, cand);
        }
      }
      closedir(d);
    }
  }
  return error(ENOENT);
}

int eom_pulseaudio_enable(void) {
  char host[EOM_PATH_CAP];
  if (find_pulse_socket(host, sizeof(host)) || !realpath(host, g_pulse_host_socket))
    return -1;
  setenv("EOM_PULSE_HOST_SOCKET", g_pulse_host_socket, 1);
  /* Native socket, cookie and client config share one virtual directory. */
  if (mask_add("/dev/pulseaudio/native", g_pulse_host_socket))
    return -1;
  return copy(g_pulse_socket, sizeof(g_pulse_socket), "/dev/pulseaudio/native");
}
int eom_pulseaudio_forward_file(const char *name, const char *host_path) {
  char guest[EOM_PATH_CAP];
  if (!name || !*name || strchr(name, '/'))
    return error(EINVAL);
  if (!host_path || !*host_path)
    return error(ENOENT);
  if (snprintf(guest, sizeof(guest), "/dev/pulseaudio/%s", name) >= (int)sizeof(guest))
    return error(ENAMETOOLONG);
  return mask_add(guest, host_path);
}
const char *eom_pulseaudio_socket(void) { return g_pulse_socket; }
const char *eom_pulseaudio_host_socket(void) { return g_pulse_host_socket; }

static int wayland_socket_candidate(const char *path) {
  struct stat st;
  return path && *path && !stat(path, &st) && S_ISSOCK(st.st_mode);
}
static int wayland_find_in_dir(const char *dir, char *out, size_t cap) {
  if (!dir || !*dir)
    return 0;
  char cand[EOM_PATH_CAP], best[EOM_PATH_CAP] = "";
  struct stat best_st = {0};
  for (int i = 0; i < 10; i++) {
    if (snprintf(cand, sizeof(cand), "%s/wayland-%d", dir, i) >= (int)sizeof(cand))
      return 0;
    struct stat st;
    /* Several compositors may share the directory: the newest socket wins,
     * so a stale wayland-N from a dead process is not selected first. */
    if (!stat(cand, &st) && S_ISSOCK(st.st_mode) &&
        (!best[0] || st.st_mtime > best_st.st_mtime)) {
      if (copy(best, sizeof(best), cand))
        return 0;
      best_st = st;
    }
  }
  return best[0] ? !copy(out, cap, best) : 0;
}
int eom_wayland_enable(void) {
  char host[EOM_PATH_CAP] = "";
  const char *name = getenv("WAYLAND_DISPLAY");
  const char *xdg = getenv("XDG_RUNTIME_DIR");
  if (name && name[0] == '/') {
    if (!wayland_socket_candidate(name))
      return error(ENOENT);
    if (copy(host, sizeof(host), name))
      return -1;
  } else if (name && *name && xdg && *xdg) {
    if (snprintf(host, sizeof(host), "%s/%s", xdg, name) >= (int)sizeof(host))
      return error(ENAMETOOLONG);
    if (!wayland_socket_candidate(host))
      return error(ENOENT);
  } else {
    /* Cocoa-Way publishes its socket in $TMPDIR/cocoa-way by default. */
    char cocoa_tmp[EOM_PATH_CAP];
    const char *dirs[4];
    int n = 0;
    if (xdg && *xdg)
      dirs[n++] = xdg;
    const char *explicit_dir = getenv("COCOA_WAY_RUNTIME_DIR");
    if (explicit_dir && *explicit_dir)
      dirs[n++] = explicit_dir;
    const char *tmp = getenv("TMPDIR");
    if (tmp && *tmp &&
        snprintf(cocoa_tmp, sizeof(cocoa_tmp), "%s/cocoa-way", tmp) < (int)sizeof(cocoa_tmp))
      dirs[n++] = cocoa_tmp;
    dirs[n++] = "/tmp/cocoa-way";
    for (int i = 0; i < n && !host[0]; i++)
      (void)wayland_find_in_dir(dirs[i], host, sizeof(host));
    if (!host[0])
      return error(ENOENT);
  }
  if (!realpath(host, g_wayland_host_socket))
    return -1;
  const char *base = strrchr(g_wayland_host_socket, '/');
  base = base ? base + 1 : g_wayland_host_socket;
  char guest[EOM_PATH_CAP];
  if (snprintf(guest, sizeof(guest), "/dev/wayland/%s", base) >= (int)sizeof(guest))
    return error(ENAMETOOLONG);
  if (mask_add(guest, g_wayland_host_socket))
    return -1;
  /* Saved for eom_forwarded_replay() in an exec'd loader. */
  setenv("EOM_WAYLAND_HOST_SOCKET", g_wayland_host_socket, 1);
  setenv("EOM_WAYLAND_GUEST_PATH", guest, 1);
  return copy(g_wayland_socket, sizeof(g_wayland_socket), guest);
}
const char *eom_wayland_socket(void) { return g_wayland_socket; }
const char *eom_wayland_host_socket(void) { return g_wayland_host_socket; }

int eom_forwarded_replay(void) {
  const char *sock = getenv("EOM_X11_HOST_SOCKET");
  const char *name = getenv("EOM_X11_GUEST_NAME");
  if (sock && *sock && name && *name) {
    char guest[EOM_PATH_CAP];
    if (snprintf(guest, sizeof(guest), "/dev/x11/%s", name) >=
            (int)sizeof(guest) ||
        mask_add(guest, sock) ||
        copy(g_x11_socket, sizeof(g_x11_socket), guest))
      return -1;
    char *colon = strrchr(guest, ':');
    if (colon && colon[1]) {
      *colon = 0;
      if (mask_add(guest, sock))
        return -1;
    }
    if (x11_expose_standard(name, sock))
      unsetenv("EOM_X11_DISPLAY");
    const char *auth = getenv("EOM_X11_HOST_AUTHORITY");
    if (auth && *auth && mask_add("/dev/x11/Xauthority", auth))
      return -1;
  }
  const char *psock = getenv("EOM_PULSE_HOST_SOCKET");
  if (psock && *psock) {
    if (mask_add("/dev/pulseaudio/native", psock))
      return -1;
    const char *cookie = getenv("EOM_PULSE_HOST_COOKIE");
    if (cookie && *cookie && mask_add("/dev/pulseaudio/cookie", cookie))
      return -1;
    const char *conf = getenv("EOM_PULSE_HOST_CLIENTCONF");
    if (conf && *conf && mask_add("/dev/pulseaudio/client.conf", conf))
      return -1;
  }
  const char *wsock = getenv("EOM_WAYLAND_HOST_SOCKET");
  const char *wguest = getenv("EOM_WAYLAND_GUEST_PATH");
  if (wsock && *wsock && wguest && *wguest) {
    if (mask_add(wguest, wsock) ||
        copy(g_wayland_socket, sizeof(g_wayland_socket), wguest))
      return -1;
    if (copy(g_wayland_host_socket, sizeof(g_wayland_host_socket), wsock))
      return -1;
  }
  return 0;
}

size_t eom_bind_count(void) { return nbind; }
const char *eom_bind_spec(size_t i) { return i < nbind ? binds[i].spec : NULL; }
const char *eom_bind_source(size_t i) { return i < nbind ? binds[i].source : NULL; }
const char *eom_bind_target(size_t i) { return i < nbind ? binds[i].target : NULL; }

/* ---- /dev sintetico do chroot ------------------------------------
 * O rootfs extraido nao tem device nodes. Em vez de listar/abrir /dev do
 * rootfs, montamos uma arvore de symlinks em /tmp/eom.dev.<hash do root>,
 * apontando para os devices do host com nomes Linux (null, urandom, sda...).
 * A arvore e somente leitura para o convidado; o kernel do host resolve os
 * symlinks, por isso o caminho /dev/* nao passa pela resolucao componente a
 * componente (que os interpretaria no espaco de nomes do convidado). */
static char g_dev_root[EOM_PATH_CAP];
const char *eom_dev_root(void) { return g_dev_root; }
/* Executavel do launcher, exposto ao convidado como /dev/eom. */
static char g_launcher_exec[EOM_PATH_CAP];
void eom_launcher_exec_set(const char *path) {
  if (path && *path)
    snprintf(g_launcher_exec, sizeof(g_launcher_exec), "%s", path);
  else
    g_launcher_exec[0] = 0;
}

/* ---- blocos visiveis no /dev sintetico (--block) ------------------ */
#define EOM_MAX_BLOCKS 64
static int g_block_all;
static char g_block_names[EOM_MAX_BLOCKS][32];
static size_t g_block_count;

static int valid_block_name(const char *name) {
  if (!name || name[0] != 's' || name[1] != 'd' || name[2] < 'a' || name[2] > 'z')
    return 0;
  if (!name[3])
    return 1;
  if (name[3] < '1' || name[3] > '9')
    return 0;
  unsigned partition = 0;
  for (const char *p = name + 3; *p; ++p) {
    if (*p < '0' || *p > '9')
      return 0;
    partition = partition * 10 + (unsigned)(*p - '0');
    if (partition > 15)
      return 0;
  }
  return partition >= 1;
}

int eom_block_add(const char *spec) {
  if (!spec || !*spec)
    return error(EINVAL);
  char buf[1024];
  if (copy(buf, sizeof(buf), spec))
    return -1;
  char parsed[EOM_MAX_BLOCKS][32];
  size_t parsed_count = 0;
  int parsed_all = 0, parsed_none = 0;
  char *save = NULL;
  for (char *p = strtok_r(buf, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
    while (*p == ' ')
      p++;
    if (!strcmp(p, "all")) {
      parsed_all = 1;
      parsed_none = 0;
      continue;
    }
    if (!strcmp(p, "none")) {
      parsed_all = 0;
      parsed_none = 1;
      parsed_count = 0;
      continue;
    }
    if (!strncmp(p, "/dev/", 5))
      p += 5;
    if (!valid_block_name(p))
      return error(EINVAL);
    size_t i;
    for (i = 0; i < parsed_count; i++)
      if (!strcmp(parsed[i], p))
        break;
    if (i < parsed_count)
      continue;
    for (i = 0; i < g_block_count; i++)
      if (!strcmp(g_block_names[i], p))
        break;
    if (i < g_block_count)
      continue;
    if (parsed_count == EOM_MAX_BLOCKS)
      return error(ENOSPC);
    strcpy(parsed[parsed_count++], p);
  }
  if (!parsed_all && !parsed_none && parsed_count == 0)
    return error(EINVAL);
  if (parsed_none) {
    g_block_all = 0;
    g_block_count = 0;
  }
  if (parsed_all)
    g_block_all = 1;
  for (size_t i = 0; i < parsed_count; ++i) {
    if (g_block_count == EOM_MAX_BLOCKS)
      return error(ENOSPC);
    strcpy(g_block_names[g_block_count++], parsed[i]);
  }
  return 0;
}

int eom_block_allowed(const char *name) {
  if (!valid_block_name(name))
    return 0;
  if (g_block_all)
    return 1;
  for (size_t i = 0; i < g_block_count; i++) {
    const char *e = g_block_names[i];
    if (!strcmp(e, name))
      return 1;
    /* Um disco (termina em letra) inclui as suas particoes (sdb -> sdb1). */
    size_t n = strlen(e);
    if (n && e[n - 1] >= 'a' && e[n - 1] <= 'z' && !strncmp(e, name, n) && name[n] >= '1' &&
        name[n] <= '9' && valid_block_name(name))
      return 1;
  }
  return 0;
}

/* ---- chroot nativo do macOS (--chroot-hard) ---------------------- */
static int g_hard_mode = EOM_HARD_NONE;
static int g_hard_entered;
static int g_hard_owner_uid = -1, g_hard_owner_gid = -1;
int eom_hard_mode(void) { return g_hard_mode; }
int eom_hard_entered(void) { return g_hard_entered; }
int eom_hard_owner_uid(void) { return g_hard_owner_uid; }
int eom_hard_owner_gid(void) { return g_hard_owner_gid; }
const char *eom_hard_mode_name(void) {
  switch (g_hard_mode) {
  case EOM_HARD_ONESHOT:
    return "one-shot";
  case EOM_HARD_USERLAND:
    return "userland";
  case EOM_HARD_MACOS:
    return "macos";
  default:
    return "none";
  }
}
int eom_hard_mode_set(const char *mode) {
  if (!mode || !*mode || !strcmp(mode, "none")) {
    g_hard_mode = EOM_HARD_NONE;
    return 0;
  }
  if (!strcmp(mode, "one-shot") || !strcmp(mode, "oneshot"))
    g_hard_mode = EOM_HARD_ONESHOT;
  else if (!strcmp(mode, "userland"))
    g_hard_mode = EOM_HARD_USERLAND;
  else if (!strcmp(mode, "macos"))
    g_hard_mode = EOM_HARD_MACOS;
  else
    return error(EINVAL);
  return 0;
}

static int dev_link(const char *dir, const char *name, const char *target) {
  char p[EOM_PATH_CAP];
  if (snprintf(p, sizeof(p), "%s/%s", dir, name) >= (int)sizeof(p))
    return -1;
  struct stat st;
  if (lstat(p, &st) == 0)
    return 0;
  return symlink(target, p);
}

/* Prepara a raiz para um chroot(2) real: os device nodes que antes eram
 * symlinks para o /dev do host precisam existir dentro da raiz, porque
 * depois do chroot o /dev do host deixa de ser visivel. */
int eom_hard_prepare(const char *root, int mode) {
  if (!root || !*root)
    return error(EINVAL);
  if (geteuid() != 0)
    return error(EPERM); /* chroot(2) exige root */
  /* Depois do chroot(2) o dono real do rootfs (quem o extraiu) deve
   * aparecer como root para o userland; guardamos esse uid/gid. */
  {
    struct stat rst;
    uid_t ou = getuid();
    gid_t og = getgid();
    if (ou == 0 && stat(root, &rst) == 0) {
      ou = rst.st_uid;
      og = rst.st_gid;
    }
    g_hard_owner_uid = (int)ou;
    g_hard_owner_gid = (int)og;
  }
  char dev[EOM_PATH_CAP], pts[EOM_PATH_CAP], shm[EOM_PATH_CAP], tmp[EOM_PATH_CAP];
  if (snprintf(dev, sizeof(dev), "%s/dev", root) >= (int)sizeof(dev) ||
      snprintf(pts, sizeof(pts), "%s/pts", dev) >= (int)sizeof(pts) ||
      snprintf(shm, sizeof(shm), "%s/shm", dev) >= (int)sizeof(shm) ||
      snprintf(tmp, sizeof(tmp), "%s/tmp", root) >= (int)sizeof(tmp))
    return error(ENAMETOOLONG);
  if ((mkdir(dev, 0755) && errno != EEXIST) || (mkdir(tmp, 01777) && errno != EEXIST))
    return -1;
  chmod(tmp, 01777);
  /* /dev/pts e /dev/shm podem nao existir (ou estar montados) no devfs do
   * macOS: sao auxiliares, nao impedem o chroot. */
  if (mkdir(pts, 0755) == 0)
    chmod(pts, 0555);
  if (mkdir(shm, 01777) == 0)
    chmod(shm, 01777);
  static const char *const names[] = {"null", "zero", "random", "urandom", "tty", "ptmx"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    char host[64], node[EOM_PATH_CAP];
    snprintf(host, sizeof(host), "/dev/%s", names[i]);
    snprintf(node, sizeof(node), "%s/%s", dev, names[i]);
    struct stat st, cur;
    if (stat(host, &st))
      continue;
    if (lstat(node, &cur) == 0)
      continue;
    if (mknod(node, S_IFCHR | 0666, st.st_rdev) && errno != EEXIST) {
      if (!i)
        return -1; /* /dev/null e essencial */
      break;       /* devfs pode recusar; segue com o que existe */
    }
  }
  /* Slaves de pty: o kernel do macOS cria /dev/ttysNNN; o convidado espera
   * /dev/pts/N -> /dev/ttysNNN (ver os hooks de pty). */
  for (unsigned n = 0; n < 256; n++) {
    char node[EOM_PATH_CAP];
    snprintf(node, sizeof(node), "%s/ttys%03u", dev, n);
    struct stat cur;
    if (lstat(node, &cur) == 0)
      continue;
    if (mknod(node, S_IFCHR | 0666, makedev(16, n)) && errno != EEXIST)
      break; /* nem todos os minors existem; segue com os criados */
  }
  dev_link(dev, "console", "/dev/tty");
  (void)mode;
  return 0;
}

int eom_hard_enter(const char *root) {
  if (g_hard_entered)
    return 0;
  if (!root || !*root)
    return error(EINVAL);
  if (chroot(root))
    return -1;
  if (chdir("/"))
    return -1;
  g_hard_entered = 1;
  return 0;
}
static unsigned dev_hash(const char *s) {
  unsigned h = 2166136261u;
  while (*s) {
    h ^= (unsigned char)*s++;
    h *= 16777619u;
  }
  return h;
}
static int dev_node(const char *dir, const char *name, const char *target) {
  char p[EOM_PATH_CAP];
  if (snprintf(p, sizeof(p), "%s/%s", dir, name) >= (int)sizeof(p))
    return -1;
  struct stat st;
  if (lstat(p, &st) == 0)
    return S_ISLNK(st.st_mode) ? 0 : -1;
  return symlink(target, p);
}
int eom_dev_init(const char *root) {
  (void)root;
  if (g_dev_root[0])
    return 0;
  /* A arvore fica dentro do /tmp privado da sessao: cada processo do
   * ElfOnMac tem o seu /dev, sem herdar nodes de outra execucao. */
  const char *tmproot = eom_tmp_root();
  if (!tmproot || !*tmproot)
    return -1;
  char path[EOM_PATH_CAP], real[EOM_PATH_CAP];
  snprintf(path, sizeof(path), "%s/dev", tmproot);
  if (mkdir(path, 0755) && errno != EEXIST)
    return -1;
  if (!realpath(path, real))
    return -1;
  snprintf(g_dev_root, sizeof(g_dev_root), "%s", real);
  static const char *const nodes[][2] = {
      {"null", "/dev/null"},      {"zero", "/dev/zero"},       {"full", "/dev/zero"},
      {"random", "/dev/urandom"}, {"urandom", "/dev/urandom"}, {"tty", "/dev/tty"},
      {"console", "/dev/tty"},    {"ptmx", "/dev/ptmx"},       {"stdin", "/dev/fd/0"},
      {"stdout", "/dev/fd/1"},    {"stderr", "/dev/fd/2"},
  };
  for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++)
    dev_node(g_dev_root, nodes[i][0], nodes[i][1]);
  {
    /* /dev/eom e o executavel do launcher. Sempre um symlink, nunca um
     * hardlink: o dyld resolve @loader_path pelo nome do vnode do executavel
     * e qualquer hardlink (este diretorio /dev, sem lib/) pode virar a base,
     * quebrando o carregamento de @loader_path/lib/libcapstone.*. O readlink
     * do convidado ja e remapeado para a visao do convidado em hook_readlink.
     * Sem o caminho (testes) mantem o diretorio. */
    char eomnode[EOM_PATH_CAP];
    if (snprintf(eomnode, sizeof(eomnode), "%s/eom", g_dev_root) >= (int)sizeof(eomnode))
      return -1;
    struct stat es;
    if (lstat(eomnode, &es) != 0) {
      if (g_launcher_exec[0]) {
        if (symlink(g_launcher_exec, eomnode))
          return -1;
      } else if (mkdir(eomnode, 0555) && errno != EEXIST) {
        return -1;
      }
    }
  }
  {
    /* Forwarded service files are masked by the path resolver; these empty
     * directories only make the services visible in /dev listings. */
    static const char *const services[] = {"x11", "pulseaudio", "wayland"};
    for (size_t i = 0; i < sizeof(services) / sizeof(services[0]); i++) {
      char guest[64], listing[EOM_PATH_CAP], path[EOM_PATH_CAP];
      snprintf(guest, sizeof(guest), "/dev/%s", services[i]);
      if (eom_mask_dir_list(guest, listing, sizeof(listing)))
        continue;
      snprintf(path, sizeof(path), "%s/%s", g_dev_root, services[i]);
      struct stat sl;
      if (lstat(path, &sl) == 0) {
        if (S_ISDIR(sl.st_mode))
          continue;
        if (unlink(path))
          return -1;
      }
      if (mkdir(path, 0555) && errno != EEXIST)
        return -1;
    }
  }
  /* Discos: sd[a-z] e sd[a-z]<particao>, o mesmo mapeamento de os.c.
   * So aparecem os pedidos em --block (ou todos com --block all). */
  for (int n = 0; n < 26; n++) {
    char host[64], name[16];
    snprintf(host, sizeof(host), "/dev/disk%d", n);
    if (access(host, F_OK))
      continue;
    snprintf(name, sizeof(name), "sd%c", 'a' + n);
    if (eom_block_allowed(name))
      dev_node(g_dev_root, name, host);
    for (int m = 1; m < 16; m++) {
      snprintf(host, sizeof(host), "/dev/disk%ds%d", n, m);
      if (access(host, F_OK))
        continue;
      snprintf(name, sizeof(name), "sd%c%d", 'a' + n, m);
      if (eom_block_allowed(name))
        dev_node(g_dev_root, name, host);
    }
  }
  /* /dev/pts fica vazio: os slaves sao resolvidos sob demanda pelos hooks
   * de pty (/dev/pts/N -> /dev/ttysNNN). Listar os ttys do host aqui
   * expunha devices que nao existem nesta sessao (blkid/ls davam ENOENT). */
  char pts[EOM_PATH_CAP];
  snprintf(pts, sizeof(pts), "%s/pts", g_dev_root);
  if (mkdir(pts, 0755) == 0 || errno == EEXIST)
    chmod(pts, 0555);
  /* /dev/fd segue os descritores do processo (o host tem fdesc); /dev/shm e
   * /dev/mqueue precisam ser diretorios graváveis para shm_open/mq_open. */
  dev_node(g_dev_root, "fd", "/dev/fd");
  char sub[EOM_PATH_CAP];
  snprintf(sub, sizeof(sub), "%s/shm", g_dev_root);
  if ((mkdir(sub, 01777) && errno != EEXIST) || chmod(sub, 01777))
    return -1;
  snprintf(sub, sizeof(sub), "%s/mqueue", g_dev_root);
  if ((mkdir(sub, 01777) && errno != EEXIST) || chmod(sub, 01777))
    return -1;
  /* Virtual DRM nodes: /dev/dri/{card0,renderD128}. The files carry the
   * eom_drm_descriptor header; hook_ioctl serves the DRM requests. */
  if (eom_drm_init(g_dev_root))
    return -1;
  /* Also expose them without a chroot: the host /dev has no dri tree, and
   * explicit masks keep every other host device untouched. */
  {
    static const char *const dri[] = {
        "/dev/dri",
        "/dev/dri/card0",
        "/dev/dri/renderD128",
        "/dev/dri/by-path",
        "/dev/dri/by-path/platform-elfonmac-card0",
        "/dev/dri/by-path/platform-elfonmac-render",
    };
    for (size_t i = 0; i < sizeof(dri) / sizeof(dri[0]); i++) {
      char host[EOM_PATH_CAP];
      if (snprintf(host, sizeof(host), "%s%s", g_dev_root, dri[i] + 4) < (int)sizeof(host))
        (void)mask_add(dri[i], host);
    }
  }
  chmod(g_dev_root, 0555);
  return 0;
}
/* ---- /tmp isolado (modo nativo) ----------------------------------
 * Sem chroot o convidado veria o /tmp compartilhado do macOS. Em vez disso
 * usa um diretorio gerado em /tmp, estavel entre execs via EOM_TMP_DIR. */
static char g_tmp_root[EOM_PATH_CAP];
static int g_tmp_forced; /* --tmp/--tmp_path: vale tambem dentro do chroot */
const char *eom_tmp_root(void) { return g_tmp_root; }
int eom_tmp_init(const char *force) {
  if (g_tmp_root[0])
    return 0;
  if (force && *force) {
    /* Nome fixo pedido pelo usuario; cria se ainda nao existe. */
    if (mkdir(force, 0755) && errno != EEXIST)
      return -1;
    char real[EOM_PATH_CAP];
    if (!realpath(force, real))
      return -1;
    snprintf(g_tmp_root, sizeof(g_tmp_root), "%s", real);
    g_tmp_forced = 1;
    setenv("EOM_TMP_DIR", g_tmp_root, 1);
    setenv("EOM_TMP_FORCED", "1", 1);
    return 0;
  }
  const char *env = getenv("EOM_TMP_DIR");
  struct stat st;
  if (env && *env && !stat(env, &st) && S_ISDIR(st.st_mode)) {
    snprintf(g_tmp_root, sizeof(g_tmp_root), "%s", env);
    /* EOM_TMP_DIR is always exported (the session dir is shared across
     * execs), but only a --tmp/--tmp_path from the original command line
     * makes /tmp follow it inside --root. Without this distinction a real
     * exec re-entry (e.g. under --gl) remaps /tmp for every child while the
     * parent shell still uses the rootfs /tmp. */
    g_tmp_forced = getenv("EOM_TMP_FORCED") != NULL;
    return 0;
  }
  char tmpl[] = "/tmp/eom.tmp.XXXXXX";
  if (!mkdtemp(tmpl))
    return -1;
  char real[EOM_PATH_CAP];
  snprintf(g_tmp_root, sizeof(g_tmp_root), "%s", realpath(tmpl, real) ? real : tmpl);
  setenv("EOM_TMP_DIR", g_tmp_root, 1);
  return 0;
}

static int bind_covers(const char *path) {
  for (size_t i = 0; i < nbind; i++)
    if (prefix(path, binds[i].target))
      return 1;
  return 0;
}

static int guest_to_host_path(const char *root, const char *proc, const char *guest, char *out,
                              size_t cap) {
  if (proc && *proc && prefix(guest, "/proc"))
    return join(out, cap, proc, guest + 5);
  const binding *best = NULL;
  for (size_t i = 0; i < nbind; i++)
    if (prefix(guest, binds[i].target) && (!best || strlen(binds[i].target) > strlen(best->target)))
      best = &binds[i];
  if (best)
    return join(out, cap, best->source, guest + strlen(best->target));
  if (!root || !*root || !strcmp(root, "/"))
    return copy(out, cap, guest);
  return join(out, cap, root, !strcmp(guest, "/") ? "" : guest);
}

int eom_path_reverse(const char *root, const char *proc, const char *host, char *out, size_t cap) {
  if (!host || host[0] != '/')
    return error(EINVAL);
  if (proc && *proc && prefix(host, proc))
    return join(out, cap, "/proc", host + strlen(proc));
  if (g_dev_root[0] && prefix(host, g_dev_root))
    return join(out, cap, "/dev", host + strlen(g_dev_root));
  const binding *best = NULL;
  for (size_t i = 0; i < nbind; i++)
    if (prefix(host, binds[i].source) && (!best || strlen(binds[i].source) > strlen(best->source)))
      best = &binds[i];
  if (best)
    return join(out, cap, best->target, host + strlen(best->source));
  /* A raiz atual ganha do /tmp sintetico da sessao: um chroot aninhado pode
   * viver dentro de g_tmp_root, e o cwd deve continuar sendo visto a partir
   * da raiz em que o convidado esta. */
  if (root && *root && strcmp(root, "/") && prefix(host, root)) {
    const char *rest = host + strlen(root);
    return copy(out, cap, *rest ? rest : "/");
  }
  if ((!root || !*root || g_tmp_forced) && g_tmp_root[0] && prefix(host, g_tmp_root))
    return join(out, cap, "/tmp", host + strlen(g_tmp_root));
#ifdef __APPLE__
  /* Darwin resolves /tmp through its physical /private/tmp location. Keep
   * guest-visible paths in the conventional Linux namespace. */
  if ((!root || !*root || g_tmp_forced) && prefix(host, "/private/tmp"))
    return join(out, cap, "/tmp", host + strlen("/private/tmp"));
#endif
  if (!root || !*root || !strcmp(root, "/"))
    return copy(out, cap, host);
  return error(ENOENT);
}

/* Visao do convidado sem expor o host: rebaseia a raiz, binds, /dev e /tmp;
 * o resto (bibliotecas do launcher, sockets do host, tmp da sessao) vira
 * /dev/eom/<nome>. */
int eom_path_guest_view(const char *root, const char *host, char *out, size_t cap) {
  if (!host || host[0] != '/')
    return error(EINVAL);
  if (!strcmp(host, "/"))
    return copy(out, cap, "/");
  if (!root || !*root)
    return copy(out, cap, host);
  if (g_dev_root[0] && prefix(host, g_dev_root))
    return join(out, cap, "/dev", host + strlen(g_dev_root));
  if (g_dev_root[0] && !strncmp(host, "/dev/", 5)) {
    /* Device node do host exposto no /dev sintetico do convidado. */
    char node[EOM_PATH_CAP];
    struct stat st;
    if (snprintf(node, sizeof(node), "%s%s", g_dev_root, host + 4) < (int)sizeof(node) &&
        lstat(node, &st) == 0)
      return copy(out, cap, host);
  }
  if (g_tmp_root[0] && prefix(host, g_tmp_root))
    return join(out, cap, "/tmp", host + strlen(g_tmp_root));
  const binding *best = NULL;
  for (size_t i = 0; i < nbind; i++)
    if (prefix(host, binds[i].source) &&
        (!best || strlen(binds[i].source) > strlen(best->source)))
      best = &binds[i];
  if (best)
    return join(out, cap, best->target, host + strlen(best->source));
  for (size_t i = 0; i < g_nmask; i++)
    if (!strcmp(host, g_masks[i].host))
      return copy(out, cap, g_masks[i].guest);
  if (strcmp(root, "/")) {
    if (prefix(host, root)) {
      const char *rest = host + strlen(root);
      return copy(out, cap, *rest ? rest : "/");
    }
  } else if (access(host, F_OK) == 0) {
    /* chroot nativo: o que existe dentro da raiz ja e caminho do convidado. */
    return copy(out, cap, host);
  }
  const char *base = strrchr(host, '/');
  (void)base;
  return copy(out, cap, "/dev/eom");
}

static int fd_path(int fd, char *out, size_t cap) {
  if (fd == AT_FDCWD || fd == -100)
    return getcwd(out, cap) ? 0 : -1;
  struct stat st;
  if (fstat(fd, &st))
    return -1;
  if (!S_ISDIR(st.st_mode))
    return error(ENOTDIR);
#ifdef __APPLE__
  char local[EOM_PATH_CAP];
  if (fcntl(fd, F_GETPATH, local) < 0)
    return -1;
  return copy(out, cap, local);
#else
  char link[64];
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, out, cap - 1);
  if (n < 0)
    return -1;
  if ((size_t)n == cap - 1)
    return error(ENAMETOOLONG);
  out[n] = 0;
  return 0;
#endif
}

/* Dentro do chroot /Users/<user> do macOS vira /home/<user>. */
static void translate_users(char *p) {
  if (strncmp(p, "/Users", 6) || (p[6] && p[6] != '/'))
    return;
  size_t n = strlen(p);
  memmove(p + 5, p + 6, n - 6 + 1);
  memcpy(p, "/home", 5);
}

int eom_path_map(const char *root, const char *proc, int dirfd, const char *path, int follow_final,
                 char *out, size_t cap) {
  if (!path)
    return error(EFAULT);
  if (!*path)
    return copy(out, cap, path); /* AT_EMPTY_PATH handled by caller */
  /* /dev e /tmp especiais valem por padrao; normaliza uma vez para decidir. */
  char norm[EOM_PATH_CAP];
  int have_norm = 0;
  if (g_dev_root[0] || g_nmask || (g_tmp_root[0] && (!root || !*root))) {
    char full[EOM_PATH_CAP];
    if (*path == '/') {
      if (!copy(full, sizeof(full), path) && !normalize(full, norm, sizeof(norm)))
        have_norm = 1;
    } else {
      char base[EOM_PATH_CAP], guestbase[EOM_PATH_CAP];
      if (!fd_path(dirfd, base, sizeof(base)) &&
          !eom_path_reverse(root, proc, base, guestbase, sizeof(guestbase)) &&
          !join(full, sizeof(full), guestbase, path) && !normalize(full, norm, sizeof(norm)))
        have_norm = 1;
    }
  }
  if (have_norm && g_nmask) {
    /* Exact guest path match: the forwarded socket or companion file is
     * resolved directly, with no symlink or extra mount in between. */
    const char *masked = mask_find(norm);
    if (masked)
      return copy(out, cap, masked);
  }
  if (have_norm && root && *root && g_dev_root[0] && prefix(norm, "/dev") && !bind_covers(norm)) {
    /* /dev do chroot: diretorio sintetico com os devices do host em nomes
     * Linux. Sem chroot vale o /dev nativo do macOS. */
    const char *rest = !strcmp(norm, "/dev") ? "" : norm + 4;
    if (!rest[0])
      return copy(out, cap, g_dev_root);
    return join(out, cap, g_dev_root, rest);
  }
  if (have_norm && g_tmp_root[0] && (!root || !*root || g_tmp_forced) && prefix(norm, "/tmp") &&
      !bind_covers(norm)) {
    if (!strcmp(norm, "/tmp"))
      return copy(out, cap, g_tmp_root);
    return join(out, cap, g_tmp_root, norm + 4);
  }
  if ((!root || !*root) && !nbind && !g_nmask && !(proc && *proc && prefix(path, "/proc")))
    return copy(out, cap, path); /* preserve native relative-dirfd semantics */
  char pending[EOM_PATH_CAP], cur[EOM_PATH_CAP] = "/", host[EOM_PATH_CAP];
  int host_base = 0;
  if (*path != '/') {
    if (fd_path(dirfd, host, sizeof(host)))
      return -1;
    if (eom_path_reverse(root, proc, host, cur, sizeof(cur))) {
      /* Base fora da raiz atual: cwd preservado por um chroot(2) anterior
       * (o Linux nao muda o cwd). Resolve em espaco de host ate um symlink
       * absoluto reiniciar na raiz do convidado. */
      if (!host[0] || copy(cur, sizeof(cur), host))
        return -1;
      host_base = 1;
    }
  }
  if (copy(pending, sizeof(pending), path))
    return -1;
  int links = 0;
  while (*pending) {
    char *p = pending;
    while (*p == '/')
      p++;
    if (!*p)
      break;
    char *slash = strchr(p, '/');
    size_t len = slash ? (size_t)(slash - p) : strlen(p);
    char part[EOM_PATH_CAP];
    memcpy(part, p, len);
    part[len] = 0;
    int trailing = slash && slash[1] == 0;
    memmove(pending, slash ? slash + 1 : p + len, strlen(slash ? slash + 1 : p + len) + 1);
    if (!strcmp(part, "."))
      continue;
    if (!strcmp(part, "..")) {
      pop_component(cur);
      continue;
    }
    char next[EOM_PATH_CAP];
    if (join(next, sizeof(next), cur, part))
      return -1;
    if (host_base) {
      if (copy(host, sizeof(host), next))
        return -1;
    } else {
      if (root && *root)
        translate_users(next);
      if (guest_to_host_path(root, proc, next, host, sizeof(host)))
        return -1;
      /* Do not resolve host symlinks in an ancestor of a virtual bind target.
       * For example, macOS /tmp is a symlink to /private/tmp, while the guest
       * mountpoint remains /tmp/<name>. */
      if (bind_target_below(next)) {
        if (copy(cur, sizeof(cur), next))
          return -1;
        continue;
      }
    }
    struct stat st;
    if (lstat(host, &st) < 0) {
      if (errno != ENOENT || *pending || trailing)
        return -1;
      if (copy(cur, sizeof(cur), next))
        return -1;
      break;
    }
    if (S_ISLNK(st.st_mode) && (follow_final || *pending || trailing)) {
      if (++links > 40)
        return error(ELOOP);
      char target[EOM_PATH_CAP], rest[EOM_PATH_CAP];
      ssize_t k = readlink(host, target, sizeof(target) - 1);
      if (k < 0)
        return -1;
      if ((size_t)k >= sizeof(target) - 1)
        return error(ENAMETOOLONG);
      target[k] = 0;
      if (target[0] == '/') {
        strcpy(cur, "/");
        host_base = 0; /* symlink absoluto reinicia na raiz do convidado */
      }
      if (join(rest, sizeof(rest), target, pending) || copy(pending, sizeof(pending), rest))
        return -1;
      continue;
    }
    if ((*pending || trailing) && !S_ISDIR(st.st_mode))
      return error(ENOTDIR);
    if (copy(cur, sizeof(cur), next))
      return -1;
  }
  if (host_base)
    return copy(out, cap, cur);
  return guest_to_host_path(root, proc, cur, out, cap);
}

int eom_path_canonicalize(const char *root, const char *proc,
                          const char *guest, char *out, size_t cap) {
  char host[EOM_PATH_CAP], canonical[EOM_PATH_CAP];
  if (!out || !cap)
    return error(EINVAL);
  if (eom_path_map(root, proc, -100, guest, 1, host, sizeof(host)))
    return -1;
  if (!realpath(host, canonical))
    return -1;
  return eom_path_reverse(root, proc, canonical, out, cap);
}

/* ---- chroot aninhado ---------------------------------------------
 * chroot(2) dentro de um chroot emulado empilha um namespace: a nova raiz
 * vira o "/" do convidado e binds/mascaras que vivem abaixo dela sao
 * rebaseados. O que fica fora deixa de resolver, como no Linux.
 * /dev, /tmp e /proc sao namespaces sinteticos da sessao e continuam nos
 * caminhos habituais. */
static char g_nested_root[EOM_PATH_CAP];
const char *eom_chroot_enter(const char *host_root, const char *guest_root) {
  char root[EOM_PATH_CAP], guest[EOM_PATH_CAP];
  struct stat st;
  if (!host_root || !*host_root || !guest_root || guest_root[0] != '/') {
    error(EINVAL);
    return NULL;
  }
  if (!realpath(host_root, root))
    return NULL;
  if (stat(root, &st))
    return NULL;
  if (!S_ISDIR(st.st_mode)) {
    error(ENOTDIR);
    return NULL;
  }
  if (normalize(guest_root, guest, sizeof(guest)))
    return NULL;
  size_t gl = strlen(guest), out = 0;
  for (size_t i = 0; i < nbind; i++) {
    binding b = binds[i];
    if (!strcmp(b.target, guest) || prefix(guest, b.target))
      continue; /* a nova raiz e este bind (ou esta dentro dele) */
    if (!prefix(b.target, guest))
      continue; /* fora do novo namespace */
    const char *rest = b.target + gl; /* "" ou "/..." */
    if (copy(b.target, sizeof(b.target), *rest ? rest : "/") ||
        snprintf(b.spec, sizeof(b.spec), "%s:%s", b.source, b.target) >= (int)sizeof(b.spec)) {
      error(ENAMETOOLONG);
      return NULL;
    }
    binds[out++] = b;
  }
  nbind = out;
  out = 0;
  for (size_t i = 0; i < g_nmask; i++) {
    mask_entry m = g_masks[i];
    if (prefix(m.guest, guest)) {
      const char *rest = m.guest + gl;
      if (copy(m.guest, sizeof(m.guest), *rest ? rest : "/")) {
        error(ENAMETOOLONG);
        return NULL;
      }
    } else if (!prefix(m.guest, "/dev") && !prefix(m.guest, "/tmp")) {
      continue; /* encaminhamento fora do novo namespace */
    }
    g_masks[out++] = m;
  }
  g_nmask = out;
  if (copy(g_nested_root, sizeof(g_nested_root), root))
    return NULL;
  return g_nested_root;
}
