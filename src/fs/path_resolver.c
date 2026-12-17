#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "guest_paths.h"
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

/* ---- /dev sintetico do chroot ------------------------------------
 * O rootfs extraido nao tem device nodes. Em vez de listar/abrir /dev do
 * rootfs, montamos uma arvore de symlinks em /tmp/eom.dev.<hash do root>,
 * apontando para os devices do host com nomes Linux (null, urandom, sda...).
 * A arvore e somente leitura para o convidado; o kernel do host resolve os
 * symlinks, por isso o caminho /dev/* nao passa pela resolucao componente a
 * componente (que os interpretaria no espaco de nomes do convidado). */
static char g_dev_root[EOM_PATH_CAP];
const char *eom_dev_root(void) { return g_dev_root; }

/* ---- blocos visiveis no /dev sintetico (--block) ------------------ */
#define EOM_MAX_BLOCKS 64
static int g_block_all;
static char g_block_names[EOM_MAX_BLOCKS][32];
static size_t g_block_count;

int eom_block_add(const char *spec) {
  if (!spec || !*spec) return error(EINVAL);
  char buf[1024];
  if (copy(buf, sizeof(buf), spec)) return -1;
  char *save = NULL;
  for (char *p = strtok_r(buf, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
    while (*p == ' ') p++;
    if (!strcmp(p, "all")) { g_block_all = 1; continue; }
    if (!strcmp(p, "none")) { g_block_all = 0; g_block_count = 0; continue; }
    if (!strncmp(p, "/dev/", 5)) p += 5;
    if (!*p || strlen(p) >= sizeof(g_block_names[0]))
      return error(EINVAL);
    size_t i;
    for (i = 0; i < g_block_count; i++)
      if (!strcmp(g_block_names[i], p)) break;
    if (i < g_block_count) continue;
    if (g_block_count == EOM_MAX_BLOCKS) return error(ENOSPC);
    strcpy(g_block_names[g_block_count++], p);
  }
  return 0;
}

int eom_block_allowed(const char *name) {
  if (g_block_all) return 1;
  for (size_t i = 0; i < g_block_count; i++) {
    const char *e = g_block_names[i];
    if (!strcmp(e, name)) return 1;
    /* Um disco (termina em letra) inclui as suas particoes (sdb -> sdb1). */
    size_t n = strlen(e);
    if (n && e[n - 1] >= 'a' && e[n - 1] <= 'z' && !strncmp(e, name, n) &&
        name[n] >= '0' && name[n] <= '9')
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
  case EOM_HARD_ONESHOT: return "one-shot";
  case EOM_HARD_USERLAND: return "userland";
  case EOM_HARD_MACOS: return "macos";
  default: return "none";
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
  if (lstat(p, &st) == 0) return 0;
  return symlink(target, p);
}

/* Prepara a raiz para um chroot(2) real: os device nodes que antes eram
 * symlinks para o /dev do host precisam existir dentro da raiz, porque
 * depois do chroot o /dev do host deixa de ser visivel. */
int eom_hard_prepare(const char *root, int mode) {
  if (!root || !*root) return error(EINVAL);
  if (geteuid() != 0) return error(EPERM); /* chroot(2) exige root */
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
  if ((mkdir(dev, 0755) && errno != EEXIST) ||
      (mkdir(tmp, 01777) && errno != EEXIST))
    return -1;
  chmod(tmp, 01777);
  /* /dev/pts e /dev/shm podem nao existir (ou estar montados) no devfs do
   * macOS: sao auxiliares, nao impedem o chroot. */
  if (mkdir(pts, 0755) == 0)
    chmod(pts, 0555);
  if (mkdir(shm, 01777) == 0)
    chmod(shm, 01777);
  static const char *const names[] = {"null", "zero", "random", "urandom",
                                     "tty", "ptmx"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    char host[64], node[EOM_PATH_CAP];
    snprintf(host, sizeof(host), "/dev/%s", names[i]);
    snprintf(node, sizeof(node), "%s/%s", dev, names[i]);
    struct stat st, cur;
    if (stat(host, &st)) continue;
    if (lstat(node, &cur) == 0) continue;
    if (mknod(node, S_IFCHR | 0666, st.st_rdev) && errno != EEXIST) {
      if (!i) return -1; /* /dev/null e essencial */
      break;            /* devfs pode recusar; segue com o que existe */
    }
  }
  /* Slaves de pty: o kernel do macOS cria /dev/ttysNNN; o convidado espera
   * /dev/pts/N -> /dev/ttysNNN (ver os hooks de pty). */
  for (unsigned n = 0; n < 256; n++) {
    char node[EOM_PATH_CAP];
    snprintf(node, sizeof(node), "%s/ttys%03u", dev, n);
    struct stat cur;
    if (lstat(node, &cur) == 0) continue;
    if (mknod(node, S_IFCHR | 0666, makedev(16, n)) && errno != EEXIST)
      break; /* nem todos os minors existem; segue com os criados */
  }
  dev_link(dev, "console", "/dev/tty");
  (void)mode;
  return 0;
}

int eom_hard_enter(const char *root) {
  if (g_hard_entered) return 0;
  if (!root || !*root) return error(EINVAL);
  if (chroot(root)) return -1;
  if (chdir("/")) return -1;
  g_hard_entered = 1;
  return 0;
}
static unsigned dev_hash(const char *s) {
  unsigned h = 2166136261u;
  while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
  return h;
}
static int dev_node(const char *dir, const char *name, const char *target) {
  char p[EOM_PATH_CAP];
  if (snprintf(p, sizeof(p), "%s/%s", dir, name) >= (int)sizeof(p))
    return -1;
  struct stat st;
  if (lstat(p, &st) == 0) return S_ISLNK(st.st_mode) ? 0 : -1;
  return symlink(target, p);
}
int eom_dev_init(const char *root) {
  (void)root;
  if (g_dev_root[0]) return 0;
  /* A arvore fica dentro do /tmp privado da sessao: cada processo do
   * ElfOnMac tem o seu /dev, sem herdar nodes de outra execucao. */
  const char *tmproot = eom_tmp_root();
  if (!tmproot || !*tmproot) return -1;
  char path[EOM_PATH_CAP], real[EOM_PATH_CAP];
  snprintf(path, sizeof(path), "%s/dev", tmproot);
  if (mkdir(path, 0755) && errno != EEXIST) return -1;
  if (!realpath(path, real)) return -1;
  snprintf(g_dev_root, sizeof(g_dev_root), "%s", real);
  static const char *const nodes[][2] = {
      {"null", "/dev/null"},      {"zero", "/dev/zero"},
      {"full", "/dev/zero"},      {"random", "/dev/urandom"},
      {"urandom", "/dev/urandom"}, {"tty", "/dev/tty"},
      {"console", "/dev/tty"},    {"ptmx", "/dev/ptmx"},
      {"stdin", "/dev/fd/0"},     {"stdout", "/dev/fd/1"},
      {"stderr", "/dev/fd/2"},
  };
  for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++)
    dev_node(g_dev_root, nodes[i][0], nodes[i][1]);
  /* Discos: sd[a-z] e sd[a-z]<particao>, o mesmo mapeamento de os.c.
   * So aparecem os pedidos em --block (ou todos com --block all). */
  for (int n = 0; n < 26; n++) {
    char host[64], name[16];
    snprintf(host, sizeof(host), "/dev/disk%d", n);
    if (access(host, F_OK)) continue;
    snprintf(name, sizeof(name), "sd%c", 'a' + n);
    if (eom_block_allowed(name)) dev_node(g_dev_root, name, host);
    for (int m = 1; m < 16; m++) {
      snprintf(host, sizeof(host), "/dev/disk%ds%d", n, m);
      if (access(host, F_OK)) continue;
      snprintf(name, sizeof(name), "sd%c%d", 'a' + n, m);
      if (eom_block_allowed(name)) dev_node(g_dev_root, name, host);
    }
  }
  /* /dev/pts fica vazio: os slaves sao resolvidos sob demanda pelos hooks
   * de pty (/dev/pts/N -> /dev/ttysNNN). Listar os ttys do host aqui
   * expunha devices que nao existem nesta sessao (blkid/ls davam ENOENT). */
  char pts[EOM_PATH_CAP];
  snprintf(pts, sizeof(pts), "%s/pts", g_dev_root);
  if (mkdir(pts, 0755) == 0 || errno == EEXIST) chmod(pts, 0555);
  /* /dev/fd segue os descritores do processo (o host tem fdesc); /dev/shm e
   * /dev/mqueue precisam ser diretorios graváveis para shm_open/mq_open. */
  dev_node(g_dev_root, "fd", "/dev/fd");
  char sub[EOM_PATH_CAP];
  snprintf(sub, sizeof(sub), "%s/shm", g_dev_root);
  if ((mkdir(sub, 01777) && errno != EEXIST) || chmod(sub, 01777)) return -1;
  snprintf(sub, sizeof(sub), "%s/mqueue", g_dev_root);
  if ((mkdir(sub, 01777) && errno != EEXIST) || chmod(sub, 01777)) return -1;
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
  if (g_tmp_root[0]) return 0;
  if (force && *force) {
    /* Nome fixo pedido pelo usuario; cria se ainda nao existe. */
    if (mkdir(force, 0755) && errno != EEXIST) return -1;
    char real[EOM_PATH_CAP];
    if (!realpath(force, real)) return -1;
    snprintf(g_tmp_root, sizeof(g_tmp_root), "%s", real);
    g_tmp_forced = 1;
    setenv("EOM_TMP_DIR", g_tmp_root, 1);
    return 0;
  }
  const char *env = getenv("EOM_TMP_DIR");
  struct stat st;
  if (env && *env && !stat(env, &st) && S_ISDIR(st.st_mode)) {
    snprintf(g_tmp_root, sizeof(g_tmp_root), "%s", env);
    g_tmp_forced = 1; /* herdado de um --tmp do processo ancestral */
    return 0;
  }
  char tmpl[] = "/tmp/eom.tmp.XXXXXX";
  if (!mkdtemp(tmpl)) return -1;
  char real[EOM_PATH_CAP];
  snprintf(g_tmp_root, sizeof(g_tmp_root), "%s",
           realpath(tmpl, real) ? real : tmpl);
  setenv("EOM_TMP_DIR", g_tmp_root, 1);
  return 0;
}

static int bind_covers(const char *path) {
  for (size_t i = 0; i < nbind; i++)
    if (prefix(path, binds[i].target)) return 1;
  return 0;
}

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
  if (g_dev_root[0] && prefix(host, g_dev_root))
    return join(out, cap, "/dev", host + strlen(g_dev_root));
  if (g_tmp_root[0] && prefix(host, g_tmp_root))
    return join(out, cap, "/tmp", host + strlen(g_tmp_root));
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

/* Dentro do chroot /Users/<user> do macOS vira /home/<user>. */
static void translate_users(char *p) {
  if (strncmp(p, "/Users", 6) || (p[6] && p[6] != '/')) return;
  size_t n = strlen(p);
  memmove(p + 5, p + 6, n - 6 + 1);
  memcpy(p, "/home", 5);
}

int eom_path_map(const char *root, const char *proc, int dirfd,
                 const char *path, int follow_final, char *out, size_t cap) {
  if (!path) return error(EFAULT);
  if (!*path) return copy(out, cap, path); /* AT_EMPTY_PATH handled by caller */
  /* /dev e /tmp especiais valem por padrao; normaliza uma vez para decidir. */
  char norm[EOM_PATH_CAP];
  int have_norm = 0;
  if (g_dev_root[0] || (g_tmp_root[0] && (!root || !*root))) {
    char full[EOM_PATH_CAP];
    if (*path == '/') {
      if (!copy(full, sizeof(full), path) &&
          !normalize(full, norm, sizeof(norm)))
        have_norm = 1;
    } else {
      char base[EOM_PATH_CAP], guestbase[EOM_PATH_CAP];
      if (!fd_path(dirfd, base, sizeof(base)) &&
          !eom_path_reverse(root, proc, base, guestbase, sizeof(guestbase)) &&
          !join(full, sizeof(full), guestbase, path) &&
          !normalize(full, norm, sizeof(norm)))
        have_norm = 1;
    }
  }
  if (have_norm && root && *root && g_dev_root[0] && prefix(norm, "/dev") &&
      !bind_covers(norm)) {
    /* /dev do chroot: diretorio sintetico com os devices do host em nomes
     * Linux. Sem chroot vale o /dev nativo do macOS. */
    const char *rest = !strcmp(norm, "/dev") ? "" : norm + 4;
    if (!rest[0]) return copy(out, cap, g_dev_root);
    return join(out, cap, g_dev_root, rest);
  }
  if (have_norm && g_tmp_root[0] && (!root || !*root || g_tmp_forced) &&
      prefix(norm, "/tmp") && !bind_covers(norm)) {
    if (!strcmp(norm, "/tmp")) return copy(out, cap, g_tmp_root);
    return join(out, cap, g_tmp_root, norm + 4);
  }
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
    if (join(next, sizeof(next), cur, part)) return -1;
    if (root && *root) translate_users(next);
    if (guest_to_host_path(root, proc, next, host, sizeof(host))) return -1;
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
