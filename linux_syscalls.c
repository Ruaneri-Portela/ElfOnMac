#define _GNU_SOURCE
#include "elfonmac.h"
#include "elf.h"
#include "linuxfs.h"
#include "host_compat.h"
#include "guest_paths.h"
#include "guest_vm.h"
#include "guest_limits.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <mach/mach_vm.h>
#include <mach/mach.h>
#include <mach/mach_port.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/un.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#if defined(__aarch64__) || defined(__arm64__)
#define EOM_READ_TP(v) __asm__ volatile("mrs %0, tpidr_el0" : "=r"(v))
#define EOM_WRITE_TP(v) __asm__ volatile("msr tpidr_el0, %0" ::"r"(v) : "memory")
#define EOM_READ_SP(v) __asm__ volatile("mov %0, sp" : "=r"(v))
#else
#define EOM_READ_TP(v) ((v) = 0)
#define EOM_WRITE_TP(v) ((void)(v))
#define EOM_READ_SP(v) ((v) = 0)
#endif

/* Registo de modulos (main.c, interp, bibliotecas mapeadas em runtime). */
eom_module_t g_eom_modules[EOM_MODULE_MAX];
int g_eom_nmodules;

void eom_add_module(uintptr_t base, size_t size, const char *name) {
  if (!base || !size || g_eom_nmodules >= EOM_MODULE_MAX)
    return;
  for (int i = 0; i < g_eom_nmodules; i++) {
    eom_module_t *m = &g_eom_modules[i];
    if (base >= m->base && base < m->base + m->size)
      return; /* ja coberto */
  }
  eom_module_t *m = &g_eom_modules[g_eom_nmodules++];
  m->base = base;
  m->size = size;
  snprintf(m->name, sizeof(m->name), "%s", name ? name : "?");
}

const char *eom_module_name(uintptr_t addr, uintptr_t *offset) {
  for (int i = 0; i < g_eom_nmodules; i++) {
    eom_module_t *m = &g_eom_modules[i];
    if (addr >= m->base && addr < m->base + m->size) {
      if (offset) *offset = addr - m->base;
      return m->name;
    }
  }
  if (offset) *offset = 0;
  return NULL;
}

static char g_proc_root[128];

/* Raiz de chroot do convidado (caminho real no host), vazia se nao ha. */
const char *g_chroot_dir;
const char *g_loader_abs;
int g_prefer_low_mmap;

const char *map_guest_path_at(int dirfd, const char *path, int follow_final,
                              char *tmp, size_t n) {
  if (eom_path_map(g_chroot_dir, g_proc_root, dirfd, path, follow_final, tmp, n))
    return NULL;
  return tmp;
}
const char *map_guest_path(const char *path, char *tmp, size_t n) {
  return map_guest_path_at(-100, path, 1, tmp, n);
}

/* Linux mount table fields use octal escapes for whitespace/backslashes. */
static void mount_field(FILE *f, const char *path) {
  for (; *path; path++) {
    switch (*path) {
    case ' ': fputs("\\040", f); break;
    case '\t': fputs("\\011", f); break;
    case '\n': fputs("\\012", f); break;
    case '\\': fputs("\\134", f); break;
    default: fputc((unsigned char)*path, f);
    }
  }
}
void init_proc_fs(void) {
  char tmpl[] = "/tmp/eom.proc.XXXXXX";
  if (!mkdtemp(tmpl)) return;
  snprintf(g_proc_root, sizeof(g_proc_root), "%s", tmpl);

  char path[256];
  FILE *f;
  snprintf(path, sizeof(path), "%s/mounts", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "none / apfs rw,relatime 0 0\ndevfs /dev devfs rw 0 0\n");
    for (size_t i = 0; i < eom_bind_count(); i++) {
      mount_field(f, eom_bind_source(i));
      fputc(' ', f);
      mount_field(f, eom_bind_target(i));
      fputs(" none rw,bind 0 0\n", f);
    }
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/meminfo", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    uint64_t mem = 0;
    size_t len = sizeof(mem);
    sysctlbyname("hw.memsize", &mem, &len, NULL, 0);
    fprintf(f,
            "MemTotal:       %llu kB\nMemFree:        %llu kB\n"
            "MemAvailable:   %llu kB\nBuffers:        0 kB\nCached:         0 kB\n"
            "SwapTotal:      0 kB\nSwapFree:       0 kB\n",
            (unsigned long long)(mem / 1024), (unsigned long long)(mem / 4096),
            (unsigned long long)(mem / 2048));
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/uptime", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "0.00 0.00\n"); fclose(f); }
  snprintf(path, sizeof(path), "%s/loadavg", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "0.00 0.00 0.00 1/1 1\n"); fclose(f); }
  snprintf(path, sizeof(path), "%s/version", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "Linux version 6.6.0 (elfonmac) #1 SMP aarch64\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/cpuinfo", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "processor\t: 0\nmodel name\t: ElfOnMac aarch64\n"
            "BogoMIPS\t: 100.00\nFeatures\t: fp asimd\n\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "cpu  0 0 0 0 0 0 0 0 0 0\nintr 0\nctxt 0\nbtime 0\n"
            "processes 1\nprocs_running 1\nprocs_blocked 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "1 (busybox) S 0 1 1 0 -1 4194560 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/statm", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "1000 200 100 10 0 300 0\n"); fclose(f); }
  snprintf(path, sizeof(path), "%s/1/status", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "Name:\tbusybox\nState:\tS (sleeping)\nPid:\t1\nPPid:\t0\n"
            "Uid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\nThreads:\t1\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/cmdline", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "busybox\0"); fclose(f); }
  snprintf(path, sizeof(path), "%s/1/comm", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "busybox\n"); fclose(f); }
  snprintf(path, sizeof(path), "%s/1/environ", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "PATH=/usr/bin:/bin\0TERM=dumb\0"); fclose(f); }
  snprintf(path, sizeof(path), "%s/1/maps", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "400000-524000 r-xp 00000000 00:00 0  /bin/busybox\n"
            "100000000-101000000 rw-p 00000000 00:00 0  [heap]\n"
            "16f000000-16f800000 rw-p 00000000 00:00 0  [stack]\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/task", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/task/1", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/task/1/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "1 (busybox) S 0 1 1 0 -1 4194560 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/fd", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/fd/0", g_proc_root);
  symlink("/dev/null", path);
  snprintf(path, sizeof(path), "%s/1/fd/1", g_proc_root);
  symlink("/dev/stdout", path);
  snprintf(path, sizeof(path), "%s/1/fd/2", g_proc_root);
  symlink("/dev/stderr", path);
  /* exe/cwd/root precisam de caminhos absolutos reais */
  {
    /* /proc/self/exe mostra o caminho do CONVIDADO (dentro do chroot):
     * ferramentas como zig derivam o prefixo de instalacao dele. O open
     * e tratado a parte em impl_openat. */
    if (g_guest_elf) {
      snprintf(path, sizeof(path), "%s/1/exe", g_proc_root);
      symlink(g_guest_elf, path);
    }
    char cwd[EOM_PATH_CAP], guest_cwd[EOM_PATH_CAP];
    if (getcwd(cwd, sizeof(cwd)) &&
        !eom_path_reverse(g_chroot_dir, g_proc_root, cwd, guest_cwd, sizeof(guest_cwd))) {
      snprintf(path, sizeof(path), "%s/1/cwd", g_proc_root);
      symlink(guest_cwd, path);
    }
    snprintf(path, sizeof(path), "%s/1/root", g_proc_root);
    symlink("/", path);
  }
  snprintf(path, sizeof(path), "%s/self", g_proc_root);
  symlink("1", path);
  snprintf(path, sizeof(path), "%s/thread-self", g_proc_root);
  symlink("1/task/1", path);
  snprintf(path, sizeof(path), "%s/net", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/net/dev", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "Inter-|   Receive                                                |  Transmit\n"
            " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
            "    lo: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n"
            "  en0: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/net/route", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/osrelease", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "6.6.0-elfonmac\n"); fclose(f); }
  snprintf(path, sizeof(path), "%s/partitions", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "major minor  #blocks  name\n"); fclose(f); }
}

static int elf_debug(void);

#define MAX_DIRFDS 256
static DIR *g_dirs[MAX_DIRFDS];
int g_proc_dir_fd = -1;
static uint64_t g_dir_off;
static int g_proc_pos;

extern void *jit_stack_top;
#if defined(__aarch64__) || defined(__arm64__)
extern __thread uintptr_t g_thread_guest_tp_good;
/* Guest LR of the current syscall: x30 slot of the innermost save frame
 * on this host thread's JIT slice. */
static inline void *guest_lr(void) {
  void *fr = eom_cur_frame();
  if (fr)
    return *(void **)((char *)fr + 496);
  return jit_stack_top ? *(void **)((char *)jit_stack_top - 0x500 + 496) : NULL;
}
static inline uint64_t *cur_save_frame(void) {
  void *fr = eom_cur_frame();
  if (fr)
    return (uint64_t *)fr;
  return jit_stack_top ? (uint64_t *)((char *)jit_stack_top - 0x500) : NULL;
}
#else
/* x86-64 has its own register save frame and clone implementation. */
__thread uintptr_t g_thread_guest_tp_good;
static inline void *guest_lr(void) { return NULL; }
static inline uint64_t *cur_save_frame(void) { return NULL; }
#endif
extern uintptr_t g_host_tp;
static inline uintptr_t enter_host_tls(void) {
  uintptr_t tp;
  EOM_READ_TP(tp);
  EOM_WRITE_TP(g_host_tp);
  return tp;
}
static inline void leave_host_tls(uintptr_t tp) {
  EOM_WRITE_TP(tp);
}

/* Guarda de TLS com cleanup: qualquer `return` restaura o TP. Substitui os
 * pares enter/leave manuais, que vazavam o TP do host em caminhos de erro. */
typedef struct {
  uintptr_t tp;
} tls_guard_t;
static void tls_guard_restore(tls_guard_t *g) {
  if (g->tp)
    EOM_WRITE_TP(g->tp);
}
static tls_guard_t tls_guard_enter(void) {
  tls_guard_t g;
  EOM_READ_TP(g.tp);
  if (g.tp > 0x10000)
    g_thread_guest_tp_good = g.tp;

  EOM_WRITE_TP(g_host_tp);
  return g;
}

/* ============================================================
 *  ERRNO: Linux numbers != macOS numbers
 * ============================================================ */
static int to_linux_errno(int e) {
  switch (e) {
  case EAGAIN: return 11;
  case EINPROGRESS: return 115;
  case EALREADY: return 114;
  case ENOTSOCK: return 88;
  case EDESTADDRREQ: return 89;
  case EMSGSIZE: return 90;
  case EPROTOTYPE: return 91;
  case ENOPROTOOPT: return 92;
  case EPROTONOSUPPORT: return 93;
  case EAFNOSUPPORT: return 97;
  case EADDRINUSE: return 98;
  case EADDRNOTAVAIL: return 99;
  case ENETDOWN: return 100;
  case ENETUNREACH: return 101;
  case ENETRESET: return 102;
  case ECONNABORTED: return 103;
  case ECONNRESET: return 104;
  case ENOBUFS: return 105;
  case EISCONN: return 106;
  case ENOTCONN: return 107;
  case ESHUTDOWN: return 108;
  case ETOOMANYREFS: return 109;
  case ETIMEDOUT: return 110;
  case ECONNREFUSED: return 111;
  case ELOOP: return 40;
  case ENAMETOOLONG: return 36;
  case EHOSTDOWN: return 112;
  case EHOSTUNREACH: return 113;
  case ENOTEMPTY: return 39;
  case EDQUOT: return 122;
  case ESTALE: return 116;
  case ENOSYS: return 38;
  case ENOTSUP:
  case EOPNOTSUPP: return 95;
  default: return e; /* 1..34 são iguais */
  }
}

#define RET(call)                                                             \
  ({                                                                          \
    long _r = (long)(call);                                                   \
    _r == -1 ? -to_linux_errno(errno) : _r;                                   \
  })

static long fail(int linux_errno) { return -linux_errno; }
/*
 * Default destination for Linux syscalls that have no Darwin-backed
 * implementation yet. Return a Linux ABI error value, not the host's -1.
 */
long hook_syscall_enosys(void) { return -38; /* -ENOSYS */ }

/* ============================================================
 *  Flags / dirfd translation
 * ============================================================ */
#define LINUX_AT_FDCWD (-100)
#define LINUX_O_CREAT 0x00040
#define LINUX_O_EXCL 0x00080
#define LINUX_O_NOCTTY 0x00100
#define LINUX_O_TRUNC 0x00200
#define LINUX_O_APPEND 0x00400
#define LINUX_O_NONBLOCK 0x00800
#define LINUX_O_DSYNC 0x01000
#define LINUX_O_DIRECTORY 0x10000
#define LINUX_O_NOFOLLOW 0x20000
#define LINUX_O_CLOEXEC 0x80000
#define LINUX_O_SYNC 0x101000
#define LINUX_O_NOATIME 0x40000
#define LINUX_AT_SYMLINK_NOFOLLOW 0x100
#define LINUX_AT_EACCESS 0x200
#define LINUX_AT_REMOVEDIR 0x200

static int mac_dirfd(int fd) {
  return fd == LINUX_AT_FDCWD ? AT_FDCWD : fd;
}

static int linux_to_mac_open_flags(int f) {
  int m = f & 3; /* O_RDONLY/O_WRONLY/O_RDWR are identical */
  if (f & LINUX_O_CREAT) m |= O_CREAT;
  if (f & LINUX_O_EXCL) m |= O_EXCL;
  if (f & LINUX_O_TRUNC) m |= O_TRUNC;
  if (f & LINUX_O_APPEND) m |= O_APPEND;
  if (f & LINUX_O_NONBLOCK) m |= O_NONBLOCK;
  /* macOS recusa O_DIRECTORY em symlinks; omitimos o sinalizador */
  if (f & LINUX_O_NOFOLLOW) m |= O_NOFOLLOW;
  if (f & LINUX_O_CLOEXEC) m |= O_CLOEXEC;
  if (f & LINUX_O_SYNC) m |= O_FSYNC;
  return m;
}

static int mac_to_linux_open_flags(int f) {
  int l = f & 3;
  if (f & O_CREAT) l |= LINUX_O_CREAT;
  if (f & O_EXCL) l |= LINUX_O_EXCL;
  if (f & O_TRUNC) l |= LINUX_O_TRUNC;
  if (f & O_APPEND) l |= LINUX_O_APPEND;
  if (f & O_NONBLOCK) l |= LINUX_O_NONBLOCK;
  if (f & O_DIRECTORY) l |= LINUX_O_DIRECTORY;
  if (f & O_NOFOLLOW) l |= LINUX_O_NOFOLLOW;
  if (f & O_CLOEXEC) l |= LINUX_O_CLOEXEC;
  if (f & O_FSYNC) l |= LINUX_O_SYNC;
  return l;
}

/* ============================================================
 *  Basic process syscalls
 * ============================================================ */
long hook_exit_group(int code) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  exit(code);
  return code;
}
long hook_set_tid_address(void *tidptr) { (void)tidptr; return getpid(); }
long hook_set_robust_list(void *head, size_t len) { (void)head; (void)len; return 0; }
long hook_get_robust_list(int tid, void **head, size_t *len) {
  (void)tid; (void)head; (void)len;
  return fail(38); /* ENOSYS: musl treats this as "not supported" */
}
long hook_getpid(void) { return getpid(); }
long hook_getppid(void) { return getppid(); }
extern __thread int g_guest_tid;
long hook_gettid(void) {
  return g_guest_tid ? g_guest_tid : getpid();
}
/* Credenciais virtualizadas e COM ESTADO: o processo Darwin nao muda de
 * identidade, mas o convidado observa o resultado dos setuid/setgid que
 * pediu (o apt baixa privilegios para _apt e verifica). */
