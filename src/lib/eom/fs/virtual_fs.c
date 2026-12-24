/*
 * linuxfs.c — servico de traducao /proc e /sys.
 *
 * O convidado Linux espera encontrar /proc e /sys; o macOS nao os fornece.
 * Esta camada intercepta aberturas desses caminhos e devolve "arquivos"
 * virtuais em memoria, no formato que o Linux usaria.
 */
#include "eom/linuxfs.h"
#include "eom/guest_paths.h"
#include "eom/lfs_cursor.h"
#include "eom/peer_channel.h"
#include "eom/gamepad.h"
#include "eom/usb.h"
#include <pthread.h>

/* Raiz do chroot emulado (definida em linux_syscalls.c): quando presente,
 * /proc/mounts e /proc/partitions mostram so o que o convidado enxerga. */
extern const char *g_chroot_dir;
extern int g_guest_forward_user;
extern uint32_t eom_guest_uid(void);
extern uint32_t eom_guest_gid(void);
/* Ambiente efetivamente entregue ao convidado (sanitizado no chroot). */
extern const char **g_guest_envp;
extern int g_guest_envc;
extern int eom_guest_pid_visible(int pid);
extern long eom_peer_proc_for_pid(int pid, uint32_t kind, uint32_t arg, char **out, size_t *len);

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

/* One interface snapshot per process: getifaddrs() must not run later from a
 * syscall hook (its large malloc has been observed to crash there), so it is
 * taken once at startup and shared read-only by every consumer. */
static struct ifaddrs *g_ifaddrs_snapshot;
static int g_ifaddrs_state; /* 0 unset, 1 ready, -1 unavailable */
struct ifaddrs *lfs_ifaddrs(void) {
  if (!g_ifaddrs_state)
    g_ifaddrs_state = getifaddrs(&g_ifaddrs_snapshot) == 0 ? 1 : -1;
  return g_ifaddrs_state == 1 ? g_ifaddrs_snapshot : NULL;
}
void lfs_ifaddrs_warm(void) { (void)lfs_ifaddrs(); }

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>
#include <libproc.h>
#include <sys/resource.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <sys/proc_info.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/mach_vm.h>
#include <mach/vm_map.h>
#include <mach/mach_init.h>
#include <mach/host_info.h>
#include <mach/vm_statistics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>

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
static pthread_mutex_t file_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t file_once=PTHREAD_ONCE_INIT;
static void lfs_lock(void){pthread_mutex_lock(&file_lock);}
static void lfs_unlock(void){pthread_mutex_unlock(&file_lock);}
static void lfs_setup(void){pthread_atfork(lfs_lock,lfs_unlock,lfs_unlock);}
static void lfs_guard_release(int *unused){(void)unused;lfs_unlock();}
#define LFS_GUARD pthread_once(&file_once,lfs_setup); lfs_lock(); int guard __attribute__((cleanup(lfs_guard_release),unused))=0

static const char *g_elf_path = "";
static const char **g_argv = NULL;
static int g_argc = 0;
static uint64_t g_img_base, g_img_size;

/* 1 se o applet do convidado (argv[0] ou argv[1] no multicall) e `name`. */
int lfs_guest_is_applet(const char *name) {
  for (int i = 0; i < g_argc && i < 3; i++) {
    const char *a = g_argv[i];
    const char *bn = strrchr(a, '/');
    bn = bn ? bn + 1 : a;
    if (!strcmp(bn, name))
      return 1;
  }
  return 0;
}

/* /proc/self/exe must expose the guest-visible path: children exec it back
 * through the guest root, and a host path would not resolve there. */
static int guest_exe_path(char *out, size_t cap) {
  const char *p = g_elf_path ? g_elf_path : "";
  if (g_chroot_dir && *g_chroot_dir && *p) {
    size_t rl = strlen(g_chroot_dir);
    while (rl > 1 && g_chroot_dir[rl - 1] == '/')
      rl--;
    if (!strncmp(p, g_chroot_dir, rl) && (p[rl] == '/' || p[rl] == '\0')) {
      const char *rest = p + rl;
      return snprintf(out, cap, "%s", *rest ? rest : "/");
    }
  }
  return snprintf(out, cap, "%s", p);
}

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

/* Copia o argv visivel do processo (NUL-separado) via KERN_PROCARGS2.
 * Reentradas do loader carregam "--exec-argv0 <alvo> <argv do convidado>";
 * nesse caso devolve so o argv do convidado, nao as opcoes do loader. */
static size_t host_proc_argv(int pid, char *out, size_t cap) {
  int argmax = 0;
  size_t am = sizeof(argmax);
  int mib2[2] = {CTL_KERN, KERN_ARGMAX};
  if (sysctl(mib2, 2, &argmax, &am, NULL, 0) < 0 || argmax <= 4)
    return 0;
  char *args = malloc((size_t)argmax);
  if (!args)
    return 0;
  int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
  size_t len = (size_t)argmax, outlen = 0;
  if (sysctl(mib, 3, args, &len, NULL, 0) == 0 && len > sizeof(int)) {
    int argc = *(int *)args;
    char *p = args + sizeof(int), *end = args + len;
    while (p < end && *p) p++;  /* caminho do executavel */
    while (p < end && !*p) p++; /* padding */
    char **av = argc > 0 ? malloc((size_t)argc * sizeof(*av)) : NULL;
    int n = 0;
    while (av && n < argc && p < end) {
      av[n++] = p;
      p += strnlen(p, (size_t)(end - p)) + 1;
    }
    int start = 0;
    for (int i = 0; av && i + 1 < n; i++)
      if (!strcmp(av[i], "--exec-argv0")) {
        start = i + 2; /* pula o alvo; o argv do convidado vem depois */
        break;
      }
    if (start >= n)
      start = 0;
    for (int i = start; av && i < n && outlen < cap; i++) {
      size_t l = strlen(av[i]) + 1;
      if (outlen + l > cap)
        break;
      memcpy(out + outlen, av[i], l);
      outlen += l;
    }
    free(av);
  }
  free(args);
  return outlen;
}

static const char *host_proc_comm(int pid, char *buf, size_t n) {
  if (g_chroot_dir && *g_chroot_dir && pid == 1) {
    /* O pid 1 do convidado e o init virtual, nao o launchd do host. */
    snprintf(buf, n, "init");
    return buf;
  }
  /* Nome do programa do convidado: para o proprio processo vem do argv do
   * convidado; para os filhos, do argv recuperado apos --exec-argv0. */
  if (pid == getpid() && g_argc > 0 && g_argv && g_argv[0]) {
    const char *bn = strrchr(g_argv[0], '/');
    snprintf(buf, n, "%.15s", bn ? bn + 1 : g_argv[0]);
    return buf;
  }
  char av[2048];
  size_t alen = host_proc_argv(pid, av, sizeof(av));
  if (alen) {
    const char *bn = strrchr(av, '/');
    snprintf(buf, n, "%.15s", bn ? bn + 1 : av);
    return buf;
  }
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  struct kinfo_proc k;
  size_t len = sizeof(k);
  if (sysctl(mib, 4, &k, &len, NULL, 0) == 0 && len > 0)
    snprintf(buf, n, "%.15s", k.kp_proc.p_comm);
  else
    snprintf(buf, n, "proc%d", pid);
  return buf;
}

/* Credenciais virtuais: no chroot o convidado enxerga root (uid 0), nao o
 * usuario que executa o ElfOnMac no host; --no-root encaminha o usuario. */
static int lfs_uid(void) {
  return (int)eom_guest_uid();
}
static int lfs_gid(void) {
  return (int)eom_guest_gid();
}

extern char **environ;

static long long boottime_sec(void) {
  struct timeval tv;
  size_t n = sizeof(tv);
  if (sysctlbyname("kern.boottime", &tv, &n, NULL, 0) == 0)
    return (long long)tv.tv_sec;
  return 0;
}

/* Contadores/MTU/flags por interface via NET_RT_IFLIST2 (contadores de 64
 * bits; o dump antigo IFINFO trunca em 32 bits e reinicia a cada 4 GiB). */
typedef struct {
  uint64_t ibytes, ipackets, ierrors, iqdrops, imcasts;
  uint64_t obytes, opackets, oerrors, collisions, omcasts;
  uint64_t baudrate;
  int mtu, flags;
} ifstat_t;

static int ifstat_get(const char *name, ifstat_t *st) {
  if (!name || !st)
    return -1;
  memset(st, 0, sizeof(*st));
#ifdef NET_RT_IFLIST2
  int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
#else
  int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0};
#endif
  /* One interface snapshot per short window: /sys/class/net/<if>/... asks
   * once per attribute file, so a materialization pass would otherwise run
   * the whole NET_RT_IFLIST2 sysctl hundreds of times. The buffer is never
   * freed (process-lifetime snapshot, like lfs_ifaddrs) so a racing reader
   * cannot see a dangling pointer. */
  static char *snap;
  static size_t snap_len;
  static double snap_at;
  struct timespec now_ts;
  clock_gettime(CLOCK_MONOTONIC, &now_ts);
  double now = now_ts.tv_sec * 1e3 + now_ts.tv_nsec / 1e6;
  if (!snap || now - snap_at > 100.0) {
    size_t need = 0;
    if (sysctl(mib, 6, NULL, &need, NULL, 0) < 0 || !need)
      return -1;
    char *buf = malloc(need);
    if (!buf)
      return -1;
    if (sysctl(mib, 6, buf, &need, NULL, 0) < 0) {
      free(buf);
      return -1;
    }
    snap = buf;
    snap_len = need;
    snap_at = now;
  }
  char *buf = snap;
  size_t need = snap_len;
  /* Compare the wanted index directly: if_indextoname() per message made
   * each lookup cost one syscall per interface on the host. */
  unsigned want = if_nametoindex(name);
  if (!want)
    return -1;
  int found = -1;
  for (size_t off = 0; off + 4 <= need;) {
    struct if_msghdr *m = (struct if_msghdr *)(buf + off);
    size_t mlen = m->ifm_msglen;
    if (mlen < 4 || off + mlen > need)
      break;
    int type = m->ifm_type;
    if (mlen >= sizeof(struct if_msghdr) &&
        (type == RTM_IFINFO
#if defined(RTM_IFINFO2)
         || type == RTM_IFINFO2
#endif
         )) {
      if (m->ifm_index == want) {
        st->flags = m->ifm_flags;
#if defined(NET_RT_IFLIST2) && defined(RTM_IFINFO2)
        if (type == RTM_IFINFO2) {
          struct if_msghdr2 *m2 = (struct if_msghdr2 *)m;
          st->ibytes = m2->ifm_data.ifi_ibytes;
          st->ipackets = m2->ifm_data.ifi_ipackets;
          st->ierrors = m2->ifm_data.ifi_ierrors;
          st->iqdrops = m2->ifm_data.ifi_iqdrops;
          st->imcasts = m2->ifm_data.ifi_imcasts;
          st->obytes = m2->ifm_data.ifi_obytes;
          st->opackets = m2->ifm_data.ifi_opackets;
          st->oerrors = m2->ifm_data.ifi_oerrors;
          st->collisions = m2->ifm_data.ifi_collisions;
          st->omcasts = m2->ifm_data.ifi_omcasts;
          st->baudrate = m2->ifm_data.ifi_baudrate;
          st->mtu = m2->ifm_data.ifi_mtu;
          found = 0;
          break;
        }
#endif
        st->ibytes = m->ifm_data.ifi_ibytes;
        st->ipackets = m->ifm_data.ifi_ipackets;
        st->ierrors = m->ifm_data.ifi_ierrors;
        st->iqdrops = m->ifm_data.ifi_iqdrops;
        st->imcasts = m->ifm_data.ifi_imcasts;
        st->obytes = m->ifm_data.ifi_obytes;
        st->opackets = m->ifm_data.ifi_opackets;
        st->oerrors = m->ifm_data.ifi_oerrors;
        st->collisions = m->ifm_data.ifi_collisions;
        st->omcasts = m->ifm_data.ifi_omcasts;
        st->baudrate = m->ifm_data.ifi_baudrate;
        st->mtu = m->ifm_data.ifi_mtu;
        found = 0;
        break;
      }
    }
    off += mlen;
  }
  return found;
}

static int iflist_info(const char *name, uint64_t *ibytes, uint64_t *ipackets,
                       uint64_t *obytes, uint64_t *opackets, int *mtu,
                       int *flags) {
  ifstat_t st;
  if (ifstat_get(name, &st) < 0)
    return -1;
  if (ibytes) *ibytes = st.ibytes;
  if (ipackets) *ipackets = st.ipackets;
  if (obytes) *obytes = st.obytes;
  if (opackets) *opackets = st.opackets;
  if (mtu) *mtu = st.mtu;
  if (flags) *flags = st.flags;
  return 0;
}

/* Numero real de threads do processo. Cada thread do convidado e uma pthread
 * do mesmo processo host, mas o runtime tambem cria threads proprias
 * (demand pager, io_uring, helpers de diagnostico) nomeadas "eom-*": elas
 * existem no Darwin e nao no Linux do convidado, entao ficam fora da conta. */
static int proc_thread_count(int pid) {
  int total = 1;
  {
    struct proc_taskinfo ti;
    memset(&ti, 0, sizeof(ti));
    if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) ==
            (int)sizeof(ti) &&
        ti.pti_threadnum > 0)
      total = (int)ti.pti_threadnum;
  }
  if (total <= 1)
    return total;
  uint64_t tids[1024];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTTHREADS, 0, tids, sizeof(tids));
  if (bytes <= 0)
    return total;
  int shown = 0;
  int n = bytes / (int)sizeof(tids[0]);
  if (n >= (int)(sizeof(tids) / sizeof(tids[0])))
    return total; /* lista truncada: nao arrisca subcontar */
  for (int i = 0; i < n; i++) {
    struct proc_threadinfo th;
    memset(&th, 0, sizeof(th));
    if (proc_pidinfo(pid, PROC_PIDTHREADINFO, tids[i], &th, sizeof(th)) !=
        (int)sizeof(th))
      return total; /* thread saiu no meio da varredura: mantem o total */
    if (strncmp(th.pth_name, "eom-", 4) != 0)
      shown++;
  }
  return shown > 0 ? shown : total;
}

/* Gera /proc/<pid>/stat real via rusage do host (ticks de 10ms / USER_HZ). */
static int pid_stat_string(int pid, const char *comm, char *buf, size_t n) {
  struct rusage_info_v4 ri;
  memset(&ri, 0, sizeof(ri));
  int have_ru = proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0;
  int ppid = 1, pgrp = pid;
  char name[32];
  if (comm) snprintf(name, sizeof(name), "%s", comm);
  else host_proc_comm(pid, name, sizeof(name));
  long long start_ticks = 0;
  {
    struct proc_bsdinfo bi;
    memset(&bi, 0, sizeof(bi));
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) == sizeof(bi)) {
      ppid = (int)bi.pbi_ppid;
      pgrp = (int)bi.pbi_pgid;
      long long st = (long long)bi.pbi_start_tvsec - boottime_sec();
      start_ticks = st * 100 + bi.pbi_start_tvusec / 10000;
    }
  }
  /* The guest pid 1 is the virtual init, whose parent is 0 as on Linux
   * (the host launchd is pid 1 outside the chroot). */
  if (g_chroot_dir && *g_chroot_dir && pid == 1)
    ppid = 0;
  unsigned long ut = have_ru ? (unsigned long)(ri.ri_user_time / 10000000ULL) : 0;
  unsigned long st = have_ru ? (unsigned long)(ri.ri_system_time / 10000000ULL) : 0;
  unsigned long vs = have_ru ? (unsigned long)ri.ri_resident_size : 0;
  unsigned long rs = have_ru ? (unsigned long)(ri.ri_resident_size / 4096) : 0;
  {
    struct proc_taskinfo ti;
    memset(&ti, 0, sizeof(ti));
    if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) ==
        (int)sizeof(ti)) {
      vs = (unsigned long)ti.pti_virtual_size;
      rs = (unsigned long)(ti.pti_resident_size / 4096);
    }
  }
  int used = snprintf(buf, n,
                      "%d (%s) R %d %d 0 -1 0 0 0 0 0 0 %lu %lu 0 0 20 "
                      "0 %d 0 %lld %lu %lu",
                      pid, name, ppid, pgrp, ut, st, proc_thread_count(pid),
                      start_ticks, vs, rs);
  if (used < 0 || (size_t)used >= n)
    return used;
  /* Linux exposes /proc/<pid>/stat fields through exit_code (field 52).
   * Consumers such as BusyBox pgrep skip beyond rss; keep the full ABI shape. */
  for (int field = 25; field <= 52 && (size_t)used < n - 3; field++)
    used += snprintf(buf + used, n - (size_t)used, " 0");
  if ((size_t)used < n - 1)
    used += snprintf(buf + used, n - (size_t)used, "\n");
  return used;
}

