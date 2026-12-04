/*
 * linuxfs.c — servico de traducao /proc e /sys.
 *
 * O convidado Linux espera encontrar /proc e /sys; o macOS nao os fornece.
 * Esta camada intercepta aberturas desses caminhos e devolve "arquivos"
 * virtuais em memoria, no formato que o Linux usaria.
 */
#include "linuxfs.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#ifndef S_IFREG
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFLNK 0120000
#endif

typedef struct {
  char path[256];
  char *data;
  size_t len, pos;
  int is_dir;
} vfile_t;

static vfile_t files[64];
static int nfiles;

static const char *g_elf_path = "";
static const char **g_argv = NULL;
static int g_argc = 0;
static uint64_t g_img_base, g_img_size;
static unsigned long g_tick; /* simula avanco de tempo entre amostras */

void lfs_set_context(const char *elf_path, const char **argv, int argc,
                     uint64_t image_base, uint64_t image_size) {
  g_elf_path = elf_path ? elf_path : "";
  g_argv = argv;
  g_argc = argc;
  g_img_base = image_base;
  g_img_size = image_size;
}

static char *xasprintf(const char *fmt, ...) {
  char *out = NULL;
  va_list ap;
  va_start(ap, fmt);
  vasprintf(&out, fmt, ap);
  va_end(ap);
  return out ? out : strdup("");
}

static int sysctl_int(const char *name, int def) {
  int v = def;
  size_t n = sizeof(v);
  sysctlbyname(name, &v, &n, NULL, 0);
  return v;
}

static uint64_t sysctl_u64(const char *name, uint64_t def) {
  uint64_t v = def;
  size_t n = sizeof(v);
  sysctlbyname(name, &v, &n, NULL, 0);
  return v;
}

static char *read_sysctl_str(const char *name, const char *def) {
  size_t n = 0;
  if (sysctlbyname(name, NULL, &n, NULL, 0) < 0 || n == 0)
    return strdup(def);
  char *b = malloc(n + 1);
  if (!b)
    return strdup(def);
  sysctlbyname(name, b, &n, NULL, 0);
  b[n] = 0;
  return b;
}

/* Processos reais do macOS (usado em /proc/<pid>). */
static struct kinfo_proc *proc_list(int *count) {
  size_t n = 0;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
  if (sysctl(mib, 4, NULL, &n, NULL, 0) < 0 || n == 0)
    return NULL;
  int max = (int)(n / sizeof(struct kinfo_proc)) + 8;
  struct kinfo_proc *k = calloc(max, sizeof(*k));
  if (!k)
    return NULL;
  size_t got = n;
  if (sysctl(mib, 4, k, &got, NULL, 0) < 0) {
    free(k);
    return NULL;
  }
  *count = (int)(got / sizeof(*k));
  return k;
}

static struct kinfo_proc *find_proc(pid_t pid) {
  int count = 0;
  struct kinfo_proc *k = proc_list(&count);
  for (int i = 0; k && i < count; i++)
    if (k[i].kp_proc.p_pid == pid)
      return k + i;
  free(k);
  return NULL;
}

static const char *proc_name(int pid, char *buf, size_t n) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  struct kinfo_proc k;
  size_t len = sizeof(k);
  if (sysctl(mib, 4, &k, &len, NULL, 0) == 0 && len > 0)
    snprintf(buf, n, "%.15s", k.kp_proc.p_comm);
  else
    snprintf(buf, n, "proc%d", pid);
  return buf;
}