static unsigned g_uid, g_euid, g_gid, g_egid;
long hook_setuid(unsigned uid) { g_uid = g_euid = uid; return 0; }
long hook_setgid(unsigned gid) { g_gid = g_egid = gid; return 0; }
long hook_setreuid(unsigned ruid, unsigned euid) {
  if (ruid != (unsigned)-1) g_uid = ruid;
  if (euid != (unsigned)-1) g_euid = euid;
  return 0;
}
long hook_setregid(unsigned rgid, unsigned egid) {
  if (rgid != (unsigned)-1) g_gid = rgid;
  if (egid != (unsigned)-1) g_egid = egid;
  return 0;
}
long hook_setresuid(unsigned ruid, unsigned euid, unsigned suid) {
  (void)suid;
  if (ruid != (unsigned)-1) g_uid = ruid;
  if (euid != (unsigned)-1) g_euid = euid;
  return 0;
}
long hook_getresuid(unsigned *ruid, unsigned *euid, unsigned *suid) {
  if (ruid) *ruid = g_uid;
  if (euid) *euid = g_euid;
  if (suid) *suid = g_euid;
  return 0;
}
long hook_setresgid(unsigned rgid, unsigned egid, unsigned sgid) {
  (void)sgid;
  if (rgid != (unsigned)-1) g_gid = rgid;
  if (egid != (unsigned)-1) g_egid = egid;
  return 0;
}
long hook_getresgid(unsigned *rgid, unsigned *egid, unsigned *sgid) {
  if (rgid) *rgid = g_gid;
  if (egid) *egid = g_egid;
  if (sgid) *sgid = g_egid;
  return 0;
}
long hook_setfsuid(unsigned uid) { (void)uid; return g_euid; }
long hook_setfsgid(unsigned gid) { (void)gid; return g_egid; }
long hook_setgroups(size_t size, const unsigned *groups) {
  (void)size; (void)groups; return 0;
}
long hook_time(long *tloc) {
  time_t now = time(NULL);
  if (now == (time_t)-1) return -to_linux_errno(errno);
  if (tloc) *tloc = (long)now;
  return (long)now;
}
long hook_truncate(const char *path, int64_t length) {
  char mapped[EOM_PATH_CAP];
  const char *host = map_guest_path(path, mapped, sizeof(mapped));
  return host ? RET(truncate(host, (off_t)length)) : RET(-1);
}
long hook_ftruncate(int fd, int64_t length) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(ftruncate(fd, (off_t)length));
}
long hook_getuid(void) { return g_uid; }
long hook_geteuid(void) { return g_euid; }
long hook_getgid(void) { return g_gid; }
long hook_getegid(void) { return g_egid; }
long hook_getsid(int pid) { return RET(getsid(pid)); }
long hook_setsid(void) { return RET(setsid()); }
long hook_getgroups(int size, int *list) {
  if (size == 0) return 1; /* uma única lista de grupo */
  if (size < 1) return fail(22);
  if (list) list[0] = 0;
  return 1;
}
long hook_getpgid(int pid) { return RET(getpgid(pid)); }
long hook_setpgid(int pid, int pgid) { return RET(setpgid(pid, pgid)); }
long hook_umask(int mask) { return RET(umask(mask)); }
long hook_sched_yield(void) { return RET(sched_yield()); }
static long sched_check_pid(int pid) {
  if (pid < 0) return fail(22);
  if (pid > 0 && kill(pid, 0) < 0) return -to_linux_errno(errno);
  return 0;
}
static long sched_check_policy(int policy) {
  if (policy == 0) return 0;              /* Linux SCHED_OTHER */
  if (policy == 1 || policy == 2 || policy == 3 || policy == 5)
    return fail(38);                      /* valid Linux policy, no Darwin map */
  return fail(22);
}
long hook_sched_getscheduler(int pid) {
  long r = sched_check_pid(pid);
  return r < 0 ? r : 0;                   /* guest processes use SCHED_OTHER */
}
long hook_sched_setscheduler(int pid, int policy, void *param) {
  long r = sched_check_pid(pid);
  if (r < 0) return r;
  r = sched_check_policy(policy);
  if (r < 0) return r;
  if (!param) return fail(14);
  if (*(int *)param != 0) return fail(22);
  return 0;
}
long hook_sched_getparam(int pid, void *param) {
  long r = sched_check_pid(pid);
  if (r < 0) return r;
  if (!param) return fail(14);
  *(int *)param = 0;
  return 0;
}
long hook_sched_get_priority_max(int policy) {
  long r = sched_check_policy(policy);
  return r < 0 ? r : 0;
}
long hook_sched_get_priority_min(int policy) {
  long r = sched_check_policy(policy);
  return r < 0 ? r : 0;
}
long hook_sched_getaffinity(int pid, size_t cpusetsize, void *mask) {
  (void)pid;
  int n = (int)sysconf(_SC_NPROCESSORS_ONLN);
  if (n < 1) n = 1;
  if (n > (int)(cpusetsize * 8)) n = (int)(cpusetsize * 8);
  if (mask) {
    memset(mask, 0, cpusetsize);
    unsigned char *m = mask;
    for (int i = 0; i < n; i++) m[i / 8] |= (unsigned char)(1u << (i % 8));
  }
  /* syscall devolve o tamanho da máscara preenchida */
  size_t bytes = ((size_t)n + 7) / 8;
  return (long)(bytes < cpusetsize ? bytes : cpusetsize);
}
/* Primitivas de espera/acordar do Darwin (libsystem_platform). */
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value,
                        uint64_t timeout);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);
#define UL_COMPARE_AND_WAIT 1

long hook_futex(void *uaddr, int op, int val, void *timeout, void *uaddr2,
                int val3) {
  (void)uaddr2;
  (void)val3;
  int cmd = op & 0x7f;
  if (elf_debug()) {
    int cur = 0;
    if (uaddr) memcpy(&cur, uaddr, sizeof(cur));
    fprintf(stderr, "[DBG] futex(op=%x,val=%d,cur=%d)\n", op, val, cur);
  }
  if (cmd == 0 || cmd == 9 /* WAIT / WAIT_BITSET */) {
    uint64_t tus = 0; /* 0 = sem timeout */
    if (timeout) {
      const struct timespec *ts = (const struct timespec *)timeout;
      if (cmd == 9 && !(op & 256 /* CLOCK_REALTIME */)) {
        /* WAIT_BITSET usa tempo absoluto: aproxima com o relogio monotono */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long d = (long long)(ts->tv_sec - now.tv_sec) * 1000000LL +
                      (ts->tv_nsec - now.tv_nsec) / 1000;
        tus = d > 0 ? (uint64_t)d : 1;
      } else {
        tus = (uint64_t)ts->tv_sec * 1000000ULL + (uint64_t)(ts->tv_nsec / 1000);
      }
    }
    int r = __ulock_wait(UL_COMPARE_AND_WAIT, uaddr, (uint32_t)val, tus);
    if (r == 0) return 0;
    errno = -r;
    return -to_linux_errno(-r);
  }
  if (cmd == 1 || cmd == 3 /* WAKE / WAKE_BITSET */) {
    int n = __ulock_wake(UL_COMPARE_AND_WAIT, uaddr, 0);
    return n < 0 ? 0 : n;
  }
  if (cmd == 2 || cmd == 4 /* FD / FS */)
    return 0;
  return fail(38); /* ENOSYS para ops nao emuladas */
}
long hook_tgkill(int tgid, int tid, int sig) {
  if (tgid != getpid()) return fail(1);
  return hook_tkill(tid, sig);
}
long hook_kill(int pid, int sig) { return RET(eom_guest_kill(pid, sig)); }
long hook_fork_safe(void) { return RET(eom_guest_fork()); }
int eom_guest_tid_to_pthread(int tid, pthread_t *out);
long hook_tkill(int tid, int sig) {
  if (sig == 6 && getenv("EOM_DEBUG_ABORT")) {
    /* Walk the guest frame chain from the trampoline save frame. */
    uint64_t *fr = cur_save_frame();
    fprintf(stderr, "[ABORT] tkill tid=%d lr=%p fp=%#llx\n", tid,
            guest_lr(), (unsigned long long)(fr ? fr[488 / 8] : 0));
    if (fr) {
      /* Stack scan for guest return addresses (x29 chain may be bogus). */
      uint64_t sp0 = fr[480 / 8];
      for (int i = 0; i < 160 && sp0; i++) {
        uint64_t v = 0;
        memcpy(&v, (void *)(uintptr_t)(sp0 + (uint64_t)i * 8), 8);
        uintptr_t off = 0;
        const char *mn = eom_module_name((uintptr_t)v, &off);
        if (mn)
          fprintf(stderr, "  stack+%d=%#llx in %s+%#llx\n", i * 8,
                  (unsigned long long)v, mn, (unsigned long long)off);
      }
    }
    uint64_t fp = fr ? fr[488 / 8] : 0;
    for (int i = 0; i < 16 && fp > 0x10000; i++) {
      /* x29 chain must live in writable stack/heap, not code: stop if the
       * first frame already looks bogus (corrupted by the fault itself). */
      uint64_t prev = 0, ret = 0;
      memcpy(&prev, (void *)(uintptr_t)fp, 8);
      memcpy(&ret, (void *)(uintptr_t)(fp + 8), 8);
      uintptr_t off = 0;
      const char *mn = eom_module_name((uintptr_t)ret, &off);
      fprintf(stderr, "  fp=%#llx ret=%#llx %s+%#llx\n",
              (unsigned long long)fp, (unsigned long long)ret,
              mn ? mn : "?", (unsigned long long)off);
      if (prev <= fp || prev > fp + 0x100000)
        break;
      fp = prev;
    }
  }
  if (sig < 0 || sig >= 65)
    return fail(22);
  if (sig == 0)
    return 0;
  pthread_t th;
  if (eom_guest_tid_to_pthread(tid, &th) < 0)
    return fail(3); /* ESRCH */
  int e = pthread_kill(th, sig);
  return e ? fail(e == ESRCH ? 3 : 22) : 0;
}
long hook_prctl(int option, unsigned long a2, unsigned long a3,
                unsigned long a4, unsigned long a5) {
  (void)a3; (void)a4; (void)a5;
  /* PR_GET_NAME=16 / PR_SET_NAME=15 -- relevant to some programs */
  if (option == 15) return 0;
  if (option == 16) return 0;
  return fail(22); /* EINVAL */
}

/* ============================================================
 *  Signals
 * ============================================================ */
/* Layout do kernel Linux (aarch64): sigset_t e um unico uint64_t.
 * ATENCAO: este e o layout do syscall, nao o sigset_t de 128 bytes da
 * libc do convidado -- usar 128 bytes aqui corrompe a stack do convidado. */
struct linux_sigaction {
  void *handler;
  unsigned long flags;
  void *restorer;
  uint64_t mask; /* 8 bytes (64 sinais) */
};

static uint32_t linux_sigset_to_mac(const uint64_t *lmask) {
  uint32_t m = 0;
  uint64_t bits = lmask ? *lmask : 0;
  for (int sig = 1; sig <= 32; sig++)
    if (bits & (1ULL << (sig - 1)))
      m |= (1U << (sig - 1));
  return m;
}

static void mac_sigset_to_linux(uint32_t m, uint64_t *lmask) {
  if (!lmask) return;
  uint64_t bits = 0;
  for (int sig = 1; sig <= 32; sig++)
    if (m & (1U << (sig - 1)))
      bits |= 1ULL << (sig - 1);
  *lmask = bits;
}

static int linux_sa_flags_to_mac(unsigned long f) {
  int m = 0;
  if (f & 0x00000001UL) m |= SA_NOCLDSTOP; /* Linux SA_NOCLDSTOP */
  if (f & 0x00000002UL) m |= SA_NOCLDWAIT; /* Linux SA_NOCLDWAIT */
  /* SA_SIGINFO e tratado pelo bridge (sempre chamamos a versao de 3 args) */
  if (f & 0x08000000UL) m |= SA_ONSTACK;   /* Linux SA_ONSTACK */
  if (f & 0x10000000UL) m |= SA_RESTART;   /* Linux SA_RESTART */
  if (f & 0x40000000UL) m |= SA_NODEFER;   /* Linux SA_NODEFER */
  if (f & 0x80000000UL) m |= SA_RESETHAND; /* Linux SA_RESETHAND */
  return m;
}

/* Bridge de sinais: o macOS entrega o sinal no thread atual, que pode estar
 * dentro de um trampoline com o TP do host. Antes de chamar o handler do
 * convidado, instalamos o TP do convidado; ao voltar, restauramos o TP. */
extern uintptr_t g_guest_tp_good;
typedef struct {
  void *handler;
  unsigned long flags;
  int used;
} eom_sigslot_t;
static eom_sigslot_t g_sigslots[65];
/* Setado pelo bridge quando um handler do convidado roda: permite que
 * chamadas bloqueantes (poll/recvfrom) devolvam EINTR como no Linux. */
static volatile int g_sig_bridge_ran;

static char *eom_hex(char *p, uint64_t v) {
  static const char d[] = "0123456789abcdef";
  *p++ = '0'; *p++ = 'x';
  int st = 0;
  for (int i = 60; i >= 0; i -= 4) {
    unsigned nib = (unsigned)((v >> i) & 0xf);
    if (nib || st || i == 0) { *p++ = d[nib]; st = 1; }
  }
  return p;
}

static void eom_sig_bridge(int sig, siginfo_t *info, void *uctx) {
  if (sig < 0 || sig > 64) return;
  eom_sigslot_t s = g_sigslots[sig];
  if (getenv("ELFONMAC_DEBUG") && (sig == 11 || sig == 10 || sig == 4 ||
                                  sig == 7 || sig == 8 || sig == 6)) {
    ucontext_t *uc = (ucontext_t *)uctx;
    char b[256], *p = b;
    memcpy(p, "BRIDGE sig=", 11); p += 11;
    p = eom_hex(p, (uint64_t)sig);
    memcpy(p, " addr=", 6); p += 6;
    p = eom_hex(p, (uint64_t)(uintptr_t)(info ? info->si_addr : 0));
#if defined(__aarch64__) || defined(__arm64__)
    memcpy(p, " pc=", 4); p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__pc);
    memcpy(p, " lr=", 4); p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__lr);
    memcpy(p, " sp=", 4); p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__sp);
    memcpy(p, " x1=", 4); p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__x[1]);
#endif
    *p++ = '\n';
    ssize_t wr = write(2, b, (size_t)(p - b));
    (void)wr;
    /* dump de todos os registos, com modulo+offset quando conhecido */
#if defined(__aarch64__) || defined(__arm64__)
    for (int i = 0; i < 29; i++) {
      uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__x[i];
      uintptr_t off = 0;
      const char *mn = eom_module_name(v, &off);
      if (!mn) continue;
      p = b;
      memcpy(p, "BRIDGE x", 9); p += 9;
      if (i >= 10) *p++ = (char)('0' + i / 10);
      *p++ = (char)('0' + i % 10);
      memcpy(p, " in ", 4); p += 4;
      size_t l = strlen(mn); if (l > 50) l = 50;
      memcpy(p, mn, l); p += l;
      memcpy(p, " + ", 3); p += 3;
      p = eom_hex(p, (uint64_t)off);
      *p++ = '\n';
      ssize_t wr = write(2, b, (size_t)(p - b));
      (void)wr;
    }
    {
      uintptr_t off = 0;
      const char *mn = eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__lr, &off);
      if (mn) {
        p = b;
        memcpy(p, "BRIDGE lr in ", 13); p += 13;
        size_t l = strlen(mn); if (l > 50) l = 50;
        memcpy(p, mn, l); p += l;
        memcpy(p, " + ", 3); p += 3;
        p = eom_hex(p, (uint64_t)off);
        *p++ = '\n';
        ssize_t wr = write(2, b, (size_t)(p - b));
        (void)wr;
      }
    }