static int str_append(char **buf, size_t *cap, size_t *used, const char *s) {
  size_t n = strlen(s);
  if (*used + n + 1 > *cap) {
    size_t nc = *cap ? *cap : 4096;
    while (nc < *used + n + 1)
      nc *= 2;
    char *nb = realloc(*buf, nc);
    if (!nb)
      return -1;
    *buf = nb;
    *cap = nc;
  }
  memcpy(*buf + *used, s, n + 1);
  *used += n;
  return 0;
}

/* No chroot o convidado nao deve ver caminhos do host: a raiz e os binds sao
 * rebaseados e o que ficou de fora aparece em /dev/eom/<nome>. */
static void guest_map_path(char *path, size_t n) {
  if (!g_chroot_dir || !*g_chroot_dir || path[0] != '/')
    return;
  char view[EOM_PATH_CAP];
  if (!eom_path_guest_view(g_chroot_dir, path, view, sizeof(view)))
    snprintf(path, n, "%s", view);
}

/* Aplica a visao do convidado a cada argumento de um cmdline NUL-separado,
 * sem mudar o tamanho do buffer (argumentos so encolhem). */
static void guest_cmdline(char *buf, size_t len) {
  size_t i = 0;
  while (i < len) {
    char *arg = buf + i;
    size_t l = strnlen(arg, len - i);
    if (!l)
      break;
    if (arg[0] == '/' && g_chroot_dir && *g_chroot_dir) {
      char view[EOM_PATH_CAP];
      if (!eom_path_guest_view(g_chroot_dir, arg, view, sizeof(view)) &&
          strlen(view) <= l) {
        size_t vl = strlen(view);
        memcpy(arg, view, vl);
        memset(arg + vl, 0, l - vl);
      }
    }
    i += l + 1;
  }
}

/* /proc/<pid>/maps (e smaps) do processo atual, a partir das regioes reais
 * da VM do Darwin. Outros processos nao expoem a VM sem task port. */
static int proc_maps_string(int pid, int smaps, char **out, size_t *len);
int eom_proc_maps_string(int pid, int smaps, char **out, size_t *len) {
  return proc_maps_string(pid, smaps, out, len);
}
static int proc_maps_string(int pid, int smaps, char **out, size_t *len) {
  if (pid != getpid())
    return -1;
  char *buf = NULL;
  size_t cap = 0, used = 0;
  mach_vm_address_t addr = 0;
  for (;;) {
    mach_vm_address_t start = addr;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (mach_vm_region(mach_task_self(), &start, &size, VM_REGION_BASIC_INFO_64,
                       (vm_region_info_t)&info, &count,
                       &object) != KERN_SUCCESS)
      break;
    if (object != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), object);
    char path[PROC_PIDPATHINFO_MAXSIZE] = "";
    proc_regionfilename(getpid(), start, path, sizeof(path));
    unsigned long long file_off = (unsigned long long)info.offset;
    if (!path[0]) {
      /* musl's pthread_getattr_np() finds the main thread stack by the
       * [stack] marker; without it the stack is reported as one page. */
      extern void *g_guest_stack_top;
      if (g_guest_stack_top && start < (uintptr_t)g_guest_stack_top &&
          (uintptr_t)g_guest_stack_top <= start + size)
        snprintf(path, sizeof(path), "[stack]");
    }
    if (!path[0]) {
      /* Guest ELF modules are mapped anonymously by the ElfOnMac loader:
       * the kernel has no vnode name, so use the module registry. */
      extern const char *eom_module_name(uintptr_t addr, uintptr_t *offset);
      uintptr_t moff = 0;
      const char *mn = eom_module_name(start, &moff);
      if (mn) {
        snprintf(path, sizeof(path), "%s", mn);
        file_off = (unsigned long long)moff;
      }
    }
    char perms[5] = {'-', '-', '-', info.shared ? 's' : 'p', 0};
    if (info.protection & VM_PROT_READ) perms[0] = 'r';
    if (info.protection & VM_PROT_WRITE) perms[1] = 'w';
    if (info.protection & VM_PROT_EXECUTE) perms[2] = 'x';
    unsigned long ino = 0;
    unsigned dev_major = 0, dev_minor = 0;
    if (path[0]) {
      struct stat st;
      if (stat(path, &st) == 0) {
        ino = (unsigned long)st.st_ino;
        dev_major = (unsigned)((st.st_dev >> 24) & 0xff);
        dev_minor = (unsigned)(st.st_dev & 0xffffff);
      }
    }
    guest_map_path(path, sizeof(path));
    char line[1600];
    snprintf(line, sizeof(line), "%llx-%llx %s %08llx %02x:%02x %lu %s\n",
             (unsigned long long)start, (unsigned long long)(start + size), perms,
             file_off, dev_major, dev_minor, ino, path[0] ? path : "");
    if (str_append(&buf, &cap, &used, line))
      break;
    if (smaps) {
      vm_region_extended_info_data_t xi;
      mach_msg_type_number_t xc = VM_REGION_EXTENDED_INFO_COUNT;
      mach_vm_address_t xa = start;
      mach_vm_size_t xs = 0;
      mach_port_t xo = MACH_PORT_NULL;
      unsigned long rss = 0;
      if (mach_vm_region(mach_task_self(), &xa, &xs, VM_REGION_EXTENDED_INFO,
                         (vm_region_info_t)&xi, &xc, &xo) == KERN_SUCCESS) {
        rss = (unsigned long)xi.pages_resident * (unsigned long)sysconf(_SC_PAGESIZE) / 1024;
        if (xo != MACH_PORT_NULL)
          mach_port_deallocate(mach_task_self(), xo);
      }
      snprintf(line, sizeof(line),
               "Size:           %8llu kB\n"
               "KernelPageSize: %8llu kB\n"
               "MMUPageSize:    %8llu kB\n"
               "Rss:            %8lu kB\n"
               "Pss:            %8lu kB\n"
               "Shared_Clean:   %8llu kB\n"
               "Shared_Dirty:   %8llu kB\n"
               "Private_Clean:  %8llu kB\n"
               "Private_Dirty:  %8llu kB\n"
               "Anonymous:      %8llu kB\n"
               "Swap:           %8llu kB\n",
               (unsigned long long)(size / 1024),
               (unsigned long long)(sysconf(_SC_PAGESIZE) / 1024),
               (unsigned long long)(sysconf(_SC_PAGESIZE) / 1024), rss, rss,
               info.shared ? (unsigned long long)rss : 0ULL, 0ULL,
               info.shared ? 0ULL : (unsigned long long)rss, 0ULL,
               path[0] ? 0ULL : (unsigned long long)rss, 0ULL);
      if (str_append(&buf, &cap, &used, line))
        break;
    }
    addr = start + size;
    if (!size)
      break;
  }
  if (!buf) {
    buf = calloc(1, 1);
    if (!buf)
      return -1;
  }
  *out = buf;
  *len = used;
  return 0;
}

/* Escapa um campo de /proc/mounts como o Linux (espaco, tab, newline, \\). */
int eom_proc_stat_string(int pid, char **out, size_t *len) {
  char buf[1024];
  pid_stat_string(pid, NULL, buf, sizeof(buf));
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}
int eom_proc_statm_string(int pid, char **out, size_t *len) {
  struct rusage_info_v4 ri;
  memset(&ri, 0, sizeof(ri));
  unsigned long rs = 0;
  if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
    rs = (unsigned long)(ri.ri_resident_size / 4096);
  char buf[256];
  snprintf(buf, sizeof(buf), "%lu %lu 0 0 0 %lu 0\n", rs, rs, rs);
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}

/* /proc/<pid>/status for this process. Shared by the virtual file and the
 * authorized peer service. */
int eom_proc_status_string(int pid, char **out, size_t *len) {
  char buf[4096];
  int ncpu = sysctl_int("hw.ncpu", 1);
  int ppid = 1, uid = 501, gid = 20;
  int threads = proc_thread_count(pid);
  struct proc_bsdinfo bi;
  memset(&bi, 0, sizeof(bi));
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) == sizeof(bi)) {
    ppid = (int)bi.pbi_ppid;
    uid = (int)bi.pbi_uid;
    gid = (int)bi.pbi_gid;
  }
  if (g_chroot_dir && *g_chroot_dir) {
    uid = lfs_uid();
    gid = lfs_gid();
    if (pid == 1)
      ppid = 0;
  }
  unsigned long long vsize = 0, rss = 0;
  struct proc_taskinfo ti;
  memset(&ti, 0, sizeof(ti));
  if (proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) == sizeof(ti)) {
    vsize = ti.pti_virtual_size / 1024;
    rss = ti.pti_resident_size / 1024;
  }
  unsigned long long cap = uid == 0 ? 0x1ffffffffffULL : 0;
  unsigned long long mask = ncpu >= 64 ? ~0ULL : ((1ULL << ncpu) - 1);
  char name[32];
  host_proc_comm(pid, name, sizeof(name));
  snprintf(buf, sizeof(buf),
           "Name:\t%s\nState:\tS (sleeping)\nTgid:\t%d\nPid:\t%d\n"
           "PPid:\t%d\nUid:\t%d\t%d\t%d\t%d\nGid:\t%d\t%d\t%d\t%d\n"
           "VmSize:\t%llu kB\nVmRSS:\t%llu kB\n"
           "CapInh:\t%016llx\nCapPrm:\t%016llx\nCapEff:\t%016llx\n"
           "CapBnd:\t%016llx\nCapAmb:\t%016llx\nNoNewPrivs:\t0\n"
           "Seccomp:\t0\nCpus_allowed:\t%llx\nCpus_allowed_list:\t0-%d\n"
           "Mems_allowed:\t1\nMems_allowed_list:\t0\n"
           "voluntary_ctxt_switches:\t0\n"
           "nonvoluntary_ctxt_switches:\t0\nThreads:\t%d\n",
           name, pid, pid, ppid, uid, uid, uid, uid, gid, gid, gid, gid, vsize,
           rss, cap, cap, cap, cap, 0ULL, mask, ncpu - 1, threads);
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}

int eom_proc_task_status_string(int pid, int tid, char **out, size_t *len) {
  char buf[1024], name[32];
  host_proc_comm(pid, name, sizeof(name));
  snprintf(buf, sizeof(buf),
           "Name:\t%s\nState:\tS (sleeping)\nTgid:\t%d\nPid:\t%d\n"
           "PPid:\t1\nUid:\t%d\t%d\t%d\t%d\nGid:\t%d\t%d\t%d\t%d\n"
           "Threads:\t%d\n",
           name, pid, tid, lfs_uid(), lfs_uid(), lfs_uid(), lfs_uid(),
           lfs_gid(), lfs_gid(), lfs_gid(), lfs_gid(), proc_thread_count(pid));
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}
int eom_proc_task_stat_string(int pid, int tid, char **out, size_t *len) {
  char buf[1024];
  pid_stat_string(pid, NULL, buf, sizeof(buf));
  if (tid > 0 && tid != pid) {
    const char *rest = strchr(buf, ' ');
    if (rest) {
      char head[1024];
      int n = snprintf(head, sizeof(head), "%d%s", tid, rest);
      if (n > 0 && (size_t)n < sizeof(head))
        memcpy(buf, head, (size_t)n + 1);
    }
  }
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}
int eom_proc_fdinfo_list(char **out, size_t *len) {
  char list[4096];
  size_t k = 0;
  for (int i = 0; i < 1024 && k + 8 < sizeof(list); i++)
    if (fcntl(i, F_GETFD) >= 0)
      k += (size_t)snprintf(list + k, sizeof(list) - k, "%d\n", i);
  *out = strdup(list);
  if (!*out)
    return -1;
  *len = k;
  return 0;
}
int eom_proc_fdinfo_string(int fd, char **out, size_t *len) {
  int flags = fd >= 0 ? fcntl(fd, F_GETFL) : -1;
  if (flags < 0)
    return -1;
  int fdflags = fcntl(fd, F_GETFD);
  off_t pos = lseek(fd, 0, SEEK_CUR);
  struct stat st;
  unsigned long long ino = 0;
  if (pos < 0)
    pos = 0;
  if (fstat(fd, &st) == 0)
    ino = (unsigned long long)st.st_ino;
  char buf[256];
  snprintf(buf, sizeof(buf), "pos:\t%lld\nflags:\t%o\nmnt_id:\t1\nino:\t%llu\n",
           (long long)pos,
           (unsigned)(flags | (fdflags >= 0 && (fdflags & 1) ? 02000000 : 0)), ino);
  *out = strdup(buf);
  if (!*out)
    return -1;
  *len = strlen(*out);
  return 0;
}

static size_t mount_field_escape(char *dst, size_t cap, const char *src) {
  size_t n = 0;
  for (; src && *src && n + 5 < cap; src++) {
    switch (*src) {
    case ' ': memcpy(dst + n, "\\040", 4); n += 4; break;
    case '\t': memcpy(dst + n, "\\011", 4); n += 4; break;
    case '\n': memcpy(dst + n, "\\012", 4); n += 4; break;
    case '\\': memcpy(dst + n, "\\134", 4); n += 4; break;
    default: dst[n++] = *src; break;
    }
  }
  dst[n] = 0;
  return n;
}

/* Lista os dispositivos de bloco por tras dos filesystems montados.
 * /sys/block, /sys/class/block e /sys/dev/block sao derivados daqui para
 * lsblk/blkid. major/minor vem de st_rdev do noh do host (numeracao Darwin;
 * o convidado so precisa de consistencia). No chroot a lista vem do /dev
 * mapeado (sd*), nunca dos discos do host. */
typedef struct {
  char name[64];
  int maj, min;
  unsigned long long sectors;
} eom_block_t;
static int eom_block_list(eom_block_t *out, int max);