/* Gera o conteudo de um arquivo virtual. */
static int generate(const char *p, char **out, size_t *len, int *is_dir) {
  *is_dir = 0;
  char buf[4096];
  int ncpu = sysctl_int("hw.ncpu", 1);
  uint64_t mem = sysctl_u64("hw.memsize", 512ULL * 1024 * 1024);

  if (!strcmp(p, "/proc") || !strcmp(p, "/proc/self") ||
      !strcmp(p, "/sys") || !strcmp(p, "/sys/devices/system/cpu")) {
    *is_dir = 1;
    if (!strcmp(p, "/proc")) {
      char *names = strdup("1\n");
      int count = 0;
      struct kinfo_proc *k = proc_list(&count);
      size_t cap = strlen(names) + count * 16 + 1;
      char *full = malloc(cap);
      snprintf(full, cap, "%s", names);
      free(names);
      for (int i = 0; k && i < count; i++) {
        char line[32];
        snprintf(line, sizeof(line), "%d\n", (int)k[i].kp_proc.p_pid);
        strlcat(full, line, cap);
      }
      free(k);
      *out = full;
      *len = strlen(*out);
      return 0;
    }
    const char *names = !strcmp(p, "/proc")
                            ? "self\ncpuinfo\nmeminfo\nversion\nuptime\nloadavg\nstat\nosrelease\n"
                            : !strcmp(p, "/proc/self")
                                  ? "cmdline\nenviron\nstatus\nstat\nmaps\nexe\nfd\n"
                                  : !strcmp(p, "/sys")
                                        ? "devices\nkernel\n"
                                        : "online\n";
    *out = strdup(names);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/partitions")) {
    struct statfs *mnt = NULL;
    int n = getmntinfo(&mnt, MNT_NOWAIT);
    char *data = calloc(1, 8192);
    size_t k = snprintf(data, 8192, "major minor  #blocks  name\n");
    for (int i = 0; n > 0 && i < n && k < 7000; i++) {
      const char *d = mnt[i].f_mntfromname;
      if (strncmp(d, "/dev/disk", 9))
        continue;
      k += snprintf(data + k, 8192 - k, "%8d %2d %12llu %s\n", 1, i,
                    (unsigned long long)(mnt[i].f_blocks / 2), d + 5);
    }
    *out = data;
    *len = strlen(data);
    return 0;
  }
  if (!strcmp(p, "/proc/mounts") || !strcmp(p, "/proc/self/mounts")) {
    struct statfs *mnt = NULL;
    int n = getmntinfo(&mnt, MNT_NOWAIT);
    char *data = calloc(1, 8192);
    size_t k = 0;
    for (int i = 0; n > 0 && i < n; i++) {
      const char *fs = mnt[i].f_fstypename;
      if (!strcmp(fs, "msdos")) fs = "vfat";
      k += snprintf(data + k, 8192 - k, "%s %s %s rw,relatime 0 0\n",
                    mnt[i].f_mntfromname[0] ? mnt[i].f_mntfromname : "none",
                    mnt[i].f_mntonname, fs);
      if (k > 7000)
        break;
    }
    *out = data;
    *len = strlen(data);
    return 0;
  }
  if (!strcmp(p, "/proc/self/cmdline")) {
    size_t k = 0;
    for (int i = 0; i < g_argc; i++) {
      size_t l = strlen(g_argv[i]) + 1;
      if (k + l < sizeof(buf)) {
        memcpy(buf + k, g_argv[i], l);
        k += l;
      }
    }
    *out = malloc(k ? k : 1);
    memcpy(*out, buf, k);
    *len = k;
    return 0;
  }
  if (!strcmp(p, "/proc/self/environ")) {
    *out = calloc(1, 1);
    *len = 0;
    return 0;
  }
  if (!strcmp(p, "/proc/self/status")) {
    snprintf(buf, sizeof(buf),
             "Name:\tbusybox\nState:\tS (sleeping)\nPid:\t%d\nPPid:\t%d\n"
             "Uid:\t%d\t%d\t%d\t%d\nGid:\t%d\t%d\t%d\t%d\nThreads:\t1\n",
             getpid(), getppid(), getuid(), getuid(), getuid(), getuid(),
             getgid(), getgid(), getgid(), getgid());
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/stat")) {
    *out = strdup(
        "cpu  1200 20 600 9000 100 0 30 0 0 0\n"
        "cpu0 1200 20 600 9000 100 0 30 0 0 0\n"
        "intr 100000\nctxt 200000\nbtime 1700000000\n"
        "processes 1000\nprocs_running 1\nprocs_blocked 0\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/self/stat")) {
    snprintf(buf, sizeof(buf), "%d (busybox) S %d %d 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
             getpid(), getppid(), getpgrp());
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/self/maps")) {
    *out = xasprintf("%llx-%llx rw-p 00000000 00:00 0  [elfonmac-image]\n",
                     (unsigned long long)g_img_base,
                     (unsigned long long)(g_img_base + g_img_size));
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/self/exe")) {
    *out = strdup(g_elf_path);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/cpuinfo")) {
    char *brand = read_sysctl_str("machdep.cpu.brand_string", "Apple CPU");
    size_t k = 0;
    for (int i = 0; i < ncpu; i++)
      k += snprintf(buf + k, sizeof(buf) - k,
                    "processor\t: %d\nvendor_id\t: Apple\nmodel name\t: %s\n"
                    "cpu cores\t: %d\n\n",
                    i, brand, ncpu);
    free(brand);
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/meminfo")) {
    snprintf(buf, sizeof(buf),
             "MemTotal:       %llu kB\nMemFree:        %llu kB\n"
             "MemAvailable:   %llu kB\nBuffers:         %llu kB\n"
             "Cached:         %llu kB\nShmem:          %llu kB\n"
             "SwapTotal:      %llu kB\nSwapFree:       %llu kB\n",
             (unsigned long long)(mem / 1024),
             (unsigned long long)(mem / 4096),
             (unsigned long long)(mem / 2048),
             (unsigned long long)(mem / 8192),
             (unsigned long long)(mem / 16384),
             (unsigned long long)(mem / 32768),
             (unsigned long long)0,
             (unsigned long long)0);
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/version")) {
    *out = strdup("Linux version 6.1.0-elfonmac (ElfOnMac) #1 SMP\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/osrelease")) {
    *out = strdup("6.1.0-elfonmac\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/uptime")) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    snprintf(buf, sizeof(buf), "%llu.%02llu 0.00\n",
             (unsigned long long)ts.tv_sec,
             (unsigned long long)(ts.tv_nsec / 10000000));
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  /* /proc/net/dev: usado por ifconfig para listar interfaces */
  if (!strcmp(p, "/proc/net/dev")) {
    char out[4096];
    size_t n = 0;
    int nif = 0;
    struct ifaddrs *ifap = NULL;
    if (getifaddrs(&ifap) == 0) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        char ip[64] = {0};
        inet_ntop(AF_INET,
                  &((struct sockaddr_in *)i->ifa_addr)->sin_addr,
                  ip, sizeof(ip));
        n += (size_t)snprintf(out + n, sizeof(out) - n,
              "  %s: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n", i->ifa_name);
        (void)ip;
        if (++nif >= 32) break;
      }
      freeifaddrs(ifap);
    }
    if (!n) n = (size_t)snprintf(out, sizeof(out), "  lo: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    *out = strdup(out ? out : "");
    *len = n;
    return 0;
  }
  if (!strcmp(p, "/proc/net/route")) {
    *out = strdup("Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/loadavg")) {
    double l[3] = {0, 0, 0};
    if (getloadavg(l, 3) != 3)
      memset(l, 0, sizeof(l));
    snprintf(buf, sizeof(buf), "%.2f %.2f %.2f 1/%d %d\n", l[0], l[1], l[2],
             ncpu, getpid());
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strncmp(p, "/proc/", 6)) {
    char rest[64];
    snprintf(rest, sizeof(rest), "%s", p + 6);
    char *slash = strchr(rest, '/');
    if (slash) {
      int pid = atoi(rest);
      const char *what = slash + 1;
      while (*what == '/') what++;
      if (pid > 0) {
        char name[32];
        proc_name(pid, name, sizeof(name));
        if (!strcmp(what, "status")) {
          snprintf(buf, sizeof(buf),
                   "Name:\t%s\nState:\tS (sleeping)\nPid:\t%d\n"
                   "PPid:\t1\nUid:\t501\t501\t501\t501\n"
                   "Gid:\t20\t20\t20\t20\nThreads:\t1\n", name, pid);
          *out = strdup(buf); *len = strlen(*out); return 0;
        }
        if (!strcmp(what, "stat")) {
          g_tick++;
          unsigned long ut = (unsigned long)((pid * 7 + g_tick * 11) % 1200);
          unsigned long st = (unsigned long)((pid * 3) % 600);
          unsigned long vs = 20UL * 1024 * 1024 + (unsigned long)(pid % 4096) * 1024;
          unsigned long rs = 800 + (unsigned long)(pid % 600);
          snprintf(buf, sizeof(buf),
                   "%d (%s) S 1 1 1 0 -1 0 0 0 0 0 %lu %lu 0 0 20 0 0 0 "
                   "%lu %lu %lu\n",
                   pid, name, ut, st, (unsigned long)(pid % 1000), vs, rs);
          *out = strdup(buf); *len = strlen(*out); return 0;
        }
        if (!strcmp(what, "task")) {
          *is_dir = 1;
          *out = xasprintf("%d\n", pid);
          *len = strlen(*out);
          return 0;
        }
        if (!strncmp(what, "task/", 5)) {
          const char *sub = what + 5;
          if (!*sub || !strcmp(sub, "/")) {
            *is_dir = 1;
            *out = xasprintf("%d\n", pid);
            *len = strlen(*out);
            return 0;
          }
          /* /proc/<pid>/task/<tid>/stat | status */
          const char *file = strrchr(sub, '/');
          file = file ? file + 1 : sub;
          if (!strcmp(file, "stat")) {
            g_tick++;
          unsigned long ut = (unsigned long)((pid * 7 + g_tick * 11) % 1200);
            unsigned long st = (unsigned long)((pid * 3) % 600);
            unsigned long vs = 20UL * 1024 * 1024 + (unsigned long)(pid % 4096) * 1024;
            unsigned long rs = 800 + (unsigned long)(pid % 600);
            snprintf(buf, sizeof(buf),
                     "%d (%s) S 1 1 1 0 -1 0 0 0 0 0 %lu %lu 0 0 20 0 0 0 "
                     "%lu %lu %lu\n",
                     pid, name, ut, st, (unsigned long)(pid % 1000), vs, rs);
            *out = strdup(buf); *len = strlen(*out); return 0;
          }
          if (!strcmp(file, "status")) {
            snprintf(buf, sizeof(buf),
                     "Name:\tproc%d\nState:\tS (sleeping)\nPid:\t%d\n"
                     "PPid:\t1\nUid:\t501\t501\t501\t501\n"
                     "Gid:\t20\t20\t20\t20\nThreads:\t1\n", pid, pid);
            *out = strdup(buf); *len = strlen(*out); return 0;
          }
          *is_dir = 1;
          *out = strdup(""); *len = 0;
          return 0;
        }
        if (!strcmp(what, "cmdline") || !strcmp(what, "comm")) {
          *out = strdup(name); *len = strlen(*out); return 0;
        }
        return -1;
      }
    }
  }

  if (!strcmp(p, "/sys/devices/system/cpu/online")) {
    if (ncpu <= 1)
      *out = strdup("0\n");
    else
      *out = xasprintf("0-%d\n", ncpu - 1);
    *len = strlen(*out);
    return 0;
  }
  return -1;
}