#endif
  }
  if (!s.handler || s.handler == (void *)1) return;
  uintptr_t old_tp;
  EOM_READ_TP(old_tp);
  /* Prefer the interrupted guest TP; then this thread's last good guest
   * TP; the process-wide main-thread value is only a last resort. */
  uintptr_t gtp = old_tp > 0x10000           ? old_tp
                  : g_thread_guest_tp_good > 0x10000
                      ? g_thread_guest_tp_good
                      : g_guest_tp_good;
  if (gtp)
    EOM_WRITE_TP(gtp);
  unsigned char fake[160];
  memset(fake, 0, sizeof(fake));
  int signo = info ? info->si_signo : sig;
  int code = info ? info->si_code : 0;
  memcpy(fake, &signo, sizeof(int));
  memcpy(fake + 8, &code, sizeof(int));
  /* Preserve guest FP state across the handler call: kernel signal
   * delivery saves all q0-q31, but host C code (memset/fprintf here)
   * freely clobbers FP caller-saved registers. */
  {
    uint64_t fpbuf[64] __attribute__((aligned(16)));
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ volatile(
        "stp q0, q1, [%0]; stp q2, q3, [%0, #32]; stp q4, q5, [%0, #64];"
        "stp q6, q7, [%0, #96]; stp q8, q9, [%0, #128];"
        "stp q10, q11, [%0, #160]; stp q12, q13, [%0, #192];"
        "stp q14, q15, [%0, #224]; stp q16, q17, [%0, #256];"
        "stp q18, q19, [%0, #288]; stp q20, q21, [%0, #320];"
        "stp q22, q23, [%0, #352]; stp q24, q25, [%0, #384];"
        "stp q26, q27, [%0, #416]; stp q28, q29, [%0, #448];"
        "stp q30, q31, [%0, #480]"
        ::"r"(fpbuf)
        : "memory");
#endif
    if (s.flags & 0x4UL) {
      void (*fn)(int, void *, void *) = (void (*)(int, void *, void *))s.handler;
      fn(sig, fake, NULL);
    } else {
      void (*fn)(int) = (void (*)(int))s.handler;
      fn(sig);
    }
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ volatile(
        "ldp q0, q1, [%0]; ldp q2, q3, [%0, #32]; ldp q4, q5, [%0, #64];"
        "ldp q6, q7, [%0, #96]; ldp q8, q9, [%0, #128];"
        "ldp q10, q11, [%0, #160]; ldp q12, q13, [%0, #192];"
        "ldp q14, q15, [%0, #224]; ldp q16, q17, [%0, #256];"
        "ldp q18, q19, [%0, #288]; ldp q20, q21, [%0, #320];"
        "ldp q22, q23, [%0, #352]; ldp q24, q25, [%0, #384];"
        "ldp q26, q27, [%0, #416]; ldp q28, q29, [%0, #448];"
        "ldp q30, q31, [%0, #480]"
        ::"r"(fpbuf)
        : "memory");
#endif
  }
  EOM_WRITE_TP(old_tp > 0x10000 ? old_tp : gtp);
  g_sig_bridge_ran = 1;
}

long hook_rt_sigaction(int sig, const struct linux_sigaction *act,
                       struct linux_sigaction *old, size_t sigsetsize) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  (void)sigsetsize;
  struct sigaction sa, oldsa;
  memset(&sa, 0, sizeof(sa));
  memset(&oldsa, 0, sizeof(oldsa));
  if (act) {
    g_sigslots[sig].handler = act->handler;
    g_sigslots[sig].flags = act->flags;
    g_sigslots[sig].used = 1;
    if (!act->handler || act->handler == (void *)1) {
      sa.sa_handler = (void (*)(int))act->handler;
    } else if (getenv("EOM_CRASH_KEEP_SEGV") &&
               (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL)) {
      /* diagnostic: keep ElfOnMac crash handler for fatal signals */
      *old = *act;
      return 0;
    } else if (getenv("EOM_NO_BRIDGE")) {
      sa.sa_handler = (void (*)(int))act->handler;
    } else {
      sa.sa_sigaction = eom_sig_bridge;
    }
    sa.sa_mask = linux_sigset_to_mac(&act->mask);
    sa.sa_flags = linux_sa_flags_to_mac(act->flags) | SA_SIGINFO;
  }
  if (getenv("ELFONMAC_VERBOSE")) {
    uintptr_t csp, ctp;
    EOM_READ_SP(csp);
    EOM_READ_TP(ctp);
    fprintf(stderr,
            "[SIG] enter sig=%d act=%p handler=%p old=%p sp=%#llx tp=%#llx\n",
            sig, (const void *)act, act ? act->handler : NULL, (void *)old,
            (unsigned long long)csp, (unsigned long long)ctp);
  }  int r = sigaction(sig, act ? &sa : NULL, old ? &oldsa : NULL);
  if (getenv("EOM_DEBUG_ABORT") && sig == 6)
    fprintf(stderr, "[ABORT] sigaction(6) handler=%p flags=%#lx -> %d\n",
            act ? act->handler : NULL, act ? act->flags : 0, r);
  if (getenv("ELFONMAC_VERBOSE"))
    fprintf(stderr,
            "[SIG] rt_sigaction sig=%d handler=%p flags=%#lx -> %d "
            "(macflags=%#x)\n",
            sig, act ? act->handler : NULL, act ? act->flags : 0, r,
            sa.sa_flags);
  if (old) {
    if (getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[SIG] old-begin sig=%d old=%p\n", sig, (void *)old);
    old->handler = g_sigslots[sig].used ? g_sigslots[sig].handler
                                        : (void *)oldsa.sa_handler;
    old->flags = g_sigslots[sig].used ? g_sigslots[sig].flags : 0;
    old->restorer = NULL;
    if (getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[SIG] old-mask sig=%d\n", sig);
    mac_sigset_to_linux(oldsa.sa_mask, &old->mask);
    if (getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[SIG] old-end sig=%d\n", sig);
  }
  if (getenv("ELFONMAC_VERBOSE"))
    fprintf(stderr, "[SIG] pre-leave sig=%d\n", sig);
  if (getenv("ELFONMAC_VERBOSE"))
    fprintf(stderr, "[SIG] leave sig=%d r=%d\n", sig, r);
  return RET(r);
}
long hook_rt_sigprocmask(int how, const uint64_t *set, uint64_t *old,
                         size_t sigsetsize) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  (void)sigsetsize;
  int mh;
  switch (how) {
  case 0: mh = SIG_BLOCK; break;
  case 1: mh = SIG_UNBLOCK; break;
  case 2: mh = SIG_SETMASK; break;
  default: return fail(22);
  }
  sigset_t ms, mold;
  if (set) {
    uint32_t bits = linux_sigset_to_mac(set);
    sigemptyset(&ms);
    for (int s = 1; s <= 32; s++)
      if (bits & (1U << (s - 1))) sigaddset(&ms, s);
  }
  int r = sigprocmask(mh, set ? &ms : NULL, old ? &mold : NULL);
  if (getenv("EOM_DEBUG_ABORT"))
    fprintf(stderr, "[ABORT] sigprocmask how=%d set=%#llx -> %d\n", how,
            set ? (unsigned long long)*set : 0, r);
  if (r == -1) { return RET(r); }
  if (old) {
    uint32_t bits = 0;
    for (int s = 1; s <= 32; s++)
      if (sigismember(&mold, s)) bits |= 1U << (s - 1);
    mac_sigset_to_linux(bits, old);
  }
  return 0;
}
long hook_rt_sigreturn(void) { return 0; }
long hook_sigaltstack(const void *ss, void *old) {
  return RET(sigaltstack((const stack_t *)ss, (stack_t *)old));
}

/* ============================================================
 *  Time / random
 * ============================================================ */
static int linux_clk(int id) {
  switch (id) {
  case 0: return CLOCK_REALTIME;
  case 1: return CLOCK_MONOTONIC;
  case 2: return CLOCK_PROCESS_CPUTIME_ID;
  case 3: return CLOCK_THREAD_CPUTIME_ID;
  case 4: return CLOCK_MONOTONIC_RAW;
  default: return CLOCK_REALTIME;
  }
}
long hook_clock_gettime(int id, struct timespec *tp) {
  return RET(clock_gettime(linux_clk(id), tp));
}
long hook_clock_getres(int id, struct timespec *tp) {
  return RET(clock_getres(linux_clk(id), tp));
}
long hook_clock_nanosleep(int id, int flags, const struct timespec *req,
                          struct timespec *rem) {
  (void)flags; /* TIMER_ABSTIME ignoring for now */
  return RET(nanosleep(req, rem));
}
long hook_nanosleep(const struct timespec *req, struct timespec *rem) {
  return RET(nanosleep(req, rem));
}
long hook_setitimer(int which, const struct itimerval *nw,
                    struct itimerval *old) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = RET(setitimer(which, nw, old));
  return r;
}
long hook_getitimer(int which, struct itimerval *cur) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = RET(getitimer(which, cur));
  return r;
}
long hook_gettimeofday(struct timeval *tv, void *tz) {
  return RET(gettimeofday(tv, (struct timezone *)tz));
}
long hook_getrandom(void *buf, size_t len, unsigned int flags) {
  (void)flags;
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  arc4random_buf(buf, len);
  return (long)len;
}
/* Linux struct sysinfo (arch/generic) */
struct linux_sysinfo {
  long uptime;
  unsigned long loads[3];
  unsigned long totalram;
  unsigned long freeram;
  unsigned long sharedram;
  unsigned long bufferram;
  unsigned long totalswap;
  unsigned long freeswap;
  unsigned short procs;
  unsigned short pad;
  unsigned long totalhigh;
  unsigned long freehigh;
  unsigned int mem_unit;
  char _f[20 - 2 * (int)sizeof(long) - (int)sizeof(int)];
};

/* Linux struct rusage (aarch64): timeval(16)x2 + 14 x long */
struct linux_rusage {
  struct timeval ru_utime, ru_stime;
  long ru_maxrss, ru_ixrss, ru_idrss, ru_isrss, ru_minflt, ru_majflt;
  long ru_nswap, ru_inblock, ru_oublock, ru_msgsnd, ru_msgrcv;
  long ru_nsignals, ru_nvcsw, ru_nivcsw;
};

long hook_getrusage(int who, struct linux_rusage *buf) {
  struct rusage ru;
  long r = RET(getrusage(who == 0 ? RUSAGE_SELF : RUSAGE_CHILDREN, &ru));
  if (r == -1) return r;
  memset(buf, 0, sizeof(*buf));
  buf->ru_utime = ru.ru_utime;
  buf->ru_stime = ru.ru_stime;
  buf->ru_maxrss = ru.ru_maxrss;
  buf->ru_minflt = ru.ru_minflt;
  buf->ru_majflt = ru.ru_majflt;
  buf->ru_nvcsw = ru.ru_nvcsw;
  buf->ru_nivcsw = ru.ru_nivcsw;
  return 0;
}

long hook_wait4(int pid, int *status, int options, void *rusage) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  int st = 0;
  pid_t r = wait4(pid, &st, options, NULL);
  if (r == -1) return RET(r);
  if (r > 0 && (WIFEXITED(st) || WIFSIGNALED(st))) eom_guest_reaped(r);
  if (status) *status = st;
  if (rusage) memset(rusage, 0, sizeof(struct linux_rusage));
  return r;
}

long hook_capget(void *header, void *data) {
  (void)data;
  if (header) memset(header, 0, 24);
  return 0;
}
long hook_capset(void *header, void *data) {
  (void)header; (void)data; return 0;
}
long hook_getpriority(int which, int who) {
  if (which != 0 || (who != 0 && who != getpid())) return fail(1);
  errno = 0;
  int r = getpriority(PRIO_PROCESS, 0);
  return errno ? -to_linux_errno(errno) : 20 - r;
}
long hook_setpriority(int which, int who, int niceval) {
  if (which != 0 || (who != 0 && who != getpid())) return fail(1);
  errno = 0;
  int current = getpriority(PRIO_PROCESS, 0);
  if (errno) return RET(-1);
  if (niceval < current) return fail(1);
  return RET(setpriority(PRIO_PROCESS, 0, niceval));
}
long hook_unshare(int flags) { (void)flags; return 0; }
long hook_reboot(int magic1, int magic2, int cmd, void *arg) {
  (void)magic1; (void)magic2; (void)cmd; (void)arg;
  return fail(1); /* EPERM: não temos permissão para reboot */
}
long hook_sethostname(const char *name, size_t len) {
  return RET(sethostname(name, len));
}
long hook_getcpu(unsigned *cpu, unsigned *node, void *cache) {
  if (cpu) *cpu = 0;
  if (node) *node = 0;
  if (cache) memset(cache, 0, 32);
  return 0;
}
long hook_fallocate(int fd, int mode, long off, long len) {
  if (fd == eom_session_fd()) return fail(9);
  (void)mode;
  return RET(ftruncate(fd, (off_t)(off + len)));
}
long hook_mknodat(int dirfd, const char *path, int mode, unsigned dev) {
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(mknodat(mac_dirfd(dirfd), path, (mode_t)mode, (dev_t)dev));
}
long hook_memfd_create(const char *name, unsigned flags) {
  (void)flags;
  char tmpl[128];
  snprintf(tmpl, sizeof(tmpl), "/tmp/eom.memfd.XXXXXX");
  int fd = mkstemp(tmpl);
  if (fd == -1) return RET(fd);
  unlink(tmpl);
  return fd;
}
long hook_pselect6(int nfds, void *readfds, void *writefds, void *exceptfds,
                   const struct timespec *timeout, const void *sigmask) {
  (void)sigmask;
  return RET(pselect(nfds, (fd_set *)readfds, (fd_set *)writefds,
                     (fd_set *)exceptfds, timeout, NULL));
}
long hook_ppoll(void *fds, unsigned nfds, const struct timespec *timeout,
                const void *sigmask, size_t sigsetsize) {
  (void)sigmask; (void)sigsetsize;
  int ms = timeout ? (int)(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000)
                   : -1;
  long r = RET(poll((struct pollfd *)fds, (nfds_t)nfds, ms));
  if (elf_debug() && nfds > 0) {
    struct pollfd *pf = (struct pollfd *)fds;
    fprintf(stderr, "[DBG] ppoll(n=%u,fd=%d,ev=%x,to=%d) -> %ld rev=%x\n", nfds,
            pf[0].fd, pf[0].events, ms, r, pf[0].revents);
  }
  return r;
}
long hook_rt_sigsuspend(const uint64_t *mask, size_t sz) {
  (void)sz;
  sigset_t s;
  sigemptyset(&s);
  if (mask) {
    uint32_t bits = linux_sigset_to_mac(mask);
    for (int i = 1; i <= 32; i++)
      if (bits & (1U << (i - 1))) sigaddset(&s, i);
  }
  sigsuspend(&s);
  return fail(4); /* EINTR */
}
long hook_rt_sigpending(uint64_t *set, size_t sz) {
  sigset_t s;
  sigemptyset(&s);
  if (sigpending(&s) == -1) return RET(-1);
  (void)sz;
  if (set) mac_sigset_to_linux(0, set);
  return 0;
}
long hook_execve(const char *path, const char **argv, const char **envp) {
  (void)envp;
  if (elf_debug()) {
    fprintf(stderr, "[DBG] execve('%s') args:", path);
    if (argv) for (int i = 0; argv[i] && i < 8; i++)
      fprintf(stderr, " [%s]", argv[i]);
    fprintf(stderr, "\n");
  }
  int n = 0;
  if (argv) while (argv[n] && n < 4000) n++;
  const char *app = argv && argv[0] ? argv[0] : path;
  const char *slash = strrchr(app, '/');
  if (slash) app = slash + 1;

  /* Chamada direta à função main do applet, sem reiniciar o libc. */
  if (g_applet_names && g_applet_main) {
    const char *name = g_applet_names;
    for (int i = 0; i < 400; i++) {
      if (!strcmp(name, app) && g_applet_main[i]) {
        typedef int (*applet_fn)(int, char **);
        applet_fn fn = (applet_fn)g_applet_main[i];
        char *av[64];
        av[0] = (char *)app;
        for (int k = 1; k < n && k < 63; k++) av[k] = (char *)argv[k];
        av[n] = NULL;
        int rc = fn(n, av);
        _exit(rc);
      }
      name += strlen(name) + 1;
    }
  }
  /* Execve real (userland Debian): reentra no loader com o chroot.
   * O filho ja vem de um fork do hook_clone. */
  {
    char mapped[1024];
    const char *host = map_guest_path(path, mapped, sizeof(mapped));
    if (!host) return RET(-1);
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] execve path=%s host=%s access=%d pid=%d\n",
              path, host, access(host, X_OK), getpid());
    if (access(host, X_OK) == 0) {
      int n = 0;
      while (argv && argv[n] && n < 4000) n++;
      /* Stack array, no malloc: we may be in a fork() child of a
       * multithreaded guest process, where malloc locks can be held by
       * threads that do not exist in the child. */
      char *av[4016 + 2 * EOM_MAX_BINDS];
      int k = 0;
      av[k++] = (char *)(g_loader_abs ? g_loader_abs : g_loader_path);
      if (g_chroot_dir && g_chroot_dir[0]) {
        av[k++] = "--root";
        av[k++] = (char *)g_chroot_dir;
      }
      for (size_t i = 0; i < eom_bind_count(); i++) {
        av[k++] = "--bind";
        av[k++] = (char *)eom_bind_spec(i);
      }
      av[k++] = "--exec";
      av[k++] = (char *)path;
      if (!n) av[k++] = (char *)path;
      for (int i = 0; i < n; i++) av[k++] = (char *)argv[i];
      av[k] = NULL;
      execv(av[0], av);
      if (getenv("EOM_DEBUG_EXEC"))
        fprintf(stderr, "[EXECDBG] execv(%s) failed errno=%d\n", av[0], errno);
      perror("execv loader");
    }
  }
  return fail(2);
}
/* Estado por thread do CONVIDADO (as threads host sao pthreads reais). */
__thread int g_in_guest_thread;
__thread int *g_clear_child_tid;
__thread int g_guest_tid; /* 0 on the main guest thread (tid == pid) */
static int g_next_guest_tid;