static int eom_block_list(eom_block_t *out, int max) {
  struct statfs *mnt = NULL;
  int n = getmntinfo(&mnt, MNT_NOWAIT), count = 0;
  if (g_chroot_dir && *g_chroot_dir) {
    /* Chroot: apenas os devices expostos em /dev (sd* <-> disk*). */
    const char *devroot = eom_dev_root();
    DIR *d = devroot && *devroot ? opendir(devroot) : NULL;
    struct dirent *e;
    while (d && (e = readdir(d)) && count < max) {
      if (e->d_name[0] != 's' || e->d_name[1] != 'd') continue;
      char link[EOM_PATH_CAP], target[EOM_PATH_CAP];
      snprintf(link, sizeof(link), "%s/%s", devroot, e->d_name);
      ssize_t tl = readlink(link, target, sizeof(target) - 1);
      if (tl < 0) continue;
      target[tl] = 0;
      unsigned long long sectors = 0;
      const char *tb = strrchr(target, '/');
      tb = tb ? tb + 1 : target;
      for (int i = 0; n > 0 && i < n; i++) {
        const char *mb = strrchr(mnt[i].f_mntfromname, '/');
        mb = mb ? mb + 1 : mnt[i].f_mntfromname;
        /* /dev/disk3s3 e o disco; /dev/disk3s3s1 e a fatia montada. */
        if (!strncmp(mb, tb, strlen(tb))) {
          sectors = ((unsigned long long)mnt[i].f_blocks *
                     (unsigned long long)mnt[i].f_bsize) / 512;
          break;
        }
      }
      snprintf(out[count].name, sizeof(out[count].name), "%s", e->d_name);
      out[count].maj = 8; /* SCSI block no Linux */
      out[count].min = count;
      out[count].sectors = sectors;
      count++;
    }
    if (d) closedir(d);
    return count;
  }
  for (int i = 0; n > 0 && i < n && count < max; i++) {
    const char *src = mnt[i].f_mntfromname;
    if (strncmp(src, "/dev/", 5))
      continue;
    const char *name = src + 5;
    int dup = 0;
    for (int j = 0; j < count; j++)
      if (!strcmp(out[j].name, name)) {
        dup = 1;
        break;
      }
    if (dup)
      continue;
    char host[300];
    struct stat st;
    snprintf(host, sizeof(host), "/dev/%s", name);
    int maj = 1, min = count;
    if (stat(host, &st) == 0) {
      maj = (int)major(st.st_rdev);
      min = (int)minor(st.st_rdev);
    }
    snprintf(out[count].name, sizeof(out[count].name), "%s", name);
    out[count].maj = maj;
    out[count].min = min;
    out[count].sectors = ((unsigned long long)mnt[i].f_blocks *
                          (unsigned long long)mnt[i].f_bsize) /
                         512;
    count++;
  }
  return count;
}

static eom_block_t *eom_block_find(eom_block_t *bl, int nb, const char *name) {
  for (int i = 0; i < nb; i++)
    if (!strcmp(bl[i].name, name))
      return &bl[i];
  return NULL;
}

static eom_block_t *eom_block_find_dev(eom_block_t *bl, int nb, int maj,
                                       int min) {
  for (int i = 0; i < nb; i++)
    if (bl[i].maj == maj && bl[i].min == min)
      return &bl[i];
  return NULL;
}

/* Atributos de /sys/{block,class/block,dev/block}/<id>/<sub>. */
static int block_attr(eom_block_t *b, const char *sub, char **out, size_t *len,
                      int *is_dir) {
  if (!*sub) {
    *is_dir = 1;
    *out = strdup("dev\nsize\nremovable\nro\n");
  } else if (!strcmp(sub, "dev")) {
    *out = xasprintf("%d:%d\n", b->maj, b->min);
  } else if (!strcmp(sub, "size")) {
    *out = xasprintf("%llu\n", b->sectors);
  } else if (!strcmp(sub, "removable") || !strcmp(sub, "ro")) {
    *out = strdup("0\n");
  } else {
    return 0;
  }
  *len = strlen(*out);
  return 1;
}

/* Classifica /proc[/self|/<pid>[/task/<tid>]]/{mounts,mountinfo}.
 * 1 = mounts, 2 = mountinfo, 0 = outro. Programas como o df do coreutils
 * usam /proc/<getpid()>/mountinfo e /proc/<getpid()>/mounts, nao "self". */
static int proc_mount_path(const char *p) {
  if (!p) return 0;
  if (!strcmp(p, "/proc/mounts")) return 1;
  if (strncmp(p, "/proc/", 6)) return 0;
  const char *q = p + 6;
  if (!strncmp(q, "self/", 5))
    q += 5;
  else if (!strncmp(q, "thread-self/", 12))
    q += 12;
  else {
    if (!isdigit((unsigned char)*q)) return 0;
    while (isdigit((unsigned char)*q)) q++;
    if (*q == '/') q++;
    if (!strncmp(q, "task/", 5)) {
      q += 5;
      if (!isdigit((unsigned char)*q)) return 0;
      while (isdigit((unsigned char)*q)) q++;
      if (*q == '/') q++;
    }
  }
  if (!strcmp(q, "mounts")) return 1;
  if (!strcmp(q, "mountinfo")) return 2;
  return 0;
}

/* Diretorios e valores de /proc/sys que o Linux essencial expoe. */
static const char *proc_sys_dir(const char *p) {
  if (!strcmp(p, "/proc/sys")) return "kernel\nvm\nnet\nfs\n";
  if (!strcmp(p, "/proc/sys/kernel"))
    return "hostname\nosrelease\nostype\ndomainname\npid_max\nthreads-max\n"
           "shmmax\nshmmni\nshmall\nmsgmax\nmsgmnb\nmsgmni\nsem\n"
           "random\n";
  if (!strcmp(p, "/proc/sys/kernel/random"))
    return "boot_id\nuuid\nentropy_avail\n";
  if (!strcmp(p, "/proc/sys/vm"))
    return "overcommit_memory\novercommit_ratio\nmax_map_count\nswappiness\n"
           "dirty_ratio\ndirty_background_ratio\nvfs_cache_pressure\n";
  if (!strcmp(p, "/proc/sys/net")) return "core\nipv4\n";
  if (!strcmp(p, "/proc/sys/net/core"))
    return "somaxconn\nrmem_max\nwmem_max\nnetdev_max_backlog\n";
  if (!strcmp(p, "/proc/sys/net/ipv4"))
    return "ip_local_port_range\nip_forward\ntcp_syncookies\ntcp_fin_timeout\n";
  if (!strcmp(p, "/proc/sys/fs"))
    return "file-max\nnr_open\npipe-max-size\naio-max-nr\ninotify\n";
  if (!strcmp(p, "/proc/sys/fs/inotify"))
    return "max_user_watches\nmax_user_instances\n";
  return NULL;
}

static void uuid_hex(char *out, size_t n, const unsigned char *b) {
  snprintf(out, n,
           "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
           "%02x%02x%02x%02x%02x%02x",
           b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10],
           b[11], b[12], b[13], b[14], b[15]);
}

static int proc_sys_file(const char *p, char *buf, size_t n, uint64_t mem,
                         int ncpu) {
  (void)ncpu;
  if (!strcmp(p, "/proc/sys/kernel/pid_max")) {
    snprintf(buf, n, "4194304\n");
  } else if (!strcmp(p, "/proc/sys/kernel/threads-max")) {
    unsigned long long v = mem / 8192;
    if (v > 4194304) v = 4194304;
    if (v < 1024) v = 1024;
    snprintf(buf, n, "%llu\n", v);
  } else if (!strcmp(p, "/proc/sys/kernel/shmmax")) {
    snprintf(buf, n, "%llu\n", (unsigned long long)(mem / 2));
  } else if (!strcmp(p, "/proc/sys/kernel/shmmni")) {
    snprintf(buf, n, "4096\n");
  } else if (!strcmp(p, "/proc/sys/kernel/shmall")) {
    snprintf(buf, n, "%llu\n", (unsigned long long)(mem / 2 / 4096));
  } else if (!strcmp(p, "/proc/sys/kernel/msgmax")) {
    snprintf(buf, n, "8192\n");
  } else if (!strcmp(p, "/proc/sys/kernel/msgmnb")) {
    snprintf(buf, n, "16384\n");
  } else if (!strcmp(p, "/proc/sys/kernel/msgmni")) {
    snprintf(buf, n, "32000\n");
  } else if (!strcmp(p, "/proc/sys/kernel/sem")) {
    snprintf(buf, n, "250\t32000\t32\t128\n");
  } else if (!strcmp(p, "/proc/sys/kernel/random/boot_id")) {
    /* Estavel durante o boot: deriva do horario de boot + hostname. */
    unsigned char id[16];
    uint64_t bt = (uint64_t)boottime_sec();
    unsigned h = 2166136261u;
    for (int i = 0; i < 8; i++) {
      h ^= (unsigned)(bt >> (8 * i)) & 0xff;
      h *= 16777619u;
    }
    for (int i = 0; i < 16; i++) {
      h ^= h >> 13;
      h *= 0x5bd1e995u;
      id[i] = (unsigned char)(h >> 24);
    }
    id[6] = (unsigned char)((id[6] & 0x0f) | 0x40);
    id[8] = (unsigned char)((id[8] & 0x3f) | 0x80);
    char u[40];
    uuid_hex(u, sizeof(u), id);
    snprintf(buf, n, "%s\n", u);
  } else if (!strcmp(p, "/proc/sys/kernel/random/uuid")) {
    unsigned char id[16];
    arc4random_buf(id, sizeof(id));
    id[6] = (unsigned char)((id[6] & 0x0f) | 0x40);
    id[8] = (unsigned char)((id[8] & 0x3f) | 0x80);
    char u[40];
    uuid_hex(u, sizeof(u), id);
    snprintf(buf, n, "%s\n", u);
  } else if (!strcmp(p, "/proc/sys/kernel/random/entropy_avail")) {
    snprintf(buf, n, "256\n");
  } else if (!strcmp(p, "/proc/sys/vm/overcommit_memory")) {
    snprintf(buf, n, "0\n");
  } else if (!strcmp(p, "/proc/sys/vm/overcommit_ratio")) {
    snprintf(buf, n, "50\n");
  } else if (!strcmp(p, "/proc/sys/vm/max_map_count")) {
    snprintf(buf, n, "65530\n");
  } else if (!strcmp(p, "/proc/sys/vm/swappiness")) {
    snprintf(buf, n, "60\n");
  } else if (!strcmp(p, "/proc/sys/vm/dirty_ratio")) {
    snprintf(buf, n, "20\n");
  } else if (!strcmp(p, "/proc/sys/vm/dirty_background_ratio")) {
    snprintf(buf, n, "10\n");
  } else if (!strcmp(p, "/proc/sys/vm/vfs_cache_pressure")) {
    snprintf(buf, n, "100\n");
  } else if (!strcmp(p, "/proc/sys/net/core/somaxconn")) {
    int v = sysctl_int("kern.ipc.somaxconn", 128);
    snprintf(buf, n, "%d\n", v);
  } else if (!strcmp(p, "/proc/sys/net/core/rmem_max") ||
             !strcmp(p, "/proc/sys/net/core/wmem_max")) {
    snprintf(buf, n, "212992\n");
  } else if (!strcmp(p, "/proc/sys/net/core/netdev_max_backlog")) {
    snprintf(buf, n, "1000\n");
  } else if (!strcmp(p, "/proc/sys/net/ipv4/ip_local_port_range")) {
    snprintf(buf, n, "32768\t60999\n");
  } else if (!strcmp(p, "/proc/sys/net/ipv4/ip_forward")) {
    snprintf(buf, n, "0\n");
  } else if (!strcmp(p, "/proc/sys/net/ipv4/tcp_syncookies")) {
    snprintf(buf, n, "1\n");
  } else if (!strcmp(p, "/proc/sys/net/ipv4/tcp_fin_timeout")) {
    snprintf(buf, n, "60\n");
  } else if (!strcmp(p, "/proc/sys/fs/file-max")) {
    int v = sysctl_int("kern.maxfiles", 491520);
    snprintf(buf, n, "%d\n", v);
  } else if (!strcmp(p, "/proc/sys/fs/nr_open")) {
    snprintf(buf, n, "1048576\n");
  } else if (!strcmp(p, "/proc/sys/fs/pipe-max-size")) {
    snprintf(buf, n, "1048576\n");
  } else if (!strcmp(p, "/proc/sys/fs/aio-max-nr")) {
    snprintf(buf, n, "65536\n");
  } else if (!strcmp(p, "/proc/sys/fs/inotify/max_user_watches")) {
    snprintf(buf, n, "524288\n");
  } else if (!strcmp(p, "/proc/sys/fs/inotify/max_user_instances")) {
    snprintf(buf, n, "128\n");
  } else {
    return 0;
  }
  return 1;
}

/* /proc/<pid>/limits no formato do Linux. O Darwin compartilha os mesmos
 * limites por processo para todos os pids visiveis, entao getrlimit basta. */
static const char *rlim_str(rlim_t v, char *b, size_t n) {
  if (v == RLIM_INFINITY) return "unlimited";
  snprintf(b, n, "%llu", (unsigned long long)v);
  return b;
}
static void proc_limits_string(char *out, size_t cap) {
  size_t k = (size_t)snprintf(out, cap, "%-25s %-20s %-20s %s\n", "Limit",
                             "Soft Limit", "Hard Limit", "Units");
  static const struct {
    const char *name;
    int res;
    const char *unit;
  } lim[] = {
#ifdef RLIMIT_CPU
      {"Max cpu time", RLIMIT_CPU, "seconds"},
#endif
#ifdef RLIMIT_FSIZE
      {"Max file size", RLIMIT_FSIZE, "bytes"},
#endif
#ifdef RLIMIT_DATA
      {"Max data size", RLIMIT_DATA, "bytes"},
#endif
#ifdef RLIMIT_STACK
      {"Max stack size", RLIMIT_STACK, "bytes"},
#endif
#ifdef RLIMIT_CORE
      {"Max core file size", RLIMIT_CORE, "bytes"},
#endif
#ifdef RLIMIT_RSS
      {"Max resident set", RLIMIT_RSS, "bytes"},
#endif
#ifdef RLIMIT_NPROC
      {"Max processes", RLIMIT_NPROC, "processes"},
#endif
#ifdef RLIMIT_NOFILE
      {"Max open files", RLIMIT_NOFILE, "files"},
#endif
#ifdef RLIMIT_MEMLOCK
      {"Max locked memory", RLIMIT_MEMLOCK, "bytes"},
#endif
#ifdef RLIMIT_AS
      {"Max address space", RLIMIT_AS, "bytes"},
#endif
  };
  for (size_t i = 0; i < sizeof(lim) / sizeof(lim[0]) && k < cap; i++) {
    struct rlimit rl;
    if (getrlimit(lim[i].res, &rl) < 0) continue;
    char sb[32], hb[32];
    k += (size_t)snprintf(out + k, cap - k, "%-25s %-20s %-20s %s\n",
                         lim[i].name, rlim_str(rl.rlim_cur, sb, sizeof(sb)),
                         rlim_str(rl.rlim_max, hb, sizeof(hb)), lim[i].unit);
  }
  if (k < cap)
    k += (size_t)snprintf(out + k, cap - k,
                         "%-25s %-20s %-20s %s\n"
                         "%-25s %-20s %-20s %s\n"
                         "%-25s %-20s %-20s %s\n"
                         "%-25s %-20s %-20s %s\n"
                         "%-25s %-20s %-20s %s\n"
                         "%-25s %-20s %-20s %s\n",
                         "Max file locks", "unlimited", "unlimited", "locks",
                         "Max pending signals", "unlimited", "unlimited",
                         "signals", "Max msgqueue size", "unlimited",
                         "unlimited", "bytes", "Max nice priority", "0", "0",
                         "", "Max realtime priority", "0", "0", "",
                         "Max realtime timeout", "unlimited", "unlimited", "us");
}

/* ---- AppleSMC: temperatures and fans (--sensors) ----------------------
 * Read-only SMC protocol, same structure as ../gtop/apple/smc.cpp (itself
 * adapted from btop and macpow). Values are cached briefly: a full key
 * scan is hundreds of IOKit calls and every hwmon file open would redo it. */
typedef struct {
  uint32_t data_size;
  uint32_t data_type;
  uint8_t data_attributes;
} smc_key_info_t;

typedef struct {
  uint32_t key;
  struct { uint8_t major, minor, build, reserved; uint16_t release; } vers;
  struct { uint16_t version, length; uint32_t cpu_limit, gpu_limit, mem_limit; } p_limit;
  smc_key_info_t key_info;
  uint8_t result, status, data8;
  uint32_t data32;
  uint8_t bytes[32];
} smc_key_data_t;

_Static_assert(sizeof(smc_key_data_t) == 80, "SMC request layout is part of the ABI");

