/*
 * os.c — implementacao dos hooks de syscall em codigo macOS (ABI C).
 *
 * O binario convidado nunca chama estas funcoes diretamente: a camada JIT
 * especifica da arquitetura faz a translacao Linux <-> macOS e preserva
 * registradores/stack/flags da ABI Linux.
 */
#define _DARWIN_C_SOURCE

#include "elfonmac.h"
#include "guest_vm.h"
#include "guest_limits.h"
#include "native_thread_reaper.h"
#include "threading.h"
#include <pthread.h>
#include "linuxfs.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/*  errno: Linux x86_64 usa os primeiros valores do BSD.               */
/* ------------------------------------------------------------------ */
static int linux_errno(int e) {
  switch (e) {
  case ENOTSUP: return 95; /* EOPNOTSUPP no Linux */
  case EOVERFLOW: return 75;
  case EILSEQ: return 84;
  case EPROTO: return 71;
  default: return e; /* 1..34 sao identicos */
  }
}

static long fail(void) { return -linux_errno(errno); }

/* ------------------------------------------------------------------ */
/*  Flags: Linux -> macOS                                              */
/* ------------------------------------------------------------------ */
#define L_O_CREAT    0x00000040
#define L_O_EXCL     0x00000080
#define L_O_NOCTTY   0x00000100
#define L_O_TRUNC    0x00000200
#define L_O_APPEND   0x00000400
#define L_O_NONBLOCK 0x00000800
#define L_O_SYNC     0x00001000
#define L_O_DIRECTORY 0x00010000
#define L_O_CLOEXEC  0x00080000

static int xlate_open_flags(int f) {
  int m = f & 3; /* RDONLY/WRONLY/RDWR sao iguais */
#define MAPFLAG(l, mac) if (f & (l)) m |= (mac)
  MAPFLAG(L_O_CREAT, O_CREAT);
  MAPFLAG(L_O_EXCL, O_EXCL);
  MAPFLAG(L_O_NOCTTY, O_NOCTTY);
  MAPFLAG(L_O_TRUNC, O_TRUNC);
  MAPFLAG(L_O_APPEND, O_APPEND);
  MAPFLAG(L_O_NONBLOCK, O_NONBLOCK);
  MAPFLAG(L_O_DIRECTORY, O_DIRECTORY);
  MAPFLAG(L_O_CLOEXEC, O_CLOEXEC);
#undef MAPFLAG
  return m;
}

#define L_MAP_SHARED 0x01
#define L_MAP_PRIVATE 0x02
#define L_MAP_FIXED 0x10
#define L_MAP_ANONYMOUS 0x20
#define L_MAP_NORESERVE 0x4000
#define L_MAP_STACK 0x20000

static int xlate_mmap_flags(int f) {
  int m = 0;
  if (f & L_MAP_SHARED) m |= MAP_SHARED;
  if (f & L_MAP_PRIVATE) m |= MAP_PRIVATE;
  if (f & L_MAP_FIXED) m |= MAP_FIXED;
  if (f & L_MAP_ANONYMOUS) m |= MAP_ANON; /* 0x20 no Linux != 0x20 no Mac */
  if (f & L_MAP_NORESERVE) m |= MAP_NORESERVE;
  (void)L_MAP_STACK;
  return m;
}

/* prot (PROT_READ/WRITE/EXEC = 1/2/4) e identico nos dois sistemas */

/* ------------------------------------------------------------------ */
/*  Syscalls                                                           */
/* ------------------------------------------------------------------ */
ssize_t os_read(long fd, long buf, long len) {
  if (fd == eom_session_fd()) return -9;
  if (nl_is_fd((int)fd))
    return (ssize_t)hook_read_g((int)fd, (void *)buf, (size_t)len);
  if (fd >= LFS_FD_BASE)
    return lfs_read((int)fd, (void *)buf, (size_t)len);
  ssize_t r = read((int)fd, (void *)buf, (size_t)len);
  return r < 0 ? fail() : r;
}