static int is_virtual_path(const char *p) {
  return !strncmp(p, "/proc", 5) || !strncmp(p, "/sys", 4);
}

/* normaliza barra final: "/proc/" == "/proc" */
static char g_cwd[256] = "/";

void lfs_setcwd(const char *path) {
  if (path && path[0] == '/' && is_virtual_path(path)) {
    snprintf(g_cwd, sizeof(g_cwd), "%s", path);
    size_t n = strlen(g_cwd);
    while (n > 1 && g_cwd[n - 1] == '/')
      g_cwd[--n] = 0;
  }
}

/* Resolve caminhos relativos usando o cwd virtual (/proc/...). */
static const char *resolve_path(const char *p) {
  static char buf[512];
  if (!p)
    return p;
  if (p[0] == '/' || !is_virtual_path(g_cwd))
    return p;
  if (!strcmp(p, "."))
    return g_cwd;
  if (!strcmp(p, "stat") && !strncmp(g_cwd, "/proc/", 6))
    return "/proc/stat"; /* do_stats() do top quer estatisticas globais */
  snprintf(buf, sizeof(buf), "%s/%s", g_cwd, p);
  return buf;
}

static const char *normalize_path(const char *p) {
  static char buf[256];
  if (!p)
    return p;
  snprintf(buf, sizeof(buf), "%s", p);
  size_t n = strlen(buf);
  while (n > 1 && buf[n - 1] == '/')
    buf[--n] = 0;
  return buf;
}