enum { SMC_CPU, SMC_GPU, SMC_ANE, SMC_SOC, SMC_CATEGORIES };
static const char *const smc_category_label[SMC_CATEGORIES] = {"CPU", "GPU", "ANE", "SoC"};

typedef struct {
  int valid;
  uint64_t stamp_ms;
  int temp_ok[SMC_CATEGORIES];
  double temp[SMC_CATEGORIES];
  int fans;
  double fan[8];
} smc_snapshot_t;

static smc_snapshot_t g_smc;
static io_connect_t g_smc_conn;
static int g_smc_state; /* 0 untried, 1 ready, -1 unavailable */

static uint64_t smc_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static io_connect_t smc_connection(void) {
  if (g_smc_state)
    return g_smc_state > 0 ? g_smc_conn : 0;
  g_smc_state = -1;
  io_service_t service =
      IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSMC"));
  if (service) {
    io_connect_t conn = 0;
    if (IOServiceOpen(service, mach_task_self(), 0, &conn) == KERN_SUCCESS) {
      g_smc_conn = conn;
      g_smc_state = 1;
    }
    IOObjectRelease(service);
  }
  return g_smc_state > 0 ? g_smc_conn : 0;
}

static uint32_t smc_fourcc(const char *text) {
  return ((uint32_t)(uint8_t)text[0] << 24) | ((uint32_t)(uint8_t)text[1] << 16) |
         ((uint32_t)(uint8_t)text[2] << 8) | (uint32_t)(uint8_t)text[3];
}

static int smc_read_key(io_connect_t conn, uint32_t key, smc_key_info_t *info,
                        uint8_t *bytes) {
  smc_key_data_t in, out;
  size_t out_size = sizeof(out);
  memset(&in, 0, sizeof(in));
  memset(&out, 0, sizeof(out));
  in.key = key;
  in.data8 = 9; /* kCmdReadKeyInfo */
  if (IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_size) != KERN_SUCCESS)
    return 0;
  *info = out.key_info;
  if (!info->data_size)
    return 0;
  memset(&in, 0, sizeof(in));
  memset(&out, 0, sizeof(out));
  in.key = key;
  in.data8 = 5; /* kCmdReadBytes */
  in.key_info = *info;
  out_size = sizeof(out);
  if (IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_size) != KERN_SUCCESS)
    return 0;
  if (bytes)
    memcpy(bytes, out.bytes, sizeof(out.bytes));
  return 1;
}

static int smc_decode(uint32_t type, const uint8_t *bytes, uint32_t size,
                      double *value) {
  if (type == smc_fourcc("flt ") && size >= 4) {
    float f;
    memcpy(&f, bytes, sizeof(f));
    *value = f;
    return 1;
  }
  if (type == smc_fourcc("ioft") && size >= 8) {
    uint64_t raw;
    memcpy(&raw, bytes, sizeof(raw));
    *value = (double)raw / 65536.0;
    return 1;
  }
  if (type == smc_fourcc("sp78") && size >= 2) {
    int16_t raw = (int16_t)((bytes[0] << 8) | bytes[1]);
    *value = raw / 256.0;
    return 1;
  }
  if (type == smc_fourcc("fpe2") && size >= 2) {
    uint16_t raw = (uint16_t)((bytes[0] << 8) | bytes[1]);
    *value = raw / 4.0;
    return 1;
  }
  return 0;
}

/* One SMC pass: average plausible readings per category, then the fans. */
static void smc_refresh(void) {
  uint64_t now = smc_now_ms();
  if (g_smc.valid && now - g_smc.stamp_ms < 1000)
    return;
  memset(&g_smc, 0, sizeof(g_smc));
  g_smc.valid = 1;
  g_smc.stamp_ms = now;
  io_connect_t conn = smc_connection();
  if (!conn)
    return;
  smc_key_info_t info;
  uint8_t bytes[32];
  if (!smc_read_key(conn, smc_fourcc("#KEY"), &info, bytes))
    return;
  uint32_t count = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
                   ((uint32_t)bytes[2] << 8) | bytes[3];
  if (count > 32768)
    count = 32768;
  double sum[SMC_CATEGORIES] = {0};
  int seen[SMC_CATEGORIES] = {0};
  double all_sum = 0;
  int all_seen = 0;
  for (uint32_t index = 0; index < count; index++) {
    smc_key_data_t in, out;
    size_t out_size = sizeof(out);
    memset(&in, 0, sizeof(in));
    memset(&out, 0, sizeof(out));
    in.data8 = 8; /* kCmdReadIndex */
    in.data32 = index;
    if (IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_size) != KERN_SUCCESS)
      continue;
    if (!out.key)
      continue;
    char name[5] = {(char)(out.key >> 24), (char)(out.key >> 16),
                   (char)(out.key >> 8), (char)out.key, 0};
    if (name[0] != 'T')
      continue;
    smc_key_info_t sensor;
    if (!smc_read_key(conn, out.key, &sensor, bytes))
      continue;
    double value;
    if (!smc_decode(sensor.data_type, bytes, sensor.data_size, &value))
      continue;
    /* A powered SoC stays between 10 and 125 C; anything else is a sensor
     * that does not exist on this model. */
    if (value < 10.0 || value > 125.0)
      continue;
    int category = name[1] == 'g' ? SMC_GPU
                 : name[1] == 'a' ? SMC_ANE
                 : (name[1] == 'p' || name[1] == 'e') ? SMC_CPU
                 : SMC_SOC;
    sum[category] += value;
    seen[category]++;
    all_sum += value;
    all_seen++;
  }
  sum[SMC_SOC] = all_sum; /* SoC is the average of every sensor, like gtop */
  seen[SMC_SOC] = all_seen;
  for (int c = 0; c < SMC_CATEGORIES; c++) {
    if (!seen[c])
      continue;
    g_smc.temp_ok[c] = 1;
    g_smc.temp[c] = sum[c] / seen[c];
  }
  if (smc_read_key(conn, smc_fourcc("FNum"), &info, bytes) && info.data_size) {
    int fans = bytes[0] > 8 ? 8 : bytes[0];
    for (int f = 0; f < fans; f++) {
      char key[5] = {'F', (char)('0' + f), 'A', 'c', 0};
      smc_key_info_t fan;
      uint8_t fan_bytes[32];
      if (!smc_read_key(conn, smc_fourcc(key), &fan, fan_bytes))
        continue;
      double rpm;
      if (!smc_decode(fan.data_type, fan_bytes, fan.data_size, &rpm))
        continue;
      if (rpm < 0 || rpm > 20000)
        continue;
      g_smc.fan[g_smc.fans++] = rpm;
    }
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[SMC] refresh cpu=%.1f gpu=%.1f ane=%.1f soc=%.1f fans=%d\n",
            g_smc.temp[SMC_CPU], g_smc.temp[SMC_GPU], g_smc.temp[SMC_ANE],
            g_smc.temp[SMC_SOC], g_smc.fans);
}

/* Temperature category for a 1-based hwmon temp index (invalid ones are
 * skipped, so the listing and the files always agree). */
static int smc_temp_category(int index) {
  int k = 0;
  for (int c = 0; c < SMC_CATEGORIES; c++)
    if (g_smc.temp_ok[c] && ++k == index)
      return c;
  return -1;
}

static int smc_has_entries(void) {
  smc_refresh();
  for (int c = 0; c < SMC_CATEGORIES; c++)
    if (g_smc.temp_ok[c])
      return 1;
  return g_smc.fans > 0;
}

/* Generates /sys/class/hwmon[/hwmon0[/...]]. Returns 0 when handled. */
static int smc_hwmon_value(const char *p, char **out, size_t *len, int *is_dir) {
  if (!strcmp(p, "/sys/class/hwmon")) {
    *is_dir = 1;
    *out = strdup(smc_has_entries() ? "hwmon0\n" : "");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/hwmon/hwmon0")) {
    if (!smc_has_entries())
      return -1;
    char list[512];
    size_t n = (size_t)snprintf(list, sizeof(list), "name\n");
    int index = 0;
    for (int c = 0; c < SMC_CATEGORIES; c++) {
      if (!g_smc.temp_ok[c])
        continue;
      index++;
      n += (size_t)snprintf(list + n, sizeof(list) - n,
                            "temp%d_label\ntemp%d_input\n", index, index);
    }
    for (int f = 1; f <= g_smc.fans; f++)
      n += (size_t)snprintf(list + n, sizeof(list) - n, "fan%d_input\n", f);
    *is_dir = 1;
    *out = strdup(list);
    *len = strlen(*out);
    return 0;
  }
  if (!strncmp(p, "/sys/class/hwmon/hwmon0/", 24)) {
    smc_refresh();
    const char *attr = p + 24;
    if (!strcmp(attr, "name")) {
      *out = strdup("applesmc\n");
      *len = strlen(*out);
      return 0;
    }
    int index = 0;
    char kind[16];
    if (sscanf(attr, "temp%d_%15s", &index, kind) == 2) {
      int category = smc_temp_category(index);
      if (category < 0)
        return -1;
      if (!strcmp(kind, "label"))
        *out = xasprintf("%s\n", smc_category_label[category]);
      else if (!strcmp(kind, "input"))
        *out = xasprintf("%.0f\n", g_smc.temp[category] * 1000.0);
      else
        return -1;
      *len = strlen(*out);
      return 0;
    }
    int consumed = 0;
    if (sscanf(attr, "fan%d_input%n", &index, &consumed) == 1 &&
        attr[consumed] == '\0' && index >= 1 && index <= g_smc.fans) {
      *out = xasprintf("%.0f\n", g_smc.fan[index - 1]);
      *len = strlen(*out);
      return 0;
    }
    return -1;
  }
  return -1;
}

static int sensors_enabled(void) { return getenv("EOM_SENSORS") != NULL; }

static char *power_supply_value(const char *entry, int *is_dir) {
  CFTypeRef info = IOPSCopyPowerSourcesInfo();
  if (!info)
    return NULL;
  CFArrayRef sources = IOPSCopyPowerSourcesList(info);
  char *value = NULL;
  for (CFIndex i = 0; sources && i < CFArrayGetCount(sources); i++) {
    CFDictionaryRef battery =
        IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(sources, i));
    if (!battery)
      continue;
    CFStringRef type = CFDictionaryGetValue(battery, CFSTR(kIOPSTypeKey));
    if (!type || !CFEqual(type, CFSTR(kIOPSInternalBatteryType)) ||
        CFDictionaryGetValue(battery, CFSTR(kIOPSIsPresentKey)) == kCFBooleanFalse)
      continue;
    CFStringRef state = CFDictionaryGetValue(battery, CFSTR(kIOPSPowerSourceStateKey));
    int on_ac = state && CFEqual(state, CFSTR(kIOPSACPowerValue));
    int charging = CFDictionaryGetValue(battery, CFSTR(kIOPSIsChargingKey)) == kCFBooleanTrue;
    int current = 0, maximum = 0;
    CFNumberRef current_number = CFDictionaryGetValue(battery, CFSTR(kIOPSCurrentCapacityKey));
    CFNumberRef maximum_number = CFDictionaryGetValue(battery, CFSTR(kIOPSMaxCapacityKey));
    int has_capacity = current_number && maximum_number &&
                       CFNumberGetValue(current_number, kCFNumberIntType, &current) &&
                       CFNumberGetValue(maximum_number, kCFNumberIntType, &maximum) &&
                       current >= 0 && maximum > 0 && current <= maximum;
    const char *status = "Not charging";
    if (charging)
      status = "Charging";
    else if (!on_ac)
      status = "Discharging";
    else if (has_capacity && current == maximum)
      status = "Full";
    if (!*entry || !strcmp(entry, "/BAT0") || !strcmp(entry, "/AC0")) {
      *is_dir = 1;
      if (!*entry)
        value = strdup("BAT0\nAC0\n");
      else if (!strcmp(entry, "/AC0"))
        value = strdup("type\nonline\n");
      else
        value = strdup(has_capacity ? "type\nstatus\ncapacity\n" : "type\nstatus\n");
    } else if (!strcmp(entry, "/BAT0/type"))
      value = strdup("Battery\n");
    else if (!strcmp(entry, "/BAT0/status"))
      value = xasprintf("%s\n", status);
    else if (!strcmp(entry, "/BAT0/capacity") && has_capacity)
      value = xasprintf("%lld\n", 100LL * current / maximum);
    else if (!strcmp(entry, "/AC0/type"))
      value = strdup("Mains\n");
    else if (!strcmp(entry, "/AC0/online"))
      value = strdup(on_ac ? "1\n" : "0\n");
    break;
  }
  if (sources)
    CFRelease(sources);
  CFRelease(info);
  return value;
}