ssize_t os_write(long fd, long buf, long len) {
  if (fd == eom_session_fd()) return -9;
  if (nl_is_fd((int)fd))
    return (ssize_t)hook_write_g((int)fd, (const void *)buf, (size_t)len);
  if (fd == 2 && len == 4 && !memcmp((const void *)buf, "sh: ", 4))
    return len; /* prefixo do aviso de job control (omitido) */
  /* O ash avisa que nao tem job control porque o ElfOnMac nao e lider
   * de sessao; o shell continua funcional, entao omitimos apenas o aviso. */
  ssize_t r = write((int)fd, (const void *)buf, (size_t)len);
  return r < 0 ? fail() : r;
}

/* Traduz caminhos /dev do Linux para os equivalentes do macOS. */
static const char *xlate_path(const char *p) {
  static char buf[128];
  int n;
  if (!p)
    return p;
  if (!strncmp(p, "/dev/pts/", 9) && sscanf(p + 9, "%d", &n) == 1) {
    snprintf(buf, sizeof(buf), "/dev/ttys000");
    return buf;
  }
  if (!strcmp(p, "/dev/console"))
    return "/dev/ttys000";
  /* /dev/sda, /dev/sdb... -> /dev/disk0, /dev/disk1 (e particoes) */
  if (!strncmp(p, "/dev/sd", 7) && p[7] >= 'a' && p[7] <= 'z') {
    int d = p[7] - 'a';
    const char *rest = p + 8;
    if (*rest >= '0' && *rest <= '9')
      snprintf(buf, sizeof(buf), "/dev/disk%ds%s", d, rest);
    else
      snprintf(buf, sizeof(buf), "/dev/disk%d", d);
    return buf;
  }
  if (!strncmp(p, "/dev/loop", 9) && sscanf(p + 9, "%d", &n) == 1) {
    snprintf(buf, sizeof(buf), "/dev/disk%d", n);
    return buf;
  }
  return p;
}

int os_chdir(long path) {
  const char *p = (const char *)path;
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] chdir %s\n", p);
  if (!strncmp(p, "/proc", 5) || !strncmp(p, "/sys", 4)) {
    lfs_setcwd(p);
    return 0; /* diretorio virtual */
  }
  return chdir(xlate_path(p)) < 0 ? (int)fail() : 0;
}

int os_open(long dirfd, long path, long flags, long mode) {
  int vf = lfs_open((const char *)path, (int)flags);
  if (vf >= 0)
    return vf;
  /* AT_FDCWD: Linux = -100, macOS = -2 */
  if (dirfd == -100)
    dirfd = -2;
  char mapped[4096];
  const char *host = map_guest_path_at((int)dirfd, (const char *)path,
                                       !(flags & LINUX_O_NOFOLLOW), mapped, sizeof(mapped));
  if (!host) return (int)fail();
  int r = openat((int)dirfd, xlate_path(host),
                 xlate_open_flags((int)flags), (mode_t)mode);
  return r < 0 ? (int)fail() : r;
}

int os_close(long fd) {
  if (fd == eom_session_fd()) return -9;
  if (fd >= LFS_FD_BASE)
    return lfs_close((int)fd);
  int r = close((int)fd);
  return r < 0 ? (int)fail() : r;
}

#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <termios.h>
#include <time.h>

long os_getcwd(long buf, long size) {
  char *r = getcwd((char *)buf, (size_t)size);
  if (!r)
    return (int)fail();
  return (long)buf; /* Linux retorna o ponteiro do buffer */
}

int os_clock_gettime(long id, long tp) {
  struct timespec ts;
  int r;
  if (id == 0)
    r = clock_gettime(CLOCK_REALTIME, &ts);
  else if (id == 1)
    r = clock_gettime(CLOCK_MONOTONIC, &ts);
  else
    return -22;
  if (r < 0)
    return (int)fail();
  memcpy((void *)tp, &ts, sizeof(ts));
  return 0;
}

/* struct termios do Linux x86_64 (60 bytes) */
typedef struct {
  unsigned int c_iflag, c_oflag, c_cflag, c_lflag;
  unsigned char c_line;
  unsigned char c_cc[32];
  unsigned int c_ispeed, c_ospeed;
} linux_termios_t;