/* Guest tid -> host pthread registry (for tkill/tgkill translation). */
#define EOM_MAX_GUEST_THREADS 1024
static struct {
  int tid;
  pthread_t th;
} g_guest_threads[EOM_MAX_GUEST_THREADS];
static pthread_mutex_t g_guest_threads_lock = PTHREAD_MUTEX_INITIALIZER;
static void eom_register_guest_tid(int tid, pthread_t th) {
  pthread_mutex_lock(&g_guest_threads_lock);
  for (int i = 0; i < EOM_MAX_GUEST_THREADS; i++) {
    if (!g_guest_threads[i].tid || g_guest_threads[i].tid == tid) {
      g_guest_threads[i].tid = tid;
      g_guest_threads[i].th = th;
      break;
    }
  }
  pthread_mutex_unlock(&g_guest_threads_lock);
}
void eom_unregister_guest_tid(int tid) {
  pthread_mutex_lock(&g_guest_threads_lock);
  for (int i = 0; i < EOM_MAX_GUEST_THREADS; i++)
    if (g_guest_threads[i].tid == tid)
      g_guest_threads[i].tid = 0;
  pthread_mutex_unlock(&g_guest_threads_lock);
}
int eom_guest_tid_to_pthread(int tid, pthread_t *out) {
  if (tid == getpid()) {
    *out = pthread_main_np();
    return 0;
  }
  pthread_mutex_lock(&g_guest_threads_lock);
  for (int i = 0; i < EOM_MAX_GUEST_THREADS; i++) {
    if (g_guest_threads[i].tid == tid) {
      *out = g_guest_threads[i].th;
      pthread_mutex_unlock(&g_guest_threads_lock);
      return 0;
    }
  }
  pthread_mutex_unlock(&g_guest_threads_lock);
  return -1;
}

#if defined(__aarch64__) || defined(__arm64__)
typedef struct {
  void *stack;
  uint64_t tls;
  uint64_t regs[31]; /* x1..x30 + entry */
  int *ctid;
  unsigned long flags;
  int tid;
} thread_start_t;

/* Linux clone flags (asm-generic): */
#define EOM_CLONE_SETTLS        0x00080000UL
#define EOM_CLONE_PARENT_SETTID 0x00100000UL
#define EOM_CLONE_CHILD_CLEARTID 0x00200000UL
#define EOM_CLONE_CHILD_SETTID  0x01000000UL

static void *thread_starter(void *arg) {
  thread_start_t t = *(thread_start_t *)arg;
  free(arg);
  g_in_guest_thread = 1;
  {
    /* Host altstack for the crash handler (see install_crash_handler). */
    void *alt = malloc(1 << 16);
    if (alt) {
      stack_t ss;
      memset(&ss, 0, sizeof(ss));
      ss.ss_sp = alt;
      ss.ss_size = 1 << 16;
      sigaltstack(&ss, NULL);
    }
  }
  /* The JIT stack slice is created lazily by eom_jit_stack_top() on the
   * first trampoline entry of this host thread. */
  if (t.tls > 0x10000)
    g_thread_guest_tp_good = t.tls;
  g_guest_tid = t.tid;
  eom_register_guest_tid(t.tid, pthread_self());
  if ((t.flags & EOM_CLONE_CHILD_SETTID) && t.ctid)
    *t.ctid = t.tid;
  if (t.flags & EOM_CLONE_CHILD_CLEARTID)
    g_clear_child_tid = t.ctid;
  if (getenv("ELFONMAC_DEBUG")) {
    uint64_t pair0 = 0, pair1 = 0;
    if (t.stack) {
      memcpy(&pair0, t.stack, 8);
      memcpy(&pair1, (char *)t.stack + 8, 8);
    }
    fprintf(stderr,
            "[THR] start stack=%p tls=%#llx entry=%#llx x1=%#llx pair=[%#llx,%#llx]\n",
            t.stack, (unsigned long long)t.tls,
            (unsigned long long)t.regs[30], (unsigned long long)t.regs[0],
            (unsigned long long)pair0, (unsigned long long)pair1);
  }
  run_guest_thread(t.stack, t.tls, t.regs);
  return NULL; /* nao deve acontecer */
}

long hook_clone(unsigned long flags, void *stack, int *ptid,
                unsigned long tls, int *ctid, unsigned long unused_x5,
                unsigned long resume_pc, void *frame) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] clone flags=%#lx stack=%p ptid=%p tls=%#lx ctid=%p\n",
            flags, stack, (void *)ptid, tls, (void *)ctid);
  (void)unused_x5;
  /* Linux clone ABI: x0=flags x1=stack x2=ptid x3=tls x4=ctid.
   * The child resumes at resume_pc (svc+4 in the libc clone wrapper,
   * which pops func/arg from the child stack and calls the start
   * routine) with x0=0 -- NOT at the saved x30 (parent continuation). */
  if ((flags & 0x100UL) && (flags & 0x10000UL)) {
    /* CLONE_VM|CLONE_THREAD: real guest thread on its own host pthread,
     * with the guest stack, guest TLS and svc-time registers. */
    if (!stack || !(frame || cur_save_frame())) return fail(22);
    if (eom_thread_reserve()) return RET(-1);
    thread_start_t *t = calloc(1, sizeof(*t));
    if (!t) { eom_thread_refund(); return fail(12); }
    t->stack = stack;
    t->tls = (flags & EOM_CLONE_SETTLS) ? tls : 0;
    t->ctid = ctid;
    t->flags = flags;
    t->tid = __sync_add_and_fetch(&g_next_guest_tid, 1) + 1000000;
    /* register state at the svc: saved by the trampoline */
    {
      uint64_t *sa = frame ? (uint64_t *)frame : cur_save_frame();
      t->regs[0] = sa[256 / 8]; /* x1 */
      for (int i = 2; i <= 27; i++)
        t->regs[i - 1] = sa[(272 + (i - 2) * 8) / 8];
      t->regs[27] = sa[480 / 8]; /* x28 */
      t->regs[28] = sa[488 / 8]; /* x29 */
      t->regs[29] = sa[496 / 8]; /* x30 */
      t->regs[30] = resume_pc;  /* child entry: svc+4 */
    }
    int child_tid = t->tid;
    pthread_t th;
    int e = pthread_create(&th, NULL, thread_starter, t);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[THR] clone flags=%#lx stack=%p ptid=%p tls=%#lx ctid=%p resume=%#lx -> %d\n",
              flags, stack, (void *)ptid, tls, (void *)ctid, resume_pc, e);
    if (e) { free(t); eom_thread_refund(); return fail(11); }
    pthread_detach(th);
    if ((flags & EOM_CLONE_PARENT_SETTID) && ptid) *ptid = child_tid;
    return child_tid;
  }
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] clone fork flags=%#lx stack=%p\n", flags, stack);
  pid_t p = eom_guest_fork();
  if (p == 0) {
    EOM_WRITE_TP(g_guest_tp);
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] fork child pid=%d\n", getpid());
  }
  return p == -1 ? RET(p) : (long)p;
}
#else
long hook_clone(unsigned long flags, void *stack, int *ptid,
                unsigned long tls, int *ctid, unsigned long unused_x5,
                unsigned long resume_pc, void *frame) {
  (void)flags; (void)stack; (void)ptid; (void)tls; (void)ctid;
  (void)unused_x5; (void)resume_pc; (void)frame;
  return -38; /* x86-64 uses do_clone in its architecture dispatcher. */
}
#endif
/* O convidado fala Linux: AF_INET6 e 10; no Darwin e 30. */
static int lin_domain_to_mac(int d) { return d == 10 ? AF_INET6 : d; }

long hook_socket(int domain, int type, int protocol) {
  if (domain == 16 /* AF_NETLINK */) {
    int fd = nl_socket();
    if (elf_debug()) fprintf(stderr, "[DBG] netlink socket -> %d\n", fd);
    return fd < 0 ? fail(97) : fd;
  }
  long r = RET(socket(lin_domain_to_mac(domain), type & 0xf, protocol));
  if (r >= 0) {
    /* Linux mete SOCK_CLOEXEC (0x80000) e SOCK_NONBLOCK (0x800) no type;
     * o Darwin nao os aceita ali. */
    int extra = type & ~0xf;
    if (extra & 0x800)
      fcntl((int)r, F_SETFL, fcntl((int)r, F_GETFL) | O_NONBLOCK);
    if (extra & 0x80000)
      fcntl((int)r, F_SETFD, FD_CLOEXEC);
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] socket(dom=%d,type=%x,proto=%d) -> %ld\n", domain,
            type, protocol, r);
  return r;
}
long hook_socket_stub(void) { return fail(97); /* EAFNOSUPPORT */ }
long hook_shutdown(int fd, int how) { return RET(shutdown(fd, how)); }

/* ------------------------------------------------------------------
 * Traducao de sockaddr Linux <-> Darwin.
 * Linux: sa_family (2 bytes) + dados. Darwin: sa_len (1) + sa_family (1)
 * + dados. Os offsets de porta/endereco coincidem a partir do byte 2.
 * ------------------------------------------------------------------ */
static socklen_t lin_to_mac_sockaddr(const void *sa, long salen,
                                     struct sockaddr_storage *ss) {
  memset(ss, 0, sizeof(*ss));
  if (!sa || salen < 2) return 0;
  uint16_t fam = *(const uint16_t *)sa;
  const uint8_t *b = (const uint8_t *)sa;
  if (fam == AF_UNIX) {
    struct sockaddr_un *u = (struct sockaddr_un *)ss;
    u->sun_family = AF_UNIX;
    size_t plen = (salen > 2) ? (size_t)salen - 2 : 0;
    size_t max = sizeof(u->sun_path) - 1;
    if (plen > max) plen = max;
    memcpy(u->sun_path, b + 2, plen);
    u->sun_path[plen] = 0;
    u->sun_len = (uint8_t)(offsetof(struct sockaddr_un, sun_path) + plen + 1);
    return u->sun_len;
  }
  if (fam == AF_INET) {
    struct sockaddr_in *in = (struct sockaddr_in *)ss;
    in->sin_len = sizeof(*in);
    in->sin_family = AF_INET;
    memcpy(&in->sin_port, b + 2, 2);
    memcpy(&in->sin_addr, b + 4, 4);
    return sizeof(*in);
  }
  if (fam == AF_INET6 || fam == 10) {
    struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;
    in6->sin6_len = sizeof(*in6);
    in6->sin6_family = AF_INET6;
    if (salen >= 28) {
      memcpy(&in6->sin6_port, b + 2, 2);
      memcpy(&in6->sin6_flowinfo, b + 4, 4);
      memcpy(&in6->sin6_addr, b + 8, 16);
      memcpy(&in6->sin6_scope_id, b + 24, 4);
    }
    return sizeof(*in6);
  }
  size_t n = (size_t)salen;
  if (n > sizeof(*ss)) n = sizeof(*ss);
  memcpy(ss, sa, n);
  ss->ss_family = (sa_family_t)fam;
  ss->ss_len = (uint8_t)n;
  return (socklen_t)n;
}

static long mac_to_lin_sockaddr(const struct sockaddr *sa, socklen_t salen,
                                void *out, long outlen) {
  if (!sa || !out || outlen < 2) return 0;
  uint8_t *b = (uint8_t *)out;
  memset(out, 0, (size_t)outlen);
  if (sa->sa_family == AF_INET && outlen >= 16) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
    *(uint16_t *)b = AF_INET;
    memcpy(b + 2, &in->sin_port, 2);
    memcpy(b + 4, &in->sin_addr, 4);
    return 16;
  }
  if (sa->sa_family == AF_INET6 && outlen >= 28) {
    const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
    *(uint16_t *)b = 10; /* AF_INET6 do Linux */
    memcpy(b + 2, &in6->sin6_port, 2);
    memcpy(b + 4, &in6->sin6_flowinfo, 4);
    memcpy(b + 8, &in6->sin6_addr, 16);
    memcpy(b + 24, &in6->sin6_scope_id, 4);
    return 28;
  }
  if (sa->sa_family == AF_UNIX) {
    const struct sockaddr_un *u = (const struct sockaddr_un *)sa;
    size_t plen = salen > offsetof(struct sockaddr_un, sun_path)
                      ? (size_t)salen - offsetof(struct sockaddr_un, sun_path)
                      : 0;
    if (plen > (size_t)outlen - 2) plen = (size_t)outlen - 2;
    *(uint16_t *)b = AF_UNIX;
    memcpy(b + 2, u->sun_path, plen);
    return (long)(plen + 2);
  }
  size_t n = salen < outlen ? salen : (size_t)outlen;
  memcpy(out, sa, n);
  return (long)n;
}

long hook_connect(int fd, const void *sa, long salen) {
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  long r = RET(connect(fd, (struct sockaddr *)&ss, sl));
  if (elf_debug())
    fprintf(stderr, "[DBG] connect(fd=%d,fam=%d,salen=%ld) -> %ld\n", fd,
            sl ? ((struct sockaddr *)&ss)->sa_family : -1, salen, r);
  return r;
}
long hook_bind(int fd, const void *sa, long salen) {
  if (nl_is_fd(fd)) return 0;
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  return RET(bind(fd, (struct sockaddr *)&ss, sl));
}
long hook_accept(int fd, void *sa, void *salenp) {
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  long r = RET(accept(fd, (struct sockaddr *)&ss, &sl));
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa,
                                              *(int *)salenp);
  return r;
}
long hook_listen(int fd, int backlog) { return RET(listen(fd, backlog)); }
long hook_getsockname(int fd, void *sa, void *salenp) {
  if (nl_is_fd(fd))
    return nl_getsockname(sa, salenp ? (int *)salenp : NULL);
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  long r = RET(getsockname(fd, (struct sockaddr *)&ss, &sl));
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa,
                                              *(int *)salenp);
  return r;
}
long hook_getpeername(int fd, void *sa, void *salenp) {
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  long r = RET(getpeername(fd, (struct sockaddr *)&ss, &sl));
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa,
                                              *(int *)salenp);
  return r;
}
static uint16_t g_icmp_id[1024];

long hook_sendto(int fd, const void *buf, size_t len, int flags,
                 const void *sa, long salen) {
  if (nl_is_fd(fd)) return nl_sendto(fd, buf, len);
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  long r;
  /* ping: guarda o id ICMP enviado -- o kernel do macOS reescreve o id
   * no wire; no Linux ele e restaurado na recepcao. */
  if (len >= 8 && fd >= 0 && fd < 1024) {
    const unsigned char *b = (const unsigned char *)buf;
    if (b[0] == 8 && b[1] == 0)
      g_icmp_id[fd] = (uint16_t)((b[4] << 8) | b[5]);
  }
  if (!sl)
    r = RET(send(fd, buf, len, flags));
  else
    r = RET(sendto(fd, buf, len, flags, (struct sockaddr *)&ss, sl));
  if (elf_debug()) {
    const unsigned char *b = (const unsigned char *)buf;
    fprintf(stderr,
            "[DBG] sendto(fd=%d,len=%zu,sa=%p,salen=%ld) -> %ld hdr=%02x %02x"
            " %02x%02x id=%02x%02x seq=%02x%02x\n", fd, len, sa, salen, r,
            len > 0 ? b[0] : 0, len > 1 ? b[1] : 0, len > 2 ? b[2] : 0,
            len > 3 ? b[3] : 0, len > 4 ? b[4] : 0, len > 5 ? b[5] : 0,
            len > 6 ? b[6] : 0, len > 7 ? b[7] : 0);
  }
  return r;
}
long hook_recvfrom(int fd, void *buf, size_t len, int flags, void *sa,
                   void *salenp) {
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  /* Sem timeout curto: no Linux um recvfrom bloqueante so sai por dados
   * ou por sinal (EINTR). O handler do convidado roda no bridge; quando
   * isso acontece devolvemos EINTR como o kernel Linux faria. */
  struct pollfd pfd = {fd, POLLIN, 0};
  int pr;
  for (;;) {
    if (g_sig_bridge_ran) {
      g_sig_bridge_ran = 0;
      return fail(4); /* EINTR */
    }
    pr = poll(&pfd, 1, 50);
    if (pr > 0) break;
    if (pr < 0 && errno == EINTR) continue;
    if (pr < 0) return fail(4);
  }
  long r = RET(recvfrom(fd, buf, len, flags, (struct sockaddr *)&ss, &sl));
  if (r >= 20) {
    /* Sockets ICMP SOCK_DGRAM: o macOS entrega o header IPv4, o Linux
     * nao. Confirmamos o tipo para nunca tocar em UDP/TCP. */
    unsigned char *b = (unsigned char *)buf;
    int st = 0;
    socklen_t stl = sizeof(st);
    if ((b[0] >> 4) == 4 && b[9] == 1 /* ICMP */ &&
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &st, &stl) == 0 &&
        st == SOCK_DGRAM) {
      size_t ihl = (size_t)(b[0] & 0xf) * 4;
      if (ihl >= 20 && (long)ihl < r) {
        memmove(b, b + ihl, (size_t)(r - (long)ihl));
        r -= (long)ihl;
      }
    }
  }
  if (elf_debug()) {
    const unsigned char *b = (const unsigned char *)buf;
    long ic = (r > 0 && (b[0] >> 4) == 4) ? (long)((b[0] & 0xf) * 4) : 0;
    if (r > 0) {
      fprintf(stderr, "[DBG] pkt:");
      for (long i = 0; i < r && i < 96; i++) fprintf(stderr, " %02x", b[i]);
      fprintf(stderr, "\n");
    }
    fprintf(stderr,
            "[DBG] recvfrom(fd=%d) -> %ld ip_type=%02x icmp_type=%d id=%02x%02x"
            " seq=%02x%02x saved_id=%04x\n", fd, r, r > 0 ? b[0] : -1,
            ic + 1 < r ? b[ic] : -1, ic + 5 < r ? b[ic + 4] : 0,
            ic + 5 < r ? b[ic + 5] : 0, ic + 7 < r ? b[ic + 6] : 0,
            ic + 7 < r ? b[ic + 7] : 0,
            fd >= 0 && fd < 1024 ? g_icmp_id[fd] : 0);
  }
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa,
                                              *(int *)salenp);
  return r;
}
/* sendmmsg: msghdr do Linux (64-bit, layout 56 bytes) dentro de mmsghdr
 * de 64 bytes. Traduzimos campo a campo e devolvemos msg_len. */