/* Gera o conteudo de um arquivo virtual. */
static int generate(const char *p, char **out, size_t *len, int *is_dir) {
  *is_dir = 0;
  if (!strcmp(p, "/dev/input"))
    return eom_gamepad_virtual_generate(p, out, len, is_dir);
  if (eom_usb_path(p))
    return eom_usb_virtual_generate(p, out, len, is_dir);
  /* /dev/x11, /dev/pulseaudio and /dev/wayland are virtual directories: their
   * entries come from the path resolver masks, never from symlinks on disk. */
  if (!strcmp(p, "/dev/x11") || !strcmp(p, "/dev/pulseaudio") ||
      !strcmp(p, "/dev/wayland")) {
    char list[1024];
    if (eom_mask_dir_list(p, list, sizeof(list)))
      return -1;
    char *dup = strdup(list);
    if (!dup)
      return -1;
    *out = dup;
    *len = strlen(dup);
    *is_dir = 1;
    return 0;
  }
  char buf[4096];
  int ncpu = sysctl_int("hw.ncpu", 1);
  uint64_t mem = sysctl_u64("hw.memsize", 512ULL * 1024 * 1024);

  const char power_supply[] = "/sys/class/power_supply";
  if (sensors_enabled() &&
      !strncmp(p, power_supply, sizeof(power_supply) - 1) &&
      (!p[sizeof(power_supply) - 1] || p[sizeof(power_supply) - 1] == '/')) {
    *out = power_supply_value(p + sizeof(power_supply) - 1, is_dir);
    if (!*out)
      return -1;
    *len = strlen(*out);
    return 0;
  }

  if (sensors_enabled() && !strncmp(p, "/sys/class/hwmon", 16) &&
      (!p[16] || p[16] == '/') && smc_hwmon_value(p, out, len, is_dir) == 0)
    return 0;

  if (!strcmp(p, "/proc") || !strcmp(p, "/proc/self") || !strcmp(p, "/proc/thread-self") ||
      !strcmp(p, "/sys") || !strcmp(p, "/sys/bus") ||
      !strcmp(p, "/sys/bus/usb") || !strcmp(p, "/sys/firmware") ||
      !strcmp(p, "/sys/firmware/devicetree") ||
      !strcmp(p, "/sys/firmware/devicetree/base") ||
      !strcmp(p, "/sys/devices/system/cpu")) {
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
        int pid = (int)k[i].kp_proc.p_pid;
        /* No chroot so aparecem os processos da sessao do convidado. */
        if (g_chroot_dir && *g_chroot_dir && !eom_guest_pid_visible(pid))
          continue;
        char line[32];
        snprintf(line, sizeof(line), "%d\n", pid);
        strlcat(full, line, cap);
      }
      free(k);
      *out = full;
      *len = strlen(*out);
      return 0;
    }
    const char *names;
    if (!strcmp(p, "/proc/self") || !strcmp(p, "/proc/thread-self"))
      names = "cmdline\nenviron\nstatus\nstat\nstatm\nmaps\nsmaps\nexe\nauxv\nfd\nfdinfo\nio\ncomm\nlimits\ncgroup\ntask\n";
    else if (!strcmp(p, "/sys"))
      names = "devices\nkernel\nclass\ndev\nbus\nfirmware\nblock\n";
    else if (!strcmp(p, "/sys/bus"))
      names = "usb\n";
    else if (!strcmp(p, "/sys/bus/usb"))
      names = "devices\n";
    else if (!strcmp(p, "/sys/firmware"))
      names = "devicetree\n";
    else if (!strcmp(p, "/sys/firmware/devicetree"))
      names = "base\n";
    else if (!strcmp(p, "/sys/firmware/devicetree/base"))
      names = "compatible\nmodel\n";
    else
      names = "online\noffline\npresent\ncpu0\n";
    *out = strdup(names);
    *len = strlen(*out);
    return 0;
  }
  {
    const char *sd = proc_sys_dir(p);
    if (sd) {
      *is_dir = 1;
      *out = strdup(sd);
      *len = strlen(*out);
      return 0;
    }
    if (proc_sys_file(p, buf, sizeof(buf), mem, ncpu)) {
      *out = strdup(buf);
      *len = strlen(*out);
      return 0;
    }
  }
  if (!strcmp(p, "/sys/kernel/mm") ||
      !strcmp(p, "/sys/kernel/mm/transparent_hugepage")) {
    *is_dir = 1;
    *out = strdup(!strcmp(p, "/sys/kernel/mm")
                      ? "transparent_hugepage\n"
                      : "enabled\ndefrag\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/kernel/mm/transparent_hugepage/enabled")) {
    *out = strdup("always madvise [never]\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/kernel/mm/transparent_hugepage/defrag")) {
    *out = strdup("[always] madvise never\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/sys/kernel/hostname")) {
    if (gethostname(buf, sizeof(buf) - 2) < 0)
      snprintf(buf, sizeof(buf), "localhost");
    size_t n = strlen(buf);
    buf[n++] = '\n';
    buf[n] = 0;
    *out = strdup(buf);
    *len = n;
    return 0;
  }
  if (!strcmp(p, "/proc/sys/kernel/osrelease")) {
    *out = strdup("6.1.0-elfonmac\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/sys/kernel/ostype")) {
    *out = strdup("Linux\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/sys/kernel/domainname")) {
    *out = strdup("(none)\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/firmware/devicetree/base/model")) {
    *out = read_sysctl_str("hw.model", "");
    if (!*out || !**out) {
      free(*out);
      *out = NULL;
      return -1;
    }
    *len = strlen(*out) + 1; /* Device-tree string properties are NUL-terminated. */
    return 0;
  }
  if (!strcmp(p, "/sys/firmware/devicetree/base/compatible")) {
    /* Lista de strings NUL-separadas, como o DT do Linux: consumidores
     * (fastfetch, lscpu) identificam o SoC pelo par vendor,model. */
    char *brand = read_sysctl_str("machdep.cpu.brand_string", "Apple Silicon");
    char dt[256];
    size_t n = 0;
    n += (size_t)snprintf(dt + n, sizeof(dt) - n, "apple,%s", brand);
    dt[n++] = '\0';
    n += (size_t)snprintf(dt + n, sizeof(dt) - n, "apple,arm-platform");
    dt[n++] = '\0';
    free(brand);
    *out = malloc(n);
    if (!*out)
      return -1;
    memcpy(*out, dt, n);
    *len = n;
    return 0;
  }
  if (!strcmp(p, "/proc/partitions")) {
    struct statfs *mnt = NULL;
    int n = getmntinfo(&mnt, MNT_NOWAIT);
    char *data = calloc(1, 8192);
    size_t k = snprintf(data, 8192, "major minor  #blocks  name\n");
    /* No chroot nao vaza os discos do host; /dev mostra o mapeamento sd*. */
    if (!(g_chroot_dir && *g_chroot_dir)) {
      for (int i = 0; n > 0 && i < n && k < 7000; i++) {
        const char *d = mnt[i].f_mntfromname;
        if (strncmp(d, "/dev/disk", 9))
          continue;
        k += snprintf(data + k, 8192 - k, "%8d %2d %12llu %s\n", 1, i,
                      (unsigned long long)(mnt[i].f_blocks / 2), d + 5);
      }
    } else {
      /* Mesmos devices da arvore /dev do chroot, em nomes Linux. */
      eom_block_t bl[64];
      int nb = eom_block_list(bl, 64);
      for (int i = 0; i < nb && k < 7000; i++)
        k += snprintf(data + k, 8192 - k, "%8d %2d %12llu %s\n", 8, bl[i].min,
                      bl[i].sectors / 2, bl[i].name);
    }
    *out = data;
    *len = strlen(data);
    return 0;
  }
  int mount_kind = proc_mount_path(p);
  if (mount_kind) {
    struct statfs *mnt = NULL;
    int n = getmntinfo(&mnt, MNT_NOWAIT);
    char *data = calloc(1, 8192);
    size_t k = 0;
    if (g_chroot_dir && *g_chroot_dir) {
      /* Chroot: so a raiz emulada e os binds, nada do host. O tipo real vem
       * do volume que hospeda o chroot: btop (only_physical) so lista mounts
       * cujo fstype apareca em /proc/filesystems, e "rootfs" nunca aparece. */
      struct statfs root_st;
      const char *root_type = "apfs";
      if (statfs(g_chroot_dir, &root_st) == 0 && root_st.f_fstypename[0])
        root_type = root_st.f_fstypename;
      /* /dev/eom: o df do busybox pula a entrada chamada "rootfs"
       * (FEATURE_SKIP_ROOTFS), e /dev/eom representa o que vem de fora. */
      if (mount_kind == 1)
        k += (size_t)snprintf(data + k, 8192 - k,
                             "/dev/eom / %s rw,relatime 0 0\n", root_type);
      else
        k += (size_t)snprintf(data + k, 8192 - k,
                             "1 0 0:1 / / rw - %s /dev/eom rw\n",
                             root_type);
    } else {
      for (int i = 0; n > 0 && i < n; i++) {
        const char *fs = mnt[i].f_fstypename;
        if (!strcmp(fs, "msdos")) fs = "vfat";
        const char *src = mnt[i].f_mntfromname[0] ? mnt[i].f_mntfromname : "none";
        char esrc[EOM_PATH_CAP], emp[EOM_PATH_CAP];
        mount_field_escape(esrc, sizeof(esrc), src);
        mount_field_escape(emp, sizeof(emp), mnt[i].f_mntonname);
        if (mount_kind == 1)
          k += snprintf(data + k, 8192 - k, "%s %s %s rw,relatime 0 0\n", esrc,
                        emp, fs);
        else
          k += snprintf(data + k, 8192 - k, "%d %d 0:%d / %s rw - %s %s rw\n",
                        i + 1, 0, i + 1, emp, fs, esrc);
        if (k > 7000)
          break;
      }
    }
    /* binds do chroot: /proc/mounts e regenerado a cada open, entao eles
     * precisam vir daqui (nao apenas do arquivo inicial em init_proc_fs). */
    for (size_t i = 0; i < eom_bind_count() && k < 7500; i++) {
      char src[EOM_PATH_CAP], tgt[EOM_PATH_CAP];
      const char *host_src = eom_bind_source(i);
      if (g_chroot_dir && *g_chroot_dir) {
        /* No chroot o convidado nao ve a origem no host; tudo que vem de fora
         * colapsa em /dev/eom (repeticoes no df sao aceitaveis). */
        host_src = "/dev/eom";
      }
      if (!mount_field_escape(src, sizeof(src), host_src) ||
          !mount_field_escape(tgt, sizeof(tgt), eom_bind_target(i)))
        continue;
      if (mount_kind == 1)
        k += (size_t)snprintf(data + k, 8192 - k, "%s %s none rw,bind 0 0\n",
                             src, tgt);
      else
        k += (size_t)snprintf(data + k, 8192 - k,
                             "%d %d 0:%d / %s rw - none %s rw\n",
                             (int)n + (int)i + 1, 0, (int)n + (int)i + 1, tgt,
                             src);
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
    guest_cmdline(*out, k);
    *len = k;
    return 0;
  }
  if (!strcmp(p, "/proc/self/environ")) {
    const char *const *env = g_guest_envp;
    int envc = g_guest_envc;
    if (!env) {
      env = (const char *const *)environ;
      envc = 0;
      while (env && env[envc])
        envc++;
    }
    size_t total = 0;
    for (int i = 0; i < envc; i++)
      total += strlen(env[i]) + 1;
    *out = calloc(1, total + 1);
    size_t k = 0;
    for (int i = 0; i < envc; i++) {
      size_t l = strlen(env[i]) + 1;
      memcpy(*out + k, env[i], l);
      k += l;
    }
    *len = k;
    return 0;
  }
  if (!strcmp(p, "/proc/self/auxv")) {
    /* The same pairs the guest stack carries, as 64-bit native-endian
     * values terminated by an AT_NULL pair, like the Linux kernel. */
    extern const uint64_t *g_guest_auxv;
    size_t pairs = 0;
    while (g_guest_auxv && g_guest_auxv[2 * pairs])
      pairs++;
    pairs++; /* AT_NULL */
    *out = calloc(1, pairs * 2 * sizeof(uint64_t));
    if (!*out)
      return -1;
    if (g_guest_auxv)
      memcpy(*out, g_guest_auxv, (pairs - 1) * 2 * sizeof(uint64_t));
    *len = pairs * 2 * sizeof(uint64_t);
    return 0;
  }
  if (!strcmp(p, "/proc/cmdline")) {
    /* Linha de boot sintetica coerente com /proc/mounts (root emulado em
     * /dev/eom). Sem ela, init scripts e fastfetch nao tem o que ler. */
    struct statfs root_st;
    const char *type = "apfs";
    if (g_chroot_dir && *g_chroot_dir && statfs(g_chroot_dir, &root_st) == 0 &&
        root_st.f_fstypename[0])
      type = root_st.f_fstypename;
    *out = xasprintf("root=/dev/eom rw rootfstype=%s\n", type);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/self/status")) {
    const char *bn = strrchr(g_elf_path, '/');
    bn = bn ? bn + 1 : g_elf_path;
    char comm[16];
    snprintf(comm, sizeof(comm), "%s", bn && *bn ? bn : "busybox");
    /* tira sufixo ".elf" comum no nome do ELF convidado */
    char *dot = strstr(comm, ".elf");
    if (dot) *dot = 0;
    snprintf(buf, sizeof(buf),
             "Name:\t%s\nState:\tS (sleeping)\nPid:\t%d\nPPid:\t%d\n"
             "Uid:\t%d\t%d\t%d\t%d\nGid:\t%d\t%d\t%d\t%d\nThreads:\t%d\n",
             comm, getpid(), getppid(), lfs_uid(), lfs_uid(), lfs_uid(),
             lfs_uid(), lfs_gid(), lfs_gid(), lfs_gid(), lfs_gid(),
             proc_thread_count(getpid()));
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/stat")) {
    /* Tempos de CPU reais do host (host_processor_info, ticks ~10ms). */
    processor_info_array_t pi = NULL;
    mach_msg_type_number_t pcnt = 0;
    natural_t ncpu_t = 0;
    unsigned long long tot[4] = {0, 0, 0, 0}; /* user nice system idle */
    char *data = calloc(1, 8192);
    size_t k = 0;
    if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &ncpu_t,
                            &pi, &pcnt) == KERN_SUCCESS && pi) {
      for (natural_t c = 0; c < ncpu_t && c < 64; c++) {
        integer_t *t = pi + c * CPU_STATE_MAX;
        /* ordem Darwin: USER, SYSTEM, IDLE, NICE -> Linux: user nice sys idle */
        k += (size_t)snprintf(data + k, 8192 - k, "cpu%u %d %d %d %d 0 0 0 0 0 0\n",
                              c, t[CPU_STATE_USER], t[CPU_STATE_NICE],
                              t[CPU_STATE_SYSTEM], t[CPU_STATE_IDLE]);
        tot[0] += (unsigned)t[CPU_STATE_USER];
        tot[1] += (unsigned)t[CPU_STATE_NICE];
        tot[2] += (unsigned)t[CPU_STATE_SYSTEM];
        tot[3] += (unsigned)t[CPU_STATE_IDLE];
      }
      vm_deallocate(mach_task_self(), (vm_address_t)pi, pcnt * sizeof(integer_t));
    } else {
      k += (size_t)snprintf(data + k, 8192 - k, "cpu0 0 0 0 0 0 0 0 0 0 0\n");
    }
    char *agg = calloc(1, 8192);
    snprintf(agg, 8192, "cpu  %llu %llu %llu %llu 0 0 0 0 0 0\n%s",
             tot[0], tot[1], tot[2], tot[3], data);
    free(data);
    int nproc_cnt = 0;
    struct kinfo_proc *kp = proc_list(&nproc_cnt);
    free(kp);
    double la[3] = {0, 0, 0};
    getloadavg(la, 3);
    (void)la;
    k = strlen(agg);
    k += (size_t)snprintf(agg + k, 8192 - k,
                          "intr %llu\nctxt %llu\nbtime %lld\n"
                          "processes %d\nprocs_running 1\nprocs_blocked 0\n",
                          tot[0] + tot[2], tot[0] + tot[2], boottime_sec(),
                          nproc_cnt);
    *out = agg;
    *len = k;
    return 0;
  }
  if (!strcmp(p, "/proc/self/stat")) {
    pid_stat_string(getpid(), "busybox", buf, sizeof(buf));
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/filesystems")) {
    /* Used by dpkg to learn the available filesystem types, and by btop to
     * decide which mounts are physical. Include the chroot backing type so
     * /dev/root is not filtered there. */
    const char *base = "nodev\tsysfs\nnodev\tproc\nnodev\ttmpfs\n"
                       "nodev\tdevtmpfs\nnodev\tdevpts\nnodev\tmqueue\n"
                       "nodev\tfuse\n\tapfs\n\text4\n";
    struct statfs root_st;
    if (g_chroot_dir && *g_chroot_dir && statfs(g_chroot_dir, &root_st) == 0 &&
        root_st.f_fstypename[0] &&
        !strstr(base, root_st.f_fstypename))
      *out = xasprintf("%s\t%s\n", base, root_st.f_fstypename);
    else
      *out = strdup(base);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/self/maps")) {
    if (!proc_maps_string(getpid(), 0, out, len))
      return 0;
    *out = strdup("");
    *len = 0;
    return 0;
  }
  if (!strcmp(p, "/proc/self/exe")) {
    char exe[EOM_PATH_CAP];
    guest_exe_path(exe, sizeof(exe));
    *out = strdup(exe);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/cpuinfo")) {
    /* Report the host brand without inventing per-core MIDR values. */
    char *brand = read_sysctl_str("machdep.cpu.brand_string", "Apple CPU");
    size_t cap = 256 + (size_t)ncpu * 420;
    char *ci = malloc(cap);
    if (!ci) {
      free(brand);
      return -1;
    }
    size_t k = 0;
    for (int i = 0; i < ncpu; i++)
      k += (size_t)snprintf(ci + k, cap - k,
                           "processor\t: %d\n"
                           "BogoMIPS\t: 100.00\n"
                           "Features\t: fp asimd evtstrm aes pmull sha1 sha2 "
                           "crc32 atomics fphp asimdhp cpuid asimdrdm lrcpc "
                           "dcpop asimddp\n"
                           "CPU architecture: 8\n"
                           "Hardware\t: %s\n"
                           "model name\t: %s\n"
                           "cpu cores\t: %d\n\n",
                           i, brand, brand, ncpu);
    free(brand);
    *out = ci;
    *len = k;
    return 0;
  }
  if (!strcmp(p, "/proc/meminfo")) {
    /* Valores do host: hw.memsize para o total e as estatisticas de VM do
     * kernel para livre/disponivel (o que o fastfetch/free mostram). */
    uint64_t freeb = mem / 4, cached = 0, active = 0, inactive = 0;
    uint64_t anon = 0, wired = 0;
    vm_statistics64_data_t vs;
    mach_msg_type_number_t vc = HOST_VM_INFO64_COUNT;
    uint64_t page = (uint64_t)sysconf(_SC_PAGESIZE);
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                          (host_info64_t)&vs, &vc) == KERN_SUCCESS) {
      freeb = (uint64_t)vs.free_count * page;
      cached = ((uint64_t)vs.inactive_count + vs.purgeable_count) * page;
      active = (uint64_t)vs.active_count * page;
      inactive = (uint64_t)vs.inactive_count * page;
      anon = (uint64_t)vs.internal_page_count * page;
      wired = (uint64_t)vs.wire_count * page;
    }
    uint64_t avail = freeb + cached + (uint64_t)0;
    if (avail > mem)
      avail = mem;
    snprintf(buf, sizeof(buf),
             "MemTotal:       %llu kB\nMemFree:        %llu kB\n"
             "MemAvailable:   %llu kB\nBuffers:         %llu kB\n"
             "Cached:         %llu kB\nSwapCached:     %llu kB\n"
             "Active:         %llu kB\nInactive:       %llu kB\n"
             "SwapTotal:      %llu kB\nSwapFree:       %llu kB\n"
             "Dirty:          %llu kB\nWriteback:      %llu kB\n"
             "AnonPages:      %llu kB\nMapped:         %llu kB\n"
             "Shmem:          %llu kB\nSlab:           %llu kB\n"
             "SReclaimable:   %llu kB\nSUnreclaim:     %llu kB\n"
             "PageTables:     %llu kB\nCommitLimit:    %llu kB\n"
             "Committed_AS:   %llu kB\n",
             (unsigned long long)(mem / 1024),
             (unsigned long long)(freeb / 1024),
             (unsigned long long)(avail / 1024),
             (unsigned long long)0,
             (unsigned long long)(cached / 1024),
             (unsigned long long)0,
             (unsigned long long)(active / 1024),
             (unsigned long long)(inactive / 1024),
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)(anon / 1024),
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)0,
             (unsigned long long)(wired / 1024),
             (unsigned long long)0,
             (unsigned long long)(mem / 1024),
             (unsigned long long)((mem - avail) / 1024));
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/vmstat")) {
    /* Contadores de VM do host no formato chave/valor do Linux: e o que o
     * vmstat (procps) le para montar a primeira linha. */
    vm_statistics64_data_t vs;
    mach_msg_type_number_t vc = HOST_VM_INFO64_COUNT;
    memset(&vs, 0, sizeof(vs));
    (void)host_statistics64(mach_host_self(), HOST_VM_INFO64,
                            (host_info64_t)&vs, &vc);
    snprintf(buf, sizeof(buf),
             "nr_free_pages %llu\nnr_active_file %llu\n"
             "nr_inactive_file %llu\nnr_anon_pages %llu\nnr_wired %llu\n"
             "pgpgin %llu\npgpgout %llu\npswpin 0\npswpout 0\n"
             "pgfault %llu\npgmajfault %llu\n",
             (unsigned long long)vs.free_count,
             (unsigned long long)vs.active_count,
             (unsigned long long)vs.inactive_count,
             (unsigned long long)vs.internal_page_count,
             (unsigned long long)vs.wire_count,
             (unsigned long long)vs.pageins,
             (unsigned long long)vs.pageouts,
             (unsigned long long)vs.faults,
             (unsigned long long)vs.pageins);
    *out = strdup(buf);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/swaps")) {
    *out = strdup("Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/devices")) {
    *out = strdup(
        "Character devices:\n"
        "  1 mem\n  4 tty\n  5 /dev/tty\n  5 /dev/console\n  5 /dev/ptmx\n"
        " 10 misc\n 13 input\n 29 fb\n128 ptm\n136 pts\n180 usb\n\n"
        "Block devices:\n  1 ramdisk\n  7 loop\n 14 sd\n 65 sd\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/misc")) {
    *out = strdup(" 55 fuse\n 63 device-mapper\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/execdomains")) {
    *out = strdup("0-0\tLinux\t\t[kernel]\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/tty/drivers")) {
    *out = strdup("/dev/tty            /dev/tty        5       0 system:/dev/tty\n"
                  "/dev/console        /dev/console    5       1 system:console\n"
                  "/dev/ptmx           /dev/ptmx       5       2 system\n"
                  "/dev/pts            /dev/pts      136 0-1048575 pty:slave\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/consoles")) {
    *out = strdup("tty0                 -WU (ECp)    4:0\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/proc/pressure") || !strcmp(p, "/proc/pressure/cpu") ||
      !strcmp(p, "/proc/pressure/io") || !strcmp(p, "/proc/pressure/memory")) {
    if (!strcmp(p, "/proc/pressure")) {
      *is_dir = 1;
      *out = strdup("cpu\nio\nmemory\n");
      *len = strlen(*out);
      return 0;
    }
    *out = strdup(!strcmp(p, "/proc/pressure/cpu")
                      ? "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                      : "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n"
                        "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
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
    static const char hdr[] =
        "Inter-|   Receive                                                |  Transmit\n"
        " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n";
    char *data = calloc(1, 8192);
    size_t n = (size_t)snprintf(data, 8192, "%s", hdr);
    struct ifaddrs *ifap = lfs_ifaddrs();
    char seen[32][16];
    int nseen = 0;
    if (ifap) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (!i->ifa_addr || !lfs_iface_allowed(i->ifa_name)) continue;
        int dup = 0;
        for (int k = 0; k < nseen; k++)
          if (!strcmp(seen[k], i->ifa_name)) dup = 1;
        if (dup) continue;
        if (nseen >= 32) break;
        snprintf(seen[nseen++], 16, "%s", i->ifa_name);
        ifstat_t st;
        if (ifstat_get(i->ifa_name, &st) < 0)
          memset(&st, 0, sizeof(st));
        n += (size_t)snprintf(data + n, 8192 - n,
                              "  %s: %llu %llu %llu %llu 0 0 0 %llu %llu %llu %llu 0 0 %llu 0 0\n",
                              i->ifa_name,
                              (unsigned long long)st.ibytes,
                              (unsigned long long)st.ipackets,
                              (unsigned long long)st.ierrors,
                              (unsigned long long)st.iqdrops,
                              (unsigned long long)st.imcasts,
                              (unsigned long long)st.obytes,
                              (unsigned long long)st.opackets,
                              (unsigned long long)st.oerrors,
                              (unsigned long long)st.collisions);
      }
    }
    *out = data;
    *len = n;
    return 0;
  }
  if (!strcmp(p, "/proc/net/route")) {
    char *data = calloc(1, 8192);
    size_t n = (size_t)snprintf(data, 8192,
        "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n");
    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_DUMP, 0};
    size_t need = 0;
    if (sysctl(mib, 6, NULL, &need, NULL, 0) == 0 && need) {
      char *buf = malloc(need);
      if (buf && sysctl(mib, 6, buf, &need, NULL, 0) == 0) {
        char *endbuf = buf + need;
        for (char *q = buf; q + sizeof(struct rt_msghdr) <= endbuf;) {
          struct rt_msghdr *rtm = (struct rt_msghdr *)q;
          if (rtm->rtm_msglen < sizeof(*rtm) || q + rtm->rtm_msglen > endbuf)
            break;
          struct sockaddr *dst = NULL, *gw = NULL, *mask = NULL;
          char *s = (char *)(rtm + 1);
          for (int bit = 0; bit < 8; bit++) {
            if (!(rtm->rtm_addrs & (1 << bit))) continue;
            struct sockaddr *cur = (struct sockaddr *)s;
            if (cur->sa_len == 0) break;
            if (bit == RTAX_DST) dst = cur;
            else if (bit == RTAX_GATEWAY) gw = cur;
            else if (bit == RTAX_NETMASK) mask = cur;
            s += (cur->sa_len + 3) & ~3u;
            if (s > q + rtm->rtm_msglen) break;
          }
          q += rtm->rtm_msglen;
          if (!dst || dst->sa_family != AF_INET)
            continue;
          char ifname[IFNAMSIZ] = {0};
          if_indextoname(rtm->rtm_index, ifname);
          if (!lfs_iface_allowed(ifname))
            continue;
          uint32_t d = 0, g = 0, mk = 0xffffffffu;
          memcpy(&d, &((struct sockaddr_in *)dst)->sin_addr, 4);
          if (gw && gw->sa_family == AF_INET)
            memcpy(&g, &((struct sockaddr_in *)gw)->sin_addr, 4);
          if (mask && mask->sa_family == AF_INET)
            memcpy(&mk, &((struct sockaddr_in *)mask)->sin_addr, 4);
          int flags = (rtm->rtm_flags & RTF_UP ? 1 : 0) |
                      (rtm->rtm_flags & RTF_GATEWAY ? 2 : 0) |
                      (rtm->rtm_flags & RTF_HOST ? 4 : 0);
          n += (size_t)snprintf(data + n, 8192 - n,
                                "%s\t%08X\t%08X\t%04X\t0\t0\t0\t%08X\t0\t0\t0\n",
                                ifname, d, g, flags, mk);
          if (n > 7000)
            break;
        }
      }
      free(buf);
    }
    *out = data;
    *len = n;
    return 0;
  }
  if (!strncmp(p, "/proc/net/", 10)) {
    const char *name = p + 10;
    const char *data = NULL;
    if (!strcmp(name, "tcp") || !strcmp(name, "tcp6") ||
        !strcmp(name, "udp") || !strcmp(name, "udp6") ||
        !strcmp(name, "raw") || !strcmp(name, "raw6"))
      data = "  sl  local_address rem_address   st tx_queue rx_queue tr "
             "tm->when retrnsmt   uid  timeout inode\n";
    else if (!strcmp(name, "unix"))
      data = "Num       RefCount Protocol Flags    Type St Inode Path\n";
    else if (!strcmp(name, "arp"))
      data = "IP address       HW type     Flags       HW address            "
             "Mask     Device\n";
    else if (!strcmp(name, "igmp"))
      data = "Idx\tDevice    : Count Querier\tGroup    Users Timer\tReporter\n";
    if (data) {
      *out = strdup(data);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(name, "if_inet6")) {
      char *d = calloc(1, 8192);
      size_t k = 0;
      struct ifaddrs *ifap = lfs_ifaddrs();
      for (struct ifaddrs *i = ifap; i && k < 7000; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET6 ||
            !lfs_iface_allowed(i->ifa_name))
          continue;
        struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)i->ifa_addr;
        const unsigned char *b = (const unsigned char *)&a6->sin6_addr;
        for (int j = 0; j < 16; j++)
          k += (size_t)snprintf(d + k, 8192 - k, "%02x", b[j]);
        unsigned plen = 0;
        if (i->ifa_netmask) {
          const unsigned char *m =
              (const unsigned char *)&((struct sockaddr_in6 *)i->ifa_netmask)
                   ->sin6_addr;
          for (int j = 0; j < 16; j++)
            for (int bit = 7; bit >= 0; bit--)
              if (m[j] & (1u << bit)) plen++;
        }
        k += (size_t)snprintf(d + k, 8192 - k,
                             " %02x %02x %02x %02x %s\n", (unsigned)if_nametoindex(i->ifa_name),
                             plen, 0, 0x80, i->ifa_name);
      }
      *out = d;
      *len = k;
      return 0;
    }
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
  if (!strcmp(p, "/proc/sysvipc")) {
    *is_dir = 1;
    *out = strdup("shm\nmsg\nsem\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strncmp(p, "/proc/sysvipc/", 14)) {
    const char *kind = p + 14;
    if (!strcmp(kind, "shm") || !strcmp(kind, "msg") || !strcmp(kind, "sem")) {
      char *d = calloc(1, 65536);
      if (!d) return -1;
      int n = eom_ipc_dump(kind, d, 65536);
      if (n < 0) {
        free(d);
        return -1;
      }
      *out = d;
      *len = (size_t)n;
      return 0;
    }
  }
  if (!strncmp(p, "/proc/", 6)) {
    char rest[EOM_PATH_CAP];
    if (snprintf(rest, sizeof(rest), "%s", p + 6) >= (int)sizeof(rest)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    char *slash = strchr(rest, '/');
    if (slash) {
      int pid = 0;
      const char *what = slash + 1;
      while (*what == '/') what++;
      if (!strncmp(rest, "self/", 5)) {
        pid = getpid();
        what = rest + 5;
      } else if (!strncmp(rest, "thread-self/", 12)) {
        pid = getpid();
        what = rest + 12;
        extern __thread int g_guest_tid;
        int tid = g_guest_tid ? g_guest_tid : pid;
        if (!strcmp(what, "stat")) return eom_proc_task_stat_string(pid, tid, out, len);
        if (!strcmp(what, "status")) return eom_proc_task_status_string(pid, tid, out, len);
      } else {
        char *end = NULL;
        long value = strtol(rest, &end, 10);
        if (end != slash || value <= 0 || value > INT_MAX) {
          errno = ENOENT;
          return -1;
        }
        pid = (int)value;
      }
      if (pid > 0) {
        if (pid == getpid() && !strcmp(what, "auxv"))
          return generate("/proc/self/auxv", out, len, is_dir);
        char name[32];
        host_proc_comm(pid, name, sizeof(name));
        if (!strncmp(what, "fdinfo", 6) && (what[6] == 0 || what[6] == '/')) {
          if (pid != getpid()) {
            uint32_t arg = what[6] ? (uint32_t)atoi(what + 7) : 0;
            if (!what[6])
              *is_dir = 1;
            if (eom_peer_proc_for_pid(pid,
                                  what[6] ? EOM_PEER_KIND_FDINFO
                                          : EOM_PEER_KIND_FDINFO_DIR,
                                  arg, out, len) >= 0)
              return 0;
            return -1;
          }
          if (!what[6]) {
            *is_dir = 1;
            return eom_proc_fdinfo_list(out, len);
          }
          return eom_proc_fdinfo_string(atoi(what + 7), out, len);
        }
        if (!strcmp(what, "status")) {
          if (pid != getpid() &&
              eom_peer_proc_for_pid(pid, EOM_PEER_KIND_STATUS, 0, out, len) >= 0)
            return 0;
          /* Never expose an empty status: parsers assume at least Name/Pid. */
          return eom_proc_status_string(pid, out, len);
        }
        if (!strcmp(what, "stat")) {
          if (pid != getpid() &&
              eom_peer_proc_for_pid(pid, EOM_PEER_KIND_STAT, 0, out, len) >= 0)
            return 0;
          /* An empty stat file crashes BusyBox ps (strchr(buf, ')') is
           * dereferenced without a NULL check): always emit a valid line. */
          return eom_proc_stat_string(pid, out, len);
        }
        if (!strcmp(what, "statm")) {
          if (pid != getpid() &&
              eom_peer_proc_for_pid(pid, EOM_PEER_KIND_STATM, 0, out, len) >= 0)
            return 0;
          return eom_proc_statm_string(pid, out, len);
        }
        if (!strcmp(what, "environ")) {
          if (pid == getpid()) {
            const char *const *env = g_guest_envp;
            int envc = g_guest_envc;
            if (!env) {
              env = (const char *const *)environ;
              envc = 0;
              while (env && env[envc])
                envc++;
            }
            size_t total = 0;
            for (int i = 0; i < envc; i++)
              total += strlen(env[i]) + 1;
            *out = calloc(1, total + 1);
            size_t kk = 0;
            for (int i = 0; i < envc; i++) {
              size_t l = strlen(env[i]) + 1;
              memcpy(*out + kk, env[i], l);
              kk += l;
            }
            *len = kk;
          } else {
            *out = calloc(1, 1);
            *len = 0;
          }
          return 0;
        }
        if (!strcmp(what, "maps") || !strcmp(what, "smaps")) {
          int want_smaps = !strcmp(what, "smaps");
          const char *pid1_maps =
              "400000-524000 r-xp 00000000 00:00 0  /bin/busybox\n"
              "100000000-101000000 rw-p 00000000 00:00 0  [heap]\n"
              "16f000000-16f800000 rw-p 00000000 00:00 0  [stack]\n";
          if (pid == 1) {
            if (want_smaps) {
              const char *stats =
                  "Size:                1168 kB\n"
                  "KernelPageSize:        4 kB\n"
                  "MMUPageSize:           4 kB\n"
                  "Rss:                  1168 kB\n"
                  "Pss:                  1168 kB\n"
                  "Shared_Clean:            0 kB\n"
                  "Shared_Dirty:            0 kB\n"
                  "Private_Clean:           0 kB\n"
                  "Private_Dirty:        1168 kB\n"
                  "Referenced:           1168 kB\n"
                  "Anonymous:            1168 kB\n"
                  "Swap:                    0 kB\n"
                  "VmFlags: rd wr mr mw me\n";
              /* The loop appends maps+stats three times. */
              size_t cap = 3 * (strlen(pid1_maps) + strlen(stats)) + 1;
              *out = calloc(1, cap);
              for (int i = 0; i < 3; i++) {
                strcat(*out, pid1_maps);
                strcat(*out, stats);
              }
            } else {
              *out = strdup(pid1_maps);
            }
            if (!*out) return -1;
            *len = strlen(*out);
            return 0;
          } else if (pid == getpid() &&
                     !proc_maps_string(pid, want_smaps, out, len)) {
            return 0;
          } else if (pid != getpid()) {
            /* Another guest process of this session: ask its authorized
             * peer service for its own maps/smaps. */
            if (eom_peer_proc_for_pid(pid,
                                      want_smaps ? EOM_PEER_KIND_SMAPS
                                                 : EOM_PEER_KIND_MAPS,
                                      0, out, len) >= 0)
              return 0;
          }
          errno = ENOENT;
          return -1;
        }
        if (!strcmp(what, "task")) {
          *is_dir = 1;
          extern int eom_guest_thread_list(int *tids, int max);
          int tids[256];
          if (pid != getpid() &&
              eom_peer_proc_for_pid(pid, EOM_PEER_KIND_TASK, 0, out, len) >= 0)
            return 0;
          int n = pid == getpid() ? eom_guest_thread_list(tids, 256) : 0;
          if (n <= 0) {
            tids[0] = pid;
            n = 1;
          }
          char list[4096];
          size_t k = 0;
          for (int i = 0; i < n && k + 16 < sizeof(list); i++)
            k += (size_t)snprintf(list + k, sizeof(list) - k, "%d\n", tids[i]);
          *out = strndup(list, k);
          *len = k;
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
          /* A task directory exists only while its thread does: the sandbox
           * stops a thread and waits for /proc/self/task/<tid> to vanish. */
          extern int eom_guest_tid_to_pthread(int tid, pthread_t *out);
          pthread_t thread;
          int tid = atoi(sub);
          int registered = tid != pid && eom_guest_tid_to_pthread(tid, &thread) == 0;
          if (getenv("LFS_DEBUG"))
            fprintf(stderr, "[LFS] task pid=%d tid=%d known=%d host=%d\n", pid, tid,
                    tid == pid || registered, (int)getpid());
          if (tid <= 0 || (pid == getpid() && tid != pid && !registered))
            return -1;
          /* /proc/<pid>/task/<tid>/stat | status */
          const char *file = strrchr(sub, '/');
          file = file ? file + 1 : sub;
          if (!strcmp(file, "stat")) {
            if (pid != getpid() &&
                eom_peer_proc_for_pid(pid, EOM_PEER_KIND_TASK_STAT, (uint32_t)tid,
                                      out, len) >= 0)
              return 0;
            return eom_proc_task_stat_string(pid, tid, out, len);
          }
          if (!strcmp(file, "status")) {
            if (pid != getpid() &&
                eom_peer_proc_for_pid(pid, EOM_PEER_KIND_TASK_STATUS, (uint32_t)tid,
                                      out, len) >= 0)
              return 0;
            return eom_proc_task_status_string(pid, tid, out, len);
          }
          if (!strchr(sub, '/') || !strcmp(file, "")) {
            *is_dir = 1;
            *out = strdup("stat\nstatus\n");
            if (!*out) return -1;
            *len = strlen(*out);
            return 0;
          }
          errno = ENOENT;
          return -1;
        }
        if (!strcmp(what, "cmdline")) {
          if (pid == getpid() && g_argc > 0) {
            size_t total = 0;
            for (int i = 0; i < g_argc; i++)
              total += strlen(g_argv[i]) + 1;
            *out = calloc(1, total ? total : 1);
            if (!*out)
              return -1;
            size_t k = 0;
            for (int i = 0; i < g_argc; i++) {
              size_t l = strlen(g_argv[i]) + 1;
              memcpy(*out + k, g_argv[i], l);
              k += l;
            }
            guest_cmdline(*out, k);
            *len = k;
            return 0;
          }
          if (g_chroot_dir && *g_chroot_dir && pid == 1) {
            *out = strdup("init");
            *len = 5; /* "init\0" */
            return 0;
          }
          size_t alen = host_proc_argv(pid, buf, sizeof(buf));
          if (alen) {
            *out = malloc(alen);
            if (!*out)
              return -1;
            memcpy(*out, buf, alen);
            guest_cmdline(*out, alen);
            *len = alen;
            return 0;
          }
          size_t n = strlen(name);
          *out = malloc(n + 1);
          if (!*out)
            return -1;
          memcpy(*out, name, n);
          (*out)[n] = '\0'; /* Linux cmdline is a NUL-separated byte stream. */
          *len = n + 1;
          return 0;
        }
        if (!strcmp(what, "io")) {
          /* btop/iotop leem read_bytes/write_bytes daqui. */
          uint64_t rb = 0, wb = 0, lw = 0;
          if (!(g_chroot_dir && *g_chroot_dir && pid == 1)) {
            struct rusage_info_v4 ri;
            memset(&ri, 0, sizeof(ri));
            if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0) {
              rb = ri.ri_diskio_bytesread;
              wb = ri.ri_diskio_byteswritten;
              lw = ri.ri_logical_writes;
            }
          }
          snprintf(buf, sizeof(buf),
                   "rchar: %llu\nwchar: %llu\nsyscr: 0\nsyscw: %llu\n"
                   "read_bytes: %llu\nwrite_bytes: %llu\n"
                   "cancelled_write_bytes: 0\n",
                   (unsigned long long)rb, (unsigned long long)wb,
                   (unsigned long long)lw, (unsigned long long)rb,
                   (unsigned long long)wb);
          *out = strdup(buf);
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "comm")) {
          *out = xasprintf("%s\n", name);
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "net") || !strncmp(what, "net/", 4)) {
          if (!strcmp(what, "net")) {
            *is_dir = 1;
            *out = strdup("dev\nroute\narp\ntcp\ntcp6\nudp\nudp6\nraw\nraw6\n"
                          "unix\nif_inet6\n");
            *len = strlen(*out);
            return 0;
          }
          char np[512];
          snprintf(np, sizeof(np), "/proc/net/%s", what + 4);
          return generate(np, out, len, is_dir);
        }
        if (!strcmp(what, "cgroup")) {
          *out = strdup("0::/\n");
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "ionice")) {
          /* psutil (used by Terminator) aborts the app when this is
           * missing; the default scheduling class is none/prio 0. */
          *out = strdup("none: prio 0\n");
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "limits")) {
          char lb[2048];
          proc_limits_string(lb, sizeof(lb));
          *out = strdup(lb);
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "oom_score") || !strcmp(what, "oom_score_adj")) {
          unsigned score = 0;
          if (!strcmp(what, "oom_score") &&
              !(g_chroot_dir && *g_chroot_dir && pid == 1)) {
            struct rusage_info_v4 ri;
            memset(&ri, 0, sizeof(ri));
            if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0 &&
                mem)
              score = (unsigned)((ri.ri_resident_size * 1000) / mem);
            if (score > 1000) score = 1000;
          }
          *out = xasprintf("%u\n", score);
          *len = strlen(*out);
          return 0;
        }
        if (!strcmp(what, "ns") || !strncmp(what, "ns/", 3)) {
          static const char *const ns[] = {
              "cgroup", "ipc", "mnt", "net", "pid", "pid_for_children",
              "time", "time_for_children", "user", "uts"};
          if (!strcmp(what, "ns")) {
            *is_dir = 1;
            char *d = calloc(1, 512);
            size_t k = 0;
            for (size_t i = 0; i < sizeof(ns) / sizeof(ns[0]); i++)
              k += (size_t)snprintf(d + k, 512 - k, "%s\n", ns[i]);
            *out = d;
            *len = k;
            return 0;
          }
          const char *sub = what + 3;
          for (size_t i = 0; i < sizeof(ns) / sizeof(ns[0]); i++) {
            if (strcmp(ns[i], sub)) continue;
            unsigned ino = 4026531840u;
            for (const char *q = sub; *q; q++)
              ino = ino * 131u + (unsigned char)*q;
            *out = xasprintf("%s:[%u]\n", sub, ino);
            *len = strlen(*out);
            return 0;
          }
          return -1;
        }
        return -1;
      }
    }
  }

  if (!strcmp(p, "/sys/devices/system/cpu/online") ||
      !strcmp(p, "/sys/devices/system/cpu/present") ||
      !strcmp(p, "/sys/devices/system/cpu/possible")) {
    if (ncpu <= 1)
      *out = strdup("0\n");
    else
      *out = xasprintf("0-%d\n", ncpu - 1);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/devices/system/cpu/kernel_max")) {
    *out = xasprintf("%d\n", ncpu - 1);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/devices/system/cpu/isolated") ||
      !strcmp(p, "/sys/devices/system/cpu/nohz_full")) {
    *out = strdup("\n");
    *len = 1;
    return 0;
  }
  if (!strcmp(p, "/sys/devices/system/cpu/offline")) {
    *out = strdup("\n");
    *len = 1;
    return 0;
  }
  if (!strcmp(p, "/sys/devices/system/cpu/cpu0") ||
      !strcmp(p, "/sys/devices/system/cpu/cpu0/online")) {
    if (!strcmp(p, "/sys/devices/system/cpu/cpu0")) {
      *is_dir = 1;
      *out = strdup("online\ntopology\n");
    } else {
      *out = strdup("1\n");
    }
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/devices/system/cpu/cpu0/topology")) {
    *is_dir = 1;
    *out = strdup("core_id\nphysical_package_id\ncore_siblings\n"
                  "core_siblings_list\nthread_siblings\nthread_siblings_list\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strncmp(p, "/sys/devices/system/cpu/cpu0/topology/", 38)) {
    const char *attr = p + 38;
    unsigned long long mask = ncpu >= 64 ? ~0ULL : ((1ULL << ncpu) - 1);
    if (!strcmp(attr, "core_id") || !strcmp(attr, "physical_package_id"))
      *out = strdup("0\n");
    else if (!strcmp(attr, "core_siblings"))
      *out = xasprintf("%llx\n", mask);
    else if (!strcmp(attr, "core_siblings_list"))
      *out = xasprintf("0-%d\n", ncpu - 1);
    else if (!strcmp(attr, "thread_siblings"))
      *out = strdup("1\n");
    else if (!strcmp(attr, "thread_siblings_list"))
      *out = strdup("0\n");
    else
      return -1;
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/bus/usb/devices") ||
      !strcmp(p, "/sys/kernel") || !strcmp(p, "/sys/devices") ||
      !strcmp(p, "/sys/devices/system") || !strcmp(p, "/sys/class") ||
      !strcmp(p, "/sys/dev")) {
    *is_dir = 1;
    char class_names[96];
    const char *names = !strcmp(p, "/sys/kernel")
                            ? "ostype\nosrelease\nhostname\nmm\n"
                            : !strcmp(p, "/sys/devices")
                                  ? "system\n"
                                  : !strcmp(p, "/sys/devices/system")
                                        ? "cpu\n"
                                        : !strcmp(p, "/sys/class")
                                              ? (snprintf(class_names, sizeof(class_names),
                                                          "block\nnet\ndrm\n%s%s",
                                                          sensors_enabled() ? "power_supply\n" : "",
                                                          sensors_enabled() ? "hwmon\n" : ""),
                                                 class_names)
                                              : !strcmp(p, "/sys/dev")
                                                    ? "block\nchar\n"
                                                    : "";
    *out = strdup(names);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/dev/char")) {
    *is_dir = 1;
    *out = strdup("");
    *len = 0;
    return 0;
  }
  if (!strcmp(p, "/sys/block") || !strcmp(p, "/sys/class/block")) {
    eom_block_t bl[64];
    int nb = eom_block_list(bl, 64);
    char *data = calloc(1, 4096);
    size_t k = 0;
    for (int i = 0; i < nb; i++)
      k += (size_t)snprintf(data + k, 4096 - k, "%s\n", bl[i].name);
    *is_dir = 1;
    *out = data;
    *len = k;
    return 0;
  }
  if (!strncmp(p, "/sys/block/", 11) || !strncmp(p, "/sys/class/block/", 17)) {
    const char *rest = p + (!strncmp(p, "/sys/block/", 11) ? 11 : 17);
    const char *slash = strchr(rest, '/');
    size_t nl = slash ? (size_t)(slash - rest) : strlen(rest);
    char name[64];
    if (nl && nl < sizeof(name)) {
      memcpy(name, rest, nl);
      name[nl] = 0;
      eom_block_t bl[64];
      int nb = eom_block_list(bl, 64);
      eom_block_t *b = eom_block_find(bl, nb, name);
      if (b && block_attr(b, slash ? slash + 1 : "", out, len, is_dir))
        return 0;
    }
  }
  if (!strcmp(p, "/sys/dev/block")) {
    eom_block_t bl[64];
    int nb = eom_block_list(bl, 64);
    char *data = calloc(1, 4096);
    size_t k = 0;
    for (int i = 0; i < nb; i++)
      k += (size_t)snprintf(data + k, 4096 - k, "%d:%d\n", bl[i].maj,
                            bl[i].min);
    *is_dir = 1;
    *out = data;
    *len = k;
    return 0;
  }
  if (!strncmp(p, "/sys/dev/block/", 15)) {
    const char *rest = p + 15;
    int maj = 0, min = 0;
    if (sscanf(rest, "%d:%d", &maj, &min) == 2) {
      const char *slash = strchr(rest, '/');
      eom_block_t bl[64];
      int nb = eom_block_list(bl, 64);
      eom_block_t *b = eom_block_find_dev(bl, nb, maj, min);
      if (b && block_attr(b, slash ? slash + 1 : "", out, len, is_dir))
        return 0;
    }
  }
  if (!strcmp(p, "/sys/kernel/ostype")) {
    *out = strdup("Linux\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/kernel/osrelease")) {
    *out = strdup("6.1.0-elfonmac\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/kernel/hostname")) {
    char hn[256] = {0};
    gethostname(hn, sizeof(hn) - 1);
    *out = xasprintf("%s\n", hn);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/drm")) {
    /* One synthetic Apple GPU plus the render node exposed in /dev/dri.
     * The device-tree modalias is the format fastfetch and other sysfs
     * consumers parse on non-PCI platforms. */
    *is_dir = 1;
    *out = strdup("card0\nrenderD128\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/drm/card0") || !strcmp(p, "/sys/class/drm/renderD128")) {
    *is_dir = 1;
    *out = strdup("device\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/drm/card0/device") ||
      !strcmp(p, "/sys/class/drm/renderD128/device")) {
    *is_dir = 1;
    *out = strdup("modalias\n");
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/drm/card0/device/modalias") ||
      !strcmp(p, "/sys/class/drm/renderD128/device/modalias")) {
    char *brand = read_sysctl_str("machdep.cpu.brand_string", "Apple Silicon");
    *out = xasprintf("of:NgpuT1Capple,%s\n", brand);
    free(brand);
    *len = strlen(*out);
    return 0;
  }
  if (!strcmp(p, "/sys/class/net")) {
    *is_dir = 1;
    char *data = calloc(1, 4096);
    size_t n = 0;
    char seen[32][16];
    int nseen = 0;
    struct ifaddrs *ifap = lfs_ifaddrs();
    if (ifap) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (!lfs_iface_allowed(i->ifa_name)) continue;
        int dup = 0;
        for (int k = 0; k < nseen; k++)
          if (!strcmp(seen[k], i->ifa_name)) dup = 1;
        if (dup || nseen >= 32) continue;
        snprintf(seen[nseen++], 16, "%s", i->ifa_name);
        n += (size_t)snprintf(data + n, 4096 - n, "%s\n", i->ifa_name);
      }
    }
    *out = data;
    *len = n;
    return 0;
  }
  if (!strncmp(p, "/sys/class/net/", 15)) {
    const char *ifname = p + 15;
    if (!*ifname || strchr(ifname, '/') == ifname + strlen(ifname) - 1 &&
        ifname[strlen(ifname) - 1] == '/')
      return -1;
    const char *slash = strchr(ifname, '/');
    char name[IFNAMSIZ];
    if (slash) {
      size_t nl = (size_t)(slash - ifname);
      if (nl >= sizeof(name))
        return -1;
      memcpy(name, ifname, nl);
      name[nl] = 0;
    } else {
      snprintf(name, sizeof(name), "%s", ifname);
    }
    unsigned idx = if_nametoindex(name);
    if (!idx || !lfs_iface_allowed(name))
      return -1;
    if (!slash) {
      *is_dir = 1;
      *out = strdup("address\nbroadcast\nmtu\nflags\noperstate\ntype\n"
                    "ifindex\niflink\ncarrier\nspeed\nduplex\nstatistics\n");
      *len = strlen(*out);
      return 0;
    }
    const char *attr = slash + 1;
    unsigned char mac[6] = {0};
    int alen = 0, sdl_type = 1;
    struct ifaddrs *ifap = lfs_ifaddrs();
    if (ifap) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (!strcmp(i->ifa_name, name) && i->ifa_addr &&
            i->ifa_addr->sa_family == AF_LINK) {
          struct sockaddr_dl *dl = (struct sockaddr_dl *)i->ifa_addr;
          sdl_type = dl->sdl_type;
          alen = dl->sdl_alen >= 6 ? 6 : dl->sdl_alen;
          if (alen > 0)
            memcpy(mac, LLADDR(dl), alen);
          break;
        }
      }
    }
    if (!strcmp(attr, "address") || !strcmp(attr, "broadcast")) {
      *out = xasprintf("%02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1],
                       mac[2], mac[3], mac[4], mac[5]);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "mtu")) {
      int mtu = 1500;
      iflist_info(name, NULL, NULL, NULL, NULL, &mtu, NULL);
      *out = xasprintf("%d\n", mtu);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "flags")) {
      int fl = 0;
      iflist_info(name, NULL, NULL, NULL, NULL, NULL, &fl);
      *out = xasprintf("0x%x\n", fl);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "operstate")) {
      unsigned fl = 0;
      struct ifaddrs *ia = lfs_ifaddrs();
      if (ia) {
        for (struct ifaddrs *i = ia; i; i = i->ifa_next)
          if (!strcmp(i->ifa_name, name)) { fl = i->ifa_flags; break; }
      }
      *out = strdup((fl & IFF_UP) && (fl & IFF_RUNNING) ? "up\n" : "down\n");
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "type")) {
      *out = xasprintf("%d\n", sdl_type == 24 /* IFT_LOOP */ ? 772 : 1);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "ifindex") || !strcmp(attr, "iflink")) {
      *out = xasprintf("%u\n", idx);
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "carrier")) {
      unsigned fl = 0;
      struct ifaddrs *ia = lfs_ifaddrs();
      if (ia) {
        for (struct ifaddrs *i = ia; i; i = i->ifa_next)
          if (!strcmp(i->ifa_name, name)) { fl = i->ifa_flags; break; }
      }
      *out = strdup((fl & IFF_UP) && (fl & IFF_RUNNING) ? "1\n" : "0\n");
      *len = strlen(*out);
      return 0;
    }
    if (!strcmp(attr, "speed") || !strcmp(attr, "duplex")) {
      ifstat_t st;
      if (ifstat_get(name, &st) < 0)
        memset(&st, 0, sizeof(st));
      if (!strcmp(attr, "speed"))
        *out = xasprintf("%lld\n", st.baudrate ? (long long)(st.baudrate / 1000000) : -1LL);
      else
        *out = strdup("full\n");
      *len = strlen(*out);
      return 0;
    }
    /* btop le rx_bytes/tx_bytes daqui para medir o trafego. */
    if (!strcmp(attr, "statistics") || !strncmp(attr, "statistics/", 11)) {
      ifstat_t st;
      if (ifstat_get(name, &st) < 0)
        memset(&st, 0, sizeof(st));
      if (!strcmp(attr, "statistics")) {
        *is_dir = 1;
        *out = strdup("rx_bytes\nrx_packets\nrx_errors\nrx_dropped\nmulticast\n"
                      "tx_bytes\ntx_packets\ntx_errors\ntx_dropped\n"
                      "collisions\n");
        *len = strlen(*out);
        return 0;
      }
      const char *key = attr + 11;
      uint64_t v;
      if (!strcmp(key, "rx_bytes")) v = st.ibytes;
      else if (!strcmp(key, "rx_packets")) v = st.ipackets;
      else if (!strcmp(key, "rx_errors")) v = st.ierrors;
      else if (!strcmp(key, "rx_dropped")) v = st.iqdrops;
      else if (!strcmp(key, "multicast")) v = st.imcasts;
      else if (!strcmp(key, "tx_bytes")) v = st.obytes;
      else if (!strcmp(key, "tx_packets")) v = st.opackets;
      else if (!strcmp(key, "tx_errors")) v = st.oerrors;
      else if (!strcmp(key, "tx_dropped")) v = 0;
      else if (!strcmp(key, "collisions")) v = st.collisions;
      else return -1;
      *out = xasprintf("%llu\n", (unsigned long long)v);
      *len = strlen(*out);
      return 0;
    }
    return -1;
  }
  return -1;
}