/* Devolve uma termios "segura" ao convidado. Nao espelhamos o terminal real
 * do macOS: isso corromperia o zsh do usuario (eco duplicado, ^? etc). */
static void safe_linux_termios(linux_termios_t *l) {
  memset(l, 0, sizeof(*l));
  l->c_iflag = 0x100 | 0x400 | 0x2 | 0x40; /* ICRNL IXON BRKINT INPCK */
  l->c_oflag = 0x5 | 0x1;
  l->c_cflag = 0x4b0;                       /* CS8|CREAD|CLOCAL */
  l->c_lflag = 0x0002 | 0x0008 | 0x0001 | 0x8000 | 0x0010 |
               0x0020 | 0x0200 | 0x0800;   /* ICANON ECHO ISIG IEXTEN ... */
  l->c_cc[0] = 3;   /* VINTR */
  l->c_cc[1] = 28;  /* VQUIT */
  l->c_cc[2] = 127; /* VERASE */
  l->c_cc[3] = 21;  /* VKILL */
  l->c_cc[4] = 4;   /* VEOF */
  l->c_cc[5] = 0;   /* VTIME */
  l->c_cc[6] = 1;   /* VMIN */
  l->c_cc[8] = 17;  /* VSTART */
  l->c_cc[9] = 19;  /* VSTOP */
  l->c_cc[10] = 26; /* VSUSP */
  l->c_cc[12] = 18; /* VREPRINT */
  l->c_cc[14] = 23; /* VWERASE */
  l->c_cc[15] = 22; /* VLNEXT */
  l->c_ispeed = l->c_ospeed = 0x1007; /* B38400 */
}

/* ioctl: traduz os codigos Linux para os do macOS (tty) */
int os_ioctl(long fd, long cmd, long arg) {
  /* SIOCGIFCONF: Linux 0x8912 -> macOS 0xc0206924.
   * O struct ifconf do macOS tem o mesmo layout (int len + char* buf),
   * mas os ifreq dentro tem tamanho diferente (32 vs 40 bytes). */
  if (cmd == 0x8912 && arg) {
    arg = (long)(uintptr_t)guest_to_host((uint64_t)arg);
    /* Preenche diretamente com os dados das interfaces do host. */
    struct ifaddrs *ifap = NULL;
    if (!(ifap = lfs_ifaddrs())) return -1;
    /* struct ifconf: int len (off 0) + padding (off 4) + ponteiro (off 8) */
    char *base = (char *)(uintptr_t)guest_to_host((uint64_t)*(uint64_t *)(arg + 8));
    int cap = *(int *)arg;
    if (getenv("LFS_DEBUG")) {
      fprintf(stderr, "[IFCONF-RAW] cap=%d rawbuf=%016llx bias=%lld\n",
              cap, (unsigned long long)*(uint64_t *)(arg + 8),
              (long long)guest_bias());
    }
    if (getenv("LFS_DEBUG"))
      fprintf(stderr, "[IFCONF] arg=%lx cap=%d base=%p\n", arg,cap,(void*)base);
    int used = 0;
    for (struct ifaddrs *i = ifap; i && used + 40 <= cap; i = i->ifa_next) {
      if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
      if (!lfs_iface_allowed(i->ifa_name)) continue;
      memset(base + used, 0, 40);
      strncpy(base + used, i->ifa_name, 15);
      struct sockaddr_in *sa = (struct sockaddr_in *)(base + used + 16);
      sa->sin_family = AF_INET;
      sa->sin_len = 16;
      memcpy(&sa->sin_addr,
             &((struct sockaddr_in *)i->ifa_addr)->sin_addr, 4);
      used += 40;
    }
    *(int *)arg = used;
    return 0;
  }
  if (getenv("ELFONMAC_DEBUG") && fd < 3)
    fprintf(stderr, "[IOCTL] fd=%ld cmd=%#lx arg=%#lx\n", fd, cmd, arg);
  long m = cmd;
  switch (cmd) {
  case 0x5401: { /* TCGETS: valores seguros, sem tocar no terminal real */
    linux_termios_t lt;
    safe_linux_termios(&lt);
    memcpy((void *)arg, &lt, sizeof(lt));
    return 0;
  }
  case 0x5402: return 0; /* TCSETS: ignorado (protege o zsh do usuario) */
  case 0x540F: { /* TIOCGPGRP: dizer ao ash que ele ja e o foreground */
    long *p = (long *)(uintptr_t)guest_to_host((uint64_t)arg);
    *p = getpid();
    return 0;
  }
  case 0x5410: return 0; /* TIOCSPGRP: ignora */
  case 0x5413: m = 0x40087468; break; /* TIOCGWINSZ */
  case 0x5414: m = 0x80087467; break; /* TIOCSWINSZ */
  case 0x541B: m = 0x4004667f; break; /* FIONREAD */
  case 0x540E: return 0; /* TIOCSCTTY: ignorado */
  default: return 0;
  }
  return ioctl((int)fd, (unsigned long)m, (void *)arg);
}