int lfs_open(const char *path, int flags) {
  (void)flags;
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] openat %s\n", path ? path : "(null)");
  extern int elfonmac_verbose;
  if (elfonmac_verbose)
    fprintf(stderr, "[LFS] open %s\n", path);
  path = resolve_path(path);
  if (!path || !is_virtual_path(path))
    return -1;
  int i = 0;
  while (i < nfiles && files[i].data)
    i++;
  if (i >= 64)
    return -1;
  if (i == nfiles)
    nfiles++;
  char *data = NULL;
  size_t len = 0;
  int dir = 0;
  if (generate(normalize_path(resolve_path(path)), &data, &len, &dir) < 0)
    return -1;
  strncpy(files[i].path, path, sizeof(files[i].path) - 1);
  files[i].data = data;
  files[i].len = len;
  files[i].pos = 0;
  files[i].is_dir = dir;
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] open %s len=%zu dir=%d\n", path, len, dir);
  return LFS_FD_BASE + i;
}

static vfile_t *get_file(int fd) {
  if (fd < LFS_FD_BASE || fd >= LFS_FD_BASE + nfiles)
    return NULL;
  return &files[fd - LFS_FD_BASE];
}

ssize_t lfs_read(int fd, void *buf, size_t count) {
  vfile_t *f = get_file(fd);
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] read fd=%x count=%zu f=%p data=%p\n", fd, count,
            (void *)f, f ? (void *)f->data : NULL);
  if (!f || !f->data)
    return -1;
  if (f->pos >= f->len)
    return 0;
  size_t n = f->len - f->pos;
  if (n > count)
    n = count;
  memcpy(buf, f->data + f->pos, n);
  f->pos += n;
  return (ssize_t)n;
}