static int is_virtual_path(const char *p) {
  return eom_lfs_namespace(p);
}

/* normaliza barra final: "/proc/" == "/proc" */
static char g_cwd[256] = "/";

void lfs_setcwd(const char *path) {
  LFS_GUARD;
  if (!path || path[0] != '/')
    return;
  /* Um cwd fora do namespace virtual nao pode continuar emprestando o
   * ultimo diretorio virtual para resolver caminhos relativos. */
  if (!is_virtual_path(path)) {
    snprintf(g_cwd, sizeof(g_cwd), "/");
    return;
  }
  snprintf(g_cwd, sizeof(g_cwd), "%s", path);
  size_t n = strlen(g_cwd);
  while (n > 1 && g_cwd[n - 1] == '/')
    g_cwd[--n] = 0;
}

/* Resolve caminhos relativos usando o cwd virtual (/proc/...). */
static const char *resolve_path(const char *p) {
  static _Thread_local char buf[512];
  if (!p)
    return p;
  if (p[0] == '/' || !is_virtual_path(g_cwd))
    return p;
  if (!strcmp(p, "."))
    return g_cwd;
  if (!strcmp(p, "stat") && !strncmp(g_cwd, "/proc/", 6))
    return "/proc/stat"; /* do_stats() do top quer estatisticas globais */
  int n=snprintf(buf,sizeof(buf),"%s/%s",g_cwd,p);
  if(n<0||(size_t)n>=sizeof(buf)){errno=ENAMETOOLONG;return NULL;}
  return buf;
}