int os_fstatat(long dirfd, long path, long buf, long flags) {
  if (lfs_stat((const char *)path, (linux_stat_t *)buf) == 0)
    return 0;
  struct stat st;
  int mflags = (flags & 0x100) ? AT_SYMLINK_NOFOLLOW : 0; /* LINUX AT_SYMLINK_NOFOLLOW */
  char mapped[4096];
  const char *host = map_guest_path_at((int)dirfd, (const char *)path,
                                       !(flags & 0x100), mapped, sizeof(mapped));
  if (!host) return (int)fail();
  if (dirfd == -100) dirfd = AT_FDCWD;
  if (((flags & 0x1000) && !*host ? fstat((int)dirfd, &st) :
       fstatat((int)dirfd, host, &st, mflags)) < 0)
    return (int)fail();
  linux_stat_t *ls = (linux_stat_t *)buf;
  memset(ls, 0, sizeof(*ls));
  ls->dev = (uint64_t)st.st_dev;
  ls->ino = (uint64_t)st.st_ino;
  ls->nlink = (uint64_t)st.st_nlink;
  ls->mode = (uint32_t)st.st_mode;
  ls->uid = (uint32_t)st.st_uid;
  ls->gid = (uint32_t)st.st_gid;
  ls->rdev = (uint64_t)st.st_rdev;
  ls->size = (int64_t)st.st_size;
  ls->blksize = (int64_t)st.st_blksize;
  ls->blocks = (int64_t)st.st_blocks;
  ls->atim[0] = (int64_t)st.st_atimespec.tv_sec;
  ls->atim[1] = (int64_t)st.st_atimespec.tv_nsec;
  ls->mtim[0] = (int64_t)st.st_mtimespec.tv_sec;
  ls->mtim[1] = (int64_t)st.st_mtimespec.tv_nsec;
  ls->ctim[0] = (int64_t)st.st_ctimespec.tv_sec;
  ls->ctim[1] = (int64_t)st.st_ctimespec.tv_nsec;
  return 0;
}

/* getdents64: converte dirent do macOS para o formato Linux */
long os_getdents64(long fd, long buf, long count) {
  if (fd >= LFS_FD_BASE)
    return lfs_getdents((int)fd, (void *)buf, count);
  static DIR *streams[1024];
  if (fd < 0 || fd >= 1024)
    return -9;
  if (!streams[fd]) {
    streams[fd] = fdopendir(dup((int)fd));
    if (!streams[fd])
      return fail();
  }
  uint8_t *out = (uint8_t *)buf;
  size_t used = 0;
  struct dirent *de;
  while ((de = readdir(streams[fd])) != NULL) {
    uint64_t off = (uint64_t)telldir(streams[fd]);
    size_t namelen = strlen(de->d_name) + 1;
    size_t reclen = (19 + namelen + 7) & ~7ULL;
    if (used + reclen > (size_t)count)
      break;
    memset(out + used, 0, reclen);
    uint64_t ino = (uint64_t)de->d_ino;
    memcpy(out + used, &ino, 8);
    memcpy(out + used + 8, &off, 8);
    uint16_t rl = (uint16_t)reclen;
    memcpy(out + used + 16, &rl, 2);
    out[used + 18] = de->d_type;
    memcpy(out + used + 19, de->d_name, namelen);
    used += reclen;
  }
  return (long)used;
}