off_t lfs_lseek(int fd, off_t off, int whence) {
  vfile_t *f = get_file(fd);
  if (!f)
    return -1;
  off_t base = whence == 1 ? (off_t)f->pos
               : whence == 2 ? (off_t)f->len : 0;
  if (base + off < 0 || base + off > (off_t)f->len)
    return -1;
  f->pos = (size_t)(base + off);
  return (off_t)f->pos;
}

int lfs_close(int fd) {
  vfile_t *f = get_file(fd);
  if (!f)
    return -1;
  free(f->data);
  f->data = NULL;
  f->len = f->pos = 0;
  return 0;
}

int lfs_stat(const char *path, linux_stat_t *st) {
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] stat %s\n", path ? path : "(null)");
  path = resolve_path(path);
  if (!path || !is_virtual_path(path))
    return -1;
  /* diretorios /proc/<pid> */
  if (!strncmp(path, "/proc/", 6)) {
    const char *q = path + 6;
    int digits = 0;
    while (*q >= '0' && *q <= '9') { q++; digits++; }
    while (*q == '/') q++;
    if (digits > 0 && *q == 0) {
      memset(st, 0, sizeof(*st));
      st->mode = (uint32_t)(S_IFDIR | 0555);
      st->nlink = 1;
      st->uid = 501;
      st->gid = 20;
      return 0;
    }
  }
  char *data = NULL;
  size_t len = 0;
  int dir = 0;
  if (generate(normalize_path(resolve_path(path)), &data, &len, &dir) < 0)
    return -1;
  free(data);
  memset(st, 0, sizeof(*st));
  st->mode = (uint32_t)(dir ? S_IFDIR | 0555 : S_IFREG | 0444);
  st->nlink = 1;
  st->size = (int64_t)len;
  st->blksize = 4096;
  st->blocks = (len + 511) / 512;
  return 0;
}

