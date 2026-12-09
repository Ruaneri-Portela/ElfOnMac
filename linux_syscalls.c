#define _GNU_SOURCE
#include "elfonmac.h"
#include "linuxfs.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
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

static char g_proc_root[128];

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
  snprintf(path, sizeof(path), "%s/1", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "1 (busybox) S 0 1 1 0 -1 4194560 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/cmdline", g_proc_root);
  f = fopen(path, "w");
  if (f) { fprintf(f, "busybox\0"); fclose(f); }
  snprintf(path, sizeof(path), "%s/self", g_proc_root);
  symlink("1", path);
}

static int elf_debug(void);

#define MAX_DIRFDS 256
static DIR *g_dirs[MAX_DIRFDS];
int g_proc_dir_fd = -1;
static uint64_t g_dir_off;
static int g_proc_pos;

extern void *jit_stack_top;
static inline void *guest_lr(void) {
  return *(void **)((char *)jit_stack_top - 0x300 + 496);
}
extern uintptr_t g_host_tp;
static inline uintptr_t enter_host_tls(void) {
  uintptr_t tp;
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
  __asm__ volatile("msr tpidr_el0, %0" ::"r"(g_host_tp) : "memory");
  return tp;
}
static inline void leave_host_tls(uintptr_t tp) {
  __asm__ volatile("msr tpidr_el0, %0" ::"r"(tp) : "memory");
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
  uintptr_t tp = enter_host_tls();
  exit(code);
  leave_host_tls(tp);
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
long hook_gettid(void) { return getpid(); }
long hook_getuid(void) { return 0; }
long hook_geteuid(void) { return 0; }
long hook_getgid(void) { return 0; }
long hook_getegid(void) { return 0; }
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
long hook_sched_getscheduler(int pid) { (void)pid; return 0; /* SCHED_OTHER */ }
long hook_sched_setscheduler(int pid, int policy, void *param) {
  (void)pid; (void)policy; (void)param; return 0;
}
long hook_sched_getparam(int pid, void *param) {
  (void)pid;
  if (param) *(int *)param = 0;
  return 0;
}
long hook_sched_get_priority_max(int policy) { (void)policy; return 0; }
long hook_sched_get_priority_min(int policy) { (void)policy; return 0; }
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
long hook_futex(void *uaddr, int op, int val, void *timeout, void *uaddr2,
                int val3) {
  (void)uaddr; (void)op; (void)val; (void)timeout; (void)uaddr2; (void)val3;
  return 0; /* single-threaded guest */
}
long hook_tgkill(int tgid, int tid, int sig) { return RET(kill(tid, sig)); }
long hook_kill(int pid, int sig) { return RET(kill(pid, sig)); }
long hook_tkill(int tid, int sig) { return RET(kill(tid, sig)); }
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
struct linux_sigaction {
  void *handler;
  unsigned long flags;
  void *restorer;
  unsigned long mask[16]; /* 128 bytes */
};

static uint32_t linux_sigset_to_mac(const unsigned long *lmask) {
  uint32_t m = 0;
  for (int sig = 1; sig <= 32; sig++) {
    if (lmask[(sig - 1) / 64] & (1ULL << ((sig - 1) % 64)))
      m |= (1U << (sig - 1));
  }
  return m;
}

static void mac_sigset_to_linux(uint32_t m, unsigned long *lmask) {
  memset(lmask, 0, 128);
  for (int sig = 1; sig <= 32; sig++)
    if (m & (1U << (sig - 1)))
      lmask[(sig - 1) / 64] |= 1ULL << ((sig - 1) % 64);
}

static int linux_sa_flags_to_mac(unsigned long f) {
  int m = 0;
  if (f & 0x00000001UL) m |= SA_NOCLDSTOP; /* Linux SA_NOCLDSTOP */
  if (f & 0x00000002UL) m |= SA_NOCLDWAIT; /* Linux SA_NOCLDWAIT */
  if (f & 0x00000004UL) m |= SA_SIGINFO;   /* Linux SA_SIGINFO */
  if (f & 0x08000000UL) m |= SA_ONSTACK;   /* Linux SA_ONSTACK */
  if (f & 0x10000000UL) m |= SA_RESTART;   /* Linux SA_RESTART */
  if (f & 0x40000000UL) m |= SA_NODEFER;   /* Linux SA_NODEFER */
  if (f & 0x80000000UL) m |= SA_RESETHAND; /* Linux SA_RESETHAND */
  return m;
}

long hook_rt_sigaction(int sig, const struct linux_sigaction *act,
                       struct linux_sigaction *old, size_t sigsetsize) {
  uintptr_t tp = enter_host_tls();
  (void)sigsetsize;
  struct sigaction sa, oldsa;
  memset(&sa, 0, sizeof(sa));
  memset(&oldsa, 0, sizeof(oldsa));
  if (act) {
    if (act->handler && act->handler != (void *)1)
      sa.sa_handler = (void (*)(int))act->handler;
    sa.sa_mask = linux_sigset_to_mac(act->mask);
    sa.sa_flags = linux_sa_flags_to_mac(act->flags);
  }
  int r = sigaction(sig, act ? &sa : NULL, old ? &oldsa : NULL);
  if (old) {
    old->handler = (void *)oldsa.sa_handler;
    old->flags = 0;
    old->restorer = NULL;
    mac_sigset_to_linux(oldsa.sa_mask, old->mask);
  }
  leave_host_tls(tp);
  return RET(r);
}
long hook_rt_sigprocmask(int how, const unsigned long *set, unsigned long *old,
                         size_t sigsetsize) {
  uintptr_t tp = enter_host_tls();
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
  if (r == -1) return RET(r);
  if (old) {
    uint32_t bits = 0;
    for (int s = 1; s <= 32; s++)
      if (sigismember(&mold, s)) bits |= 1U << (s - 1);
    mac_sigset_to_linux(bits, old);
  }
  leave_host_tls(tp);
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
long hook_gettimeofday(struct timeval *tv, void *tz) {
  return RET(gettimeofday(tv, (struct timezone *)tz));
}
long hook_getrandom(void *buf, size_t len, unsigned int flags) {
  (void)flags;
  uintptr_t tp = enter_host_tls();
  arc4random_buf(buf, len);
  leave_host_tls(tp);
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
  uintptr_t tp = enter_host_tls();
  int st = 0;
  pid_t r = wait4(pid, &st, options, NULL);
  leave_host_tls(tp);
  if (r == -1) return RET(r);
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
  int r = getpriority(which == 1 ? PRIO_PROCESS : which == 2 ? PRIO_PGRP
                                                             : PRIO_USER,
                      who);
  return RET(r);
}
long hook_setpriority(int which, int who, int niceval) {
  return RET(setpriority(which == 1 ? PRIO_PROCESS
                                    : which == 2 ? PRIO_PGRP : PRIO_USER,
                         who, niceval));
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
  (void)mode;
  return RET(ftruncate(fd, (off_t)(off + len)));
}
long hook_mknodat(int dirfd, const char *path, int mode, unsigned dev) {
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
  return RET(poll((struct pollfd *)fds, (nfds_t)nfds, ms));
}
long hook_rt_sigsuspend(const unsigned long *mask, size_t sz) {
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
long hook_rt_sigpending(unsigned long *set, size_t sz) {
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
  if (argv) while (argv[n] && n < 60) n++;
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
  return fail(2);
}
long hook_clone(void) {
  uintptr_t host_tp = enter_host_tls();
  pid_t p = fork();
  if (p == 0) __asm__ volatile("msr tpidr_el0, %0" ::"r"(g_guest_tp) : "memory");
  else leave_host_tls(host_tp);
  return p == -1 ? RET(p) : (long)p;
}
long hook_socket(int domain, int type, int protocol) {
  return RET(socket(domain, type, protocol));
}
long hook_socket_stub(void) { return fail(97); /* EAFNOSUPPORT */ }
long hook_shutdown(int fd, int how) { return RET(shutdown(fd, how)); }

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
  int vfd = lfs_open(path, flags);
  if (vfd >= 0) return vfd;
  /* /proc é suportado por um diretório temporário real: assim o
   * parser de mtab/proc do BusyBox usa stdio normal, sem código especial. */
  if (g_proc_root[0] &&
      (strcmp(path, "/proc") == 0 || strncmp(path, "/proc/", 6) == 0)) {
    char real[512];
    snprintf(real, sizeof(real), "%s%s", g_proc_root, path + 5);
    if (elf_debug()) fprintf(stderr, "[DBG] /proc -> %s\n", real);
    path = real;
  }
  int mflags = linux_to_mac_open_flags(flags);
  long r = RET(openat(mac_dirfd(dirfd), path, mflags, (mode_t)mode));
  if (elf_debug())
    fprintf(stderr, "[DBG] openat(dir=%d,'%s',flags=%x->%x) -> %ld\n", dirfd,
            path, flags, mflags, r);
  return r;
}
long hook_openat(int dirfd, const char *path, int flags, int mode) {
  uintptr_t tp = enter_host_tls();
  long r = impl_openat(dirfd, path, flags, mode);
  leave_host_tls(tp);
  return r;
}
long hook_creat(const char *path, int mode) {
  return RET(creat(path, (mode_t)mode));
}
long hook_read_g(int fd, void *buf, size_t n) {
  if (fd >= LFS_FD_BASE) return lfs_read(fd, buf, n);
  long _r = RET(read(fd, buf, n));
  if (elf_debug()) {
    uintptr_t tp;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    fprintf(stderr, "[DBG] read(%d,%p,%zu) -> %ld tp=%#llx\n", fd, buf, n, _r,
            (unsigned long long)tp);
  }
  return _r;
}
long hook_write_g(int fd, const void *buf, size_t n) {
  return RET(write(fd, buf, n));
}
long hook_close_fd(int fd) {
  if (fd >= LFS_FD_BASE) return lfs_close(fd);
  if (fd >= 0 && fd < MAX_DIRFDS && g_dirs[fd]) {
    closedir(g_dirs[fd]);
    g_dirs[fd] = NULL;
  }
  return RET(close(fd));
}
long hook_pread64(int fd, void *buf, size_t count, long off) {
  return RET(pread(fd, buf, count, (off_t)off));
}
long hook_pwrite64(int fd, const void *buf, size_t count, long off) {
  return RET(pwrite(fd, buf, count, (off_t)off));
}
long hook_readv(int fd, const struct iovec *iov, int iovcnt) {
  return RET(readv(fd, iov, iovcnt));
}
static int g_writev_dbg;
long hook_writev(int fd, const struct iovec *iov, int iovcnt) {
  uintptr_t tp = enter_host_tls();
  long r = RET(writev(fd, iov, iovcnt));
  leave_host_tls(tp);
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
  return RET(preadv(fd, iov, iovcnt, (off_t)off));
}
long hook_pwritev(int fd, const struct iovec *iov, int iovcnt, long off) {
  return RET(pwritev(fd, iov, iovcnt, (off_t)off));
}
long hook_pipe2(int fds[2], int flags) {
  int mflags = 0;
  if (flags & LINUX_O_NONBLOCK) mflags |= O_NONBLOCK;
  if (flags & LINUX_O_CLOEXEC) mflags |= O_CLOEXEC;
  return RET(pipe2(fds, mflags));
}
long hook_dup(int fd) { return RET(dup(fd)); }
long hook_dup3(int oldfd, int newfd, int flags) {
  int r = dup2(oldfd, newfd);
  if (r == -1) return RET(r);
  if (flags & LINUX_O_CLOEXEC) fcntl(newfd, F_SETFD, FD_CLOEXEC);
  return r;
}
long hook_dup2(int oldfd, int newfd) { return RET(dup2(oldfd, newfd)); }
long hook_fcntl_cmd(int fd, int cmd, long arg) {
  int mcmd = cmd;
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
  int r = fcntl(fd, mcmd, arg);
  /* F_GETFL returns macOS flags; translate back to Linux flags */
  long out = (cmd == 3 && r != -1) ? mac_to_linux_open_flags(r) : RET(r);
  if (elf_debug())
    fprintf(stderr, "[DBG] fcntl(%d,%d,%ld) -> %ld\n", fd, cmd, arg, out);
  return out;
}
/* termios: Linux aarch64 tem c_line + 19 cc; macOS tem 20 cc sem c_line. */
struct linux_termios {
  uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
  uint8_t c_line;
  uint8_t c_cc[19];
  uint32_t c_ispeed, c_ospeed;
};
static void lin2mac_termios(const struct linux_termios *l, struct termios *m) {
  memset(m, 0, sizeof(*m));
  m->c_iflag = l->c_iflag; m->c_oflag = l->c_oflag;
  m->c_cflag = l->c_cflag; m->c_lflag = l->c_lflag;
  for (int i = 0; i < 19; i++) m->c_cc[i] = l->c_cc[i];
  m->c_ispeed = l->c_ispeed; m->c_ospeed = l->c_ospeed;
}
static void mac2lin_termios(const struct termios *m, struct linux_termios *l) {
  memset(l, 0, sizeof(*l));
  l->c_iflag = m->c_iflag; l->c_oflag = m->c_oflag;
  l->c_cflag = m->c_cflag; l->c_lflag = m->c_lflag;
  for (int i = 0; i < 19; i++) l->c_cc[i] = m->c_cc[i];
  l->c_ispeed = m->c_ispeed; l->c_ospeed = m->c_ospeed;
}

long hook_ioctl(int fd, unsigned long req, unsigned long arg) {
  unsigned long r;
  struct termios mt;
  struct linux_termios *lt = (struct linux_termios *)arg;
  uintptr_t tp = enter_host_tls();
  long out;
  switch (req) {
  case 0x5413: r = TIOCGWINSZ; break;
  case 0x5414: r = TIOCSWINSZ; break;
  case 0x5401: /* TCGETS */
    out = ioctl(fd, TIOCGETA, &mt);
    if (out == 0) mac2lin_termios(&mt, lt);
    leave_host_tls(tp);
    return RET(out);
  case 0x5402: /* TCSETS */
    lin2mac_termios(lt, &mt);
    out = ioctl(fd, TIOCSETA, &mt);
    leave_host_tls(tp);
    return RET(out);
  case 0x540B: r = TIOCSETAF; break;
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
  leave_host_tls(tp);
  if (elf_debug()) fprintf(stderr, "[DBG] ioctl(%d,%#lx) -> %ld\n", fd, req, out);
  return out;
}
long hook_faccessat(int dirfd, const char *path, int mode, int flags) {
  int mflags = 0;
  if (flags & LINUX_AT_SYMLINK_NOFOLLOW) mflags |= AT_SYMLINK_NOFOLLOW;
  if (flags & LINUX_AT_EACCESS) mflags |= AT_EACCESS;
  return RET(faccessat(mac_dirfd(dirfd), path, mode, mflags));
}
long hook_chdir(const char *path) { return RET(chdir(path)); }
long hook_fchdir(int fd) { return RET(fchdir(fd)); }
long hook_lseek(int fd, long offset, int whence) {
  if (fd >= LFS_FD_BASE) return lfs_lseek(fd, offset, whence);
  long r = RET(lseek(fd, offset, whence));
  if (elf_debug())
    fprintf(stderr, "[DBG] lseek(%d,%ld,%d) -> %ld\n", fd, offset, whence, r);
  return r;
}
long hook_readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz) {
  if (lfs_readlink(path, buf, bufsiz) >= 0) return 0;
  return RET(readlinkat(mac_dirfd(dirfd), path, buf, bufsiz));
}
long hook_getcwd(char *buf, size_t size) { return RET(getcwd(buf, size)); }
long hook_mkdirat(int dirfd, const char *path, int mode) {
  return RET(mkdirat(mac_dirfd(dirfd), path, (mode_t)mode));
}
long hook_unlinkat(int dirfd, const char *path, int flags) {
  int mflags = (flags & LINUX_AT_REMOVEDIR) ? AT_REMOVEDIR : 0;
  return RET(unlinkat(mac_dirfd(dirfd), path, mflags));
}
long hook_renameat(int olddir, const char *oldpath, int newdir,
                   const char *newpath) {
  return RET(renameat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath));
}
long hook_symlinkat(const char *target, int dirfd, const char *linkpath) {
  return RET(symlinkat(target, mac_dirfd(dirfd), linkpath));
}
long hook_linkat(int olddir, const char *oldpath, int newdir,
                 const char *newpath, int flags) {
  return RET(linkat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath,
                    flags));
}
long hook_fchmod(int fd, int mode) { return RET(fchmod(fd, (mode_t)mode)); }
long hook_fchmodat(int dirfd, const char *path, int mode, int flags) {
  return RET(fchmodat(mac_dirfd(dirfd), path, (mode_t)mode, flags));
}
long hook_fchown(int fd, int uid, int gid) {
  (void)fd; (void)uid; (void)gid;
  return 0;
}
long hook_fchownat(int dirfd, const char *path, int uid, int gid, int flags) {
  /* O convidado vê uid/gid 0; no macOS esses valores não são permitidos.
   * Traduzimos 0 para o utilizador real e chamamos fchownat() de verdade. */
  uid_t hu = uid == 0 ? getuid() : (uid_t)uid;
  gid_t hg = gid == 0 ? getgid() : (gid_t)gid;
  long r = RET(fchownat(mac_dirfd(dirfd), path, hu, hg, flags));
  if (elf_debug())
    fprintf(stderr, "[DBG] fchownat(dir=%d,'%s',%d,%d,%d) -> %ld\n", dirfd, path,
            uid, gid, flags, r);
  return r;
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
  if (lfs_statfs(path, buf) == 0) return 0;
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
  return RET(utimensat(mac_dirfd(dirfd), path, ts, flags));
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
  if (lfs_stat(path, (linux_stat_t *)buf) == 0) return 0;
  struct stat st;
  int mflags = (flags & LINUX_AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0;
  long r = RET(fstatat(mac_dirfd(dirfd), path, &st, mflags));
  if (elf_debug()) {
    fprintf(stderr, "[DBG] fstatat('%s') r=%ld words:", path, r);
    uint64_t *w = (uint64_t *)buf;
    for (int k = 0; k < 4; k++)
      fprintf(stderr, " %llx", (unsigned long long)w[k]);
    fprintf(stderr, "\n");
  }
  if (r < 0) {
    /* BusyBox cp compara st_ino mesmo quando o fstatat falha: damos um
     * inode sintético estável por caminho para não confundir ficheiros
     * inexistentes com o mesmo ficheiro. */
    memset(buf, 0, sizeof(struct linux_stat));
    uint64_t h = 1469598103934665603ULL;
    for (const char *c = path; *c; c++) {
      h ^= (unsigned char)*c;
      h *= 1099511628211ULL;
    }
    ((struct linux_stat *)buf)->st_ino = h & 0x7fffffffffffffffULL;
    return 0;
  }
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
long hook_statx(int dirfd, const char *path, int flags, unsigned int mask,
                void *buf) {
  (void)mask;
  struct linux_stat ls;
  long r = hook_newfstatat(dirfd, path, &ls, flags);
  if (r == -1) return r;
  /* statx struct: mask(4) blksize(4) attributes(4) nlink(4) ... too complex;
   * leave zeroed except basic fields for callers that only check success */
  memset(buf, 0, 256);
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
  uintptr_t tp = enter_host_tls();
  long r = impl_getdents64(fd, buf, count);
  leave_host_tls(tp);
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

/* Não desmapear é seguro para um convidado de curta duração e evita
 * problemas com as regras de mprotect/munmap do macOS. */
long hook_munmap_g(void *addr, size_t len) {
  (void)addr; (void)len;
  return 0;
}

long hook_mprotect_g(void *addr, size_t len, int prot) {
  /* macOS não permite mprotect de sub-ranges de um mapeamento anónimo;
   * toda a memória do convidado já é RW+X, então a operação é um no-op. */
  (void)addr; (void)len; (void)prot;
  return 0;
#if 0
  uintptr_t a = (uintptr_t)addr;
  size_t aligned_len = (len + (a & 0xfff) + 0xfff) & ~((size_t)0xfff);
  void *aligned = (void *)(a & ~((uintptr_t)0xfff));
  if (elf_debug())
    fprintf(stderr, "[DBG] mprotect(%p,%#zx,%x) -> %p,%#zx\n", addr, len, prot,
            aligned, aligned_len);
  return RET(mprotect(aligned, aligned_len, prot));
#endif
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
  if (p < b || p > b + guest_heap_size)
    return (void *)-12; /* -ENOMEM */
  guest_brk_cur = (void *)p;
  return guest_brk_cur;
}

void *hook_mmap2(void *addr, size_t len, int prot, int flags, int fd,
                 off_t off) {
  int mf = 0;
  if (flags & 0x01) mf |= MAP_SHARED;
  if (flags & 0x02) mf |= MAP_PRIVATE;
  int fixed = (flags & 0x10) != 0;
  if (fixed) mf |= MAP_FIXED;
  if (flags & 0x20) mf |= MAP_ANON;
  if (!(mf & (MAP_SHARED | MAP_PRIVATE))) mf |= MAP_PRIVATE;

  /* Linux ignora o endereço sugerido quando MAP_FIXED não foi pedido. */
  if (!fixed) addr = NULL;

  /* musl cria páginas de guarda com mmap(PROT_NONE, MAP_FIXED|MAP_ANON)
   * sobre o heap. No macOS isso destrói o mapeamento à volta; no Linux
   * apenas muda a proteção. Emulamos com mprotect quando o endereço já
   * pertence ao nosso heap. */
  if (fixed && fd == -1 && prot == PROT_NONE && addr &&
      (uintptr_t)addr >= (uintptr_t)guest_heap_base &&
      (uintptr_t)addr < (uintptr_t)guest_heap_base + guest_heap_size) {
    /* No macOS, mudar a proteção de uma página de um mapeamento anónimo
     * torna as páginas vizinhas inacessíveis; o convidado só usa esta
     * página como guarda, então apenas devolvemos o endereço. */
    return addr;
  }

  void *r = mmap(addr, len, prot, mf, fd, off);
  void *res = r == MAP_FAILED ? (void *)(long)-to_linux_errno(errno) : r;
  if (elf_debug() && len > (1ULL << 30))
    fprintf(stderr, "[DBG] HUGE mmap len=%#zx lr=%p\n", len, guest_lr());
  if (elf_debug())
    fprintf(stderr, "[DBG] mmap(%p,%#zx,prot=%x,flags=%x,fd=%d) -> %p\n",
            addr, len, prot, flags, fd, res);
  return res;
}
long hook_mremap(void *oldaddr, size_t oldsize, size_t newsize, int flags,
                 void *newaddr) {
  (void)flags; (void)newaddr;
  void *p = malloc(newsize);
  if (!p) return fail(12);
  memcpy(p, oldaddr, oldsize < newsize ? oldsize : newsize);
  munmap(oldaddr, oldsize);
  return (long)p;
}
long hook_madvise(void *addr, size_t len, int advice) {
  (void)addr; (void)len; (void)advice;
  return 0; /* Linux MADV_* values differ from macOS */
}
long hook_msync(void *addr, size_t len, int flags) {
  return RET(msync(addr, len, flags));
}
long hook_mincore(void *addr, size_t len, unsigned char *vec) {
  (void)addr; (void)len; (void)vec;
  return 0;
}

static int linux_resource(int r) {
  switch (r) {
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
  int res = linux_resource(resource);
  if (res < 0) return fail(22);
  struct rlimit rl;
  if (newlim) {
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
  struct rlimit rl = {buf->rlim_cur, buf->rlim_max};
  return RET(setrlimit(res, &rl));
}

long hook_uname(void *buf) {
  uintptr_t dbg_tp;
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dbg_tp));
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
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dbg_tp));
  if (elf_debug()) {
    fprintf(stderr, "[DBG] uname end tp=%#llx sys=%s node=%s rel=%s\n",
            (unsigned long long)dbg_tp, (char *)buf, (char *)buf + 65,
            (char *)buf + 130);
  }
  return 0;
}