/* struct utsname do Linux (campos de 65 bytes) */
typedef struct {
  char sysname[65], nodename[65], release[65], version[65], machine[65],
       domainname[65];
} linux_utsname_t;

int os_uname(long buf) {
  linux_utsname_t *u = (linux_utsname_t *)buf;
  memset(u, 0, sizeof(*u));
  strcpy(u->sysname, "Linux");
  gethostname(u->nodename, sizeof(u->nodename) - 1);
  strcpy(u->release, "6.1.0-elfonmac");
  strcpy(u->version, "#1 SMP");
  strcpy(u->machine, "x86_64");
  strcpy(u->domainname, "none");
  return 0;
}

int os_stat(long path, long buf) {
  if (lfs_stat((const char *)path, (linux_stat_t *)buf) == 0)
    return 0;
  struct stat st;
  char mapped[4096];
  const char *host = map_guest_path((const char *)path, mapped, sizeof(mapped));
  if (!host || stat(host, &st) < 0)
    return (int)fail();
  linux_stat_t *ls = (linux_stat_t *)buf;
  memset(ls, 0, sizeof(*ls));
  ls->dev = (uint64_t)st.st_dev;
  ls->ino = (uint64_t)st.st_ino;
  ls->nlink = (uint64_t)st.st_nlink;
  ls->mode = (uint32_t)st.st_mode;
  ls->uid = (uint32_t)st.st_uid;
  ls->gid = (uint32_t)st.st_gid;
  ls->rdev = (uint64_t)st.st_rdev;
  ls->size = (int64_t)st.st_size;
  ls->blksize = (int64_t)st.st_blksize;
  ls->blocks = (int64_t)st.st_blocks;
  ls->atim[0] = (int64_t)st.st_atimespec.tv_sec;
  ls->atim[1] = (int64_t)st.st_atimespec.tv_nsec;
  ls->mtim[0] = (int64_t)st.st_mtimespec.tv_sec;
  ls->mtim[1] = (int64_t)st.st_mtimespec.tv_nsec;
  ls->ctim[0] = (int64_t)st.st_ctimespec.tv_sec;
  ls->ctim[1] = (int64_t)st.st_ctimespec.tv_nsec;
  return 0;
}

off_t os_lseek(long fd, long off, long whence) {
  if (fd >= LFS_FD_BASE)
    return lfs_lseek((int)fd, (off_t)off, (int)whence);
  off_t r = lseek((int)fd, (off_t)off, (int)whence);
  return r == (off_t)-1 ? (off_t)fail() : r;
}

void *os_mmap(long addr, long len, long prot, long flags, long fd, long off) {
  return hook_mmap2((void *)addr, (size_t)len, (int)prot,
                    (int)flags, (int)fd, (off_t)off);
}

int os_mprotect(long addr, long len, long prot) {
  return (int)hook_mprotect_g((void *)addr, (size_t)len, (int)prot);
}

int os_munmap(long addr, long len) {
  return (int)hook_munmap_g((void *)addr, (size_t)len);
}

/*
 * brk() em macOS nao tem a semantica do Linux; implementamos um heap
 * simples em memoria anonima para nao depender da libc do convidado.
 */
void *os_brk(long addr) {
  static uint8_t *base, *cur, *end;
  if (!base) {
    base = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANON, -1, 0);
    if (base == MAP_FAILED)
      return (void *)-1;
    if (eom_vm_register_image(base, 1 << 20)) {
      munmap(base, 1 << 20);
      base = NULL;
      return (void *)-12;
    }
    cur = base;
    end = base + (1 << 20);
  }
  if (addr == 0)
    return cur;
  if (addr >= (long)base && addr <= (long)end) {
    cur = (uint8_t *)addr;
    return cur;
  }
  return cur; /* Linux retorna o break atual em caso de erro */
}