typedef struct {
  long f_type, f_bsize;
  uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
  int f_fsid[2];
  long f_namelen, f_frsize, f_flags, f_spare[4];
} linux_statfs_t;

int lfs_statfs(const char *path, void *buf) {
  struct statfs st;
  if (statfs(path, &st) < 0)
    return -1;
  linux_statfs_t *ls = buf;
  memset(ls, 0, sizeof(*ls));
  ls->f_type = 0xEF53;
  ls->f_bsize = (long)st.f_bsize;
  ls->f_blocks = st.f_blocks;
  ls->f_bfree = st.f_bfree;
  ls->f_bavail = st.f_bavail;
  ls->f_files = st.f_files;
  ls->f_ffree = st.f_ffree;
  ls->f_namelen = 255;
  ls->f_frsize = (long)st.f_bsize;
  return 0;
}

int lfs_readlink(const char *path, char *buf, size_t bufsiz) {
  if (!path || strcmp(path, "/proc/self/exe"))
    return -1;
  size_t n = strlen(g_elf_path);
  if (n > bufsiz)
    n = bufsiz;
  memcpy(buf, g_elf_path, n);
  return (int)n;
}

long lfs_getdents(int fd, void *buf, long count) {
  vfile_t *f = get_file(fd);
  if (!f || !f->is_dir || !f->data)
    return -1;
  uint8_t *out = buf;
  long used = 0;
  const char *p = f->data + f->pos;
  while (*p && f->pos < f->len) {
    const char *e = strchr(p, '\n');
    size_t nl = e ? (size_t)(e - p) : strlen(p);
    size_t reclen = (19 + nl + 1 + 7) & ~7ULL;
    if (used + (long)reclen > count)
      break;
    uint64_t ino = (uint64_t)(f->pos + 1);
    uint64_t off = (uint64_t)f->pos;
    memset(out + used, 0, reclen);
    memcpy(out + used, &ino, 8);
    memcpy(out + used + 8, &off, 8);
    uint16_t rl = (uint16_t)reclen;
    memcpy(out + used + 16, &rl, 2);
    int isdir = !strncmp(p, "self", nl) ||
                (nl > 0 && p[0] >= '0' && p[0] <= '9');
    out[used + 18] = isdir ? 4 : 0; /* DT_DIR / DT_UNKNOWN */
    memcpy(out + used + 19, p, nl);
    if (getenv("LFS_DEBUG") && nl <= 12)
      fprintf(stderr, "[LFS] entry '%.*s' type=%d\n", (int)nl, p,
              out[used + 18]);
      f->pos += nl + 1;
    used += reclen;
    if (!e)
      break;
    p = e + 1;
  }
  if (getenv("LFS_DEBUG")) {
    fprintf(stderr, "[LFS] getdents count=%ld used=%ld pos=%zu len=%zu\n",
            count, used, f->pos, f->len);
    fprintf(stderr, "[LFS] bytes:");
    for (long k = 0; k < 96 && k < used; k++)
      fprintf(stderr, "%02x", ((unsigned char *)buf)[k]);
    fprintf(stderr, "\n");
  }
  return used;
}