static const char *normalize_path(const char *p) {
  static _Thread_local char buf[256];
  if (!p)
    return p;
  if(strlen(p)>=sizeof(buf)){errno=ENAMETOOLONG;return NULL;}
  snprintf(buf, sizeof(buf), "%s", p);
  size_t n = strlen(buf);
  while (n > 1 && buf[n - 1] == '/')
    buf[--n] = 0;
  return buf;
}

int lfs_open(const char *path, int flags) {
  LFS_GUARD;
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
  const char *normalized=normalize_path(path);
  if(!normalized||generate(normalized,&data,&len,&dir)<0||!data){free(data);return -1;}
  path=normalized;
  snprintf(files[i].path,sizeof(files[i].path),"%s",path);
  files[i].data = data;
  files[i].len = len;
  files[i].pos = 0;
  files[i].is_dir = dir;
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] open %s len=%zu dir=%d\n", path, len, dir);
  return LFS_FD_BASE + i;
}

int lfs_generate(const char *path, char **out, size_t *len, int *is_dir) {
  return generate(path, out, len, is_dir);
}

static vfile_t *get_file(int fd) {
  if (fd < LFS_FD_BASE || fd >= LFS_FD_BASE + nfiles)
    return NULL;
  vfile_t *f=&files[fd-LFS_FD_BASE];
  return f->data?f:NULL;
}