long hook_sendmmsg(int fd, void *vec, unsigned vlen, int flags) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long sent = 0, last = -9;
  for (unsigned i = 0; i < vlen; i++) {
    unsigned char *p = (unsigned char *)vec + (size_t)i * 64;
    uint64_t name = *(uint64_t *)(p + 0);
    uint32_t namelen = *(uint32_t *)(p + 8);
    uint64_t iov = *(uint64_t *)(p + 16);
    uint64_t iovlen = *(uint64_t *)(p + 24);
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (name && namelen >= 2)
      sl = lin_to_mac_sockaddr((void *)(uintptr_t)name, namelen, &ss);
    struct msghdr dm;
    memset(&dm, 0, sizeof(dm));
    dm.msg_iov = (struct iovec *)(uintptr_t)iov;
    dm.msg_iovlen = (int)iovlen;
    if (sl) {
      dm.msg_name = &ss;
      dm.msg_namelen = sl;
    }
    long r = RET(sendmsg(fd, &dm, flags));
    if (r < 0) { last = r; break; }
    *(uint32_t *)(p + 56) = (uint32_t)r;
    sent++;
  }
  return sent ? sent : last;
}

long hook_sendmsg(int fd, const void *msg, int flags) {
  const struct msghdr *m = (const struct msghdr *)msg;
  if (nl_is_fd(fd)) {
    unsigned char tmp[16384];
    size_t n = 0;
    for (size_t i = 0; i < m->msg_iovlen && n < sizeof(tmp); i++) {
      size_t c = m->msg_iov[i].iov_len;
      if (n + c > sizeof(tmp)) c = sizeof(tmp) - n;
      memcpy(tmp + n, m->msg_iov[i].iov_base, c);
      n += c;
    }
    return nl_sendto(fd, tmp, n);
  }
  struct msghdr mm = *m;
  struct sockaddr_storage ss;
  if (m->msg_name && m->msg_namelen >= 2) {
    mm.msg_namelen = lin_to_mac_sockaddr(m->msg_name, m->msg_namelen, &ss);
    mm.msg_name = &ss;
  }
  return RET(sendmsg(fd, &mm, flags));
}
long hook_recvmsg(int fd, void *msg, int flags) {
  struct msghdr *m = (struct msghdr *)msg;
  struct sockaddr_storage ss;
  struct msghdr mm = *m;
  if (nl_is_fd(fd)) {
    /* netlink emulado: o remetente e sempre o kernel (sockaddr_nl) */
    if (m->msg_name && m->msg_namelen >= 12) {
      unsigned char *p = m->msg_name;
      memset(p, 0, 12);
      *(uint16_t *)p = 16;
      m->msg_namelen = 12;
    }
    mm.msg_name = NULL;
    mm.msg_namelen = 0;
    long r = RET(recvmsg(fd, &mm, flags));
    if (elf_debug())
      fprintf(stderr, "[DBG] nl recvmsg -> %ld\n", r);
    return r;
  }
  mm.msg_name = &ss;
  mm.msg_namelen = sizeof(ss);
  long r = RET(recvmsg(fd, &mm, flags));
  if (r >= 0 && m->msg_name)
    m->msg_namelen = (socklen_t)mac_to_lin_sockaddr(
        (struct sockaddr *)&ss, mm.msg_namelen, m->msg_name, m->msg_namelen);
  return r;
}
long hook_socketpair(int domain, int type, int protocol, int *sv) {
  int extra = type & ~0xf;
  int base_type = type & 0xf;
  long r = RET(socketpair(lin_domain_to_mac(domain), base_type, protocol, sv));
  if (r >= 0) {
    for (int i = 0; i < 2; i++) {
      if (extra & 0x800) fcntl(sv[i], F_SETFL, fcntl(sv[i], F_GETFL) | O_NONBLOCK);
      if (extra & 0x80000) fcntl(sv[i], F_SETFD, FD_CLOEXEC);
    }
  }
  return r;
}
/* IPPROTO_IP: numeros Linux -> Darwin */
static int map_ip_opt(int opt) {
  switch (opt) {
  case 1: return 3;   /* IP_TOS */
  case 2: return 4;   /* IP_TTL */
  case 4: return 1;   /* IP_OPTIONS */
  case 12: return 24; /* IP_RECVTTL */
  case 32: return 9;  /* IP_MULTICAST_IF */
  case 33: return 10; /* IP_MULTICAST_TTL */
  case 34: return 11; /* IP_MULTICAST_LOOP */
  case 35: return 12; /* IP_ADD_MEMBERSHIP */
  case 36: return 13; /* IP_DROP_MEMBERSHIP */
  default: return -1;
  }
}

long hook_setsockopt(int fd, int level, int opt, const void *val, long len) {
  if (level == 1) level = SOL_SOCKET;
  if (level == 0) {
    int m = map_ip_opt(opt);
    if (opt == 8) return 0; /* IP_PKTINFO: inexistente no Darwin */
    if (m > 0) opt = m;
  }
  if (level == SOL_SOCKET) {
    switch (opt) {
    case 7: opt = SO_SNDBUF; break;
    case 8: opt = SO_RCVBUF; break;
    case 20: opt = SO_RCVTIMEO; break;
    case 21: opt = SO_SNDTIMEO; break;
    case 32: opt = SO_SNDBUF; break;
    case 33: opt = SO_RCVBUF; break;
    }
    if (opt == SO_RCVTIMEO || opt == SO_SNDTIMEO) {
      struct timeval tv = {1, 0};
      return RET(setsockopt(fd, level, opt, &tv, sizeof(tv)));
    }
  }
  long r = RET(setsockopt(fd, level, opt, val, (socklen_t)len));
  if (r < 0 && level == 0) return 0; /* opcao IP nao suportada: ignorar */
  return r;
}
long hook_getsockopt(int fd, int level, int opt, void *val, void *lenp) {
  if (level == 1) level = SOL_SOCKET;
  if (level == 0) {
    int m = map_ip_opt(opt);
    if (m > 0) opt = m;
  }
  if (level == SOL_SOCKET) {
    switch (opt) {
    case 7: opt = SO_SNDBUF; break;
    case 8: opt = SO_RCVBUF; break;
    case 20: opt = SO_RCVTIMEO; break;
    case 21: opt = SO_SNDTIMEO; break;
    case 32: opt = SO_SNDBUF; break;
    case 33: opt = SO_RCVBUF; break;
    }
  }
  return RET(getsockopt(fd, level, opt, val, (socklen_t *)lenp));
}

long hook_sysinfo(void *buf) {
  struct linux_sysinfo *si = buf;
  memset(si, 0, sizeof(*si));
  time_t boottime = 0;
  size_t len = sizeof(boottime);
  if (sysctlbyname("kern.boottime", &boottime, &len, NULL, 0) == 0)
    si->uptime = time(NULL) - boottime;
  uint64_t mem = 0;
  len = sizeof(mem);
  if (sysctlbyname("hw.memsize", &mem, &len, NULL, 0) == 0)
    si->totalram = mem;
  si->freeram = si->totalram / 4;
  si->mem_unit = 1;
  si->procs = 1;
  return 0;
}

long hook_sendfile(int out_fd, int in_fd, long *offset, size_t count) {
  off_t o = offset ? (off_t)*offset : 0;
  off_t sent = 0;
  int r = sendfile(out_fd, in_fd, o, &sent, NULL, 0);
  if (r == -1) return RET(r);
  if (offset) *offset = sent;
  (void)count;
  return (long)sent;
}

long hook_times(void *buf) { /* Linux struct tms is 4x long -- same as macOS */
  clock_t r = times((struct tms *)buf);
  return r == (clock_t)-1 ? RET(r) : (long)r;
}

/* ============================================================
 *  File system
 * ============================================================ */
long impl_openat(int dirfd, const char *path, int flags, int mode) {
  /* /proc é suportado por um diretório temporário real: assim o
   * parser de mtab/proc do BusyBox usa stdio normal, sem código especial.
   * O mapeamento vem antes do lfs para que opendir/chdir vejam o mesmo
   * conjunto de arquivos. */
  char mapped[EOM_PATH_CAP];
  if (!path) return fail(14);
  int was_proc = path && (strcmp(path, "/proc") == 0 ||
                          strncmp(path, "/proc/", 6) == 0);
  /* Virtual files see the original guest name. */
  if (!was_proc) {
    int vfd = lfs_open(path, flags);
    if (vfd >= 0) return vfd;
  }
  const char *original = path;
  /* /proc/self/exe e um "magic link" no Linux: abrir com O_NOFOLLOW
   * funciona la; como aqui e um symlink normal, removemos o bit. */
  if (was_proc) flags &= ~0x20000; /* O_NOFOLLOW */
  /* /proc/self/exe (magic link): abre o ELF real no host. */
  if (was_proc && g_guest_elf &&
      (!strcmp(original, "/proc/self/exe") || !strcmp(original, "/proc/thread-self/exe") ||
       (!strncmp(original, "/proc/", 6) && original[6] >= '0' &&
        original[6] <= '9' && strstr(original, "/exe") &&
        strstr(original, "/exe")[4] == 0))) {
    char hostelf[EOM_PATH_CAP];
    const char *hp = map_guest_path(g_guest_elf, hostelf, sizeof(hostelf));
    if (!hp) return RET(-1);
    int mfl = linux_to_mac_open_flags(flags & ~0x20000);
    return RET(openat(AT_FDCWD, hp, mfl, (mode_t)mode));
  }
  path = map_guest_path_at(dirfd, original, !(flags & LINUX_O_NOFOLLOW), mapped, sizeof(mapped));
  if (!path) return RET(-1);
  int mflags = linux_to_mac_open_flags(flags);
  long r = RET(openat(mac_dirfd(dirfd), path, mflags, (mode_t)mode));
  if (elf_debug())
    fprintf(stderr, "[DBG] openat(dir=%d,'%s',flags=%x->%x) -> %ld\n", dirfd,
            path, flags, mflags, r);
  return r;
}
long hook_openat(int dirfd, const char *path, int flags, int mode) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = impl_openat(dirfd, path, flags, mode);
  return r;
}
long hook_creat(const char *path, int mode) {
  return hook_openat(-100, path, LINUX_O_CREAT | LINUX_O_TRUNC | 1, mode);
}
long hook_read_g(int fd, void *buf, size_t n) {
  if (fd == eom_session_fd()) return fail(9);
  if (fd >= LFS_FD_BASE) return lfs_read(fd, buf, n);
  long _r = RET(read(fd, buf, n));
  if (elf_debug()) {
    uintptr_t tp;
    EOM_READ_TP(tp);
    fprintf(stderr, "[DBG] read(%d,%p,%zu) -> %ld tp=%#llx", fd, buf, n, _r,
            (unsigned long long)tp);
    if (_r > 0 && _r <= 8) {
      fprintf(stderr, " bytes:");
      for (long i = 0; i < _r; i++)
        fprintf(stderr, " %02x", ((unsigned char *)buf)[i]);
    }
    fprintf(stderr, "\n");
  }
  return _r;
}
/* eventfd2 emulated on a pipe pair: guest reads the read end (normal
 * pipe reads return the 8-byte counters written), guest writes are
 * redirected to the hidden write end. */
#define EOM_EVENTFD_MAX 1024
static int g_eventfd_wr[EOM_EVENTFD_MAX];
static unsigned char g_eventfd_valid[EOM_EVENTFD_MAX];
static int eom_eventfd_write_end(int fd) {
  if (fd < 0 || fd >= EOM_EVENTFD_MAX || !g_eventfd_valid[fd])
    return -1;
  return g_eventfd_wr[fd];
}
long hook_eventfd2(unsigned int initval, int flags) {
  int p[2];
  if (eom_host_pipe2(p, O_CLOEXEC) < 0)
    return RET(-1);
  int rfd = p[0];
  if (rfd >= 0 && rfd < EOM_EVENTFD_MAX) {
    g_eventfd_wr[rfd] = p[1];
    g_eventfd_valid[rfd] = 1;
    if (initval) {
      uint64_t v = initval;
      ssize_t wr = write(p[1], &v, sizeof(v));
      (void)wr;
    }
    if (flags & LINUX_O_NONBLOCK)
      fcntl(rfd, F_SETFL, fcntl(rfd, F_GETFL) | O_NONBLOCK);
    return rfd;
  }
  close(p[0]);
  close(p[1]);
  return fail(24); /* EMFILE */
}
long hook_write_g(int fd, const void *buf, size_t n) {
  if (fd == eom_session_fd()) return fail(9);
  long r;
  int wfd = eom_eventfd_write_end(fd);
  if (nl_is_fd(fd)) r = nl_sendto(fd, buf, n);
  else if (wfd >= 0) r = RET(write(wfd, buf, n));
  else r = RET(write(fd, buf, n));
  if (elf_debug())
    fprintf(stderr, "[DBG] write(%d,%zu) -> %ld nl=%d\n", fd, n, r,
            nl_is_fd(fd));
  return r;
}
long hook_close_fd(int fd) {
  if (fd == eom_session_fd()) return fail(9);
  if (fd >= 0 && fd < EOM_EVENTFD_MAX && g_eventfd_valid[fd]) {
    close(g_eventfd_wr[fd]);
    g_eventfd_wr[fd] = -1;
    g_eventfd_valid[fd] = 0;
  }
  if (nl_is_fd(fd)) return nl_close(fd);
  if (fd >= LFS_FD_BASE) return lfs_close(fd);
  if (fd >= 0 && fd < MAX_DIRFDS && g_dirs[fd]) {
    closedir(g_dirs[fd]);
    g_dirs[fd] = NULL;
  }
  return RET(close(fd));
}
long hook_pread64(int fd, void *buf, size_t count, long off) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(pread(fd, buf, count, (off_t)off));
}
long hook_pwrite64(int fd, const void *buf, size_t count, long off) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(pwrite(fd, buf, count, (off_t)off));
}
long hook_readv(int fd, const struct iovec *iov, int iovcnt) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(readv(fd, iov, iovcnt));
}
static int g_writev_dbg;
long hook_writev(int fd, const struct iovec *iov, int iovcnt) {
  if (fd == eom_session_fd()) return fail(9);
  if (nl_is_fd(fd)) {
    unsigned char tmp[16384];
    size_t n = 0;
    for (int i = 0; i < iovcnt && n < sizeof(tmp); i++) {
      size_t c = iov[i].iov_len;
      if (n + c > sizeof(tmp)) c = sizeof(tmp) - n;
      memcpy(tmp + n, iov[i].iov_base, c);
      n += c;
    }
    return nl_sendto(fd, tmp, n);
  }
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = RET(writev(fd, iov, iovcnt));
  if (elf_debug() && g_writev_dbg++ < 12 && iovcnt > 0) {
    unsigned char c = iov[0].iov_len ? *(unsigned char *)iov[0].iov_base : 0;
    fprintf(stderr, "[DBG] writev fd=%d n=%d len=%zu len2=%zu first=%#x -> %ld [",
            fd, iovcnt, iov[0].iov_len,
            iovcnt > 1 ? iov[1].iov_len : 0, c, r);
    for (size_t k = 0; k < 16 && k < iov[0].iov_len; k++)
      fprintf(stderr, "%02x", ((unsigned char *)iov[0].iov_base)[k]);
    fprintf(stderr, "]\n");
  }
  return r;
}
long hook_preadv(int fd, const struct iovec *iov, int iovcnt, long off) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(preadv(fd, iov, iovcnt, (off_t)off));
}
long hook_pwritev(int fd, const struct iovec *iov, int iovcnt, long off) {
  if (fd == eom_session_fd()) return fail(9);
  return RET(pwritev(fd, iov, iovcnt, (off_t)off));
}
long hook_pipe2(int fds[2], int flags) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] pipe2 flags=%x\n", flags);
  if (!fds) return fail(14); /* EFAULT */
  if (flags & ~(LINUX_O_NONBLOCK | LINUX_O_CLOEXEC))
    return fail(22); /* EINVAL */
  int mflags = 0;
  if (flags & LINUX_O_NONBLOCK) mflags |= O_NONBLOCK;
  if (flags & LINUX_O_CLOEXEC) mflags |= O_CLOEXEC;
  return RET(eom_host_pipe2(fds, mflags));
}
long hook_dup(int fd) {
  return fd == eom_session_fd() ? fail(9) : RET(dup(fd));
}
long hook_dup3(int oldfd, int newfd, int flags) {
  if (oldfd == eom_session_fd() || newfd == eom_session_fd()) return fail(9);
  if (oldfd == newfd || flags & ~LINUX_O_CLOEXEC) return fail(22);
  int r = dup2(oldfd, newfd);
  if (r == -1) return RET(r);
  if (flags & LINUX_O_CLOEXEC) fcntl(newfd, F_SETFD, FD_CLOEXEC);
  return r;
}
long hook_dup2(int oldfd, int newfd) {
  if (oldfd == eom_session_fd() || newfd == eom_session_fd()) return fail(9);
  return RET(dup2(oldfd, newfd));
}
/* struct flock: Linux {type,whence,start,len,pid} vs Darwin
 * {start,len,pid,type,whence} -- traduzimos nos comandos de lock. */