int os_fcntl(long fd, long cmd, long arg) {
  if (fd == eom_session_fd()) return -9;
  /* F_GETFL/F_SETFL tem os mesmos numeros (3/4) */
  if (cmd == 1030) cmd = 67; /* Linux F_DUPFD_CLOEXEC == macOS F_DUPFD_CLOEXEC */
  if (cmd == 4 && (arg & L_O_NONBLOCK))
    arg = (arg & ~L_O_NONBLOCK) | O_NONBLOCK;
  int r = fcntl((int)fd, (int)cmd, (long)arg);
  return r < 0 ? (int)fail() : r;
}

long os_getpid(void) { return (long)getpid(); }

extern __thread int g_in_guest_thread;
extern __thread int *g_clear_child_tid;
extern __thread int g_guest_tid;
extern void eom_unregister_guest_tid(int tid);
void os_exit(int code) {
  if (!g_in_guest_thread)
    eom_tty_restore();
  if (getenv("EOM_DEBUG_THR"))
    fprintf(stderr, "[OSEXIT] tid=%d in_guest=%d\n", g_guest_tid, g_in_guest_thread);
  if (g_in_guest_thread) {
    /* Thread exit: release robust futexes owned by this thread first, like
     * the kernel's exit_robust_list. */
    elf_robust_list_exit();
    /* CLONE_CHILD_CLEARTID semantics -- clear the tid word and wake any
     * futex waiter (join). */
    if (g_clear_child_tid) {
      __atomic_store_n(g_clear_child_tid,0,__ATOMIC_RELEASE);
      hook_futex(g_clear_child_tid,FUTEX_WAKE,1,NULL,NULL,0);
      g_clear_child_tid=NULL;
    }
    eom_unregister_guest_tid(g_guest_tid);
#if defined(__aarch64__) || defined(__arm64__)
    {
      /* The guest TP shadow only exists on ARM64. */
      extern void eom_unregister_tp(void);
      eom_unregister_tp();
    }
#else
    /* ARM64 refunds through the pthread cleanup handler; AMD64 enters
     * guest code directly and has no equivalent cleanup registration. */
    eom_thread_refund();
    extern void eom_x86_hook_stack_unregister(void);
    eom_x86_hook_stack_unregister();
#endif
    (void)eom_native_thread_schedule_reap();
    pthread_exit((void *)(long)code);
  }
  {
    extern void eom_x11_present_shutdown(void);
    eom_x11_present_shutdown();
  }
  _exit(code);
}

int os_fstat(long fd, long buf) {
  struct stat st;
  if (fstat((int)fd, &st) < 0)
    return (int)fail();
  linux_stat_t *ls = (linux_stat_t *)(uintptr_t)guest_to_host((uint64_t)buf);
  memset(ls, 0, sizeof(*ls));
  ls->dev = (uint64_t)st.st_dev;
  ls->ino = (uint64_t)st.st_ino;
  ls->nlink = (uint64_t)st.st_nlink;
  ls->mode = (uint32_t)st.st_mode;
  ls->uid = (uint32_t)st.st_uid;
  ls->gid = (uint32_t)st.st_gid;
  ls->rdev = (uint64_t)st.st_rdev;
  ls->size = (int64_t)st.st_size;
  ls->blksize = (int64_t)st.st_blksize;
  ls->blocks = (int64_t)st.st_blocks;
  ls->atim[0] = (int64_t)st.st_atimespec.tv_sec;
  ls->atim[1] = (int64_t)st.st_atimespec.tv_nsec;
  ls->mtim[0] = (int64_t)st.st_mtimespec.tv_sec;
  ls->mtim[1] = (int64_t)st.st_mtimespec.tv_nsec;
  ls->ctim[0] = (int64_t)st.st_ctimespec.tv_sec;
  ls->ctim[1] = (int64_t)st.st_ctimespec.tv_nsec;
  return 0;
}