int lfs_fd_path(int fd, char *out, size_t cap) {
  LFS_GUARD;
  vfile_t *f = get_file(fd);
  if (!f) { errno = EBADF; return -1; }
  if (!out || !cap) { errno = EFAULT; return -1; }
  size_t n = strlen(f->path);
  if (n >= cap) { errno = ENAMETOOLONG; return -1; }
  memcpy(out, f->path, n + 1);
  return 0;
}

int lfs_fstat(int fd, linux_stat_t *st) {
  LFS_GUARD;
  vfile_t *f=get_file(fd);
  if(!f){errno=EBADF;return -1;}
  if(!st){errno=EFAULT;return -1;}
  memset(st,0,sizeof(*st));
  st->mode=f->is_dir?S_IFDIR|0555:S_IFREG|0444;
  st->nlink=1;st->size=(int64_t)f->len;st->blksize=4096;
  st->blocks=f->len/512+(f->len%512!=0);
  return 0;
}

ssize_t lfs_read(int fd, void *buf, size_t count) {
  LFS_GUARD;
  vfile_t *f = get_file(fd);
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] read fd=%x count=%zu f=%p data=%p\n", fd, count,
            (void *)f, f ? (void *)f->data : NULL);
  if(!f){errno=EBADF;return -1;}
  if(f->is_dir){errno=EISDIR;return -1;}
  if(!buf&&count){errno=EFAULT;return -1;}
  if(!count)return 0;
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
  LFS_GUARD;
  vfile_t *f=get_file(fd);
  if(!f){errno=EBADF;return -1;}
  if(eom_lfs_seek(&f->pos,f->len,off,whence))return -1;
  return (off_t)f->pos;
}
int lfs_close(int fd) {
  LFS_GUARD;
  vfile_t *f=get_file(fd);
  if(!f){errno=EBADF;return -1;}
  free(f->data);memset(f,0,sizeof(*f));return 0;
}

int lfs_stat(const char *path, linux_stat_t *st) {
  LFS_GUARD;
  if(!st){errno=EFAULT;return -1;}
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] stat %s\n", path ? path : "(null)");
  path = resolve_path(path);
  if (!path || !is_virtual_path(path))
    return -1;
  int usb_stat = eom_usb_virtual_stat(path, st);
  if (usb_stat != 0)
    return usb_stat < 0 ? -1 : 0;
  int gamepad_stat = eom_gamepad_virtual_stat(path, st);
  if (gamepad_stat != 0)
    return gamepad_stat < 0 ? -1 : 0;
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
      st->uid = (uint32_t)lfs_uid();
      st->gid = (uint32_t)lfs_gid();
      return 0;
    }
  }
  char *data = NULL;
  size_t len = 0;
  int dir = 0;
  const char *normalized=normalize_path(path);
  if(!normalized||generate(normalized,&data,&len,&dir)<0||!data){free(data);return -1;}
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

int lfs_fstatfs(int fd, void *buf) {
  LFS_GUARD;
  vfile_t *f = get_file(fd);
  if (!f) { errno = EBADF; return -1; }
  linux_statfs_t *ls = buf;
  memset(ls, 0, sizeof(*ls));
  /* Magias do Linux: sem elas ferramentas como lsblk descartam /sys. */
  ls->f_type = !strncmp(f->path, "/sys", 4)  ? 0x62656572UL
               : !strncmp(f->path, "/proc", 5) ? 0x9fa0UL
                                              : 0xEF53UL;
  ls->f_bsize = 4096;
  ls->f_namelen = 255;
  ls->f_frsize = 4096;
  return 0;
}

int lfs_statfs(const char *path, void *buf) {  struct statfs st;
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
  if (!path)
    return -1;
  if (!strcmp(path, "/proc/self/exe")) {
    char exe[EOM_PATH_CAP];
    guest_exe_path(exe, sizeof(exe));
    size_t n = strlen(exe);
    if (n > bufsiz)
      n = bufsiz;
    memcpy(buf, exe, n);
    return (int)n;
  }
  /* /sys/dev/block/<maj>:<min> e um symlink para ../../block/<nome>. */
  if (!strncmp(path, "/sys/dev/block/", 15)) {
    int maj = 0, min = 0;
    if (sscanf(path + 15, "%d:%d", &maj, &min) == 2) {
      eom_block_t bl[64];
      int nb = eom_block_list(bl, 64);
      eom_block_t *b = eom_block_find_dev(bl, nb, maj, min);
      if (b) {
        int n = snprintf(buf, bufsiz, "../../block/%s", b->name);
        if (n >= 0 && (size_t)n < bufsiz)
          return n;
      }
    }
  }
  return -1;
}

long lfs_getdents(int fd, void *buf, long count) {
  LFS_GUARD;
  vfile_t *f=get_file(fd);
  if(!f){errno=EBADF;return -1;}
  if(!f->is_dir){errno=ENOTDIR;return -1;}
  if(count<0){errno=EINVAL;return -1;}
  if(!buf&&count){errno=EFAULT;return -1;}
  long used=0;
  int all_dirs=!strcmp(f->path,"/sys/block")||
               !strcmp(f->path,"/sys/class/block")||
               !strcmp(f->path,"/sys/dev/block");
  int usb_dirs = !strcmp(f->path, "/sys/bus/usb/devices") ||
                 !strcmp(f->path, "/dev/bus/usb") ||
                 (!strncmp(f->path, "/dev/bus/usb/", 13) &&
                  !strchr(f->path + 13, '/'));
  int gamepad_devices = !strcmp(f->path, "/dev/input");
  if (getenv("LFS_DEBUG"))
    fprintf(stderr, "[LFS] getdents %s pos=%zu len=%zu\n", f->path, f->pos,
            f->len);
  /* fdinfo entries are numeric file names, not pids/tids. */
  int fdinfo_dir=strstr(f->path,"/fdinfo")!=NULL;
  while(f->pos<f->len){
    const char *p=f->data+f->pos,*e=memchr(p,'\n',f->len-f->pos);
    size_t n=e?(size_t)(e-p):f->len-f->pos;
    int isdir=all_dirs||usb_dirs||
              (!fdinfo_dir&&((n==4&&!memcmp(p,"self",4))||
                             (n&&p[0]>='0'&&p[0]<='9')));
    static const char *dirs[]={"devices","kernel","class","dev","system","cpu","cpu0","net","block","char","task","fd"};
    for(size_t k=0;k<sizeof(dirs)/sizeof(*dirs);k++)
      if(strlen(dirs[k])==n&&!memcmp(p,dirs[k],n))isdir=1;
    long rc=eom_lfs_dirent(f->data,f->len,&f->pos,
                           buf?(unsigned char *)buf+used:NULL,(size_t)(count-used),
                           all_dirs?10:(gamepad_devices?2:(isdir?4:0)));
    if(rc<0)return used?used:-1;
    if(!rc)break;
    used+=rc;
  }
  return used;
}