struct linux_flock {
  short l_type;
  short l_whence;
  int64_t l_start;
  int64_t l_len;
  int32_t l_pid;
};
long hook_fcntl_cmd(int fd, int cmd, long arg) {
  if (fd == eom_session_fd()) return fail(9);
  int mcmd = cmd;
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  switch (cmd) {
  case 1030: mcmd = F_DUPFD_CLOEXEC; break; /* F_DUPFD_CLOEXEC */
  case 5: mcmd = F_GETLK; break;            /* Linux F_GETLK */
  case 6: mcmd = F_SETLK; break;
  case 7: mcmd = F_SETLKW; break;
  case 8: mcmd = F_SETOWN; break;
  case 9: mcmd = F_GETOWN; break;
  default: break;
  }
  if (cmd == 4 /* F_SETFL */) arg = mac_to_linux_open_flags((int)arg);
  long out;
  if (cmd == 5 || cmd == 6 || cmd == 7) {
    struct linux_flock *lf = (struct linux_flock *)arg;
    struct flock mf;
    memset(&mf, 0, sizeof(mf));
    if (lf) {
      mf.l_type = lf->l_type;
      mf.l_whence = lf->l_whence;
      mf.l_start = lf->l_start;
      mf.l_len = lf->l_len;
      mf.l_pid = lf->l_pid;
    }
    int r = fcntl(fd, mcmd, &mf);
    if (lf && cmd == 5) {
      lf->l_type = mf.l_type;
      lf->l_whence = mf.l_whence;
      lf->l_start = mf.l_start;
      lf->l_len = mf.l_len;
      lf->l_pid = mf.l_pid;
    }
    out = RET(r);
  } else {
    int r = fcntl(fd, mcmd, arg);
    /* F_GETFL returns macOS flags; translate back to Linux flags */
    out = (cmd == 3 && r != -1) ? mac_to_linux_open_flags(r) : RET(r);
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] fcntl(%d,%d,%ld) -> %ld\n", fd, cmd, arg, out);
  return out;
}
long hook_flock(int fd, int operation) {
  int op = operation & ~4; /* Linux LOCK_NB */
  if (operation & ~15) return fail(22);
  if (op != 1 && op != 2 && op != 8) return fail(22);
  return RET(flock(fd, operation));
}
/* struct termios do KERNEL Linux (asm-generic/termbits.h): exatamente
 * 36 bytes -- sem c_ispeed/c_ospeed (isso e da libc). Escrever mais do
 * que isso estoura o buffer de quem chamou o ioctl (stack smashing). */
struct linux_termios {
  uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
  uint8_t c_line;
  uint8_t c_cc[19];
};
/* Traducao de termios Linux <-> Darwin. As flags tem valores diferentes
 * nas duas plataformas (e a ordem dos c_cc tambem), por isso mapeamos
 * cada uma pelo nome. */
#define LIN_IGNBRK 0x1
#define LIN_BRKINT 0x2
#define LIN_IGNPAR 0x4
#define LIN_PARMRK 0x8
#define LIN_INPCK  0x10
#define LIN_ISTRIP 0x20
#define LIN_INLCR  0x40
#define LIN_IGNCR  0x80
#define LIN_ICRNL  0x100
#define LIN_IXON   0x400
#define LIN_IXANY  0x800
#define LIN_IXOFF  0x1000
#define LIN_IMAXBEL 0x2000
#define LIN_IUTF8  0x4000
#define LIN_OPOST  0x1
#define LIN_OLCUC  0x2
#define LIN_ONLCR  0x4
#define LIN_OCRNL  0x8
#define LIN_ONOCR  0x10
#define LIN_ONLRET 0x20
#define LIN_OFILL  0x40
#define LIN_OFDEL  0x80
#define LIN_CSIZE  0x30
#define LIN_CS6    0x10
#define LIN_CS7    0x20
#define LIN_CSTOPB 0x40
#define LIN_CREAD  0x80
#define LIN_PARENB 0x100
#define LIN_PARODD 0x200
#define LIN_HUPCL  0x400
#define LIN_CLOCAL 0x800
#define LIN_ISIG   0x1
#define LIN_ICANON 0x2
#define LIN_XCASE  0x4
#define LIN_ECHO   0x8
#define LIN_ECHOE  0x10
#define LIN_ECHOK  0x20
#define LIN_ECHONL 0x40
#define LIN_NOFLSH 0x80
#define LIN_TOSTOP 0x100
#define LIN_ECHOCTL 0x200
#define LIN_ECHOPRT 0x400
#define LIN_ECHOKE 0x800
#define LIN_FLUSHO 0x1000
#define LIN_PENDIN 0x4000
#define LIN_IEXTEN 0x8000
#define LIN_B38400 0xf

#define MAP_BIT(l, d, LB, DB)                                                  \
  do {                                                                        \
    if ((l) & (LB)) (d) |= (DB);                                               \
  } while (0)

static void lin2mac_termios(const struct linux_termios *l, struct termios *m) {
  memset(m, 0, sizeof(*m));
  m->c_iflag = 0;
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IGNBRK, IGNBRK);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_BRKINT, BRKINT);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IGNPAR, IGNPAR);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_PARMRK, PARMRK);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_INPCK, INPCK);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_ISTRIP, ISTRIP);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_INLCR, INLCR);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IGNCR, IGNCR);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_ICRNL, ICRNL);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IXON, IXON);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IXANY, IXANY);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IXOFF, IXOFF);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IMAXBEL, IMAXBEL);
  MAP_BIT(l->c_iflag, m->c_iflag, LIN_IUTF8, IUTF8);
  m->c_oflag = 0;
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_OPOST, OPOST);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_ONLCR, ONLCR);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_OCRNL, OCRNL);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_ONOCR, ONOCR);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_ONLRET, ONLRET);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_OFILL, OFILL);
  MAP_BIT(l->c_oflag, m->c_oflag, LIN_OFDEL, OFDEL);
  m->c_cflag = 0;
  if ((l->c_cflag & LIN_CSIZE) == LIN_CS6) m->c_cflag |= CS6;
  else if ((l->c_cflag & LIN_CSIZE) == LIN_CS7) m->c_cflag |= CS7;
  else m->c_cflag |= CS8;
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_CSTOPB, CSTOPB);
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_CREAD, CREAD);
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_PARENB, PARENB);
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_PARODD, PARODD);
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_HUPCL, HUPCL);
  MAP_BIT(l->c_cflag, m->c_cflag, LIN_CLOCAL, CLOCAL);
  m->c_lflag = 0;
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ISIG, ISIG);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ICANON, ICANON);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHO, ECHO);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHOE, ECHOE);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHOK, ECHOK);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHONL, ECHONL);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_NOFLSH, NOFLSH);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_TOSTOP, TOSTOP);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHOCTL, ECHOCTL);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHOPRT, ECHOPRT);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_ECHOKE, ECHOKE);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_FLUSHO, FLUSHO);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_PENDIN, PENDIN);
  MAP_BIT(l->c_lflag, m->c_lflag, LIN_IEXTEN, IEXTEN);
  static const struct { int lin, mac; } cc[] = {
      {0 /*VINTR*/, VINTR},       {1 /*VQUIT*/, VQUIT},
      {2 /*VERASE*/, VERASE},     {3 /*VKILL*/, VKILL},
      {4 /*VEOF*/, VEOF},         {5 /*VTIME*/, VTIME},
      {6 /*VMIN*/, VMIN},         {8 /*VSTART*/, VSTART},
      {9 /*VSTOP*/, VSTOP},       {10 /*VSUSP*/, VSUSP},
      {11 /*VEOL*/, VEOL},        {12 /*VREPRINT*/, VREPRINT},
      {13 /*VDISCARD*/, VDISCARD},{14 /*VWERASE*/, VWERASE},
      {15 /*VLNEXT*/, VLNEXT},     {16 /*VEOL2*/, VEOL2},
  };
  for (size_t i = 0; i < sizeof(cc) / sizeof(cc[0]); i++)
    m->c_cc[cc[i].mac] = l->c_cc[cc[i].lin];
}
static void mac2lin_termios(const struct termios *m, struct linux_termios *l) {
  memset(l, 0, sizeof(*l));
  l->c_iflag = 0;
  MAP_BIT(m->c_iflag, l->c_iflag, IGNBRK, LIN_IGNBRK);
  MAP_BIT(m->c_iflag, l->c_iflag, BRKINT, LIN_BRKINT);
  MAP_BIT(m->c_iflag, l->c_iflag, IGNPAR, LIN_IGNPAR);
  MAP_BIT(m->c_iflag, l->c_iflag, PARMRK, LIN_PARMRK);
  MAP_BIT(m->c_iflag, l->c_iflag, INPCK, LIN_INPCK);
  MAP_BIT(m->c_iflag, l->c_iflag, ISTRIP, LIN_ISTRIP);
  MAP_BIT(m->c_iflag, l->c_iflag, INLCR, LIN_INLCR);
  MAP_BIT(m->c_iflag, l->c_iflag, IGNCR, LIN_IGNCR);
  MAP_BIT(m->c_iflag, l->c_iflag, ICRNL, LIN_ICRNL);
  MAP_BIT(m->c_iflag, l->c_iflag, IXON, LIN_IXON);
  MAP_BIT(m->c_iflag, l->c_iflag, IXANY, LIN_IXANY);
  MAP_BIT(m->c_iflag, l->c_iflag, IXOFF, LIN_IXOFF);
  MAP_BIT(m->c_iflag, l->c_iflag, IMAXBEL, LIN_IMAXBEL);
  MAP_BIT(m->c_iflag, l->c_iflag, IUTF8, LIN_IUTF8);
  l->c_oflag = 0;
  MAP_BIT(m->c_oflag, l->c_oflag, OPOST, LIN_OPOST);
  MAP_BIT(m->c_oflag, l->c_oflag, ONLCR, LIN_ONLCR);
  MAP_BIT(m->c_oflag, l->c_oflag, OCRNL, LIN_OCRNL);
  MAP_BIT(m->c_oflag, l->c_oflag, ONOCR, LIN_ONOCR);
  MAP_BIT(m->c_oflag, l->c_oflag, ONLRET, LIN_ONLRET);
  MAP_BIT(m->c_oflag, l->c_oflag, OFILL, LIN_OFILL);
  MAP_BIT(m->c_oflag, l->c_oflag, OFDEL, LIN_OFDEL);
  l->c_cflag = LIN_B38400;
  if ((m->c_cflag & CSIZE) == CS6) l->c_cflag |= LIN_CS6;
  else if ((m->c_cflag & CSIZE) == CS7) l->c_cflag |= LIN_CS7;
  else l->c_cflag |= LIN_CSIZE;
  MAP_BIT(m->c_cflag, l->c_cflag, CSTOPB, LIN_CSTOPB);
  MAP_BIT(m->c_cflag, l->c_cflag, CREAD, LIN_CREAD);
  MAP_BIT(m->c_cflag, l->c_cflag, PARENB, LIN_PARENB);
  MAP_BIT(m->c_cflag, l->c_cflag, PARODD, LIN_PARODD);
  MAP_BIT(m->c_cflag, l->c_cflag, HUPCL, LIN_HUPCL);
  MAP_BIT(m->c_cflag, l->c_cflag, CLOCAL, LIN_CLOCAL);
  l->c_lflag = 0;
  MAP_BIT(m->c_lflag, l->c_lflag, ISIG, LIN_ISIG);
  MAP_BIT(m->c_lflag, l->c_lflag, ICANON, LIN_ICANON);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHO, LIN_ECHO);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHOE, LIN_ECHOE);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHOK, LIN_ECHOK);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHONL, LIN_ECHONL);
  MAP_BIT(m->c_lflag, l->c_lflag, NOFLSH, LIN_NOFLSH);
  MAP_BIT(m->c_lflag, l->c_lflag, TOSTOP, LIN_TOSTOP);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHOCTL, LIN_ECHOCTL);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHOPRT, LIN_ECHOPRT);
  MAP_BIT(m->c_lflag, l->c_lflag, ECHOKE, LIN_ECHOKE);
  MAP_BIT(m->c_lflag, l->c_lflag, FLUSHO, LIN_FLUSHO);
  MAP_BIT(m->c_lflag, l->c_lflag, PENDIN, LIN_PENDIN);
  MAP_BIT(m->c_lflag, l->c_lflag, IEXTEN, LIN_IEXTEN);
  static const struct { int lin, mac; } cc[] = {
      {0 /*VINTR*/, VINTR},       {1 /*VQUIT*/, VQUIT},
      {2 /*VERASE*/, VERASE},     {3 /*VKILL*/, VKILL},
      {4 /*VEOF*/, VEOF},         {5 /*VTIME*/, VTIME},
      {6 /*VMIN*/, VMIN},         {8 /*VSTART*/, VSTART},
      {9 /*VSTOP*/, VSTOP},       {10 /*VSUSP*/, VSUSP},
      {11 /*VEOL*/, VEOL},        {12 /*VREPRINT*/, VREPRINT},
      {13 /*VDISCARD*/, VDISCARD},{14 /*VWERASE*/, VWERASE},
      {15 /*VLNEXT*/, VLNEXT},     {16 /*VEOL2*/, VEOL2},
  };
  for (size_t i = 0; i < sizeof(cc) / sizeof(cc[0]); i++)
    l->c_cc[cc[i].lin] = m->c_cc[cc[i].mac];
}

long hook_ioctl(int fd, unsigned long req, unsigned long arg) {
  unsigned long r;
  struct termios mt;
  struct linux_termios *lt = (struct linux_termios *)arg;
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long out;
  switch (req) {
  case 0x5413: r = TIOCGWINSZ; break;
  case 0x5414: r = TIOCSWINSZ; break;
  case 0x5401: /* TCGETS */
    out = ioctl(fd, TIOCGETA, &mt);
    if (out == 0) mac2lin_termios(&mt, lt);
      return RET(out);
  case 0x5402: /* TCSETS */
    lin2mac_termios(lt, &mt);
    out = ioctl(fd, TIOCSETA, &mt);
      return RET(out);
  case 0x540B: r = TIOCSETAF; break;
  case 0x540F: r = TIOCGPGRP; break; /* TCGETPGRP */
  case 0x8942: {                    /* SIOCGIFHWADDR (Linux) */
    struct ifaddrs *ifap = NULL;
    char name[IFNAMSIZ + 1];
    memcpy(name, (void *)arg, IFNAMSIZ);
    name[IFNAMSIZ] = 0;
    unsigned char mac[6] = {0};
    unsigned short hwtype = 1; /* ARPHRD_ETHER */
    if (getifaddrs(&ifap) == 0) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (strcmp(i->ifa_name, name) || !i->ifa_addr ||
            i->ifa_addr->sa_family != AF_LINK)
          continue;
        struct sockaddr_dl *dl = (struct sockaddr_dl *)i->ifa_addr;
        if (dl->sdl_type == 6 /* IFT_LOOP */) hwtype = 772;
        if (dl->sdl_alen >= 6)
          memcpy(mac, LLADDR(dl), 6);
        break;
      }
      freeifaddrs(ifap);
    }
    unsigned char *out = (unsigned char *)arg;
    *(unsigned short *)(out + 16) = hwtype;
    memcpy(out + 18, mac, 6);
      return 0;
  }
  case 0x5410: r = TIOCSPGRP; break; /* TCSETPGRP */
  case 0x540E: r = TIOCSCTTY; break;  /* TIOCSCTTY */
  case 0x541B: r = FIONREAD; break;
  default: r = req; break;
  }
  out = RET(ioctl(fd, r, (void *)arg));
  if (out == -1 && req == 0x5413 && arg) {
    struct winsize *ws = (struct winsize *)arg;
    ws->ws_row = 24; ws->ws_col = 80;
    ws->ws_xpixel = ws->ws_ypixel = 0;
    out = 0;
  }
  if (elf_debug()) fprintf(stderr, "[DBG] ioctl(%d,%#lx) -> %ld\n", fd, req, out);
  return out;
}
long hook_faccessat(int dirfd, const char *path, int mode, int flags) {
  int mflags = 0;
  char mapped[EOM_PATH_CAP];
  if (flags & LINUX_AT_SYMLINK_NOFOLLOW) mflags |= AT_SYMLINK_NOFOLLOW;
  if (flags & LINUX_AT_EACCESS) mflags |= AT_EACCESS;
  path = map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(faccessat(mac_dirfd(dirfd), path, mode, mflags));
}
long hook_chdir(const char *path) {
  char mapped[EOM_PATH_CAP];
  const char *host = map_guest_path(path, mapped, sizeof(mapped));
  return host ? RET(chdir(host)) : RET(-1);
}
long hook_chroot(const char *path) {
  char mapped[EOM_PATH_CAP];
  char real[PATH_MAX];
  if (eom_bind_count()) return fail(16); /* do not silently remap existing binds */
  const char *p = map_guest_path(path, mapped, sizeof(mapped));
  if (!p) return RET(-1);
  if (!realpath(p, real)) return fail(2); /* ENOENT */
  struct stat st;
  if (stat(real, &st) < 0) return fail(2);
  if (!S_ISDIR(st.st_mode)) return fail(20); /* ENOTDIR */
  /* Emulacao: nao mudamos a raiz do processo host, so a traducao de
   * caminhos do convidado. */
  g_chroot_dir = strdup(real);
  return 0;
}
long hook_fchdir(int fd) { return RET(fchdir(fd)); }
long hook_lseek(int fd, long offset, int whence) {
  if (fd >= LFS_FD_BASE) return lfs_lseek(fd, offset, whence);
  long r = RET(lseek(fd, offset, whence));
  if (elf_debug())
    fprintf(stderr, "[DBG] lseek(%d,%ld,%d) -> %ld\n", fd, offset, whence, r);
  return r;
}
long hook_readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz) {
  char mapped[EOM_PATH_CAP];
  if (!path) return fail(14);
  long v = lfs_readlink(path, buf, bufsiz);
  if (v >= 0) return v;
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(readlinkat(mac_dirfd(dirfd), path, buf, bufsiz));
}
long hook_getcwd(char *buf, size_t size) {
  if (!buf) return fail(14);
  char host[EOM_PATH_CAP];
  if (!getcwd(host, sizeof(host))) return RET(-1);
  if (eom_path_reverse(g_chroot_dir, g_proc_root, host, buf, size)) return RET(-1);
  return strlen(buf) + 1;
}
long hook_mkdirat(int dirfd, const char *path, int mode) {
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(mkdirat(mac_dirfd(dirfd), path, (mode_t)mode));
}
long hook_unlinkat(int dirfd, const char *path, int flags) {
  int mflags = (flags & LINUX_AT_REMOVEDIR) ? AT_REMOVEDIR : 0;
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(unlinkat(mac_dirfd(dirfd), path, mflags));
}
long hook_renameat(int olddir, const char *oldpath, int newdir,
                   const char *newpath) {
  char m1[EOM_PATH_CAP], m2[EOM_PATH_CAP];
  oldpath = map_guest_path_at(olddir, oldpath, 0, m1, sizeof(m1));
  if (!oldpath) return RET(-1);
  newpath = map_guest_path_at(newdir, newpath, 0, m2, sizeof(m2));
  if (!newpath) return RET(-1);
  return RET(renameat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath));
}
long hook_symlinkat(const char *target, int dirfd, const char *linkpath) {
  char mapped[EOM_PATH_CAP];
  linkpath = map_guest_path_at(dirfd, linkpath, 0, mapped, sizeof(mapped));
  if (!linkpath) return RET(-1);
  return RET(symlinkat(target, mac_dirfd(dirfd), linkpath));
}
long hook_linkat(int olddir, const char *oldpath, int newdir,
                 const char *newpath, int flags) {
  char m1[EOM_PATH_CAP], m2[EOM_PATH_CAP];
  oldpath = map_guest_path_at(olddir, oldpath, !!(flags & 0x400), m1, sizeof(m1));
  if (!oldpath) return RET(-1);
  newpath = map_guest_path_at(newdir, newpath, 0, m2, sizeof(m2));
  if (!newpath) return RET(-1);
  return RET(linkat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath,
                    flags));
}
long hook_fchmod(int fd, int mode) { return RET(fchmod(fd, (mode_t)mode)); }
long hook_fchmodat(int dirfd, const char *path, int mode, int flags) {
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path) return RET(-1);
  return RET(fchmodat(mac_dirfd(dirfd), path, (mode_t)mode, flags));
}
long hook_fchown(int fd, int uid, int gid) {
  (void)fd; (void)uid; (void)gid;
  return 0;
}
long hook_fchownat(int dirfd, const char *path, int uid, int gid, int flags) {
  (void)dirfd; (void)path; (void)uid; (void)gid; (void)flags;
  return 0; /* emulado: o convidado corre como root */
}
struct linux_statfs {
  unsigned long f_type, f_bsize;
  unsigned long f_blocks, f_bfree, f_bavail;
  unsigned long f_files, f_ffree;
  int f_fsid[2];
  unsigned long f_namelen, f_frsize, f_flags, f_spare[4];
};
static void fill_statfs(struct linux_statfs *ls, const struct statfs *ms) {
  memset(ls, 0, sizeof(*ls));
  ls->f_bsize = ms->f_bsize;
  ls->f_blocks = ms->f_blocks;
  ls->f_bfree = ms->f_bfree;
  ls->f_bavail = ms->f_bavail;
  ls->f_files = ms->f_files;
  ls->f_ffree = ms->f_ffree;
  ls->f_namelen = 1024;
  ls->f_frsize = ms->f_bsize;
}
long hook_statfs(const char *path, struct linux_statfs *buf) {
  char mapped[EOM_PATH_CAP];
  if (!path) return fail(14);
  if (lfs_statfs(path, buf) == 0) return 0;
  path = map_guest_path(path, mapped, sizeof(mapped));
  if (!path) return RET(-1);
  struct statfs st;
  long r = RET(statfs(path, &st));
  if (r == -1) return r;
  fill_statfs(buf, &st);
  return 0;
}
long hook_fstatfs(int fd, struct linux_statfs *buf) {
  struct statfs st;
  long r = RET(fstatfs(fd, &st));
  if (r == -1) return r;
  fill_statfs(buf, &st);
  return 0;
}
long hook_utimensat(int dirfd, const char *path, const struct timespec *ts,
                    int flags) {
  char mapped[EOM_PATH_CAP];
  const char *p = path ? map_guest_path_at(dirfd, path, !(flags & 0x100), mapped, sizeof(mapped)) : NULL;
  if (path && !p) return RET(-1);
  /* O Darwin nao aceita path NULL em utimensat: usa futimens. */
  long r = p ? RET(utimensat(mac_dirfd(dirfd), p, ts, flags))
             : RET(futimens(dirfd, ts));
  if (elf_debug())
    fprintf(stderr, "[DBG] utimensat(%d,'%s',%p%s%s, %d) -> %ld\n", dirfd, p,
            (const void *)ts,
            ts ? " [" : "", ts ? "times]" : "", flags, r);
  return r;
}
long hook_sync(void) { sync(); return 0; }
long hook_fsync(int fd) { return RET(fsync(fd)); }
long hook_fdatasync(int fd) { return RET(fsync(fd)); }

/* ------------------- stat translation ------------------- */
/* musl aarch64 (arch/generic/bits/stat.h): uid_t/gid_t têm 4 bytes */
struct linux_stat {
  unsigned long st_dev;     /*  0 */
  unsigned long st_ino;     /*  8 */
  unsigned int st_mode;     /* 16 */
  unsigned int st_nlink;    /* 20 */
  unsigned int st_uid;      /* 24 */
  unsigned int st_gid;      /* 28 */
  unsigned long st_rdev;    /* 32 */
  unsigned long __pad;      /* 40 */
  long st_size;             /* 48 */
  int st_blksize;           /* 56 */
  int __pad2;               /* 60 */
  long st_blocks;           /* 64 */
  long atime;               /* 72 */
  unsigned long atime_nsec; /* 80 */
  long mtime;               /* 88 */
  unsigned long mtime_nsec; /* 96 */
  long ctime;               /*104 */
  unsigned long ctime_nsec; /*112 */
  unsigned int reserved[2]; /*120 */
};

static void fill_linux_stat(struct linux_stat *ls, const struct stat *ms) {
  memset(ls, 0, sizeof(*ls));
  ls->st_dev = (unsigned long)ms->st_dev;
  ls->st_ino = (unsigned long)ms->st_ino;
  ls->st_mode = (unsigned int)ms->st_mode;
  ls->st_nlink = (unsigned int)ms->st_nlink;
  ls->st_uid = ms->st_uid;
  ls->st_gid = ms->st_gid;
  ls->st_rdev = (unsigned long)ms->st_rdev;
  ls->st_size = (long)ms->st_size;
  ls->st_blksize = (int)ms->st_blksize;
  ls->st_blocks = (long)ms->st_blocks;
  ls->atime = (long)ms->st_atimespec.tv_sec;
  ls->atime_nsec = (unsigned long)ms->st_atimespec.tv_nsec;
  ls->mtime = (long)ms->st_mtimespec.tv_sec;
  ls->mtime_nsec = (unsigned long)ms->st_mtimespec.tv_nsec;
  ls->ctime = (long)ms->st_ctimespec.tv_sec;
  ls->ctime_nsec = (unsigned long)ms->st_ctimespec.tv_nsec;
}

long hook_fstat(int fd, struct linux_stat *buf) {
  struct stat st;
  long r = RET(fstat(fd, &st));
  if (elf_debug())
    fprintf(stderr, "[DBG] fstat(%d) size=%lld -> %p\n", fd,
            (long long)st.st_size, buf);
  if (r == -1) return r;
  fill_linux_stat(buf, &st);
  return 0;
}
long hook_newfstatat(int dirfd, const char *path, struct linux_stat *buf,
                     int flags) {
  char mapped[EOM_PATH_CAP];
  if (!path) return fail(14);
  if (lfs_stat(path, (linux_stat_t *)buf) == 0) return 0;
  path = map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path) return RET(-1);
  struct stat st;
  int mflags = (flags & LINUX_AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0;
  long r;
  if ((flags & 0x1000) && path && !path[0]) {
    /* AT_EMPTY_PATH: stat do proprio fd (o Darwin nao tem esta flag) */
    r = RET(fstat(dirfd, &st));
  } else {
    r = RET(fstatat(mac_dirfd(dirfd), path, &st, mflags));
  }
  if (elf_debug()) {
    fprintf(stderr, "[DBG] fstatat('%s') r=%ld words:", path, r);
    uint64_t *w = (uint64_t *)buf;
    for (int k = 0; k < 4; k++)
      fprintf(stderr, " %llx", (unsigned long long)w[k]);
    fprintf(stderr, "\n");
  }
  if (r < 0) return r;
  fill_linux_stat(buf, &st);
  if (elf_debug()) {
    fprintf(stderr, "[DBG] filled st_size=%ld words:",
            ((struct linux_stat *)buf)->st_size);
    uint64_t *w = (uint64_t *)buf;
    for (int k = 0; k < 16; k++) fprintf(stderr, " %llx", (unsigned long long)w[k]);
    fprintf(stderr, "\n");
  }
  return 0;
}
/* struct statx do Linux (uapi/linux/stat.h) */
struct linux_statx_ts {
  int64_t tv_sec;
  uint32_t tv_nsec;
  int32_t pad;
};
struct linux_statx {
  uint32_t mask, blksize;
  uint64_t attributes;
  uint32_t nlink, uid, gid;
  uint16_t mode, spare0;
  uint64_t ino, size, blocks, attributes_mask;
  struct linux_statx_ts atime, btime, ctime, mtime;
  uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
  uint64_t mnt_id;
  uint32_t dio_mem_align, dio_offset_align;
  uint64_t spare3[12];
};
#define STATX_BASIC_STATS 0x7ff

long hook_statx(int dirfd, const char *path, int flags, unsigned int mask,
                void *buf) {
  (void)mask;
  struct linux_stat ls;
  long r = hook_newfstatat(dirfd, path, &ls, flags);
  if (r < 0) return r;
  struct linux_statx *sx = (struct linux_statx *)buf;
  memset(sx, 0, sizeof(*sx));
  uint64_t dev = (uint64_t)ls.st_dev;
  sx->mask = STATX_BASIC_STATS;
  sx->blksize = (uint32_t)ls.st_blksize;
  sx->nlink = (uint32_t)ls.st_nlink;
  sx->uid = ls.st_uid;
  sx->gid = ls.st_gid;
  sx->mode = (uint16_t)ls.st_mode;
  sx->ino = (uint64_t)ls.st_ino;
  sx->size = (uint64_t)ls.st_size;
  sx->blocks = (uint64_t)ls.st_blocks;
  sx->atime.tv_sec = ls.atime;
  sx->atime.tv_nsec = (uint32_t)ls.atime_nsec;
  sx->mtime.tv_sec = ls.mtime;
  sx->mtime.tv_nsec = (uint32_t)ls.mtime_nsec;
  sx->ctime.tv_sec = ls.ctime;
  sx->ctime.tv_nsec = (uint32_t)ls.ctime_nsec;
  sx->dev_major = (uint32_t)((dev >> 8) & 0xfff);
  sx->dev_minor = (uint32_t)((dev & 0xff) | ((dev >> 12) & 0xffffff00));
  return 0;
}

/* ------------------- getdents64 ------------------- */
struct linux_dirent64 {
  uint64_t d_ino;
  int64_t d_off;
  unsigned short d_reclen;
  unsigned char d_type;
  char d_name[];
};

static long impl_getdents64(int fd, void *buf, size_t count);

long hook_getdents64(int fd, void *buf, size_t count) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = impl_getdents64(fd, buf, count);
  return r;
}

/* DIR* persistente por fd: o getdents64 do Linux é iterativo e a posição
 * tem de avançar entre chamadas (fdopendir() faz rewind se aberto de novo). */
long impl_getdents64(int fd, void *buf, size_t count) {
  if (fd < 0 || fd >= MAX_DIRFDS) return fail(9); /* EBADF */
  DIR *dir = g_dirs[fd];
  if (!dir) {
    int dupfd = dup(fd);
    if (dupfd == -1) return RET(dupfd);
    dir = fdopendir(dupfd);
    if (!dir) { int e = errno; close(dupfd); return -to_linux_errno(e); }
    g_dirs[fd] = dir;
  }

  size_t used = 0;
  char *out = (char *)buf;
  struct dirent *de;
  while ((de = readdir(dir)) != NULL) {
    size_t namelen = strlen(de->d_name);
    size_t reclen =
        (offsetof(struct linux_dirent64, d_name) + namelen + 1 + 7) & ~7UL;
    if (used + reclen > count) break;
    struct linux_dirent64 *ld = (struct linux_dirent64 *)(out + used);
    ld->d_ino = de->d_ino;
    ld->d_off = ++g_dir_off;
    ld->d_reclen = (unsigned short)reclen;
    ld->d_type = de->d_type;
    memcpy(ld->d_name, de->d_name, namelen + 1);
    if (elf_debug())
      fprintf(stderr, "[DBG] dent '%s' type=%d off=%lld reclen=%u used=%zu/%zu\n",
              de->d_name, de->d_type, (long long)ld->d_off, ld->d_reclen, used,
              count);
    used += reclen;
  }
  return (long)used;
}

/* ============================================================
 *  Memory / misc
 * ============================================================ */
static int elf_debug(void) {
  static int v = -1;
  if (v < 0) v = getenv("ELFONMAC_DEBUG") != NULL;
  return v;
}

/* Destructive VM operations may touch only registered guest memory. */
long hook_munmap_g(void *addr, size_t len) {
  return RET(eom_vm_unmap(addr, len));
}
long hook_mprotect_g(void *addr, size_t len, int prot) {
  return RET(eom_vm_protect(addr, len, prot));
}

void *hook_brk_g(void *addr) {
  if (elf_debug())
    fprintf(stderr, "[DBG] brk(%p) cur=%p\n", addr, guest_brk_cur);
  if (getenv("ELFONMAC_NOBRK"))
    return (void *)-12;
  if (!addr)
    return guest_brk_cur;
  uintptr_t p = (uintptr_t)addr;
  uintptr_t b = (uintptr_t)guest_heap_base;
  if (!b || p < b || p - b > guest_heap_size)
    return guest_brk_cur; /* Linux returns the previous break on failure */
  /* O kernel Linux da paginas zeradas quando o brk cresce (mesmo depois de
   * ter encolhido). Sem isto o malloc do convidado ve lixo antigo. */
  if (p > (uintptr_t)guest_brk_cur)
    memset(guest_brk_cur, 0, p - (uintptr_t)guest_brk_cur);
  guest_brk_cur = (void *)p;
  return guest_brk_cur;
}

void *hook_mmap2(void *addr, size_t len, int prot, int flags, int fd,
                 off_t off) {
  if (getenv("EOM_DEBUG_MMAP"))
    fprintf(stderr, "[MMAP] call addr=%p len=%#zx prot=%x flags=%x fd=%d off=%#llx\n",
            addr, len, prot, flags, fd, (unsigned long long)off);
  int noreplace = !!(flags & 0x100000);
  if (fd >= 0 && fd == eom_session_fd()) return (void *)(long)-9;
  if (!len || off < 0 || (uint64_t)off > INT64_MAX - len ||
      len > EOM_VM_MAX_IMAGE * 2)
    return (void *)(long)-22;
  if ((flags & 3) != 1 && (flags & 3) != 2)
    return (void *)(long)-22;
  int mf = 0;
  if (flags & 0x01) mf |= MAP_SHARED;
  if (flags & 0x02) mf |= MAP_PRIVATE;
  int fixed = (flags & 0x10) != 0;
  if (fixed) mf |= MAP_FIXED;
  /* MAP_ANONYMOUS do Linux e 0x20; no Darwin 0x20 e MAP_RENAME e o
   * anonimo e MAP_ANON (0x1000). MAP_DENYWRITE(0x800) e
   * MAP_EXECUTABLE(0x1000) do Linux colidem com MAP_JIT/MAP_ANON do
   * Darwin: so traduzimos o que tem significado equivalente. */
  int linux_anon = (flags & 0x20) != 0;
  if (linux_anon) mf |= MAP_ANON;
  if (!(mf & (MAP_SHARED | MAP_PRIVATE))) mf |= MAP_PRIVATE;

  /* Linux ignora o endereço sugerido quando MAP_FIXED não foi pedido. */
  if (!fixed && !noreplace) addr = NULL;

  /* The brk image cannot be replaced by guest MAP_FIXED. A legitimate
   * anonymous guard request may only change permissions inside that image. */
  if (fixed && !noreplace && linux_anon && prot == PROT_NONE && addr &&
      guest_heap_base && (uintptr_t)addr >= (uintptr_t)guest_heap_base &&
      (uintptr_t)addr - (uintptr_t)guest_heap_base < guest_heap_size &&
      len <= guest_heap_size - ((uintptr_t)addr - (uintptr_t)guest_heap_base)) {
    return eom_vm_protect(addr, len, PROT_NONE) == 0 ? addr :
           (void *)(long)-to_linux_errno(errno);
  }

  /* macOS (arm64) recusa mapear ficheiros ELF do convidado como
   * executaveis: nao tem assinatura de codigo Mach-O. Mapeamos anonimo
   * RW, copiamos o conteudo e mudamos a protecao (permitido com a
   * entitlement allow-unsigned-executable-memory). O codigo resultante
   * e depois patcheado pelo JIT. */
  if ((prot & PROT_EXEC) && fd >= 0 && !(mf & MAP_ANON)) {
    int af = (mf & ~MAP_SHARED) | MAP_PRIVATE | MAP_ANON;
    void *r = eom_vm_map(addr, len, PROT_READ | PROT_WRITE, af, -1, 0, noreplace);
    if (r != MAP_FAILED) {
      /* Loop: a single pread may return short (signal/EOF tail), which
       * would silently zero the tail of large segments (mode tables,
       * list sentinels in .data/.rodata). */
      size_t done = 0;
      while (done < len) {
        ssize_t n = pread(fd, (uint8_t *)r + done, len - done, off + done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
          int saved = errno;
          eom_vm_unmap(r, len);
          return (void *)(long)-to_linux_errno(saved);
        }
        if (!n) break;
        done += (size_t)n;
      }
      /* patch dos svc do modulo carregado (libc, ld.so, ...) enquanto
       * a pagina ainda e gravavel */
      Elf64_Ehdr ieh;
      if (pread(fd, &ieh, sizeof(ieh), 0) == sizeof(ieh) &&
          memcmp(ieh.e_ident, ELFMAG, SELFMAG) == 0) {
        /* so codigo real: secoes SHF_EXECINSTR do modulo */
        arch_reset_exec_ranges();
        if (ieh.e_shoff && ieh.e_shentsize == sizeof(Elf64_Shdr)) {
          for (int i = 0; i < ieh.e_shnum; i++) {
            Elf64_Shdr ish;
            if (pread(fd, &ish, sizeof(ish),
                      ieh.e_shoff + (off_t)i * sizeof(ish)) != sizeof(ish))
              break;
            if (ish.sh_flags & SHF_EXECINSTR)
              arch_add_exec_range(ish.sh_addr, ish.sh_size);
          }
        }
        Elf64_Phdr iph;
        for (int i = 0; i < ieh.e_phnum; i++) {
          if (pread(fd, &iph, sizeof(iph),
                    ieh.e_phoff + (off_t)i * sizeof(iph)) != sizeof(iph))
            break;
          if (iph.p_type != PT_LOAD || !(iph.p_flags & PF_X))
            continue;
          if ((iph.p_offset & ~0xfffULL) == (uint64_t)off) {
            arch_patch_module(r, iph.p_vaddr & ~0xfffULL, len);
            break;
          }
        }
        arch_reset_exec_ranges();
      }
      if (eom_vm_protect(r, len, prot)) {
        int saved = errno;
        eom_vm_unmap(r, len);
        return (void *)(long)-to_linux_errno(saved);
      }
      {
        char mpath[1024];
        if (fcntl(fd, F_GETPATH, mpath) < 0)
          snprintf(mpath, sizeof(mpath), "lib@%p", r);
        const char *nm = strrchr(mpath, '/');
        eom_add_module((uintptr_t)r, len, nm ? nm + 1 : mpath);
      }
      if (r == MAP_FAILED && getenv("EOM_DEBUG_MMAP")) {
        char mp[1024] = "?";
        fcntl(fd, F_GETPATH, mp, sizeof(mp));
        fprintf(stderr, "[MMAP] exec-copy FAIL %s fd=%d addr=%p len=%#zx off=%#llx errno=%d\n",
                mp, fd, addr, len, (unsigned long long)off, errno);
      }
      if (elf_debug() || getenv("EOM_DEBUG_MMAP")) {
        char mp[1024] = "?";
        fcntl(fd, F_GETPATH, mp, sizeof(mp));
        fprintf(stderr, "[MMAP] exec-copy %s fd=%d addr=%p len=%#zx off=%#llx prot=%x flags=%x -> %p\n",
                mp, fd, addr, len, (unsigned long long)off, prot, flags, r);
      }
    }
    return r == MAP_FAILED ? (void *)(long)-to_linux_errno(errno) : r;
  }
  /* Reserva de espaco de bibliotecas dinamicas (ld.so: PROT_NONE anon
   * grande): entrega perto da imagem para os branches do JIT alcancarem.
   * O hint do mmap nao e garantido: verificamos a distancia e tentamos
   * varios candidatos. */
  if (g_prefer_low_mmap && prot == PROT_NONE && !noreplace && !(mf & MAP_FIXED) &&
      (mf & MAP_ANON) && len >= 0x10000 && jit_region_external) {
    uintptr_t start = (uintptr_t)jit_region_external +
                      jit_region_external_size + 0x1000000;
    for (int t = 0; t < 24; t++) {
      void *want = (void *)((start + (uintptr_t)t * 0x400000ULL) & ~0xfffffULL);
      void *r = eom_vm_map(want, len, prot, mf & ~MAP_FIXED, -1, 0, 0);
      if (r == MAP_FAILED) continue;
      int64_t d = (int64_t)(uintptr_t)r -
                  (int64_t)(uintptr_t)jit_region_external;
      if (d > -0x6000000 && d < 0x6000000) {
        eom_add_module((uintptr_t)r, len, "lib-reserva");
        if (elf_debug() || getenv("EOM_DEBUG_MMAP"))
          fprintf(stderr, "[MMAP] reserva len=%#zx want=%p -> %p (d=%#llx)\n", len, want, r,
                  (unsigned long long)d);
        return r;
      }
      eom_vm_unmap(r, len);
    }
  }
  void *r = eom_vm_map(addr, len, prot, mf, linux_anon ? -1 : fd, off, noreplace);
  if (getenv("EOM_DEBUG_MMAP") && r == MAP_FAILED)
    fprintf(stderr, "[MMAP] FAIL addr=%p len=%#zx prot=%x flags=%x fd=%d off=%#llx errno=%d\n",
            addr, len, prot, flags, fd, (unsigned long long)off, errno);
  if (getenv("EOM_DEBUG_MMAP") && fd >= 0) {
    char mp[1024] = "?";
    fcntl(fd, F_GETPATH, mp, sizeof(mp));
    fprintf(stderr, "[MMAP] file %s fd=%d addr=%p len=%#zx off=%#llx prot=%x flags=%x -> %p\n",
            mp, fd, addr, len, (unsigned long long)off, prot, flags, r);
  }
  int saved_errno = errno;
  if (r != MAP_FAILED && fd >= 0) {
    char mpath[1024];
    if (fcntl(fd, F_GETPATH, mpath) < 0)
      snprintf(mpath, sizeof(mpath), "file@%p", r);
    const char *nm = strrchr(mpath, '/');
    eom_add_module((uintptr_t)r, len, nm ? nm + 1 : mpath);
  }
  void *res = r == MAP_FAILED ? (void *)(long)-to_linux_errno(saved_errno) : r;
  if (elf_debug() && len > (1ULL << 30))
    fprintf(stderr, "[DBG] HUGE mmap len=%#zx lr=%p\n", len, guest_lr());
  if (elf_debug())
    fprintf(stderr,
            "[DBG] mmap(%p,%#zx,prot=%x,flags=%x,fd=%d,off=%#llx) -> %p errno=%d\n",
            addr, len, prot, flags, fd, (unsigned long long)off, res,
            r == MAP_FAILED ? saved_errno : 0);
  return res;
}
long hook_mremap(void *oldaddr, size_t oldsize, size_t newsize, int flags,
                 void *newaddr) {
  (void)newaddr;
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  if (!oldsize || !newsize || flags & ~1 ||
      oldsize > SIZE_MAX - (page-1) || newsize > SIZE_MAX - (page-1))
    return fail(22);
  size_t old = (oldsize + page-1) & ~(page-1);
  size_t new = (newsize + page-1) & ~(page-1);
  if (!eom_vm_can_read(oldaddr, old)) return fail(14);
  if (new == old) return (long)oldaddr;
  if (new < old) {
    long rc = RET(eom_vm_unmap((char *)oldaddr + new, old-new));
    return rc < 0 ? rc : (long)oldaddr;
  }
  /* Do not copy arbitrary guest pointers to host malloc memory. Growing
   * or moving a mapping requires a complete transactional remap. */
  return fail(38);
}
long hook_madvise(void *addr, size_t len, int advice) {
  return RET(eom_vm_advise(addr, len, advice));
}
long hook_msync(void *addr, size_t len, int flags) {
  return RET(eom_vm_sync(addr, len, flags));
}
long hook_mincore(void *addr, size_t len, unsigned char *vec) {
  return RET(eom_vm_mincore(addr, len, vec));
}

static int linux_resource(int r) {
  switch (r) {
  case 0: return RLIMIT_CPU;
  case 3: return RLIMIT_STACK;
  case 4: return RLIMIT_CORE;
  case 5: return RLIMIT_RSS;
  case 6: return RLIMIT_NPROC;
  case 7: return RLIMIT_NOFILE;
  case 8: return RLIMIT_MEMLOCK;
  case 9: return RLIMIT_AS;
  default: return -1;
  }
}
/* Linux struct rlimit: 2 x 64-bit; macOS: 2 x 64-bit -- same layout */
struct linux_rlimit { uint64_t rlim_cur, rlim_max; };

long hook_prlimit64(int pid, int resource, const struct linux_rlimit *newlim,
                    struct linux_rlimit *oldlim) {
  if (pid != 0 && pid != getpid()) return fail(1);
  int res = linux_resource(resource);
  if (res < 0) return fail(22);
  struct rlimit rl;
  if (newlim) {
    struct rlimit current;
    if (getrlimit(res, &current)) return RET(-1);
    if (newlim->rlim_max > current.rlim_max) return fail(1);
    rl.rlim_cur = newlim->rlim_cur;
    rl.rlim_max = newlim->rlim_max;
    long r = RET(setrlimit(res, &rl));
    if (r != 0) return r;
  }
  if (oldlim) {
    long r = RET(getrlimit(res, &rl));
    if (r != 0) return r;
    oldlim->rlim_cur = rl.rlim_cur;
    oldlim->rlim_max = rl.rlim_max;
  }
  return 0;
}
long hook_getrlimit(int resource, struct linux_rlimit *buf) {
  int res = linux_resource(resource);
  if (res < 0) return fail(22);
  struct rlimit rl;
  long r = RET(getrlimit(res, &rl));
  if (r != 0) return r;
  buf->rlim_cur = rl.rlim_cur;
  buf->rlim_max = rl.rlim_max;
  return 0;
}
long hook_setrlimit(int resource, const struct linux_rlimit *buf) {
  int res = linux_resource(resource);
  if (res < 0) return fail(22);
  if (!buf) return fail(14);
  struct rlimit current;
  if (getrlimit(res, &current)) return RET(-1);
  if (buf->rlim_max > current.rlim_max) return fail(1);
  struct rlimit rl = {buf->rlim_cur, buf->rlim_max};
  return RET(setrlimit(res, &rl));
}

long hook_uname(void *buf) {
  uintptr_t dbg_tp;
  EOM_READ_TP(dbg_tp);
  if (elf_debug())
    fprintf(stderr, "[DBG] uname tp=%#llx\n", (unsigned long long)dbg_tp);
  /* Linux struct utsname: 6 fields x 65 bytes */
  char *p = (char *)buf;
  struct utsname u;
  memset(&u, 0, sizeof(u));
  uname(&u);
  const char *fields[6] = {"Linux", u.nodename, "6.6.0",
                           "#1 SMP ElfOnMac", "aarch64", ""};
  for (int i = 0; i < 6; i++) {
    strncpy(p + i * 65, fields[i], 64);
    p[i * 65 + 64] = '\0';
  }
  EOM_READ_TP(dbg_tp);
  if (elf_debug()) {
    fprintf(stderr, "[DBG] uname end tp=%#llx sys=%s node=%s rel=%s\n",
            (unsigned long long)dbg_tp, (char *)buf, (char *)buf + 65,
            (char *)buf + 130);
  }
  return 0;
}
