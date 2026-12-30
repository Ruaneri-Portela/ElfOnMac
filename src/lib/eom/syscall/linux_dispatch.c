#define _GNU_SOURCE
#include "eom/elfonmac.h"
#include "eom/video_bridge.h"
#include "eom/guest_iov.h"
#include "eom/elf.h"
#include "eom/linuxfs.h"
#include "eom/fuse_fs.h"
#include "eom/lfs_cursor.h"
#include "eom/x18_rewrite.h"
#include "eom/x18_abi.h"
#include "eom/host_compat.h"
#include "eom/guest_paths.h"
#include "eom/guest_drm.h"
#include "eom/guest_vm.h"
#include "eom/native_thread_reaper.h"
#include "eom/guest_limits.h"
#include "eom/guest_exec.h"
#include "eom/guest_process.h"
#include "eom/guest_root_session.h"
#include "eom/apk_metadata.h"
#include "eom/guest_cred.h"
#include "eom/guest_cred_wire.h"
#include "eom/guest_fcntl.h"
#include "eom/nethelper.h"
#include "eom/threading.h"
#include "eom/guest_shared_futex.h"
#include "eom/opengl.h"
#include "eom/x11_present.h"
#include "eom/abstract_unix.h"
#include "eom/peer_channel.h"
#include "eom/gamepad.h"
#include "eom/usb.h"
#include "eom/serial.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <netinet/tcp.h>
#include <stdatomic.h>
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
#ifndef IPV6_BOUND_IF
#define IPV6_BOUND_IF 125
#endif
#include <sys/un.h>
#include <sys/ucred.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/event.h>
#include <sys/xattr.h>
#include <sys/times.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <ctype.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <libproc.h>
#include <pwd.h>
#include <grp.h>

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
/* Diagnostic watchpoint target shared with thread_starter and loader. */
uintptr_t g_watch_slot;

/* Best-effort DT_SONAME of an already mapped module, so anonymous names
 * (memfd-backed libraries) still identify the library in logs. */
static void module_soname(uintptr_t base, size_t size, char *out, size_t cap) {
  out[0] = 0;
  const Elf64_Ehdr *eh = (const void *)base;
  if (cap < 2 || eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
      eh->e_phoff > (1u << 20) || eh->e_phnum > 256)
    return;
  const Elf64_Phdr *ph = (const void *)(base + eh->e_phoff);
  uintptr_t dyn = 0;
  size_t dynsz = 0;
  for (unsigned i = 0; i < eh->e_phnum; i++)
    if (ph[i].p_type == PT_DYNAMIC) {
      dyn = base + ph[i].p_vaddr;
      dynsz = ph[i].p_memsz;
    }
  if (!dyn || dynsz < sizeof(Elf64_Dyn))
    return;
  uint64_t strtab = 0, soname = 0;
  for (Elf64_Dyn *d = (Elf64_Dyn *)dyn; (uintptr_t)d < dyn + dynsz && d->d_tag != DT_NULL; d++) {
    if (d->d_tag == DT_STRTAB)
      strtab = d->d_un.d_ptr;
    else if (d->d_tag == DT_SONAME)
      soname = d->d_un.d_val;
  }
  /* DT_STRTAB may be a link-time (relative) address or already relocated. */
  if (strtab && strtab < base)
    strtab += base;
  if (strtab >= base && strtab < base + size && soname < size - (strtab - base)) {
    const char *str = (const char *)(uintptr_t)(strtab + soname);
    size_t n = 0;
    while (n + 1 < cap && n < 127 && str[n] >= 0x20 && str[n] < 0x7f)
      n++;
    if (n && !str[n])
      snprintf(out, cap, "%s", str);
  }
}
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
  if (name && strstr(name, "memfd")) {
    char soname[128];
    module_soname(base, size, soname, sizeof(soname));
    if (soname[0])
      snprintf(m->name, sizeof(m->name), "%s(%s)", name, soname);
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[MOD] tid=%p pid=%d idx=%d base=%#lx size=%#zx %s\n", (void *)pthread_self(),
            (int)getpid(), g_eom_nmodules - 1, (unsigned long)base, size, m->name);
#if defined(__arm64__) || defined(__aarch64__)
  /* Diagnostic: catch the writer of SDL's global function-pointer slot. */
  if (getenv("EOM_WATCH_SDL_SLOT") && name && strstr(name, "libSDL3")) {
    extern int eom_hw_watch_all(uintptr_t);
    static int armed;
    if (!armed) {
      g_watch_slot = base + 0x24cef0;
      int rc = eom_hw_watch_all(g_watch_slot);
      armed = 1;
      fprintf(stderr, "[HW-WATCH] SDL slot %#lx armed rc=%d\n", (unsigned long)g_watch_slot, rc);
    }
  }
#endif
}

/* 1 when a mapped module's name contains NAME (e.g. "libglut"). */
int eom_module_loaded(const char *name) {
  if (!name || !*name)
    return 0;
  for (int i = 0; i < g_eom_nmodules; i++)
    if (strstr(g_eom_modules[i].name, name))
      return 1;
  return 0;
}

const char *eom_module_name(uintptr_t addr, uintptr_t *offset) {
  for (int i = 0; i < g_eom_nmodules; i++) {
    eom_module_t *m = &g_eom_modules[i];
    if (addr >= m->base && addr < m->base + m->size) {
      if (offset)
        *offset = addr - m->base;
      return m->name;
    }
  }
  if (offset)
    *offset = 0;
  return NULL;
}

/* Resumo leve dos PCs que mais entregam sinal na ponte (sem locks: a
 * contagem e aproximada e serve so para diagnostico). */
static struct {
  uint64_t pc;
  unsigned long count;
} fault_top[8];
static void eom_note_fault(uint64_t pc) {
  for (int i = 0; i < 8; i++)
    if (fault_top[i].count && fault_top[i].pc == pc) {
      fault_top[i].count++;
      return;
    }
  for (int i = 0; i < 8; i++)
    if (!fault_top[i].count) {
      fault_top[i].pc = pc;
      fault_top[i].count = 1;
      return;
    }
  static unsigned rr;
  fault_top[rr++ & 7] = (typeof(fault_top[0])){pc, 1};
}
void eom_fault_summary(void) {
  for (int i = 0; i < 8; i++) {
    if (!fault_top[i].count)
      continue;
    uintptr_t off = 0;
    const char *mn = eom_module_name((uintptr_t)fault_top[i].pc, &off);
    fprintf(stderr, "[FAULTS] %s+%#llx x%lu\n", mn ? mn : "?", (unsigned long long)off,
            fault_top[i].count);
  }
}

static char g_proc_root[128];
static char g_sys_root[128];
static int g_sys_materialized;
static char g_sys_done_root[128];

static int materialize_sys_tree(const char *guest, const char *host, unsigned depth);

/* /sys is a read-only virtual tree that most applets never touch; building it
 * eagerly cost ~20 ms of every process startup. Materialize on first access. */
static void materialize_sys_tree_lazy(void) {
  /* Nao usar pthread_once: uma chamada antes de g_sys_root existir marcaria o
   * once como consumido e a arvore nunca seria construida. */
  if (!g_sys_root[0])
    return;
  /* Exec em processo chama main() de novo e init_proc_fs cria outra raiz:
   * materializa de novo quando o diretorio muda. */
  if (g_sys_materialized && !strcmp(g_sys_done_root, g_sys_root))
    return;
  int rc = materialize_sys_tree("/sys", g_sys_root, 0);
  if (getenv("EOM_DEBUG_SYS"))
    fprintf(stderr, "[SYS] materialize root=%s rc=%d\n", g_sys_root, rc);
  if (rc == 0) {
    g_sys_materialized = 1;
    snprintf(g_sys_done_root, sizeof(g_sys_done_root), "%s", g_sys_root);
  }
}
void eom_sys_materialize(void) { materialize_sys_tree_lazy(); }

static int materialize_sys_tree(const char *guest, const char *host, unsigned depth) {
  if (depth > 12)
    return -1;
  char *data = NULL;
  size_t len = 0;
  int is_dir = 0;
  if (lfs_generate(guest, &data, &len, &is_dir) < 0) {
    if (getenv("EOM_DEBUG_SYS"))
      fprintf(stderr, "[SYS] generate failed: %s\n", guest);
    free(data);
    return -1;
  }
  if (!is_dir) {
    FILE *f = fopen(host, "w");
    if (!f) {
      free(data);
      return -1;
    }
    if (len)
      fwrite(data, 1, len, f);
    fclose(f);
    free(data);
    return 0;
  }
  mkdir(host, 0755);
  char *save = NULL;
  for (char *name = strtok_r(data, "\n", &save); name; name = strtok_r(NULL, "\n", &save)) {
    if (!*name || strchr(name, '/'))
      continue;
    char child_guest[512], child_host[512];
    snprintf(child_guest, sizeof(child_guest), "%s/%s", guest, name);
    snprintf(child_host, sizeof(child_host), "%s/%s", host, name);
    materialize_sys_tree(child_guest, child_host, depth + 1);
  }
  free(data);
  return 0;
}

/* Raiz de chroot do convidado (caminho real no host), vazia se nao ha. */
const char *g_chroot_dir;
const char *g_loader_abs;
/* --no-root: encaminha a identidade do usuario que iniciou o launcher em vez
 * de apresentar o chroot como uid/gid 0. */
int g_guest_forward_user;

static uint32_t forwarded_id(const char *env, uint32_t fallback) {
  if (getuid() == 0) {
    const char *s = getenv(env);
    if (s && *s) {
      char *end = NULL;
      unsigned long v = strtoul(s, &end, 10);
      if (end && !*end)
        return (uint32_t)v;
    }
  }
  return fallback;
}

uint32_t eom_guest_uid(void) {
  if (g_chroot_dir && *g_chroot_dir && !g_guest_forward_user)
    return 0;
  uint32_t uid = (uint32_t)getuid();
  return g_guest_forward_user ? forwarded_id("SUDO_UID", uid) : uid;
}

uint32_t eom_guest_gid(void) {
  if (g_chroot_dir && *g_chroot_dir && !g_guest_forward_user)
    return 0;
  uint32_t gid = (uint32_t)getgid();
  return g_guest_forward_user ? forwarded_id("SUDO_GID", gid) : gid;
}

/* Supplementary groups of the forwarded user (primary group included). */
static int forwarded_groups(gid_t *out, int max) {
  int n = -1;
  struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
  int cap = max;
  if (pw && getgrouplist(pw->pw_name, (int)eom_guest_gid(), (int *)out, &cap) >= 0)
    n = cap;
  if (n < 0)
    n = getgroups(max, out);
  return n;
}

/* JIT W^X state per thread, with the call site of the last enable, so a crash
 * report can show who re-protected the arena. */
/* Threads start in JIT execute mode; a write-mode default makes the first
 * protect(0)/protect(state) pair restore write mode and the next JIT fetch
 * fault with SIGBUS. */
static _Thread_local int g_jit_wp_state = 1;
static _Thread_local int g_jit_wp_depth;
static _Thread_local uintptr_t g_jit_wp_caller;
static _Thread_local uintptr_t g_jit_wp_hist[4];
static _Thread_local int g_jit_wp_hist_n;
void eom_jit_protect(int enable) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
  /* Nesting-safe: only the 0<->1 transition touches the per-thread W^X
   * state, so an inner protect(0/1) pair cannot flip the mode an outer
   * writer still relies on. */
  if (pthread_jit_write_protect_supported_np()) {
    if (enable) {
      if (g_jit_wp_depth > 0)
        g_jit_wp_depth--;
      if (g_jit_wp_depth == 0)
        pthread_jit_write_protect_np(1);
    } else {
      if (g_jit_wp_depth == 0)
        pthread_jit_write_protect_np(0);
      g_jit_wp_depth++;
    }
  }
#endif
  g_jit_wp_state = enable;
  uintptr_t caller = (uintptr_t)__builtin_return_address(0);
  if (enable)
    g_jit_wp_caller = caller;
  /* Ring of the last events; the low bit stores the requested state. */
  for (int i = 3; i > 0; i--)
    g_jit_wp_hist[i] = g_jit_wp_hist[i - 1];
  g_jit_wp_hist[0] = (caller & ~(uintptr_t)1) | (uintptr_t)(enable & 1);
  if (g_jit_wp_hist_n < 4)
    g_jit_wp_hist_n++;
}
int eom_jit_protect_state(uintptr_t *caller) {
  if (caller)
    *caller = g_jit_wp_caller;
  return g_jit_wp_state;
}
int eom_jit_protect_history(uintptr_t *out, int max) {
  int n = g_jit_wp_hist_n < max ? g_jit_wp_hist_n : max;
  for (int i = 0; i < n; i++)
    out[i] = g_jit_wp_hist[i];
  return n;
}

/* fork() keeps only the calling thread but the per-thread W^X state and its
 * nesting depth come along; a child that inherited write mode must go back to
 * execute mode before it fetches instructions from JIT pages. */
void eom_jit_reset_after_fork(void) {
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
  if (pthread_jit_write_protect_supported_np())
    pthread_jit_write_protect_np(1);
#endif
  g_jit_wp_state = 1;
  g_jit_wp_depth = 0;
}

/* Retomada ao convidado: no ARM64 o sigreturn do Darwin perde x18; o stub
 * em arch/arm64/syscall.c o restaura antes de voltar ao PC interrompido. */
static void eom_resume_guest(void *uctx) {
#if defined(__aarch64__) || defined(__arm64__)
  /* Every recovery path funnels here. Resuming at pc 0 re-faults forever
   * (millions of x18-stub bails): report once and terminate instead. */
  {
    ucontext_t *uc = (ucontext_t *)uctx;
    uintptr_t pc = uc && uc->uc_mcontext ? (uintptr_t)uc->uc_mcontext->__ss.__pc : 0;
    if (pc < 0x10000) {
      uintptr_t off = 0;
      const char *mod = pc ? eom_module_name(pc, &off) : NULL;
      fprintf(stderr, "[RESUME] refusing invalid pc=%#lx %s+%#llx\n", (unsigned long)pc,
              mod ? mod : "?", (unsigned long long)off);
      _exit(128 + 11);
    }
  }
  arch_restore_x18_on_resume(uctx);
#else
  (void)uctx;
#endif
}
int g_prefer_low_mmap;
uint64_t g_main_image_vmin, g_main_image_vmax;
unsigned long g_eom_syscalls, g_eom_ro_repairs, g_eom_slot_repairs;
eom_ro_ptr_t *g_ro_ptrs;
size_t g_ro_ptr_count;

/* Corrige um slot de memoria do convidado de expected para fixed, mudando a
 * protecao temporariamente quando necessario. Retorna 1 se escreveu. */
static int eom_repair_slot(uint64_t slot, uint64_t expected, uint64_t fixed,
                           int trusted_data_slot) {
  int dbg = getenv("EOM_DEBUG_REPAIR") && expected == 0x2103788;
  uint64_t stored = 0;
  memcpy(&stored, (void *)(uintptr_t)slot, sizeof(stored));
  if (dbg)
    fprintf(stderr, "[REPAIR] slot=%#llx expected=%#llx stored=%#llx\n", (unsigned long long)slot,
            (unsigned long long)expected, (unsigned long long)stored);
  if (stored != expected)
    return 0;
  mach_vm_address_t region = (mach_vm_address_t)slot;
  mach_vm_size_t region_size = 0;
  vm_region_basic_info_data_64_t region_info;
  mach_port_t region_object = MACH_PORT_NULL;
  mach_msg_type_number_t region_info_count = VM_REGION_BASIC_INFO_COUNT_64;
  kern_return_t kr =
      mach_vm_region(mach_task_self(), &region, &region_size, VM_REGION_BASIC_INFO_64,
                     (vm_region_info_t)&region_info, &region_info_count, &region_object);
  if (region_object != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), region_object);
  if (dbg)
    fprintf(stderr, "[REPAIR] kr=%d region=%#llx size=%#llx prot=%d trusted=%d\n", (int)kr,
            (unsigned long long)region, (unsigned long long)region_size,
            (int)region_info.protection, trusted_data_slot);
  if (kr != KERN_SUCCESS || region > slot || slot + sizeof(stored) > region + region_size ||
      ((region_info.protection & VM_PROT_EXECUTE) && !trusted_data_slot))
    return 0;
  vm_prot_t original_prot = region_info.protection;
  int changed_protection = 0;
  if (!(original_prot & VM_PROT_WRITE)) {
    mach_vm_address_t page = slot & ~((mach_vm_address_t)vm_page_size - 1);
    kern_return_t pk =
        mach_vm_protect(mach_task_self(), page, vm_page_size, FALSE, original_prot | VM_PROT_WRITE);
    if (pk == KERN_SUCCESS)
      changed_protection = 1;
    else if (getenv("EOM_DEBUG_REPAIR"))
      fprintf(stderr, "[REPAIR-PROT] fail slot=%#llx prot=%d kr=%d\n", (unsigned long long)slot,
              (int)original_prot, (int)pk);
  }
  if (!(original_prot & VM_PROT_WRITE) && !changed_protection)
    return 0;
  /* A imagem pode estar em arena MAP_JIT: a escrita exige desligar a
   * protecao de escrita do JIT nesta thread (mesmo padrao do patch de
   * codigo em arch/arm64/syscall.c). */
  int jit_write = pthread_jit_write_protect_supported_np();
  if (jit_write)
    eom_jit_protect(0);
  memcpy((void *)(uintptr_t)slot, &fixed, sizeof(fixed));
  if (jit_write)
    eom_jit_protect(1);
  {
    uint64_t check = 0;
    memcpy(&check, (void *)(uintptr_t)slot, sizeof(check));
    if (check != fixed) {
      if (getenv("EOM_DEBUG_REPAIR"))
        fprintf(stderr, "[REPAIR-VERIFY] slot=%#llx esperado=%#llx lido=%#llx\n",
                (unsigned long long)slot, (unsigned long long)fixed, (unsigned long long)check);
      if (changed_protection) {
        mach_vm_address_t page = slot & ~((mach_vm_address_t)vm_page_size - 1);
        (void)mach_vm_protect(mach_task_self(), page, vm_page_size, FALSE, original_prot);
      }
      return 0;
    }
  }
  if (changed_protection) {
    mach_vm_address_t page = slot & ~((mach_vm_address_t)vm_page_size - 1);
    (void)mach_vm_protect(mach_task_self(), page, vm_page_size, FALSE, original_prot);
  }
  return 1;
}

const char *map_guest_path_at(int dirfd, const char *path, int follow_final, char *tmp, size_t n) {
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1) {
    errno = EOPNOTSUPP;
    return NULL;
  }
  if (on_fuse < 0)
    return NULL;
  /* /sys e sempre virtual (o rootfs em disco nao tem sysfs): resolve para a
   * arvore materializada do host em qualquer hook, nao so no open. */
  if (path && path[0] == '/' && g_sys_root[0] &&
      (!strcmp(path, "/sys") || !strncmp(path, "/sys/", 5))) {
    materialize_sys_tree_lazy();
    snprintf(tmp, n, "%s%s", g_sys_root, path + 4);
    return tmp;
  }
  /* A virtual directory fd (/dev/x11, /dev/pulseaudio) has no host path:
   * rebuild the guest path from the lfs table before mapping it. */
  if (dirfd >= LFS_FD_BASE && path && path[0] != '/' && path[0]) {
    char base[EOM_PATH_CAP], full[EOM_PATH_CAP];
    if (lfs_fd_path(dirfd, base, sizeof(base)))
      return NULL;
    if (snprintf(full, sizeof(full), "%s/%s", base, path) >= (int)sizeof(full)) {
      errno = ENAMETOOLONG;
      return NULL;
    }
    path = full;
    dirfd = -100;
  }
  if (eom_path_map(g_chroot_dir, g_proc_root, dirfd, path, follow_final, tmp, n))
    return NULL;
  if (eom_fuse_path_mounted(tmp)) {
    errno = EOPNOTSUPP;
    return NULL;
  }
  return tmp;
}
const char *map_guest_path(const char *path, char *tmp, size_t n) {
  if (!path)
    return path;
  return map_guest_path_at(-100, path, 1, tmp, n);
}

long hook_mount(const char *source, const char *target, const char *type,
                unsigned long flags, const void *data) {
  if (!source || !target || !type)
    return -14;
  if (strcmp(source, "fuse") && strncmp(source, "fuse.", 5))
    return -19;
  char mapped[EOM_PATH_CAP];
  if (!map_guest_path_at(-100, target, 1, mapped, sizeof(mapped)))
    return -to_linux_errno(errno);
  struct stat st;
  if (stat(mapped, &st) < 0)
    return -to_linux_errno(errno);
  if (!S_ISDIR(st.st_mode))
    return -20;
  if (eom_fuse_mount(-1, target, type, flags, (const char *)data) < 0)
    return -to_linux_errno(errno);
  return 0;
}

long hook_umount2(const char *target, int flags) {
  if (!target)
    return -14;
  if (eom_fuse_unmount(target, flags) < 0)
    return -to_linux_errno(errno);
  return 0;
}

/* Linux mount table fields use octal escapes for whitespace/backslashes. */
static void mount_field(FILE *f, const char *path) {
  for (; *path; path++) {
    switch (*path) {
    case ' ':
      fputs("\\040", f);
      break;
    case '\t':
      fputs("\\011", f);
      break;
    case '\n':
      fputs("\\012", f);
      break;
    case '\\':
      fputs("\\134", f);
      break;
    default:
      fputc((unsigned char)*path, f);
    }
  }
}
void init_proc_fs(void) {
  char tmpl[] = "/tmp/eom.proc.XXXXXX";
  if (!mkdtemp(tmpl))
    return;
  snprintf(g_proc_root, sizeof(g_proc_root), "%s", tmpl);
  char sys_path[512];
  snprintf(sys_path, sizeof(sys_path), "%s/sys", g_proc_root);
  mkdir(sys_path, 0755);
  snprintf(sys_path, sizeof(sys_path), "%s/sys/kernel", g_proc_root);
  mkdir(sys_path, 0755);
  {
    static const char *const keys[] = {"hostname", "osrelease", "ostype", "domainname"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
      char guest[128], target[512];
      char *data = NULL;
      size_t len = 0;
      int is_dir = 0;
      snprintf(guest, sizeof(guest), "/proc/sys/kernel/%s", keys[i]);
      if (lfs_generate(guest, &data, &len, &is_dir) < 0 || is_dir) {
        free(data);
        continue;
      }
      snprintf(target, sizeof(target), "%s/sys/kernel/%s", g_proc_root, keys[i]);
      FILE *sysf = fopen(target, "w");
      if (sysf) {
        if (len)
          fwrite(data, 1, len, sysf);
        fclose(sysf);
      }
      free(data);
    }
  }
  /* /proc/sys completo no disco: sysctl -a e ferramentas que fazem readdir
   * precisam ver a arvore, nao apenas abrir caminhos conhecidos. */
  {
    char proc_sys_host[512];
    snprintf(proc_sys_host, sizeof(proc_sys_host), "%s/sys", g_proc_root);
    materialize_sys_tree("/proc/sys", proc_sys_host, 0);
  }
  /* Linux defaults for unmapped IDs. Do not advertise namespace support. */
  {
    static const char *const defaults[][2] = {
        {"kernel/overflowuid", "65534\n"},
        {"kernel/overflowgid", "65534\n"},
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
      char path[512];
      snprintf(path, sizeof(path), "%s/sys/%s", g_proc_root, defaults[i][0]);
      char dir[512];
      snprintf(dir, sizeof(dir), "%s", path);
      char *slash = strrchr(dir, '/');
      if (!slash)
        continue;
      *slash = 0;
      mkdir(dir, 0755);
      if (!access(path, F_OK))
        continue; /* o host tem valor real: preserva */
      FILE *f = fopen(path, "w");
      if (f) {
        fputs(defaults[i][1], f);
        fclose(f);
      }
    }
  }
  /* Reusa a raiz /sys quando main() reentra no mesmo processo (exec em
   * processo): um cwd herdado dentro da arvore antiga deixaria de bater
   * certo com a nova raiz. */
  if (!g_sys_root[0]) {
    char sys_tmpl[] = "/tmp/eom.sys.XXXXXX";
    if (mkdtemp(sys_tmpl)) {
      snprintf(g_sys_root, sizeof(g_sys_root), "%s", sys_tmpl);
      /* /sys is materialized on first access: most guests never touch it,
       * and building the whole tree eagerly costs ~200 ms per process start.
       * EOM_SYS_EAGER=1 restores the eager build (from the loader, where the
       * state it depends on is already initialized). */
      if (getenv("EOM_SYS_EAGER"))
        materialize_sys_tree_lazy();
    }
  }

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
  /* cpuinfo e meminfo vem da mesma fonte que o /proc virtual, para os
   * valores reais do host valerem tambem no caminho materializado. */
  {
    static const char *dyn[] = {"cpuinfo", "meminfo"};
    for (size_t i = 0; i < sizeof(dyn) / sizeof(dyn[0]); i++) {
      char guest[64];
      snprintf(guest, sizeof(guest), "/proc/%s", dyn[i]);
      char *data = NULL;
      size_t len = 0;
      int is_dir = 0;
      if (lfs_generate(guest, &data, &len, &is_dir) < 0 || is_dir) {
        free(data);
        continue;
      }
      snprintf(path, sizeof(path), "%s/%s", g_proc_root, dyn[i]);
      f = fopen(path, "w");
      if (f) {
        if (len)
          fwrite(data, 1, len, f);
        fclose(f);
      }
      free(data);
    }
  }
  snprintf(path, sizeof(path), "%s/uptime", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "0.00 0.00\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/loadavg", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "0.00 0.00 0.00 1/1 1\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/version", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "Linux version 6.6.0 (elfonmac) #1 SMP aarch64\n");
    fclose(f);
  }

  snprintf(path, sizeof(path), "%s/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "cpu  0 0 0 0 0 0 0 0 0 0\nintr 0\nctxt 0\nbtime 0\n"
               "processes 1\nprocs_running 1\nprocs_blocked 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/1/stat", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "1 (busybox) S 0 1 1 0 -1 4194560 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
               "0 0 0 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/statm", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "1000 200 100 10 0 300 0\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/status", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "Name:\tbusybox\nState:\tS (sleeping)\nPid:\t1\nPPid:\t0\n"
               "Uid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\nThreads:\t1\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/cmdline", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "busybox\0");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/comm", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "busybox\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/environ", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "PATH=/usr/bin:/bin\0TERM=dumb\0");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/1/maps", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "400000-524000 r-xp 00000000 00:00 0  /bin/busybox\n"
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
    fprintf(f, "1 (busybox) S 0 1 1 0 -1 4194560 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
               "0 0 0 0\n");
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
  {
    char *data = NULL;
    size_t len = 0;
    int is_dir = 0;
    if (lfs_generate("/proc/net/dev", &data, &len, &is_dir) == 0 && !is_dir) {
      f = fopen(path, "w");
      if (f) {
        if (len)
          fwrite(data, 1, len, f);
        fclose(f);
      }
    }
    free(data);
  }
  snprintf(path, sizeof(path), "%s/net/route", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f,
            "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/net/arp", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "IP address       HW type     Flags       HW address            Mask     Device\n");
    fclose(f);
  }
  static const char inet_table_header[] =
      "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt"
      "   uid  timeout inode\n";
  const char *inet_tables[] = {"tcp", "tcp6", "udp", "udp6", "raw", "raw6"};
  for (size_t i = 0; i < sizeof(inet_tables) / sizeof(inet_tables[0]); i++) {
    snprintf(path, sizeof(path), "%s/net/%s", g_proc_root, inet_tables[i]);
    f = fopen(path, "w");
    if (f) {
      fputs(inet_table_header, f);
      fclose(f);
    }
  }
  snprintf(path, sizeof(path), "%s/net/unix", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "Num       RefCount Protocol Flags    Type St Inode Path\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/modules", g_proc_root);
  f = fopen(path, "w");
  if (f)
    fclose(f);
  snprintf(path, sizeof(path), "%s/osrelease", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "6.6.0-elfonmac\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/partitions", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "major minor  #blocks  name\n");
    fclose(f);
  }
  /* Nenhum dispositivo de bloco Linux e exposto pelo executor. */
  snprintf(path, sizeof(path), "%s/diskstats", g_proc_root);
  f = fopen(path, "w");
  if (f)
    fclose(f);
  snprintf(path, sizeof(path), "%s/cmdline", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fclose(f);
  }
  /* sysctl(8) walks /proc/sys; provide a read-only Linux view backed by the
   * host's identity rather than exposing the host's native sysctl namespace. */
  snprintf(path, sizeof(path), "%s/sys", g_proc_root);
  mkdir(path, 0755);
  snprintf(path, sizeof(path), "%s/sys/kernel", g_proc_root);
  mkdir(path, 0755);
  char hostname[256] = {0};
  if (gethostname(hostname, sizeof(hostname) - 1) < 0)
    snprintf(hostname, sizeof(hostname), "localhost");
  snprintf(path, sizeof(path), "%s/sys/kernel/hostname", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "%s\n", hostname);
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/sys/kernel/osrelease", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "6.6.0-elfonmac\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/sys/kernel/ostype", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "Linux\n");
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/sys/kernel/domainname", g_proc_root);
  f = fopen(path, "w");
  if (f) {
    fprintf(f, "(none)\n");
    fclose(f);
  }
}

/* ---- /proc dinamico: a arvore temporaria da estrutura, mas o conteudo
 * dos arquivos e renovado a cada abertura a partir do host real. ---- */
static void proc_rmtree(const char *path) {
  DIR *d = opendir(path);
  if (!d) {
    unlink(path);
    return;
  }
  struct dirent *e;
  char child[600];
  while ((e = readdir(d)) != NULL) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
      continue;
    snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
    struct stat st;
    if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode))
      proc_rmtree(child);
    else
      unlink(child);
  }
  closedir(d);
  rmdir(path);
}

static void proc_touch(const char *path) {
  FILE *f = fopen(path, "a");
  if (f)
    fclose(f);
}

/* Rebuilding a pid dir costs hundreds of syscalls (fd symlinks). Pollers
 * such as the GIO mount monitor reopen /proc files in a tight loop, so a
 * short per-pid TTL keeps the tree fresh enough without starving the UI. */
static int proc_pid_recent(int pid) {
  static struct {
    int pid;
    uint64_t ns;
  } cache[8];
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
  size_t slot = (size_t)pid % 8;
  if (cache[slot].pid == pid && now - cache[slot].ns < 100000000ull)
    return 1;
  cache[slot].pid = pid;
  cache[slot].ns = now;
  return 0;
}
/* Atomically (re)point a symlink: readers see the old or new target, never a
 * missing link. Concurrent glycin loads resolve /proc/self/fd/N while the lazy
 * refresh rebuilds that directory, so a plain unlink+symlink loses races. */
static void proc_replace_symlink(const char *target, const char *linkpath) {
  char tmp[700];
  snprintf(tmp, sizeof(tmp), "%s.new%d", linkpath, (int)getpid());
  unlink(tmp);
  if (symlink(target, tmp) == 0) {
    if (rename(tmp, linkpath) != 0)
      unlink(tmp);
  }
}

static void proc_ensure_pid_dir(int pid) {
  if (proc_pid_recent(pid))
    return;
  char dir[512], sub[600];
  snprintf(dir, sizeof(dir), "%s/%d", g_proc_root, pid);
  mkdir(dir, 0755);
  snprintf(sub, sizeof(sub), "%s/task/%d", dir, pid);
  char taskdir[600];
  snprintf(taskdir, sizeof(taskdir), "%s/task", dir);
  mkdir(taskdir, 0755);
  mkdir(sub, 0755);
  snprintf(sub, sizeof(sub), "%s/fd", dir);
  mkdir(sub, 0755);
  static const char *files[] = {"stat",    "status", "cmdline", "comm",
                                "environ", "maps",   "statm",   "io"};
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
    char fp[600];
    snprintf(fp, sizeof(fp), "%s/%s", dir, files[i]);
    proc_touch(fp);
    snprintf(fp, sizeof(fp), "%s/task/%d/%s", dir, pid, files[i]);
    proc_touch(fp);
  }
  /* exe: caminho do executavel real do processo (na visao do convidado) */
  char lp[600];
  snprintf(lp, sizeof(lp), "%s/exe", dir);
  {
    char target[1024] = {0};
    if (pid == getpid() && g_guest_elf)
      snprintf(target, sizeof(target), "%s", g_guest_elf);
    else if (proc_pidpath(pid, target, sizeof(target)) <= 0)
      snprintf(target, sizeof(target), "/");
    else if (g_chroot_dir && *g_chroot_dir) {
      char view[EOM_PATH_CAP];
      if (!eom_path_guest_view(g_chroot_dir, target, view, sizeof(view)))
        snprintf(target, sizeof(target), "%s", view);
    }
    proc_replace_symlink(target, lp);
  }
  /* cwd/root */
  snprintf(lp, sizeof(lp), "%s/cwd", dir);
  if (pid == getpid()) {
    char cwd[1024], view[EOM_PATH_CAP];
    const char *t = "/";
    if (getcwd(cwd, sizeof(cwd))) {
      if (!g_chroot_dir || !*g_chroot_dir ||
          !eom_path_guest_view(g_chroot_dir, cwd, view, sizeof(view)))
        t = g_chroot_dir && *g_chroot_dir ? view : cwd;
    }
    proc_replace_symlink(t, lp);
  } else {
    struct stat lst;
    if (lstat(lp, &lst) != 0)
      symlink("/", lp);
  }
  snprintf(lp, sizeof(lp), "%s/root", dir);
  {
    struct stat lst;
    if (lstat(lp, &lst) != 0)
      symlink("/", lp);
  }
  if (pid == getpid()) {
    /* fd/: um symlink por fd aberto do processo host (= convidado). Each link
     * is replaced atomically; stale ones (closed fd) are removed. */
    char fdpath[600];
    snprintf(fdpath, sizeof(fdpath), "%s/fd", dir);
    for (int fd = 0; fd < 256; fd++) {
      char target[1024];
      char fp[700];
      snprintf(fp, sizeof(fp), "%s/%d", fdpath, fd);
      if (fcntl(fd, F_GETPATH, target) == 0) {
        char view[EOM_PATH_CAP];
        const char *t = target;
        if (g_chroot_dir && *g_chroot_dir &&
            !eom_path_guest_view(g_chroot_dir, target, view, sizeof(view)))
          t = view;
        proc_replace_symlink(t, fp);
      } else
        unlink(fp);
    }
  }
}

static void proc_update_self_links(void);

static void proc_ensure_pids(void) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
  size_t n = 0;
  if (sysctl(mib, 4, NULL, &n, NULL, 0) < 0 || !n)
    return;
  int max = (int)(n / sizeof(struct kinfo_proc)) + 8;
  struct kinfo_proc *k = calloc((size_t)max, sizeof(*k));
  if (!k)
    return;
  size_t got = n;
  if (sysctl(mib, 4, k, &got, NULL, 0) < 0) {
    free(k);
    return;
  }
  int count = (int)(got / sizeof(*k));
  /* No chroot so aparecem os processos da sessao do convidado (pid 1 e o
   * init virtual mantido pela arvore /proc). */
  int rooted = g_chroot_dir && *g_chroot_dir;
  for (int i = 0; i < count; i++) {
    int pid = (int)k[i].kp_proc.p_pid;
    if (pid > 0 && (!rooted || pid == 1 || eom_guest_pid_visible(pid)))
      proc_ensure_pid_dir(pid);
  }
  /* remove diretorios de pids mortos (ou fora da sessao, no chroot) */
  DIR *d = opendir(g_proc_root);
  if (d) {
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
      if (!isdigit((unsigned char)e->d_name[0]))
        continue;
      int pid = atoi(e->d_name);
      int alive = 0;
      for (int i = 0; i < count; i++)
        if ((int)k[i].kp_proc.p_pid == pid) {
          alive = 1;
          break;
        }
      if (alive && rooted && pid != 1 && !eom_guest_pid_visible(pid))
        alive = 0;
      if (!alive && pid != getpid()) {
        char fp[600];
        snprintf(fp, sizeof(fp), "%s/%s", g_proc_root, e->d_name);
        proc_rmtree(fp);
      }
    }
    closedir(d);
  }
  free(k);
  proc_ensure_pid_dir(getpid());
  proc_update_self_links();
}

/* self -> pid real; thread-self -> pid/task/pid */
static void proc_update_self_links(void) {
  char lp[600], tgt[64];
  snprintf(lp, sizeof(lp), "%s/self", g_proc_root);
  snprintf(tgt, sizeof(tgt), "%d", getpid());
  proc_replace_symlink(tgt, lp);
  snprintf(lp, sizeof(lp), "%s/thread-self", g_proc_root);
  snprintf(tgt, sizeof(tgt), "%d/task/%d", getpid(), getpid());
  proc_replace_symlink(tgt, lp);
}

/* Renova o conteudo de um arquivo /proc/* na arvore temporaria a partir do
 * estado real do host (via lfs_generate). Chamado antes de open/stat. */
static void proc_refresh(const char *guest_path) {
  if (!g_proc_root[0] || !guest_path ||
      (strcmp(guest_path, "/proc") != 0 && strncmp(guest_path, "/proc/", 6)))
    return;
  if (getenv("EOM_PROCDEBUG"))
    fprintf(stderr, "[PROC] refresh %s\n", guest_path);
  char pathbuf[1024];
  snprintf(pathbuf, sizeof(pathbuf), "%s", guest_path);
  size_t pl = strlen(pathbuf);
  while (pl > 1 && pathbuf[pl - 1] == '/')
    pathbuf[--pl] = 0;
  if (!strcmp(pathbuf, "/proc")) {
    proc_ensure_pids();
    return;
  }
  /* /proc/<pid>/... e /proc/self/...: garante a estrutura do pid */
  const char *rest = pathbuf + 6;
  int pid = 0;
  if (!strcmp(rest, "self") || !strncmp(rest, "self/", 5) || !strcmp(rest, "thread-self") ||
      !strncmp(rest, "thread-self/", 12)) {
    pid = getpid();
    proc_update_self_links();
  } else if (isdigit((unsigned char)rest[0]))
    pid = atoi(rest);
  if (pid > 0 && (!(g_chroot_dir && *g_chroot_dir) || pid == 1 || eom_guest_pid_visible(pid)))
    proc_ensure_pid_dir(pid);
  /* symlinks magicos nao sao arquivos regulares */
  size_t bl = strlen(pathbuf);
  if ((bl >= 4 && !strcmp(pathbuf + bl - 4, "/exe")) ||
      (bl >= 4 && !strcmp(pathbuf + bl - 4, "/cwd")) ||
      (bl >= 5 && !strcmp(pathbuf + bl - 5, "/root")) ||
      (bl >= 3 && !strcmp(pathbuf + bl - 3, "/fd")))
    return;
  char *data = NULL;
  size_t len = 0;
  int is_dir = 0;
  if (lfs_generate(pathbuf, &data, &len, &is_dir) < 0) {
    free(data);
    return;
  }
  char target[1200];
  snprintf(target, sizeof(target), "%s%s", g_proc_root, pathbuf + 5);
  /* garante diretorio pai */
  char parent[1200];
  snprintf(parent, sizeof(parent), "%s", target);
  char *slash = strrchr(parent, '/');
  if (slash) {
    *slash = 0;
    /* mkdir -p simples do pai */
    char tmp[1200];
    snprintf(tmp, sizeof(tmp), "%s", parent);
    for (char *q = tmp + 1; *q; q++) {
      if (*q == '/') {
        *q = 0;
        mkdir(tmp, 0755);
        *q = '/';
      }
    }
    mkdir(parent, 0755);
  }
  if (is_dir) {
    mkdir(target, 0755);
    /* Materializa os filhos listados: readdir do convidado enxerga o
     * diretorio real, nao a lista virtual. Conteudo e regenerado no open. */
    char *save = NULL;
    for (char *name = strtok_r(data, "\n", &save); name; name = strtok_r(NULL, "\n", &save)) {
      if (!*name || strchr(name, '/'))
        continue;
      char child[1400];
      snprintf(child, sizeof(child), "%s/%s", target, name);
      struct stat st;
      if (lstat(child, &st) != 0) {
        /* A listed child may itself be a directory (a pid, a tid, an fd
         * number): creating it as a file would make the next open of
         * <dir>/<child>/... fail with ENOTDIR. */
        char gchild[1400];
        snprintf(gchild, sizeof(gchild), "%s/%s", pathbuf, name);
        char *cdata = NULL;
        size_t clen = 0;
        int cdir = 0;
        int known = lfs_generate(gchild, &cdata, &clen, &cdir) == 0;
        free(cdata);
        if (known && cdir) {
          mkdir(child, 0755);
        } else {
          FILE *cf = fopen(child, "w");
          if (cf)
            fclose(cf);
        }
      }
    }
    free(data);
    return;
  }
  /* Rewrite only when the content changed: mount monitors watch these
   * files with inotify, and an unconditional write on every open fed a
   * reopen/write feedback loop. */
  int unchanged = 0;
  {
    struct stat st;
    if (stat(target, &st) == 0 && (size_t)st.st_size == len) {
      FILE *old = fopen(target, "r");
      if (old) {
        char *prev = len ? malloc(len) : NULL;
        unchanged = prev && fread(prev, 1, len, old) == len && !memcmp(prev, data, len);
        free(prev);
        fclose(old);
      }
    }
  }
  FILE *f = unchanged ? NULL : fopen(target, "w");
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[PROC] refresh %s -> %s data=%p len=%zu open=%d\n", pathbuf, target,
            (void *)data, len, f != NULL);
  if (f) {
    fwrite(data, 1, len, f);
    fclose(f);
  }
  free(data);
}

static int elf_debug(void);

#define MAX_DIRFDS 256
static DIR *g_dirs[MAX_DIRFDS];
static size_t g_serial_dir_pos[MAX_DIRFDS];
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
extern int g_virtual_tp;
static inline uintptr_t enter_host_tls(void) {
  uintptr_t tp;
  EOM_READ_TP(tp);
  EOM_WRITE_TP(g_host_tp);
  return tp;
}
static inline void leave_host_tls(uintptr_t tp) { EOM_WRITE_TP(tp); }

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
  tls_guard_t g = {0};
  /* HVF roda o convidado no hardware: TPIDR_EL0 pertence a ele e nao ha
   * TP virtualizado pela engine. Mantem o TLS do host intacto. */
  if (g_engine_is_hvf)
    return g;
  EOM_READ_TP(g.tp);
  EOM_WRITE_TP(g_host_tp);
  /* This is Darwin TLS: do not touch it while the guest TP is installed. */
  if (g.tp > 0x10000)
    g_thread_guest_tp_good = g.tp;
  return g;
}
#if defined(__aarch64__) || defined(__arm64__)
#define JITFAULT_DBG(...)                                                                          \
  do {                                                                                             \
    if (getenv("EOM_DEBUG_ABORT"))                                                                  \
      fprintf(stderr, "[JITSTORE] " __VA_ARGS__);                                                   \
  } while (0)
/* Replay a store from Linux code that assumes a JIT mapping is writable
 * while its thread is in Darwin's execute mode. */
int eom_guest_jit_write_fault(int sig, siginfo_t *info, void *ctx) {
  ucontext_t *uc = ctx;
  if ((sig != SIGBUS && sig != SIGSEGV) || !info || !uc || !uc->uc_mcontext)
    return 0;
  if (getenv("EOM_DEBUG_ABORT")) {
    fprintf(stderr, "[JITENTRY] sig=%d addr=%p esr=%#x mc=%p depth=%d supp=%d\n", sig,
            info ? info->si_addr : 0,
            (uc && uc->uc_mcontext) ? (unsigned)uc->uc_mcontext->__es.__esr : 0,
            (void *)(uc ? uc->uc_mcontext : 0), g_jit_wp_depth,
            pthread_jit_write_protect_supported_np());
  }
  const uint32_t esr = uc->uc_mcontext->__es.__esr;
  /* Lower-EL data abort, write, permission fault at any translation level. */
  if ((esr & 0xfc00007cu) != 0x9000004cu) {
    if (getenv("EOM_DEBUG_ABORT") && info) {
      /* Registry says the range is ours; ask Mach what is really there. */
      uintptr_t a = (uintptr_t)info->si_addr, rlo = 0, rhi = 0;
      int rprot = 0, rsh = 0, ran = 0;
      mach_vm_address_t mreg = a;
      mach_vm_size_t msz = 0;
      vm_region_basic_info_data_64_t minfo;
      mach_msg_type_number_t mcnt = VM_REGION_BASIC_INFO_COUNT_64;
      mach_port_t mobj = MACH_PORT_NULL;
      kern_return_t mkr = a ? mach_vm_region(mach_task_self(), &mreg, &msz,
                                            VM_REGION_BASIC_INFO_64,
                                            (vm_region_info_t)&minfo, &mcnt, &mobj)
                            : KERN_INVALID_ADDRESS;
      if (mobj != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), mobj);
      int reg = eom_vm_query_try((void *)a, &rlo, &rhi, &rprot, &rsh, &ran);
      fprintf(stderr,
              "[JITFAULT] skip esr=%#x addr=%#lx mach kr=%d %#llx-%#llx prot=%#x reg=%d %#lx-%#lx prot=%#x mask=%#llx\n",
              esr, (unsigned long)a, (int)mkr, (unsigned long long)mreg,
              (unsigned long long)(mreg + msz),
              mkr == KERN_SUCCESS ? (unsigned)minfo.protection : 0u, reg,
              (unsigned long)rlo, (unsigned long)rhi, rprot,
              (unsigned long long)((const uint64_t *)&uc->uc_sigmask)[0]);
    }
    JITFAULT_DBG("skip esr=%#x sig=%d\n", esr, sig);
    return 0;
  }
  const uintptr_t pc = uc->uc_mcontext->__ss.__pc;
  if (pc < 0x10000 || pc > UINTPTR_MAX - 4 || (pc & 3)) {
    JITFAULT_DBG("skip pc=%#lx\n", (unsigned long)pc);
    return 0;
  }
  if (getenv("EOM_DEBUG_ABORT")) {
    uintptr_t moff = 0, lroff = 0;
    const char *mname = eom_module_name(pc, &moff);
    fprintf(stderr,
            "[JITFAULT] enter sig=%d pc=%#lx mod=%s+%#lx addr=%#lx esr=%#x "
            "x0=%#llx x1=%#llx x2=%#llx x3=%#llx lrmod=%s+%#lx\n",
            sig, (unsigned long)pc, mname ? mname : "?", (unsigned long)moff,
            info ? (unsigned long)(uintptr_t)info->si_addr : 0UL, esr,
            (unsigned long long)uc->uc_mcontext->__ss.__x[0],
            (unsigned long long)uc->uc_mcontext->__ss.__x[1],
            (unsigned long long)uc->uc_mcontext->__ss.__x[2],
            (unsigned long long)uc->uc_mcontext->__ss.__x[3],
            eom_module_name(uc->uc_mcontext->__ss.__lr, &lroff) ? eom_module_name(uc->uc_mcontext->__ss.__lr, &lroff) : "?",
            (unsigned long)lroff);
  }
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (g_jit_wp_depth || !pthread_jit_write_protect_supported_np()) {
    if (getenv("EOM_DEBUG_ABORT"))
      fprintf(stderr, "[JITSTORE] gate depth=%d supported=%d\n", g_jit_wp_depth,
              pthread_jit_write_protect_supported_np());
    return 0;
  }
  uint32_t ins;
  mach_vm_size_t got;
  if (mach_vm_read_overwrite(mach_task_self(), pc, sizeof(ins),
                             (mach_vm_address_t)&ins, &got) != KERN_SUCCESS ||
      got != sizeof(ins)) {
    JITFAULT_DBG("skip unreadable pc=%#lx\n", (unsigned long)pc);
    return 0;
  }
  const unsigned rn = (ins >> 5) & 31, rt = ins & 31;
  if ((ins & 0xffffffe0u) == 0xd50b7420u) { /* DC ZVA, Xt: zero a cache block */
    uint64_t dczid = 0, base = 0;
    __asm__ volatile("mrs %0, dczid_el0" : "=r"(dczid));
    if ((dczid & 0x10) || rt == 31)
      return 0;
    size_t line = (size_t)4 << (dczid & 0xf);
    static const unsigned char zeros[1024];
    if (line > sizeof(zeros))
      return 0;
    if (rt < 29)
      base = uc->uc_mcontext->__ss.__x[rt];
    else if (rt == 29)
      base = uc->uc_mcontext->__ss.__fp;
    else
      base = uc->uc_mcontext->__ss.__lr;
    if (!eom_vm_jit_store(pc, (uintptr_t)base, zeros, line, 0, eom_jit_protect))
      return 0;
    uc->uc_mcontext->__ss.__pc = pc + 4;
    return 1;
  }
  intptr_t offset = 0;
  size_t size, nregs = 1;
  int release = 0, vector = 0, reg_rm = -1, reg_option = 0, reg_shift = 0;
  int writeback = 0;
  intptr_t wb_delta = 0;
  unsigned rt2 = 0;
  if ((ins & 0x3ffffc00u) == 0x089ffc00u) { /* STLR */
    release = 1;
    size = 1u << (ins >> 30);
    offset = 0;
  } else if ((ins & 0x3fc00000u) == 0x39000000u) { /* STR (unsigned immediate) */
    size = 1u << (ins >> 30);
    offset = (intptr_t)(((ins >> 10) & 0xfff) * size);
  } else if ((ins & 0x3fe00c00u) == 0x38000000u) { /* STUR (signed immediate) */
    size = 1u << (ins >> 30);
    const unsigned imm = (ins >> 12) & 0x1ff;
    offset = (intptr_t)((int)(imm ^ 0x100) - 0x100); /* unscaled byte offset */
  } else if ((ins & 0x3fe00c00u) == 0x38000400u ||
             (ins & 0x3fe00c00u) == 0x38000c00u) {
    /* STR (immediate) with post-index (01) or pre-index (11). */
    const unsigned imm = (ins >> 12) & 0x1ff;
    size = 1u << (ins >> 30);
    wb_delta = (intptr_t)((int)(imm ^ 0x100) - 0x100);
    writeback = 1;
    offset = (ins & 0x3fe00c00u) == 0x38000c00u ? wb_delta : 0;
  } else if ((ins & 0x3fc00000u) == 0x29000000u ||
             (ins & 0x3fc00000u) == 0x29800000u ||
             (ins & 0x3fc00000u) == 0x28800000u) {
    /* STP (integer): signed offset, pre-index or post-index. */
    const unsigned opc = (ins >> 30) & 3;
    if (opc == 1 || opc == 3 || (ins & 0x00400000u))
      return 0;
    nregs = 2;
    size = opc == 2 ? 8 : 4;
    rt2 = (ins >> 10) & 31;
    int imm7 = (int)((ins >> 15) & 0x7f);
    if (imm7 & 0x40)
      imm7 -= 0x80;
    intptr_t off = (intptr_t)imm7 * (intptr_t)size;
    if ((ins & 0x3fc00000u) == 0x28800000u) { /* post-index */
      offset = 0;
      writeback = 1;
      wb_delta = off;
    } else if ((ins & 0x3fc00000u) == 0x29800000u) { /* pre-index */
      offset = off;
      writeback = 1;
      wb_delta = off;
    } else {
      offset = off;
    }
  } else if ((ins & 0x3f000000u) == 0x3d000000u ||
             (ins & 0x3f000c00u) == 0x3c000000u) {
    /* STR/STUR (SIMD&FP): bits 31-30 and bit 23 select B/H/S/D/Q. */
    const unsigned opc = (ins >> 30) & 3, q = (ins >> 23) & 1;
    if (q && opc)
      return 0;
    vector = 1;
    size = q ? 16 : 1u << opc;
    if (ins & 0x01000000u)
      offset = (intptr_t)(((ins >> 10) & 0xfff) * size);
    else {
      const unsigned imm = (ins >> 12) & 0x1ff;
      offset = (intptr_t)((int)(imm ^ 0x100) - 0x100);
    }
  } else if ((ins & 0x3f000000u) == 0x2d000000u) { /* STP (SIMD&FP) */
    const unsigned opc = (ins >> 30) & 3;
    if (opc == 3)
      return 0;
    vector = 1;
    nregs = 2;
    size = 4u << opc;
    rt2 = (ins >> 10) & 31;
    int imm7 = (int)((ins >> 15) & 0x7f);
    if (imm7 & 0x40)
      imm7 -= 0x80;
    offset = (intptr_t)imm7 * (intptr_t)size;
  } else if ((ins & 0x3fe00c00u) == 0x38200800u) { /* STR (register) */
    size = 1u << (ins >> 30);
    reg_rm = (int)((ins >> 16) & 31);
    reg_option = (int)((ins >> 13) & 7);
    reg_shift = (int)((ins >> 12) & 1);
  } else if ((ins & 0x3f000c00u) == 0x3c000800u) { /* STR (register, SIMD&FP) */
    const unsigned opc = (ins >> 30) & 3, q = (ins >> 23) & 1;
    if (q && opc)
      return 0;
    vector = 1;
    size = q ? 16 : 1u << opc;
    reg_rm = (int)((ins >> 16) & 31);
    reg_option = (int)((ins >> 13) & 7);
    reg_shift = (int)((ins >> 12) & 1);
  } else {
    JITFAULT_DBG("undecoded ins=%08x pc=%#lx addr=%#lx\n", ins, (unsigned long)pc,
                 info ? (unsigned long)(uintptr_t)info->si_addr : 0UL);
    return 0;
  }
  const arm_thread_state64_t *regs = &uc->uc_mcontext->__ss;
  uint64_t xr[32];
  memcpy(xr, regs->__x, 29 * sizeof(uint64_t));
  xr[29] = regs->__fp;
  xr[30] = regs->__lr;
  xr[31] = 0; /* XZR as a data register */
  const uintptr_t base = rn == 31 ? (uintptr_t)regs->__sp : (uintptr_t)xr[rn];
  if (reg_rm >= 0) {
    uint64_t v = xr[reg_rm];
    switch (reg_option) {
    case 2: v = (uint32_t)v; break;                    /* UXTW */
    case 3: break;                                    /* LSL */
    case 6: v = (uint64_t)(int64_t)(int32_t)v; break;  /* SXTW */
    case 7: break;                                    /* SXTX */
    default: return 0;
    }
    int shift = reg_shift ? (size == 8 ? 3 : size == 4 ? 2 : size == 2 ? 1 : 0) : 0;
    offset = (intptr_t)(v << shift);
  }
  const uintptr_t addr = (uintptr_t)info->si_addr;
  if ((offset < 0 ? base < (uintptr_t)-offset : base > UINTPTR_MAX - (uintptr_t)offset) ||
      base + (uintptr_t)offset != addr || (release && (addr & (size - 1)))) {
    JITFAULT_DBG("skip ins=%08x base=%#lx off=%td addr=%#lx size=%zu vec=%d rm=%d\n", ins,
                 (unsigned long)base, offset, (unsigned long)addr, size, vector, reg_rm);
    return 0;
  }
  unsigned char src[32] = {0};
  if (vector) {
    memcpy(src, &uc->uc_mcontext->__ns.__v[rt], size);
    if (nregs == 2)
      memcpy(src + size, &uc->uc_mcontext->__ns.__v[rt2], size);
  } else {
    memcpy(src, &xr[rt], size);
    if (nregs == 2)
      memcpy(src + size, &xr[rt2], size);
  }
  uint64_t rbefore[10] = {0};
  int rchk = 0;
  if (getenv("EOM_DEBUG_ABORT")) {
    static int rn_dbg;
    if (rn_dbg++ < 20) {
      for (int k = 0; k < 10; k++)
        rbefore[k] = uc->uc_mcontext->__ss.__x[19 + k];
      rchk = 1;
    }
  }
  if (!eom_vm_jit_store(pc, addr, src, size * nregs, release, eom_jit_protect))
    return 0;
  if (writeback) {
    arm_thread_state64_t *ss = &uc->uc_mcontext->__ss;
    if (rn == 31)
      ss->__sp += (uint64_t)wb_delta;
    else if (rn == 29)
      ss->__fp += (uint64_t)wb_delta;
    else if (rn == 30)
      ss->__lr += (uint64_t)wb_delta;
    else
      ss->__x[rn] += (uint64_t)wb_delta;
  }
  if (rchk) {
    fprintf(stderr, "[REGCHK] pc=%#lx ins=%08x wb=%d rn=%u delta=%ld :", (unsigned long)pc, ins,
            writeback, rn, (long)wb_delta);
    for (int k = 0; k < 10; k++) {
      uint64_t now = uc->uc_mcontext->__ss.__x[19 + k];
      if (now != rbefore[k])
        fprintf(stderr, " x%d:%#lx->%#lx", 19 + k, (unsigned long)rbefore[k],
                (unsigned long)now);
    }
    fprintf(stderr, "\n");
  }
  uc->uc_mcontext->__ss.__pc = pc + 4;
  return 1;
}
/* EOM_PATCH_FDCHECK: at the diagnostic brk that replaced the call to
 * CrashOnFdOwnershipViolation, dump the candidate descriptor and the owner
 * object from the registers, restore the original call and resume. */
int eom_fdcheck_scan(void *uctx) {
  ucontext_t *uc = uctx;
  if (!uc || !uc->uc_mcontext)
    return 0;
  arm_thread_state64_t *ss = &uc->uc_mcontext->__ss;
  uint32_t ins = 0;
  mach_vm_size_t got = 0;
  if (mach_vm_read_overwrite(mach_task_self(), ss->__pc, sizeof(ins),
                             (mach_vm_address_t)&ins, &got) != KERN_SUCCESS ||
      got != sizeof(ins) || ins != 0xd4202460u)
    return 0;
  fprintf(stderr, "[FDCHECK] pid=%d pc=%#llx lr=%#llx\n", (int)getpid(),
          (unsigned long long)ss->__pc, (unsigned long long)ss->__lr);
  uint64_t regs[31];
  memcpy(regs, ss->__x, 29 * sizeof(uint64_t));
  regs[29] = ss->__fp;
  regs[30] = ss->__lr;
  for (int r = 0; r <= 30; r++) {
    uint64_t v = regs[r];
    if (v > 0 && v < 0x100000)
      fprintf(stderr, "[FDCHECK] x%d=%#llx (small)\n", r, (unsigned long long)v);
    else if (v > 0x100000) {
      uint32_t w[4] = {0};
      mach_vm_size_t g = 0;
      if (mach_vm_read_overwrite(mach_task_self(), v, sizeof(w),
                                 (mach_vm_address_t)w, &g) == KERN_SUCCESS && g == sizeof(w))
        fprintf(stderr, "[FDCHECK] x%d=%#llx -> %d %d %d %d\n", r, (unsigned long long)v,
                (int)w[0], (int)w[1], (int)w[2], (int)w[3]);
    }
  }
  size_t pg = (size_t)sysconf(_SC_PAGESIZE);
  uintptr_t page = (uintptr_t)ss->__pc & ~(uintptr_t)(pg - 1);
  if (mprotect((void *)page, pg, PROT_READ | PROT_WRITE) != 0)
    return 0;
  *(uint32_t *)(uintptr_t)ss->__pc = 0x9400005bu;
  __builtin___clear_cache((char *)(uintptr_t)ss->__pc, (char *)(uintptr_t)ss->__pc + 4);
  mprotect((void *)page, pg, PROT_READ | PROT_EXEC);
  return 1;
}
#endif

/* Direct libc-stub bindings call into Darwin without crossing a syscall
 * trampoline. Expose the same host-TP guard for those ABI adapters. */
uintptr_t eom_host_tls_enter(void) {
  tls_guard_t g = tls_guard_enter();
  return g.tp;
}
void eom_host_tls_leave(uintptr_t guest_tp) {
  /* Guest TP is virtual: the real TPIDR_EL0 always stays on the host TP,
   * so there is nothing to restore here. */
  (void)guest_tp;
}

/* ============================================================
 *  ERRNO: Linux numbers != macOS numbers
 * ============================================================ */
int to_linux_errno(int e) {
  switch (e) {
  case EAGAIN:
    return 11;
  case EINPROGRESS:
    return 115;
  case EALREADY:
    return 114;
  case ENOTSOCK:
    return 88;
  case EDESTADDRREQ:
    return 89;
  case EMSGSIZE:
    return 90;
  case EPROTOTYPE:
    return 91;
  case ENOPROTOOPT:
    return 92;
  case EPROTONOSUPPORT:
    return 93;
  case EAFNOSUPPORT:
    return 97;
  case EADDRINUSE:
    return 98;
  case EADDRNOTAVAIL:
    return 99;
  case ENETDOWN:
    return 100;
  case ENETUNREACH:
    return 101;
  case ENETRESET:
    return 102;
  case ECONNABORTED:
    return 103;
  case ECONNRESET:
    return 104;
  case ENOBUFS:
    return 105;
  case EISCONN:
    return 106;
  case ENOTCONN:
    return 107;
  case ESHUTDOWN:
    return 108;
  case ETOOMANYREFS:
    return 109;
  case ETIMEDOUT:
    return 110;
  case ECONNREFUSED:
    return 111;
  case ELOOP:
    return 40;
  case ENAMETOOLONG:
    return 36;
  case EHOSTDOWN:
    return 112;
  case EHOSTUNREACH:
    return 113;
  case ENOTEMPTY:
    return 39;
  case EDQUOT:
    return 122;
  case ESTALE:
    return 116;
  case ENOSYS:
    return 38;
  case ENOTSUP:
    return 95;
#if EOPNOTSUPP != ENOTSUP
  case EOPNOTSUPP:
    return 95;
#endif
  case EDEADLK:
    return 35;
  case ENOLCK:
    return 37;
  case EOVERFLOW:
    return 75;
  case EILSEQ:
    return 84;
  case ECANCELED:
    return 125;
  case EBADMSG:
    return 74;
  case ENODATA:
    return 61;
#if defined(ENOATTR) && ENOATTR != ENODATA
  case ENOATTR:
    return 61; /* atributo ausente: Linux usa ENODATA */
#endif
  case ENOSR:
    return 63;
  case ENOSTR:
    return 60;
  case ETIME:
    return 62;
  case EPROTO:
    return 71;
  case EIDRM:
    return 43;
  case ENOMSG:
    return 42;
  case EMULTIHOP:
    return 72;
  case ENOLINK:
    return 67;
  case ESOCKTNOSUPPORT:
    return 94;
  case EPFNOSUPPORT:
    return 96;
  default:
    return e; /* 1..34 são iguais */
  }
}

#define RET(call)                                                                                  \
  ({                                                                                               \
    long _r = (long)(call);                                                                        \
    _r == -1 ? -to_linux_errno(errno) : _r;                                                        \
  })

static long fail(int linux_errno) { return -linux_errno; }
/*
 * Default destination for Linux syscalls that have no Darwin-backed
 * implementation yet. Return a Linux ABI error value, not the host's -1.
 */
long hook_syscall_enosys(void) { return -38; /* -ENOSYS */ }
long hook_personality(unsigned long persona) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  const char *saved = getenv("EOM_LINUX_PERSONALITY");
  unsigned long old = saved ? strtoul(saved, NULL, 0) : 0;
  if ((uint32_t)persona == 0xffffffffu)
    return (long)old;
  if (persona != 0 && persona != 8)
    return fail(22); /* Unsupported Linux personality/flags. */
  char value[16];
  snprintf(value, sizeof(value), "%lu", persona);
  if (setenv("EOM_LINUX_PERSONALITY", value, 1) < 0)
    return RET(-1);
  return (long)old;
}
/* Tools such as psutil query their own pid explicitly (who = getpid()),
 * not only the Linux "0 means self" form. */
static int ioprio_self(int which, int who) {
  return which == 1 && (who == 0 || who == getpid());
}
long hook_ioprio_get(int which, int who) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (!ioprio_self(which, who))
    return fail(3); /* ESRCH: only the current guest process is virtualized. */
  const char *saved = getenv("EOM_GUEST_IOPRIO");
  return saved ? (long)strtol(saved, NULL, 0) : 0;
}
long hook_ioprio_set(int which, int who, int priority) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  int cls = (priority >> 13) & 7;
  int data = priority & 0x1fff;
  if (!ioprio_self(which, who))
    return fail(3); /* ESRCH */
  if (cls > 3 || (cls == 1 || cls == 2) && data > 7)
    return fail(22); /* EINVAL */
  char value[24];
  snprintf(value, sizeof(value), "%d", priority);
  return RET(setenv("EOM_GUEST_IOPRIO", value, 1));
}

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
#define LINUX_O_CLOEXEC 0x80000
#define LINUX_O_SYNC 0x101000
#define LINUX_O_NOATIME 0x40000
#define LINUX_AT_SYMLINK_NOFOLLOW 0x100
#define LINUX_AT_EACCESS 0x200
#define LINUX_AT_EMPTY_PATH 0x1000
#define LINUX_AT_REMOVEDIR 0x200

static int mac_dirfd(int fd) { return fd == LINUX_AT_FDCWD ? AT_FDCWD : fd; }

static int linux_to_mac_open_flags(int f) {
  int m = f & 3; /* O_RDONLY/O_WRONLY/O_RDWR are identical */
  if (f & LINUX_O_CREAT)
    m |= O_CREAT;
  if (f & LINUX_O_EXCL)
    m |= O_EXCL;
  if (f & LINUX_O_TRUNC)
    m |= O_TRUNC;
  if (f & LINUX_O_APPEND)
    m |= O_APPEND;
  if (f & LINUX_O_NONBLOCK)
    m |= O_NONBLOCK;
  if (f & LINUX_O_NOCTTY)
    m |= O_NOCTTY;
  /* Sem O_DIRECTORY um open de arquivo comum "passa" e o mv do convidado
   * conclui que o destino e um diretorio (ex.: /etc/shells/shells.tmp). */
  if (f & LINUX_O_DIRECTORY)
    m |= O_DIRECTORY;
  if (f & LINUX_O_NOFOLLOW)
    m |= O_NOFOLLOW;
  if (f & LINUX_O_CLOEXEC)
    m |= O_CLOEXEC;
  if (f & LINUX_O_SYNC)
    m |= O_FSYNC;
  return m;
}

static int mac_to_linux_open_flags(int f) {
  int l = f & 3;
  if (f & O_CREAT)
    l |= LINUX_O_CREAT;
  if (f & O_EXCL)
    l |= LINUX_O_EXCL;
  if (f & O_TRUNC)
    l |= LINUX_O_TRUNC;
  if (f & O_APPEND)
    l |= LINUX_O_APPEND;
  if (f & O_NONBLOCK)
    l |= LINUX_O_NONBLOCK;
  if (f & O_DIRECTORY)
    l |= LINUX_O_DIRECTORY;
  if (f & O_NOFOLLOW)
    l |= LINUX_O_NOFOLLOW;
  if (f & O_CLOEXEC)
    l |= LINUX_O_CLOEXEC;
  if (f & O_FSYNC)
    l |= LINUX_O_SYNC;
  return l;
}

/* ============================================================
 *  Basic process syscalls
 * ============================================================ */
static void sem_undo_apply(void);
static void sem_undo_record(int semid, int semnum, int adj);
/* Terminate the descendants of a dying guest process: children must not
 * keep running attached to a dead parent. EOM_KEEP_CHILDREN=1 opts out
 * (daemons that deliberately detach). */
static void kill_descendants(pid_t pid, int depth) {
  if (depth > 32 || getenv("EOM_KEEP_CHILDREN"))
    return;
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
  size_t n = 0;
  if (sysctl(mib, 4, NULL, &n, NULL, 0) < 0 || !n)
    return;
  struct kinfo_proc *k = malloc(n);
  if (!k)
    return;
  if (sysctl(mib, 4, k, &n, NULL, 0) < 0) {
    free(k);
    return;
  }
  int count = (int)(n / sizeof(*k));
  for (int i = 0; i < count; i++) {
    pid_t child = k[i].kp_proc.p_pid;
    if (child <= 0 || k[i].kp_eproc.e_ppid != pid)
      continue;
    kill_descendants(child, depth + 1);
    kill(child, SIGKILL);
    if (elf_debug())
      fprintf(stderr, "[TREE] pid %d exiting: killed child %d\n", (int)pid,
              (int)child);
  }
  free(k);
}

/* Called from the _hook_exit trampoline before _os_exit: logs the armed
 * musl lock word when a guest thread terminates, so a thread exiting inside
 * a critical section (leaked congestion) is visible. */
void eom_thread_exit_trace(void) {
  extern int g_hw_watch_global_on;
  extern uintptr_t g_hw_watch_global_at;
  extern __thread int g_guest_tid;
  if (!g_hw_watch_global_on || !getenv("EOM_DEBUG_EXEC"))
    return;
  fprintf(stderr, "[THREAD-EXIT] tid=%d lock@%p=%#x\n",
          g_guest_tid ? g_guest_tid : getpid(), (void *)g_hw_watch_global_at,
          *(volatile uint32_t *)g_hw_watch_global_at);
}

long hook_exit_group(int code) {
  eom_tty_restore();
  /* The calling thread's robust futexes are released before the process
   * disappears; other threads are terminated without their own walk. */
  elf_robust_list_exit();
  if (getenv("EOM_RING_ON_EXIT")) {
    eom_syscall_ring_dump();
    eom_open_fail_dump();
  }
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (elf_debug())
    fprintf(stderr, "[DBG] exit_group(%d) pid=%d\n", code, getpid());
  sem_undo_apply(); /* SEM_UNDO: desfaz ajustes do processo que sai */
  kill_descendants(getpid(), 0);
  eom_root_session_close();
  eom_x11_present_shutdown();
  _exit(code); /* exit_group terminates all host threads, not just caller */
}
extern __thread int *g_clear_child_tid;
__thread int g_hw_watch_on;
__thread uintptr_t g_hw_watch_at;
long hook_set_tid_address(void *tidptr) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  {
    extern uintptr_t eom_shadow_tp(uint64_t *);
    const char *wo = getenv("EOM_HW_WATCH_TPOFF");
    if (wo && !g_hw_watch_on) {
      uintptr_t addr = eom_shadow_tp(NULL) + (uintptr_t)(intptr_t)strtoll(wo, NULL, 0);
      int wrc = eom_hw_watch(addr);
      if (wrc == 0) {
        g_hw_watch_on = 1;
        g_hw_watch_at = addr;
        fprintf(stderr, "[HW-WATCH] armed %#llx (tp%+lld) thread=%d\n", (unsigned long long)addr,
                (long long)strtoll(wo, NULL, 0), getpid());
      } else {
        fprintf(stderr, "[HW-WATCH] arm failed %#llx rc=%d\n", (unsigned long long)addr, wrc);
      }
    }
    /* Absolute address: armed on every thread at its start, so a writer in a
     * worker thread (decoder, sink) is caught too. Use with EOM_FIXED_LAYOUT
     * so the address is stable across runs. */
    const char *wa = getenv("EOM_HW_WATCH_ADDR");
    if (wa && !g_hw_watch_on) {
      uintptr_t addr = (uintptr_t)strtoull(wa, NULL, 0);
      if (addr && eom_hw_watch(addr) == 0) {
        g_hw_watch_on = 1;
        g_hw_watch_at = addr;
        fprintf(stderr, "[HW-WATCH] armed %#llx thread=%d\n", (unsigned long long)addr,
                getpid());
      }
    }
  }
  g_clear_child_tid = tidptr;
  return hook_gettid();
}
extern __thread int g_guest_tid;
long hook_set_robust_list(void *head, size_t len) {
  /* struct robust_list_head is {ptr, long, ptr} on every 64-bit ABI. */
  if (len != 3 * sizeof(uint64_t))
    return fail(22);
  if (!head)
    return fail(14);
  /* HVF guests live in a separate address space: a guest pointer cannot be
   * walked from host code, so only record it for the native engines. */
  if (g_engine_is_hvf)
    return 0;
  elf_robust_list_set(head, len, g_guest_tid ? g_guest_tid : (int)getpid());
  if (getenv("EOM_DEBUG_THR"))
    fprintf(stderr, "[RP] set head=%p len=%zu tid=%d\n", head, len,
            g_guest_tid ? g_guest_tid : (int)getpid());
  return 0;
}
long hook_get_robust_list(int tid, void **head, size_t *len) {
  if (!head || !len)
    return fail(14);
  int self = g_guest_tid ? g_guest_tid : (int)getpid();
  if (tid && tid != self)
    return fail(3); /* ESRCH: no ptrace access to another guest process */
  if (elf_robust_list_get(head, len))
    return fail(3);
  return 0;
}
/* Sinal de engine: o HVF executa um unico processo virtual (pid 1);
 * o backend native devolve o pid do host. */
int g_engine_is_hvf;
long hook_getpid(void) {
  if (g_engine_is_hvf)
    return 1;
  return getpid();
}
long hook_getppid(void) { return getppid(); }
extern __thread int g_guest_tid;
long hook_gettid(void) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  return g_guest_tid ? g_guest_tid : getpid();
}
/* Virtual credentials are intentionally separate from Darwin credentials.
 * They describe the Linux userland; host filesystem permissions still apply. */
static eom_cred guest_cred;
static pthread_once_t cred_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t cred_lock = PTHREAD_MUTEX_INITIALIZER;
static void cred_prepare(void) { pthread_mutex_lock(&cred_lock); }
static void cred_release(void) { pthread_mutex_unlock(&cred_lock); }
static uint32_t guest_file_uid(const struct stat *st) {
  if (g_chroot_dir && *g_chroot_dir && !g_guest_forward_user) {
    if (st->st_uid == getuid())
      return 0;
    if (eom_hard_mode() == EOM_HARD_MACOS && eom_hard_owner_uid() >= 0 &&
        (int)st->st_uid == eom_hard_owner_uid())
      return 0;
  }
  return (uint32_t)st->st_uid;
}
static uint32_t guest_file_gid(const struct stat *st) {
  if (g_chroot_dir && *g_chroot_dir && !g_guest_forward_user) {
    if (st->st_gid == getgid())
      return 0;
    if (eom_hard_mode() == EOM_HARD_MACOS && eom_hard_owner_gid() >= 0 &&
        (int)st->st_gid == eom_hard_owner_gid())
      return 0;
  }
  return (uint32_t)st->st_gid;
}
static void cred_init(void) {
  int rooted = g_chroot_dir && *g_chroot_dir;
  if (rooted && !g_guest_forward_user) {
    eom_ids_init(&guest_cred.uid, 0, 0);
    eom_ids_init(&guest_cred.gid, 0, 0);
  } else if (g_guest_forward_user) {
    uint32_t uid = eom_guest_uid(), gid = eom_guest_gid();
    eom_ids_init(&guest_cred.uid, uid, uid);
    eom_ids_init(&guest_cred.gid, gid, gid);
  } else {
    eom_ids_init(&guest_cred.uid, getuid(), geteuid());
    eom_ids_init(&guest_cred.gid, getgid(), getegid());
  }
  gid_t native[EOM_GROUP_MAX];
  int n = -1;
  if (g_guest_forward_user)
    n = forwarded_groups(native, EOM_GROUP_MAX);
  else if (!rooted)
    n = getgroups(EOM_GROUP_MAX, native);
  if (n >= 0) {
    guest_cred.ngroups = (size_t)n;
    for (int i = 0; i < n; i++)
      guest_cred.groups[i] = native[i];
  }
  const char *wire = getenv(EOM_CRED_KEY);
  if (wire) {
    if (eom_cred_decode(wire, &guest_cred)) {
      static const char msg[] = "[-] invalid virtual credential state\n";
      (void)write(2, msg, sizeof(msg) - 1);
      _exit(126);
    }
    unsetenv(EOM_CRED_KEY);
  }
  pthread_atfork(cred_prepare, cred_release, cred_release);
}
void eom_guest_cred_init(void) { pthread_once(&cred_once, cred_init); }
static void cred_enter(void) {
  pthread_once(&cred_once, cred_init);
  pthread_mutex_lock(&cred_lock);
}
static int guest_exec_credentials(const char *guest_path, eom_cred *cred) {
  const char *no_new_privs = getenv("EOM_GUEST_NO_NEW_PRIVS");
  if (!guest_path || !cred || (no_new_privs && no_new_privs[0] == '1'))
    return 0;
  char mapped[EOM_PATH_CAP];
  const char *host_path = map_guest_path(guest_path, mapped, sizeof(mapped));
  if (!host_path)
    return 0;
  int fd = open(host_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  struct stat st;
  int rc = fstat(fd, &st);
  if (rc == 0 && eom_apk_metadata_apply(g_chroot_dir, host_path, &st) < 0) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  unsigned char magic[4] = {0};
  ssize_t n = rc == 0 ? pread(fd, magic, sizeof(magic), 0) : -1;
  int saved = errno;
  close(fd);
  if (rc < 0 || n < 0) {
    errno = saved;
    return 0;
  }
  if (!S_ISREG(st.st_mode) || n != sizeof(magic) || memcmp(magic, ELFMAG, SELFMAG) != 0)
    return 0;
#ifdef MNT_NOSUID
  struct statfs fs;
  if (statfs(host_path, &fs) == 0 && (fs.f_flags & MNT_NOSUID))
    return 0;
#endif
  int setuid = (st.st_mode & S_ISUID) != 0;
  int setgid = (st.st_mode & S_ISGID) != 0 && (st.st_mode & S_IXGRP) != 0;
  if (setuid || setgid)
    eom_cred_apply_exec(cred, guest_file_uid(&st), guest_file_gid(&st), setuid, setgid, 0);
  return 0;
}
#define CRED_CHANGE(action)                                                                        \
  do {                                                                                             \
    cred_enter();                                                                                  \
    int _rc = (action);                                                                            \
    int _saved = errno;                                                                            \
    cred_release();                                                                                \
    if (_rc < 0) {                                                                                 \
      errno = _saved;                                                                              \
      return RET(-1);                                                                              \
    }                                                                                              \
    return 0;                                                                                      \
  } while (0)
long hook_setuid(unsigned id) {
  if (id == EOM_ID_KEEP)
    return fail(22);
  CRED_CHANGE(eom_ids_set(&guest_cred.uid, id));
}
long hook_setgid(unsigned id) {
  if (id == EOM_ID_KEEP)
    return fail(22);
  CRED_CHANGE(eom_ids_set(&guest_cred.gid, id));
}
long hook_setreuid(unsigned r, unsigned e) { CRED_CHANGE(eom_ids_setre(&guest_cred.uid, r, e)); }
long hook_setregid(unsigned r, unsigned e) { CRED_CHANGE(eom_ids_setre(&guest_cred.gid, r, e)); }
long hook_setresuid(unsigned r, unsigned e, unsigned v) {
  CRED_CHANGE(eom_ids_setres(&guest_cred.uid, r, e, v));
}
long hook_setresgid(unsigned r, unsigned e, unsigned v) {
  CRED_CHANGE(eom_ids_setres(&guest_cred.gid, r, e, v));
}
#undef CRED_CHANGE
static long cred_getres(eom_ids *id, unsigned *r, unsigned *e, unsigned *v) {
  if (!r || !e || !v)
    return fail(14);
  cred_enter();
  *r = id->real;
  *e = id->effective;
  *v = id->saved;
  cred_release();
  return 0;
}
long hook_getresuid(unsigned *r, unsigned *e, unsigned *v) {
  return cred_getres(&guest_cred.uid, r, e, v);
}
long hook_getresgid(unsigned *r, unsigned *e, unsigned *v) {
  return cred_getres(&guest_cred.gid, r, e, v);
}
long hook_setfsuid(unsigned id) {
  uint32_t old;
  cred_enter();
  int rc = eom_ids_setfs(&guest_cred.uid, id, &old);
  int saved = errno;
  cred_release();
  /* Linux returns the previous fsuid even when the change is denied. */
  (void)rc;
  (void)saved;
  return old;
}
long hook_setfsgid(unsigned id) {
  uint32_t old;
  cred_enter();
  int rc = eom_ids_setfs(&guest_cred.gid, id, &old);
  int saved = errno;
  cred_release();
  (void)rc;
  (void)saved;
  return old;
}
long hook_setgroups(size_t size, const unsigned *groups) {
  cred_enter();
  int rc = guest_cred.uid.effective == 0 ? eom_groups_set(&guest_cred, size, groups) : -1;
  if (rc < 0 && guest_cred.uid.effective != 0)
    errno = EPERM;
  int saved = errno;
  cred_release();
  errno = saved;
  return RET(rc);
}
long hook_time(long *tloc) {
  time_t now = time(NULL);
  if (now == (time_t)-1)
    return -to_linux_errno(errno);
  if (tloc)
    *tloc = (long)now;
  return (long)now;
}
long hook_truncate(const char *path, int64_t length) {
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(-100, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_truncate_path(fuse_path, length));
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  const char *host = map_guest_path(path, mapped, sizeof(mapped));
  return host ? RET(truncate(host, (off_t)length)) : RET(-1);
}
static int seal_truncate_check(int fd, off_t length);
long hook_ftruncate(int fd, int64_t length) {
  if (eom_fuse_is_file_fd(fd))
    return RET(eom_fuse_ftruncate(fd, length));
  if (fd == eom_session_fd())
    return fail(9);
  if (seal_truncate_check(fd, (off_t)length))
    return RET(-1);
  return RET(ftruncate(fd, (off_t)length));
}
static long cred_read(uint32_t *value) {
  cred_enter();
  long out = *value;
  cred_release();
  return out;
}
uint32_t eom_guest_ruid(void) {
  return (uint32_t)cred_read(&guest_cred.uid.real);
}
uint32_t eom_guest_euid(void) {
  return (uint32_t)cred_read(&guest_cred.uid.effective);
}
uint32_t eom_guest_rgid(void) {
  return (uint32_t)cred_read(&guest_cred.gid.real);
}
uint32_t eom_guest_egid(void) {
  return (uint32_t)cred_read(&guest_cred.gid.effective);
}
long hook_getuid(void) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  return cred_read(&guest_cred.uid.real);
}
long hook_geteuid(void) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  return cred_read(&guest_cred.uid.effective);
}
long hook_getgid(void) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  return cred_read(&guest_cred.gid.real);
}
long hook_getegid(void) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  return cred_read(&guest_cred.gid.effective);
}
long hook_getsid(int pid) {
  if (pid > 0 && pid != getpid() && !eom_guest_pid_visible(pid))
    return fail(3); /* ESRCH: fora da raiz */
  return RET(getsid(pid));
}
long hook_setsid(void) {
  if (getenv("EOM_SUPERVISED"))
    return fail(1);
  return RET(setsid());
}
long hook_getgroups(int size, int *list) {
  cred_enter();
  int rc = eom_groups_get(&guest_cred, size, (uint32_t *)list);
  int saved = errno;
  cred_release();
  errno = saved;
  return RET(rc);
}
long hook_getpgid(int pid) {
  if (pid > 0 && pid != getpid() && !eom_guest_pid_visible(pid))
    return fail(3); /* ESRCH: fora da raiz */
  return RET(getpgid(pid));
}
long hook_setpgid(int pid, int pgid) {
  if (pid > 0 && pid != getpid() && !eom_guest_pid_visible(pid))
    return fail(3);
  if (pgid > 0 && pgid != getpgrp() && !eom_guest_pid_visible(pgid))
    return fail(1);
  if (getenv("EOM_SUPERVISED")) {
    if (pgid != getpgrp())
      return fail(1);
    if (pid != 0 && pid != getpid() && eom_guest_kill(pid, 0) < 0)
      return RET(-1);
  }
  return RET(setpgid(pid, pgid));
}
long hook_umask(int mask) {
  mode_t previous = umask(mask);
  eom_fuse_set_umask((unsigned)mask);
  return RET(previous);
}
long hook_sched_yield(void) { return RET(sched_yield()); }
int eom_guest_tid_to_pthread(int tid, pthread_t *out);

static long sched_check_pid(int pid) {
  if (pid < 0)
    return fail(22);
  if (pid > 0) {
    pthread_t thread;
    /* Linux also accepts a TID here. Darwin kill() only sees host PIDs. */
    if (eom_guest_tid_to_pthread(pid, &thread) != 0 && kill(pid, 0) < 0)
      return -to_linux_errno(errno);
  }
  return 0;
}
static long sched_check_policy(int policy) {
  if (policy == 0)
    return 0; /* Linux SCHED_OTHER */
  if (policy == 1 || policy == 2 || policy == 3 || policy == 5)
    return fail(38); /* valid Linux policy, no Darwin map */
  return fail(22);
}
long hook_sched_getscheduler(int pid) {
  long r = sched_check_pid(pid);
  return r < 0 ? r : 0; /* guest processes use SCHED_OTHER */
}
long hook_sched_setscheduler(int pid, int policy, void *param) {
  long r = sched_check_pid(pid);
  if (r < 0)
    return r;
  r = sched_check_policy(policy);
  if (r < 0)
    return r;
  if (!param)
    return fail(14);
  if (*(int *)param != 0)
    return fail(22);
  return 0;
}
long hook_sched_getparam(int pid, void *param) {
  long r = sched_check_pid(pid);
  if (r < 0)
    return r;
  if (!param)
    return fail(14);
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
  if (n < 1)
    n = 1;
  /* Diagnostic/workaround: cap the CPU count the guest sees, which sizes
   * thread pools (libvpx decoder workers) and their lock contention. */
  const char *cap = getenv("EOM_CPUS");
  if (cap && atoi(cap) > 0 && atoi(cap) < n)
    n = atoi(cap);
  if (n > (int)(cpusetsize * 8))
    n = (int)(cpusetsize * 8);
  if (mask) {
    memset(mask, 0, cpusetsize);
    unsigned char *m = mask;
    for (int i = 0; i < n; i++)
      m[i / 8] |= (unsigned char)(1u << (i % 8));
  }
  /* syscall devolve o tamanho da máscara preenchida */
  size_t bytes = ((size_t)n + 7) / 8;
  return (long)(bytes < cpusetsize ? bytes : cpusetsize);
}
/* Use one futex backend for both guest ISAs and CHILD_CLEARTID. The
 * backend supports wait/wake, bitsets and requeue within this process.
 * Cross-process shared futexes are not implemented. */
/* Field address recorded from a futex call site (diagnostic): lets the
 * bridge phases report when the TopicMonitor sem_t pointer changes. */
static uintptr_t g_sem_field_addr;
static uint64_t g_sem_field_val;
extern void *g_guest_stack_top;
/* Guard page for the sem_t pointer field (diagnostic): while the bridged
 * handler runs, the page is read-only; a writer faults and the bridge
 * reports its PC before unprotecting. */
static uintptr_t g_guard_page;
static volatile int g_guard_active;
/* Diagnostic (EOM_FRAME_CHECK): the trampoline epilogue restores SP from
 * [frame+0x1e0] and reads the saved x28/x16 below it. A marker outside mapped
 * RW memory means the frame was corrupted before this svc. */
static void frame_check(const char *where) {
  const char *mode = getenv("EOM_FRAME_CHECK");
  if (!mode || !eom_cur_frame())
    return;
  uint64_t *chk = cur_save_frame();
  if (!chk)
    return;
  static __thread int announced;
  int verbose = mode[0] == '2' && !announced;
  uintptr_t marker = chk[0x1e0 / 8], aligned = chk[0x218 / 8];
  mach_vm_address_t q = marker;
  mach_vm_size_t span = 0;
  vm_region_basic_info_data_64_t hinfo;
  mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t obj = MACH_PORT_NULL;
  kern_return_t kr = mach_vm_region(mach_task_self(), &q, &span, VM_REGION_BASIC_INFO_64,
                                   (vm_region_info_t)&hinfo, &cnt, &obj);
  if (obj != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), obj);
  int mapped = kr == KERN_SUCCESS && q <= marker && marker < q + span;
  unsigned prot = mapped ? (unsigned)hinfo.protection : 0u;
  if (!mapped || !(prot & VM_PROT_WRITE) || (marker & ~(uintptr_t)0xf) != aligned)
    fprintf(stderr, "[FRAME] %s pid=%d th=%p marker=%#lx aligned=%#lx mapped=%d [%#llx,%#llx) prot=%#x\n",
            where, (int)getpid(), (void *)pthread_self(), (unsigned long)marker,
            (unsigned long)aligned, mapped, (unsigned long long)q, (unsigned long long)(q + span),
            prot);
  else if (verbose) {
    announced = 1;
    fprintf(stderr, "[FRAME] check active %s th=%p marker=%#lx prot=%#x\n", where,
            (void *)pthread_self(), (unsigned long)marker, prot);
  }
}

/* Defined next to the signal bridge below; hook_futex runs earlier. */
static __thread volatile unsigned g_sig_bridge_stop;
/* Set by an execution backend that tracks pending guest signals outside
 * the native bridge (the HVF runtime): a pending signal without SA_RESTART
 * must interrupt a blocking host syscall. NULL on native engines. */
static int (*g_guest_sig_interrupt)(void);
void eom_set_guest_sig_interrupt(int (*fn)(void)) { g_guest_sig_interrupt = fn; }

long hook_futex(void *uaddr, int op, int val, void *timeout, void *uaddr2, int val3) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  frame_check("futex");
  /* Reject invalid pointers before debug logging or atomics can fault on
   * the host. Mach checks cover stack/image addresses outside the dynamic
   * VM registry; registered byte-range checks avoid a Mach call in the
   * usual heap case. This is validation, not a concurrent unmap barrier. */
  int base_op = op & 127;
  if (!uaddr) return -14;
  if ((uintptr_t)uaddr & 3) return -22;
  int needs_write = base_op == FUTEX_LOCK_PI || base_op == FUTEX_UNLOCK_PI ||
                    base_op == FUTEX_TRYLOCK_PI;
  if (!(needs_write ? eom_vm_can_write(uaddr, 4) : eom_vm_can_read(uaddr, 4)) &&
      !eom_proc_vm_addr_ok((uintptr_t)uaddr, 4, needs_write))
    return -14;
  if (base_op == FUTEX_REQUEUE || base_op == FUTEX_CMP_REQUEUE ||
      base_op == FUTEX_WAKE_OP || base_op == FUTEX_WAIT_REQUEUE_PI ||
      base_op == FUTEX_CMP_REQUEUE_PI) {
    if (!uaddr2) return -14;
    if ((uintptr_t)uaddr2 & 3) return -22;
    int write2 = base_op == FUTEX_WAKE_OP || base_op == FUTEX_WAIT_REQUEUE_PI ||
                 base_op == FUTEX_CMP_REQUEUE_PI;
    if (!(write2 ? eom_vm_can_write(uaddr2, 4) : eom_vm_can_read(uaddr2, 4)) &&
        !eom_proc_vm_addr_ok((uintptr_t)uaddr2, 4, write2))
      return -14;
  }
  struct timespec safe_timeout;
  if (timeout && (base_op == FUTEX_WAIT || base_op == FUTEX_WAIT_BITSET ||
                  base_op == FUTEX_LOCK_PI || base_op == FUTEX_WAIT_REQUEUE_PI)) {
    if (!eom_vm_can_read(timeout, sizeof(safe_timeout)) &&
        !eom_proc_vm_addr_ok((uintptr_t)timeout, sizeof(safe_timeout), 0))
      return -14;
    memcpy(&safe_timeout, timeout, sizeof(safe_timeout));
    if (safe_timeout.tv_sec < 0 || safe_timeout.tv_nsec < 0 ||
        safe_timeout.tv_nsec >= 1000000000L) return -22;
    timeout = &safe_timeout;
  }
  elf_futex_set_tid(g_guest_tid ? g_guest_tid : (int)getpid());
  /* The futex watchdog reports the guest call site: hand it the saved x30
   * and guest SP of this svc frame. */
  if (getenv("EOM_FUTEX_WATCHDOG") || getenv("EOM_FUTEX_DEBUG") ||
      getenv("EOM_COND_POLL_CALLER")) {
    uint64_t *fr = cur_save_frame();
    if (fr) {
      elf_futex_set_caller(fr[496 / 8], fr[536 / 8], g_guest_tid);
      elf_futex_set_frame(fr[488 / 8]);
    }
  }
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[FUTEX] self=%d tid=%d uaddr=%p op=%#x val=%d\n", getpid(),
            g_guest_tid ? g_guest_tid : getpid(), uaddr, (unsigned)op, val);
  /* Priority-inheritance futexes: the visible lock/unlock/takeover
   * semantics are emulated; the actual priority boost is not. */
  {
    int pi = op & 127;
    int tid = g_guest_tid ? g_guest_tid : (int)getpid();
    if (pi == FUTEX_LOCK_PI || pi == FUTEX_UNLOCK_PI || pi == FUTEX_TRYLOCK_PI)
      return elf_futex_pi((uint32_t *)uaddr, op, (const struct timespec *)timeout, tid);
    if (pi == FUTEX_WAIT_REQUEUE_PI)
      return elf_futex_wait_requeue_pi((uint32_t *)uaddr, (uint32_t)val,
                                      (const struct timespec *)timeout, (uint32_t *)uaddr2,
                                      tid);
    if (pi == FUTEX_CMP_REQUEUE_PI)
      return elf_futex_requeue_pi((uint32_t *)uaddr, val, (int)(uintptr_t)timeout,
                                 (uint32_t *)uaddr2, (uint32_t)val3, tid);
  }
  if (elf_debug()) {
    extern uintptr_t eom_shadow_tp(uint64_t *);
    uint64_t msr_lr = 0;
    uintptr_t gt = eom_shadow_tp(&msr_lr);
    uintptr_t rlo = 0, rhi = 0;
    int rprot = 0, rsh = 0, ran = 0;
    int reg = eom_vm_query((void *)gt, &rlo, &rhi, &rprot, &rsh, &ran);
    {
      sigset_t cur;
      pthread_sigmask(SIG_SETMASK, NULL, &cur);
      fprintf(stderr, "[DBG]   blocked sigchld=%d sigsegv=%d sigtrap=%d\n",
              sigismember(&cur, SIGCHLD), sigismember(&cur, SIGSEGV), sigismember(&cur, SIGTRAP));
    }
    uint64_t *fr = cur_save_frame();
    {
      uintptr_t mo = 0;
      const char *mm = msr_lr ? eom_module_name(msr_lr - 4, &mo) : NULL;
      fprintf(stderr, "[DBG] heap base=%#llx cur=%#llx tp_in_heap=%d\n",
              (unsigned long long)(uintptr_t)guest_heap_base,
              (unsigned long long)(uintptr_t)guest_brk_cur,
              gt >= (uintptr_t)guest_heap_base && gt < (uintptr_t)guest_brk_cur);
      fprintf(stderr,
              "[DBG] guest_tp=%#llx registered=%d [%#llx,%#llx) prot=%d anon=%d last_msr=%s+%#llx "
              "guest_sp=%#llx\n",
              (unsigned long long)gt, reg, (unsigned long long)rlo, (unsigned long long)rhi, rprot,
              ran, mm ? mm : "?", (unsigned long long)mo,
              (unsigned long long)(fr ? fr[536 / 8] : 0));
    }
    uint64_t lr = fr ? fr[496 / 8] : 0;
    uintptr_t off = 0, aoff = 0;
    const char *mod = lr ? eom_module_name(lr - 4, &off) : NULL;
    const char *amod = eom_module_name((uintptr_t)uaddr, &aoff);
    fprintf(stderr,
            "[DBG] futex tid=%ld addr=%p op=%d val=%d cur=%u timeout=%p at=%s+%#llx base=%#llx\n",
            hook_gettid(), uaddr, op, val, uaddr ? *(volatile uint32_t *)uaddr : 0u, timeout,
            mod ? mod : "?", (unsigned long long)off, (unsigned long long)(lr ? lr - 4 - off : 0));
    {
      uintptr_t rlo = 0, rhi = 0;
      int rprot = 0, rshared = 0, ranon = 0;
      int reg = eom_vm_query(uaddr, &rlo, &rhi, &rprot, &rshared, &ranon);
      fprintf(stderr, "[DBG]   addr registered=%d [%#llx,%#llx) prot=%d shared=%d anon=%d\n", reg,
              (unsigned long long)rlo, (unsigned long long)rhi, rprot, rshared, ranon);
      if (uaddr && *(volatile uint32_t *)uaddr == 0x80000000u) {
        uint64_t w64 = *(volatile uint64_t *)((uintptr_t)uaddr & ~7ULL);
        uintptr_t qlo = 0, qhi = 0;
        int qprot = 0, qsh = 0, qan = 0;
        int qreg = eom_vm_query((void *)(uintptr_t)w64, &qlo, &qhi, &qprot, &qsh, &qan);
        fprintf(stderr,
                "[DBG]   state64=%#llx target registered=%d [%#llx,%#llx) prot=%d anon=%d "
                "guest_stack=[%#llx,%#llx) in_stack=%d\n",
                (unsigned long long)w64, qreg, (unsigned long long)qlo, (unsigned long long)qhi,
                qprot, qan, (unsigned long long)(uintptr_t)g_guest_stack_top - (16ULL << 20),
                (unsigned long long)(uintptr_t)g_guest_stack_top,
                w64 >= (uint64_t)(uintptr_t)g_guest_stack_top - (16ULL << 20) &&
                    w64 < (uint64_t)(uintptr_t)g_guest_stack_top);
      }
      if (fr && (op & 0x7f) == 0) {
        fprintf(stderr, "[DBG]   uaddr slots:");
        for (int k = 0; k < 0x480 / 8; k++)
          if (fr[k] == (uint64_t)(uintptr_t)uaddr)
            fprintf(stderr, " %#x", k * 8);
        fprintf(stderr, "\n");
        for (int k = 0; k < 0x480 / 8; k++) {
          uintptr_t v = fr[k];
          uintptr_t rlo = 0, rhi = 0;
          int rprot = 0, rsh = 0, ran = 0;
          if (v < 0x10000 || !eom_vm_query((void *)v, &rlo, &rhi, &rprot, &rsh, &ran) ||
              !(rprot & 1) || v + 8 >= rhi)
            continue;
          uint64_t w = 0;
          memcpy(&w, (void *)(v + 8), 8);
          if (w == (uint64_t)(uintptr_t)uaddr)
            fprintf(stderr, "[DBG]   self candidate slot %#x = %#llx\n", k * 8,
                    (unsigned long long)v);
        }
        int armed = 0;
        {
          static int scanned;
          if (!scanned) {
            scanned = 1;
            uintptr_t hits[16];
            size_t nh =
                eom_vm_find_word((uint64_t)(uintptr_t)uaddr, hits, 16, 512ULL * 1024 * 1024);
            fprintf(stderr, "[DBG]   word scan matches=%zu:", nh);
            for (size_t h = 0; h < nh; h++)
              fprintf(stderr, " %#llx", (unsigned long long)hits[h]);
            fprintf(stderr, "\n");
            if (nh && getenv("EOM_HW_WATCH")) {
              int rc = eom_hw_watch(hits[0]);
              fprintf(stderr, "[HW-WATCH] arm %#llx rc=%d\n", (unsigned long long)hits[0], rc);
              if (rc == 0)
                armed = 1;
            }
            if (0 && nh && getenv("EOM_GUARD_SEM")) {
              size_t pg = (size_t)sysconf(_SC_PAGESIZE);
              uintptr_t page = hits[0] & ~(uintptr_t)(pg - 1);
              if (mprotect((void *)page, pg, PROT_READ) == 0) {
                g_guard_page = page;
                g_guard_active = 1;
                armed = 1;
                fprintf(stderr, "[GUARD] armed dynamically at %#llx\n",
                        (unsigned long long)hits[0]);
              } else {
                fprintf(stderr, "[GUARD] mprotect failed page=%#llx errno=%d\n",
                        (unsigned long long)page, errno);
              }
            }
          }
        }
        if (armed) {
          /* Let the guest continue instead of sleeping on the broken wait so
           * the guarded page can catch the next writer. */
          return fail(22);
        }
        uint64_t x22 = fr[432 / 8], x23 = fr[440 / 8], field = 0;
        g_sem_field_addr = (uintptr_t)x22 + 8;
        if (eom_vm_can_read((void *)(uintptr_t)(x22 + 8), sizeof(field)))
          memcpy(&field, (void *)(uintptr_t)(x22 + 8), sizeof(field));
        /* Cache the value: the signal bridge must never dereference this
         * address again (x22 is often not a valid pointer, and a fault in
         * the handler recurses until the process hangs). */
        g_sem_field_val = field;
        fprintf(stderr, "[DBG]   caller x22=%#llx field[+8]=%#llx x23=%#llx\n",
                (unsigned long long)x22, (unsigned long long)field,
                (unsigned long long)x23);
      }
    }
    int opbase = op & 0x7f;
    if (fr && (opbase == 0 || opbase == 8 || opbase == 9)) {
      uint64_t fp = fr[488 / 8];
      for (int d = 0; d < 10 && fp > 0x10000; d++) {
        uint64_t nfp = 0, nlr = 0;
        memcpy(&nfp, (void *)(uintptr_t)fp, 8);
        memcpy(&nlr, (void *)(uintptr_t)(fp + 8), 8);
        uintptr_t foff = 0;
        const char *fmod = nlr ? eom_module_name(nlr - 4, &foff) : NULL;
        fprintf(stderr, "[DBG]   bt%d %s+%#llx\n", d, fmod ? fmod : "?", (unsigned long long)foff);
        if (nfp <= fp || nfp - fp > (1ULL << 20))
          break;
        fp = nfp;
      }
    }
  }
  int broker_shared = 0;
  if (!(op & FUTEX_WAIT_PRIVATE)) {
    int shared = eom_vm_futex_shared(uaddr);
    if (getenv("EOM_SF_DEBUG"))
      fprintf(stderr, "[SF] pid=%d futex addr=%p op=%d shared=%d\n", (int)getpid(),
              uaddr, op, shared);
    if (shared < 0)
      return fail(14);
    if (shared) {
      const char *session = eom_tmp_root();
      if ((!session || !*session) && eom_tmp_init(NULL) == 0)
        session = eom_tmp_root();
      eom_shared_futex_set_dir(session && *session ? session : "/tmp");
      broker_shared = 1;
    }
    int cmd = op & 127;
    if (!broker_shared && (cmd == FUTEX_REQUEUE || cmd == FUTEX_CMP_REQUEUE || cmd == FUTEX_WAKE_OP) &&
        eom_vm_futex_shared(uaddr2))
      return fail(38);
    if (broker_shared && (cmd == FUTEX_REQUEUE || cmd == FUTEX_CMP_REQUEUE || cmd == FUTEX_WAKE_OP) &&
        eom_vm_futex_shared(uaddr2) != 1)
      return fail(38);
  }
  /* SA_RESTART: a wait interrupted by a restartable handler is retried with
   * the remaining time, like the Linux kernel. FUTEX_WAIT_BITSET carries an
   * absolute timeout, so it is passed through unchanged. */
  int cmd = op & 127;
  int waiting = cmd == FUTEX_WAIT || cmd == FUTEX_WAIT_BITSET;
  struct timespec rel_deadline;
  int rel_has_deadline = 0;
  if (waiting && timeout && cmd == FUTEX_WAIT) {
    const struct timespec *ts = timeout;
    if (ts->tv_sec >= 0 && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (ts->tv_sec < (time_t)(INT64_MAX - now.tv_sec - 1)) {
        rel_deadline.tv_sec = now.tv_sec + ts->tv_sec;
        rel_deadline.tv_nsec = now.tv_nsec + ts->tv_nsec;
        if (rel_deadline.tv_nsec >= 1000000000L) {
          rel_deadline.tv_sec++;
          rel_deadline.tv_nsec -= 1000000000L;
        }
        rel_has_deadline = 1;
      }
    }
  }
  unsigned futex_stop = g_sig_bridge_stop;
  for (;;) {
    struct timespec rem, *tsp = timeout;
    if (rel_has_deadline) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      if (now.tv_sec > rel_deadline.tv_sec ||
          (now.tv_sec == rel_deadline.tv_sec && now.tv_nsec >= rel_deadline.tv_nsec))
        return fail(110); /* ETIMEDOUT */
      rem.tv_sec = rel_deadline.tv_sec - now.tv_sec;
      rem.tv_nsec = rel_deadline.tv_nsec - now.tv_nsec;
      if (rem.tv_nsec < 0) {
        rem.tv_sec--;
        rem.tv_nsec += 1000000000L;
      }
      tsp = &rem;
    }
    long fr;
    if (broker_shared) {
      struct eom_shared_futex_args sfa = {uaddr, op, (uint32_t)val, tsp,
                                          uaddr2, (uint32_t)val3};
      fr = RET(eom_shared_futex_ex(&sfa));
    } else {
      fr = elf_futex(uaddr, op, (uint32_t)val, tsp, (uintptr_t)uaddr2, val3);
    }
    if (elf_debug())
      fprintf(stderr, "[DBG] futex result addr=%p op=%d val=%d -> %ld\n", uaddr, op, val, fr);
    if (!waiting || fr != -4 /* EINTR */ || g_sig_bridge_stop != futex_stop)
      return fr;
  }
}
/* Traducao de numeros de sinal Linux<->macOS (definida junto ao bridge). */
static int lin_to_mac_sig(int sig);
static int mac_to_lin_sig(int sig);

/* ---- real-time signals (32-64) ------------------------------------
 * Darwin has no RT signals. They are queued in the process (lowest number
 * first, FIFO within a number) and consumed by signalfd/sigtimedwait; a
 * guest handler is not invoked asynchronously for them yet. */
#define EOM_RT_SIG_MAX 128
typedef struct {
  int sig, code;
  int32_t pid;
  int tid; /* intended guest thread (0 = process-directed, main thread) */
  uint32_t uid;
  uint64_t value;
} eom_rt_sig_t;
static eom_rt_sig_t g_rt_queue[EOM_RT_SIG_MAX];
static int g_rt_count;
static pthread_mutex_t g_rt_lock = PTHREAD_MUTEX_INITIALIZER;
/* Signals 32-64 have no Darwin counterpart, so their blocked state lives
 * only here; the host mask carries 1-31. */
static __thread uint64_t tls_guest_sig_blocked;
static uint32_t linux_sigset_to_mac(const uint64_t *lmask);
static void mac_sigset_to_linux(uint32_t m, uint64_t *lmask);
/* Guest signal mask in the Linux bit layout (bit sig-1). Signals 1-31 are
 * carried by the host mask (Darwin numbering, so it must be translated),
 * 32-64 by tls_guest_sig_blocked. */
static uint64_t guest_mask_to_linux(const sigset_t *host) {
  uint32_t hb = 0;
  uint64_t lm = 0;
  for (int s = 1; s <= 32; s++)
    if (sigismember(host, s) == 1)
      hb |= 1U << (s - 1);
  mac_sigset_to_linux(hb, &lm);
  /* tls_guest_sig_blocked mirrors the full 64-bit request in some paths;
   * the host mask already carries 1-31, so only 32-64 come from it. */
  return (tls_guest_sig_blocked & ~UINT64_C(0x7fffffff)) | lm;
}
/* Restore the mask a handler left in uc_sigmask, like the Linux sigreturn:
 * the handler's own rt_sigprocmask changes are discarded. */
static void guest_mask_from_linux(uint64_t m) {
  sigset_t set;
  uint32_t hb = linux_sigset_to_mac(&m);
  sigemptyset(&set);
  for (int s = 1; s <= 32; s++)
    if (hb & (1U << (s - 1)))
      sigaddset(&set, s);
  /* Same invariants as hook_rt_sigprocmask. */
  sigdelset(&set, SIGTRAP);
  sigdelset(&set, SIGKILL);
  sigdelset(&set, SIGSTOP);
  sigprocmask(SIG_SETMASK, &set, NULL);
  tls_guest_sig_blocked = m & ~UINT64_C(0x7fffffff); /* signals 32-64 */
}
int eom_guest_tid_to_pthread(int tid, pthread_t *out);
extern __thread int g_guest_tid;

static uint32_t guest_sig_uid(void) {
  return eom_guest_uid();
}
/* The main guest thread is tid 0 internally; callers pass getpid(). */
static int rt_target_tid(int tid) { return tid == getpid() ? 0 : tid; }
/* Is this queued signal deliverable to thread `tid`? Process-directed
 * signals (tid 0) may run on any thread; thread-directed ones only on
 * their target. */
static int rt_for_thread(const eom_rt_sig_t *q, int tid) {
  return q->tid == 0 || q->tid == tid;
}
static double eom_rt_t(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static int rt_enqueue(int sig, int code, int32_t pid, uint32_t uid, uint64_t value, int tid) {
  if (sig < 32 || sig > 64)
    return -22;
  if (getenv("EOM_FUTEX_DEBUG"))
    fprintf(stderr, "[RTENQ t=%.3f] sig=%d tid=%d pid=%d\n", eom_rt_t(), sig, tid, (int)pid);
  pthread_mutex_lock(&g_rt_lock);
  int r = -11; /* EAGAIN when the queue is full, like RLIMIT_SIGPENDING */
  if (g_rt_count < EOM_RT_SIG_MAX) {
    int pos = g_rt_count;
    while (pos > 0 && g_rt_queue[pos - 1].sig > sig) {
      g_rt_queue[pos] = g_rt_queue[pos - 1];
      pos--;
    }
    g_rt_queue[pos] = (eom_rt_sig_t){sig, code, pid, rt_target_tid(tid), uid, value};
    g_rt_count++;
    r = 0;
  }
  pthread_mutex_unlock(&g_rt_lock);
  return r;
}
/* Pop the lowest-numbered queued signal inside mask (Linux bit numbering). */
static int rt_take(uint64_t mask, eom_rt_sig_t *out) {
  pthread_mutex_lock(&g_rt_lock);
  int r = 0;
  for (int i = 0; i < g_rt_count; i++)
    if (rt_for_thread(&g_rt_queue[i], g_guest_tid) &&
        (mask & (1ULL << (g_rt_queue[i].sig - 1)))) {
      r = g_rt_queue[i].sig;
      if (out)
        *out = g_rt_queue[i];
      memmove(&g_rt_queue[i], &g_rt_queue[i + 1],
              (size_t)(g_rt_count - i - 1) * sizeof(g_rt_queue[0]));
      g_rt_count--;
      break;
    }
  pthread_mutex_unlock(&g_rt_lock);
  return r;
}
static void eom_sig_bridge(int sig, siginfo_t *info, void *uctx);
/* SIGEMT has no Linux counterpart, so a guest can never target it directly:
 * it is the carrier that wakes a thread to run a queued RT handler. */
#define EOM_RT_MUX_SIG SIGEMT
static void rt_mux_handler(int sig, siginfo_t *info, void *uctx) {
  eom_sig_bridge(sig, info, uctx);
}
static void rt_mux_install(void) {
  static int done;
  if (done)
    return;
  done = 1;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = rt_mux_handler;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&sa.sa_mask);
  sigaction(EOM_RT_MUX_SIG, &sa, NULL);
}
static void rt_kick(pthread_t th) {
  rt_mux_install();
  if (getenv("EOM_FUTEX_DEBUG")) {
    struct sigaction cur;
    if (sigaction(EOM_RT_MUX_SIG, NULL, &cur) == 0)
      fprintf(stderr, "[RTKICK t=%.3f] disposition sigemt handler=%p ours=%d\n", eom_rt_t(),
              (void *)cur.sa_sigaction,
              cur.sa_sigaction == (void (*)(int, siginfo_t *, void *))rt_mux_handler);
  }
  int r = pthread_kill(th, EOM_RT_MUX_SIG);
  if (getenv("EOM_FUTEX_DEBUG"))
    fprintf(stderr, "[RTKICK t=%.3f] th=%p sigemt=%d r=%d\n", eom_rt_t(), (void *)th,
            EOM_RT_MUX_SIG, r);
}
static void rt_kick_tid(int tid) {
  pthread_t th;
  int ok = eom_guest_tid_to_pthread(tid, &th);
  if (getenv("EOM_FUTEX_DEBUG"))
    fprintf(stderr, "[RTKICK] tid=%d mapped=%d th=%p\n", tid, ok, ok ? (void *)th : NULL);
  if (!ok)
    rt_kick(th);
}

static uint64_t rt_pending_mask(void) {
  pthread_mutex_lock(&g_rt_lock);
  uint64_t m = 0;
  for (int i = 0; i < g_rt_count; i++)
    m |= 1ULL << (g_rt_queue[i].sig - 1);
  pthread_mutex_unlock(&g_rt_lock);
  return m;
}
/* Pending signals this thread may consume: process-directed ones plus its
 * own thread-directed ones. */
static uint64_t rt_pending_mask_for(int tid) {
  pthread_mutex_lock(&g_rt_lock);
  uint64_t m = 0;
  for (int i = 0; i < g_rt_count; i++)
    if (rt_for_thread(&g_rt_queue[i], tid))
      m |= 1ULL << (g_rt_queue[i].sig - 1);
  pthread_mutex_unlock(&g_rt_lock);
  return m;
}

long hook_tgkill(int tgid, int tid, int sig) {
  if (sig >= 32 && sig <= 64) {
    if (tgid != getpid())
      return fail(1);
    pthread_t th;
    if (tid != getpid() && eom_guest_tid_to_pthread(tid, &th))
      return fail(3);
    int r = rt_enqueue(sig, -6 /* SI_TKILL */, tgid, guest_sig_uid(), 0, tid);
    if (r)
      return fail(-r);
    rt_kick_tid(tid);
    if (sig == 33) {
      int self = g_guest_tid ? g_guest_tid : (int)getpid();
      if (tid == self)
        eom_futex_interrupt();
      else
        eom_futex_cancel_tid(tid);
    }
    return 0;
  }
  if (tgid != getpid())
    return fail(1);
  return hook_tkill(tid, sig);
}
long hook_kill(int pid, int sig) {
  if (sig >= 32 && sig <= 64) {
    if (pid != 0 && pid != getpid())
      return fail(1); /* no cross-process RT delivery yet */
    int r = rt_enqueue(sig, 0 /* SI_USER */, pid ? pid : getpid(), guest_sig_uid(), 0, 0);
    if (r)
      return fail(-r);
    rt_kick_tid(getpid()); /* process-directed: the main thread runs it */
    return 0;
  }
  int host = eom_signal_to_host(sig);
  if (host < 0)
    return fail(22);
  long r = RET(eom_guest_kill(pid, host));
  if (elf_debug())
    fprintf(stderr, "[DBG] kill(pid=%d, sig=%d->%d) -> %ld errno=%d\n", pid, sig, host, r,
            r < 0 ? errno : 0);
  return r;
}
/* Per-thread sequence of handler-bridge runs. A blocking hook captures it
 * before waiting and returns EINTR only if a handler ran during that wait,
 * so an earlier signal never poisons a later, unrelated syscall. */
static __thread volatile unsigned g_sig_bridge_seq;
/* Incremented only when a handler without SA_RESTART ran. A hook that sees
 * g_sig_bridge_seq change but this counter unchanged may restart the wait,
 * like the Linux kernel does for SA_RESTART syscalls. */
static __thread volatile unsigned g_sig_bridge_stop;
/* The ucontext of the bridged handler running on this thread, if any: a
 * guest rt_sigreturn resumes it instead of returning to the handler. */
static __thread void *g_bridge_lu_cur;
/* Set around the handler call: a guest rt_sigreturn on x86-64 abandons the
 * handler and returns here so the edited frame is applied as usual. */
static __thread jmp_buf *g_sigret_jmp;
/* Set by an explicit rt_sigreturn; the bridge keeps its JIT cursor
 * reservation when the handler resumes the guest at an edited PC. */
static __thread int g_sigret_cursor_keep;
static pid_t fork_with_timerfd_reset(void);
long hook_fork_safe(void) { return RET(fork_with_timerfd_reset()); }
long hook_tkill(int tid, int sig) {
  if (sig >= 32 && sig <= 64) {
    pthread_t th;
    if (eom_guest_tid_to_pthread(tid, &th))
      return fail(3);
    int r = rt_enqueue(sig, -6 /* SI_TKILL */, getpid(), guest_sig_uid(), 0, tid);
    if (r)
      return fail(-r);
    rt_kick_tid(tid);
    /* musl's cancellation signal (SIGCANCEL) must break the target out of a
     * futex wait even when the carrier cannot run its handler. */
    if (sig == 33) {
      int self = g_guest_tid ? g_guest_tid : (int)getpid();
      if (tid == self)
        eom_futex_interrupt();
      else
        eom_futex_cancel_tid(tid);
    }
    return 0;
  }
  if (sig == 6 && getenv("EOM_SYSCALL_RING")) {
    eom_syscall_ring_dump(); /* last syscalls before an abort */
    eom_open_fail_dump();
  }
  if (sig == 6 && getenv("EOM_DEBUG_ABORT")) {
    /* Walk the guest frame chain from the trampoline save frame. */
    uint64_t *fr = cur_save_frame();
    fprintf(stderr, "[ABORT] tkill tid=%d lr=%p fp=%#llx\n", tid, guest_lr(),
            (unsigned long long)(fr ? fr[488 / 8] : 0));
    if (fr) {
      /* Stack scan for guest return addresses (x29 chain may be bogus). */
      uint64_t sp0 = fr[480 / 8];
      for (int i = 0; i < 160 && sp0; i++) {
        uint64_t v = 0;
        memcpy(&v, (void *)(uintptr_t)(sp0 + (uint64_t)i * 8), 8);
        uintptr_t off = 0;
        const char *mn = eom_module_name((uintptr_t)v, &off);
        if (mn)
          fprintf(stderr, "  stack+%d=%#llx in %s+%#llx\n", i * 8, (unsigned long long)v, mn,
                  (unsigned long long)off);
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
      fprintf(stderr, "  fp=%#llx ret=%#llx %s+%#llx\n", (unsigned long long)fp,
              (unsigned long long)ret, mn ? mn : "?", (unsigned long long)off);
      if (prev <= fp || prev > fp + 0x100000)
        break;
      fp = prev;
    }
  }
  int host = eom_signal_to_host(sig);
  if (host < 0)
    return fail(22);
  pthread_t th;
  if (eom_guest_tid_to_pthread(tid, &th) < 0)
    return fail(3); /* ESRCH */
  int e = pthread_kill(th, host);
  return e ? fail(e == ESRCH ? 3 : 22) : 0;
}
long hook_prctl(int option, unsigned long a2, unsigned long a3, unsigned long a4,
                unsigned long a5) {
  (void)a3;
  (void)a4;
  (void)a5;
  /* PR_SET_NAME=15 / PR_GET_NAME=16: the guest name is only diagnostic, but
   * forwarding it keeps host samples and futex dumps readable. */
  if (option == 15) {
    const char *src = (const char *)(uintptr_t)a2;
    if (!src)
      return fail(14);
    char name[17] = {0};
    for (int i = 0; i < 16 && src[i]; i++)
      name[i] = src[i];
    pthread_setname_np(name);
    return 0;
  }
  if (option == 16) {
    char *dst = (char *)(uintptr_t)a2;
    if (!dst)
      return fail(14);
    char name[64] = {0};
    pthread_getname_np(pthread_self(), name, sizeof(name));
    int n = 0;
    for (; n < 15 && name[n]; n++)
      dst[n] = name[n];
    dst[n] = 0;
    return 0;
  }
  /* PR_*_NO_NEW_PRIVS is guest-local and must not change host policy. */
  if (option == 39) {
    const char *value = getenv("EOM_GUEST_NO_NEW_PRIVS");
    return value && value[0] == '1' ? 1 : 0;
  }
  if (option == 38) {
    if (a2 != 1)
      return fail(22);
    if (setenv("EOM_GUEST_NO_NEW_PRIVS", "1", 1) < 0)
      return RET(-1);
    return 0;
  }
  /* The guest capability set is empty and is not backed by host caps. */
  if (option == 47) { /* PR_CAP_AMBIENT */
    if (a2 == 1) {    /* IS_SET */
      return a3 <= 40 ? 0 : fail(22);
    }
    if (a2 == 2)
      return fail(1); /* RAISE: no inheritable guest capability */
    if (a2 == 3 || a2 == 4)
      return 0; /* LOWER / CLEAR_ALL */
    return fail(22);
  }
  if (option == 23) {               /* PR_CAPBSET_READ */
    return a2 <= 40 ? 0 : fail(22); /* empty guest bounding set */
  }
  if (option == 24) { /* PR_CAPBSET_DROP */
    return a2 <= 40 ? 0 : fail(22);
  }
  if (option == 1) { /* PR_SET_PDEATHSIG: semantics not emulated */
    return a2 <= 64 ? 0 : fail(22);
  }
  if (option == 3)
    return 1; /* PR_GET_DUMPABLE */
  if (option == 4)
    return 0; /* PR_SET_DUMPABLE */
  if (option == 21)
    return 0; /* PR_GET_SECCOMP */
  /* PR_SET_SECCOMP: Darwin has no seccomp. The guest already runs behind
   * this loader's syscall translation, so accept the request without
   * installing a filter instead of breaking sandbox-aware daemons. */
  if (option == 22)
    return a2 <= 2 ? 0 : fail(22);
  if (option == 29)
    return 0; /* PR_SET_TIMERSLACK */
  if (option == 30)
    return 50000; /* PR_GET_TIMERSLACK */
  if (option == 36)
    return 0; /* PR_SET_CHILD_SUBREAPER */
  if (option == 37)
    return 0;      /* PR_GET_CHILD_SUBREAPER */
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

static int lin_to_mac_sig(int sig) { return eom_signal_to_host(sig); }
static int mac_to_lin_sig(int sig) { return eom_signal_from_host(sig); }

static uint32_t linux_sigset_to_mac(const uint64_t *lmask) {
  uint32_t m = 0;
  uint64_t bits = lmask ? *lmask : 0;
  for (int sig = 1; sig <= 63; sig++)
    if (bits & (1ULL << (sig - 1))) {
      int ms = lin_to_mac_sig(sig);
      if (ms >= 1 && ms <= 32)
        m |= (1U << (ms - 1));
    }
  return m;
}

static void mac_sigset_to_linux(uint32_t m, uint64_t *lmask) {
  if (!lmask)
    return;
  uint64_t bits = 0;
  for (int sig = 1; sig <= 32; sig++)
    if (m & (1U << (sig - 1))) {
      int ls = mac_to_lin_sig(sig);
      if (ls >= 1 && ls <= 64)
        bits |= (1ULL << (ls - 1));
    }
  *lmask = bits;
}

/* ---- signalfd: fila por fd consumida na thread do convidado ----------
 * O fd e o read end de um pipe; quando ha sinal pendente escrevemos um byte
 * nele (sfd_prime_all), entao poll/epoll do host acordam normalmente.
 * read() consome com sigpending+sigwait, a mesma base do rt_sigtimedwait. */
#define EOM_SFD_MAX 256
#define EOM_SFD_Q 128
typedef struct {
  int refs, wr, primed;
  pthread_mutex_t lock;
  uint64_t mask; /* bits na numeracao Linux */
  struct {
    uint32_t signo, code;
    int32_t pid;
    uint32_t uid;
  } q[EOM_SFD_Q];
  unsigned head, count;
} eom_signalfd_t;
static eom_signalfd_t *g_sfd[EOM_SFD_MAX];
static pthread_mutex_t g_sfd_table = PTHREAD_MUTEX_INITIALIZER;
static int g_sfd_live;

static eom_signalfd_t *sfd_get(int fd) { return fd >= 0 && fd < EOM_SFD_MAX ? g_sfd[fd] : NULL; }
static void sfd_unref(eom_signalfd_t *c) {
  pthread_mutex_lock(&g_sfd_table);
  int last = --c->refs <= 0;
  pthread_mutex_unlock(&g_sfd_table);
  if (last) {
    close(c->wr);
    pthread_mutex_destroy(&c->lock);
    free(c);
  }
}
static void sfd_close(int fd) {
  eom_signalfd_t *c = NULL;
  pthread_mutex_lock(&g_sfd_table);
  if (fd >= 0 && fd < EOM_SFD_MAX && g_sfd[fd]) {
    c = g_sfd[fd];
    g_sfd[fd] = NULL;
    g_sfd_live--;
  }
  pthread_mutex_unlock(&g_sfd_table);
  if (c)
    sfd_unref(c);
}
static long sfd_duplicate(int src, long dst) {
  if (dst < 0 || dst >= EOM_SFD_MAX || dst == src) return dst;
  pthread_mutex_lock(&g_sfd_table);
  eom_signalfd_t *c = sfd_get(src), *old = g_sfd[dst];
  if (c != old) {
    if (old) g_sfd_live--;
    if (c) { c->refs++; g_sfd_live++; }
    g_sfd[dst] = c;
  }
  pthread_mutex_unlock(&g_sfd_table);
  if (old && old != c) sfd_unref(old);
  return dst;
}
static int sfd_any(void) {
  pthread_mutex_lock(&g_sfd_table);
  int a = g_sfd_live > 0;
  pthread_mutex_unlock(&g_sfd_table);
  return a;
}
static int sfd_pending(eom_signalfd_t *c) {
  pthread_mutex_lock(&c->lock);
  uint64_t mask = c->mask;
  pthread_mutex_unlock(&c->lock);
  if (mask & rt_pending_mask_for(g_guest_tid))
    return 1;
  uint32_t m = linux_sigset_to_mac(&mask);
  sigset_t pending;
  sigpending(&pending);
  for (int s = 1; s <= 31; s++)
    if ((m & (1u << (s - 1))) && sigismember(&pending, s))
      return 1;
  return 0;
}
/* Deixa legivel todo signalfd com sinal pendente (um token por vez). */
static void sfd_prime_all(void) {
  pthread_mutex_lock(&g_sfd_table);
  for (int fd = 0; fd < EOM_SFD_MAX; fd++) {
    eom_signalfd_t *c = g_sfd[fd];
    if (!c)
      continue;
    if (sfd_pending(c)) {
      if (!c->primed) {
        char t = 0;
        ssize_t w = write(c->wr, &t, 1);
        if (w == 1)
          c->primed = 1;
      }
    }
  }
  pthread_mutex_unlock(&g_sfd_table);
}
static long sfd_read(int fd, void *buf, size_t n) {
  eom_signalfd_t *c = sfd_get(fd);
  if (!c)
    return fail(9);
  if (n < 128)
    return fail(22);
  int nonblock = (fcntl(fd, F_GETFL) & O_NONBLOCK) != 0;
  for (;;) {
    pthread_mutex_lock(&c->lock);
    uint64_t mask = c->mask;
    pthread_mutex_unlock(&c->lock);
    eom_rt_sig_t rt;
    if (rt_take(mask, &rt)) { /* queued real-time signal */
      struct pollfd pf = {fd, POLLIN, 0};
      if (poll(&pf, 1, 0) > 0) {
        char tok;
        ssize_t rd = read(fd, &tok, 1);
        (void)rd;
      }
      c->primed = 0;
      unsigned char si[128];
      memset(si, 0, sizeof(si));
      uint32_t signo = (uint32_t)rt.sig, code = (uint32_t)rt.code;
      int32_t pid = rt.pid;
      uint32_t uid = rt.uid;
      int32_t iv = (int32_t)rt.value;
      memcpy(si + 0, &signo, 4);
      memcpy(si + 8, &code, 4);
      memcpy(si + 12, &pid, 4);
      memcpy(si + 16, &uid, 4);
      memcpy(si + 44, &iv, 4);
      memcpy(si + 48, &rt.value, 8);
      memcpy(buf, si, 128);
      return 128;
    }
    uint32_t m = linux_sigset_to_mac(&mask);
    sigset_t pending;
    sigpending(&pending);
    int sig = 0;
    for (int s = 1; s <= 31; s++)
      if ((m & (1u << (s - 1))) && sigismember(&pending, s)) {
        sig = s;
        break;
      }
    if (sig) {
      sigset_t one;
      sigemptyset(&one);
      sigaddset(&one, sig);
      int got = 0;
      if (sigwait(&one, &got) == 0) {
        /* Drena a marca de prontidao so se ela existir: um read sem poll
         * anterior nao deixa token e o read bloquearia para sempre. */
        struct pollfd pf = {fd, POLLIN, 0};
        if (poll(&pf, 1, 0) > 0) {
          char tok;
          ssize_t rd = read(fd, &tok, 1);
          (void)rd;
        }
        c->primed = 0;
        uint32_t signo = (uint32_t)mac_to_lin_sig(got), code = 0;
        int32_t pid = getpid();
        uint32_t uid = eom_guest_uid();
        unsigned char si[128];
        memset(si, 0, sizeof(si));
        memcpy(si + 0, &signo, 4);
        memcpy(si + 8, &code, 4);
        memcpy(si + 12, &pid, 4);
        memcpy(si + 16, &uid, 4);
        memcpy(buf, si, 128);
        return 128;
      }
    }
    if (nonblock)
      return fail(11);
    usleep(1000);
  }
}
long hook_signalfd(int fd, const uint64_t *mask, size_t sigsetsize) {
  return hook_signalfd4(fd, mask, sigsetsize, 0);
}
long hook_signalfd4(int fd, const uint64_t *mask, size_t sigsetsize, int flags) {
  if (!mask)
    return fail(14);
  if (sigsetsize != 8 || (flags & ~(0x800 | 0x80000)))
    return fail(22);
  if (fd < -1)
    return fail(9);
  uint64_t m = *mask;
  if (fd >= 0) {
    eom_signalfd_t *c = sfd_get(fd);
    if (!c)
      return fail(22);
    pthread_mutex_lock(&c->lock);
    c->mask = m;
    pthread_mutex_unlock(&c->lock);
    return fd;
  }
  int p[2];
  if (eom_host_pipe2(p, O_CLOEXEC) < 0)
    return RET(-1);
  if (p[0] >= EOM_SFD_MAX) {
    close(p[0]);
    close(p[1]);
    return fail(24);
  }
  if (!(flags & 0x80000) && fcntl(p[0], F_SETFD, 0) < 0) {
    int saved = errno;
    close(p[0]);
    close(p[1]);
    return fail(to_linux_errno(saved));
  }
  if (eom_host_fd_flags(p[0], flags & 0x800 ? O_NONBLOCK : 0) < 0 ||
      eom_host_fd_flags(p[1], O_NONBLOCK) < 0) {
    int saved = errno;
    close(p[0]);
    close(p[1]);
    return fail(to_linux_errno(saved));
  }
  eom_signalfd_t *c = calloc(1, sizeof(*c));
  if (!c) {
    close(p[0]);
    close(p[1]);
    return fail(12);
  }
  pthread_mutex_init(&c->lock, NULL);
  c->refs = 1;
  c->wr = p[1];
  c->mask = m;
  pthread_mutex_lock(&g_sfd_table);
  g_sfd[p[0]] = c;
  g_sfd_live++;
  pthread_mutex_unlock(&g_sfd_table);
  return p[0];
}

#define EOM_LINUX_SA_NODEFER 0x40000000UL
#define EOM_LINUX_SA_RESETHAND 0x80000000UL

static int linux_sa_flags_to_mac(unsigned long f) {
  int m = 0;
  if (f & 0x00000001UL)
    m |= SA_NOCLDSTOP; /* Linux SA_NOCLDSTOP */
  if (f & 0x00000002UL)
    m |= SA_NOCLDWAIT; /* Linux SA_NOCLDWAIT */
  /* SA_SIGINFO e tratado pelo bridge (sempre chamamos a versao de 3 args) */
  if ((f & 0x08000000UL) && !getenv("EOM_NO_SIGALTSTACK"))
    m |= SA_ONSTACK; /* Linux SA_ONSTACK */
  if (f & 0x10000000UL)
    m |= SA_RESTART; /* Linux SA_RESTART */
  if (f & EOM_LINUX_SA_NODEFER)
    m |= SA_NODEFER; /* Linux SA_NODEFER */
  /* SA_RESETHAND is handled by the guest signal bridge. */
  return m;
}

/* Bridge de sinais: o macOS entrega o sinal no thread atual, que pode estar
 * dentro de um trampoline com o TP do host. Antes de chamar o handler do
 * convidado, instalamos o TP do convidado; ao voltar, restauramos o TP. */
extern uintptr_t g_guest_tp_good;
typedef struct {
  void *handler;
  unsigned long flags;
  uint64_t mask; /* Linux sa_mask, for reconstructing the interrupted mask */
  int used;
} eom_sigslot_t;
static eom_sigslot_t g_sigslots[65];
/* Setado pelo bridge quando um handler do convidado roda: permite que
 * chamadas bloqueantes (poll/recvfrom) devolvam EINTR como no Linux. */

static char *eom_hex(char *p, uint64_t v) {
  static const char d[] = "0123456789abcdef";
  *p++ = '0';
  *p++ = 'x';
  int st = 0;
  for (int i = 60; i >= 0; i -= 4) {
    unsigned nib = (unsigned)((v >> i) & 0xf);
    if (nib || st || i == 0) {
      *p++ = d[nib];
      st = 1;
    }
  }
  return p;
}

static int eom_recover_junk_tp_fault(int sig, siginfo_t *info, ucontext_t *uc) {
#if defined(__aarch64__) || defined(__arm64__)
  if ((sig != SIGSEGV && sig != SIGBUS) || !info || (uintptr_t)info->si_addr >= 0x10000)
    return 0;
  uint64_t pc = (uint64_t)uc->uc_mcontext->__ss.__pc;
  uintptr_t module_off = 0;
  if (!eom_module_name((uintptr_t)pc, &module_off))
    return 0;
  uint32_t ins = 0;
  memcpy(&ins, (void *)(uintptr_t)pc, sizeof(ins));
  int is_memory = (ins & 0x3b000000u) == 0x39000000u || (ins & 0x3b200c00u) == 0x38000000u ||
                  (ins & 0x3b200c00u) == 0x38000400u || (ins & 0x3b200c00u) == 0x38000c00u ||
                  (ins & 0x3b200c00u) == 0x38200800u || (ins & 0x3a000000u) == 0x28000000u ||
                  (ins & 0x0f000000u) == 0x0c000000u;
  if (!is_memory)
    return 0;
  unsigned rn = (ins >> 5) & 31;
  if (rn >= 29)
    return 0;
  uint64_t *regs = uc->uc_mcontext->__ss.__x;
  uint64_t base = regs[rn];
  uint64_t far = (uint64_t)(uintptr_t)info->si_addr;
  if (base >= 0x10000 || (far > base ? far - base : base - far) > 0x1000)
    return 0;
  uint64_t good = g_thread_guest_tp_good > 0x10000 ? g_thread_guest_tp_good
                  : g_guest_tp_good > 0x10000      ? g_guest_tp_good
                                                   : g_guest_tp;
  uintptr_t live_tp = 0;
  EOM_READ_TP(live_tp);
  /* musl's __errno_location returns TP-0xa4. Darwin's signal context does
   * not expose TPIDR_EL0, so a fault in the caller has no nearby MRS to scan.
   * Match the exact interrupted live-TP delta before repairing errno's base. */
  int stale_host_errno = g_host_tp > 0xa4 && far == (uint64_t)(g_host_tp - 0xa4);
  if (good > 0x10000 && base == far &&
      ((live_tp > 0xa4 && far == (uint64_t)(live_tp - 0xa4)) || stale_host_errno) && good >= 0xa4) {
    uint64_t fixed = good - 0xa4;
    regs[rn] = fixed;
    /* A caller may have spilled the bad errno pointer before its first
     * dereference (musl's aligned_alloc does this across munmap). Repair
     * that exact stack spill too, or its later reload recreates the fault. */
    uint64_t sp = uc->uc_mcontext->__ss.__sp;
    int repaired_spill = 0;
    for (int k = 1; k <= 16 && pc >= (uint64_t)(4 * k); k++) {
      uint32_t prev = 0;
      memcpy(&prev, (void *)(uintptr_t)(pc - (uint64_t)(4 * k)), sizeof(prev));
      if ((prev & 0xFFC003E0u) != 0xF90003E0u || (prev & 31) != rn)
        continue;
      uint64_t slot = sp + (uint64_t)((prev >> 10) & 0xfff) * 8;
      uint64_t spilled = 0;
      if (slot >= sp && slot - sp < 0x1000 &&
          (memcpy(&spilled, (void *)(uintptr_t)slot, sizeof(spilled)), spilled == base)) {
        memcpy((void *)(uintptr_t)slot, &fixed, sizeof(fixed));
        repaired_spill = 1;
      }
      break;
    }
    if (!g_virtual_tp)
      EOM_WRITE_TP(good);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[RECOVER-TP] errno x%u %#llx->%#llx tp=%#llx spill=%d\n", rn,
              (unsigned long long)base, (unsigned long long)fixed, (unsigned long long)good,
              repaired_spill);
    return 1;
  }

  uint64_t tp_junk = 0;
  int found_tp = 0;
  for (int k = 1; k <= 8; k++) {
    uint32_t prev = 0;
    memcpy(&prev, (void *)(uintptr_t)(pc - (uintptr_t)k * 4), sizeof(prev));
    if ((prev & 0xffffffe0u) != 0xd53bd040u)
      continue; /* MRS Xt, TPIDR_EL0 */
    unsigned rt = prev & 31;
    if (rt >= 29 || regs[rt] >= 0x10000)
      continue;
    tp_junk = regs[rt];
    found_tp = 1;
    break;
  }
  if (!found_tp)
    return 0;
  int64_t delta = (int64_t)base - (int64_t)tp_junk;
  if (delta < -0x1000 || delta > 0x1000)
    return 0;
  if (good <= 0x10000 || (delta < 0 && good < (uint64_t)-delta))
    return 0;
  uint64_t fixed_base = (uint64_t)((int64_t)good + delta);
  regs[rn] = fixed_base;
  if (!g_virtual_tp)
    EOM_WRITE_TP(good);
  if (getenv("ELFONMAC_DEBUG")) {
    char b[192], *p = b;
    memcpy(p, "[RECOVER-TP] base=", 18);
    p += 18;
    p = eom_hex(p, base);
    memcpy(p, " tp=", 4);
    p += 4;
    p = eom_hex(p, tp_junk);
    memcpy(p, " -> ", 4);
    p += 4;
    p = eom_hex(p, fixed_base);
    *p++ = '\n';
    (void)write(STDERR_FILENO, b, (size_t)(p - b));
  }
  return 1;
#else
  (void)sig;
  (void)info;
  (void)uc;
#endif
  return 0;
}

/* ET_EXEC images are rebased because Darwin cannot map their low addresses.
 * The static pointer scan cannot identify every const pointer table. If a
 * guest load faults on an exact raw VA inside that image, repair the base
 * register and retry the instruction before delivering SIGSEGV to the guest. */
static int eom_recover_raw_image_pointer(int sig, siginfo_t *info, ucontext_t *uc) {
#if defined(__aarch64__) || defined(__arm64__)
  if ((sig != SIGSEGV && sig != SIGBUS) || !info || !g_prefer_low_mmap ||
      getenv("EOM_NO_PTR_RECOVER"))
    return 0;
  uint64_t lo = g_main_image_vmin, hi = g_main_image_vmax;
  if (!lo || hi <= lo)
    arch_image_range(&lo, &hi);
  uint64_t far = (uint64_t)(uintptr_t)info->si_addr;
  uint64_t pc = (uint64_t)uc->uc_mcontext->__ss.__pc;
  if (getenv("EOM_DEBUG_REPAIR")) {
    uintptr_t poff = 0;
    const char *pm = eom_module_name((uintptr_t)pc, &poff);
    static int strlen_dbg;
    if (pm && !strcmp(pm, "ld-linux") && poff >= 0x5ef80 && poff <= 0x5f000 && strlen_dbg < 2) {
      strlen_dbg++;
      uint64_t want = (uint64_t)uc->uc_mcontext->__ss.__x[1];
      fprintf(stderr, "[STRLEN-FAULT] pc_off=%#llx x1=%#llx far=%#llx lr=%#llx x20=%#llx\n",
              (unsigned long long)poff, (unsigned long long)want, (unsigned long long)far,
              (unsigned long long)uc->uc_mcontext->__ss.__lr,
              (unsigned long long)uc->uc_mcontext->__ss.__x[20]);
      int found = 0;
      for (int mi = 0; mi < g_eom_nmodules && found < 6; mi++) {
        eom_module_t *m = &g_eom_modules[mi];
        uint8_t chunk[4096];
        for (uint64_t a = m->base; a < m->base + m->size && found < 6; a += sizeof(chunk)) {
          size_t wantn = m->base + m->size - a < sizeof(chunk) ? (size_t)(m->base + m->size - a)
                                                               : sizeof(chunk);
          mach_vm_size_t got = 0;
          if (mach_vm_read_overwrite(mach_task_self(), a, wantn,
                                     (mach_vm_address_t)(uintptr_t)chunk, &got) != KERN_SUCCESS ||
              got != wantn)
            continue;
          for (size_t o = 0; o + 8 <= wantn; o += 8) {
            uint64_t w;
            memcpy(&w, chunk + o, 8);
            if (w == want) {
              fprintf(stderr, "[STRLEN-SRC] slot=%s+%#llx\n", m->name,
                      (unsigned long long)(a + o - m->base));
              found++;
            }
          }
        }
      }
      if (!found)
        fprintf(stderr, "[STRLEN-SRC] nenhum slot com %#llx\n", (unsigned long long)want);
    }
  }
  uintptr_t module_off = 0;
  if (!lo || hi <= lo || far < lo || far >= hi)
    return 0;
  int64_t bias = guest_bias();
  if (bias <= 0 || far > UINT64_MAX - (uint64_t)bias)
    return 0;
  uint64_t fixed = far + (uint64_t)bias;
  uint64_t mapped_lo = lo + (uint64_t)bias;
  uint64_t mapped_hi = hi + (uint64_t)bias;
  if (fixed < mapped_lo || fixed >= mapped_hi)
    return 0;
  /* A sparse callback table may contain an isolated absolute function
   * pointer. Rebase only an instruction fetch from a guest call site. */
  if (pc == far && !(pc & 3) && (uc->uc_mcontext->__es.__esr >> 26) == 0x20 &&
      arch_is_exec_addr(pc) && eom_module_name(uc->uc_mcontext->__ss.__lr, &module_off) &&
      eom_module_name(fixed, &module_off)) {
    uc->uc_mcontext->__ss.__pc = fixed;
    return 1;
  }
  if (!eom_module_name((uintptr_t)pc, &module_off))
    return 0;
  static unsigned recoveries;
  if (recoveries >= 100000)
    return 0;
  /* Teto por PC: se o mesmo site volta a falhar muitas vezes, o reparo so
   * conserta o registrador e a origem e recarregada em seguida (loop). Conte
   * apenas repeticoes do mesmo endereco: um unico site pode carregar muitos
   * ponteiros absolutos diferentes durante a inicializacao do GCC. */
  static uint64_t last_fault_pc;
  static uint64_t last_fault_far;
  static unsigned pc_streak;
  const char *capenv = getenv("EOM_PC_STREAK_CAP");
  unsigned pc_cap = capenv ? (unsigned)strtoul(capenv, NULL, 10) : 256;
  if (pc == last_fault_pc && far == last_fault_far) {
    if (pc_cap && ++pc_streak > pc_cap)
      return 0;
  } else {
    last_fault_pc = pc;
    last_fault_far = far;
    pc_streak = 1;
  }
  uint32_t ins = 0;
  memcpy(&ins, (void *)(uintptr_t)pc, sizeof(ins));
  int is_memory = (ins & 0x3b000000u) == 0x39000000u || /* unsigned imm */
                  (ins & 0x3b200c00u) == 0x38000000u || /* unscaled imm */
                  (ins & 0x3b200c00u) == 0x38000400u || /* post-index */
                  (ins & 0x3b200c00u) == 0x38000c00u || /* pre-index */
                  (ins & 0x3b200c00u) == 0x38200800u || /* register offset */
                  (ins & 0x3a000000u) == 0x28000000u || /* pair */
                  (ins & 0x0f000000u) == 0x0c000000u;   /* SIMD structure */
  if (!is_memory)
    return 0;
  unsigned rn = (ins >> 5) & 31;
  uint64_t *regs = uc->uc_mcontext->__ss.__x;
  uint64_t raw_base = rn == 31 ? (uint64_t)uc->uc_mcontext->__ss.__sp : regs[rn];
  int64_t delta = (int64_t)far - (int64_t)raw_base;
  if (raw_base < lo || raw_base >= hi || delta < -0x1000 || delta > 0x1000)
    return 0;
  uint64_t fixed_base = raw_base + (uint64_t)bias;
  if (rn == 31) {
    uc->uc_mcontext->__ss.__sp = fixed_base;
  } else {
    regs[rn] = fixed_base;
    int source_slot_repaired = 0;
    /* If this pointer was just loaded from a writable guest global, repair
     * the source slot too. This prevents every later use of the same field
     * from re-entering the signal bridge. */
    for (int back = 1; back <= 16 && pc >= (uint64_t)(4 * back); back++) {
      uint32_t prev = 0;
      memcpy(&prev, (void *)(uintptr_t)(pc - 4 * back), sizeof(prev));
      if ((prev & 0xffc00000u) == 0xf9400000u && (prev & 31) == rn) {
        unsigned source_reg = (prev >> 5) & 31;
        if (source_reg != rn) {
          uint64_t source_base =
              source_reg == 31 ? (uint64_t)uc->uc_mcontext->__ss.__sp : regs[source_reg];
          uint64_t source_slot = source_base + (uint64_t)((prev >> 10) & 0xfff) * 8;
          /* Aceita qualquer regiao gravavel do convidado (heap incluso),
           * nao so modulos; a protecao e validada abaixo. */
          if (source_slot >= source_base && source_slot - source_base < 0x100000) {
            if (eom_repair_slot(source_slot, raw_base, fixed_base, 0)) {
              source_slot_repaired = 1;
              g_eom_slot_repairs++;
              if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[RECOVER-SLOT] %#llx %#llx->%#llx\n",
                        (unsigned long long)source_slot, (unsigned long long)raw_base,
                        (unsigned long long)fixed_base);
            }
          }
        }
        break;
      }
    }
    /* Corrige os slots read-only de .rodata que guardam o mesmo ponteiro
     * sem bias. O valor chegou aqui porque o convidado o desreferenciou
     * como ponteiro, entao todas as copias estaticas dele sao candidatas
     * legitimas (tabelas repetem o mesmo ponteiro para varias entradas). */
    if (getenv("EOM_DEBUG_REPAIR")) {
      static int cnt_dbg;
      if (cnt_dbg < 5 && raw_base >= 0x2000000 && raw_base < 0x2200000) {
        size_t mm = 0;
        for (size_t q = 0; q < g_ro_ptr_count; q++)
          if (g_ro_ptrs[q].value == raw_base)
            mm++;
        fprintf(stderr, "[RO-COUNT] raw=%#llx matches=%zu n=%zu\n", (unsigned long long)raw_base,
                mm, g_ro_ptr_count);
        cnt_dbg++;
      }
    }
    for (size_t ri = 0; !source_slot_repaired && ri < g_ro_ptr_count; ri++) {
      if (g_ro_ptrs[ri].value != raw_base)
        continue;
      if (eom_repair_slot(g_ro_ptrs[ri].slot, raw_base, fixed_base, 1)) {
        g_ro_ptrs[ri].value = fixed_base;
        g_eom_ro_repairs++;
      }
    }
    /* Keep exact aliases and a nearby loop bound in the same address
     * domain. Fixing only the post-index base makes string loops run past
     * their end pointer. Avoid rewriting unrelated nearby scalar registers. */
    for (unsigned i = 0; i < 29; i++) {
      if (i == rn || regs[i] != raw_base)
        continue;
      regs[i] += (uint64_t)bias;
    }
    unsigned end_reg = 31;
    for (unsigned k = 1; k <= 8; k++) {
      uint32_t next = 0;
      memcpy(&next, (void *)(uintptr_t)(pc + (uintptr_t)k * 4), sizeof(next));
      int cmp64 = (next & 0xffe0fc1fu) == 0xeb00001fu;
      int cmp32 = (next & 0x7fe0fc1fu) == 0x6b00001fu;
      if ((cmp64 || cmp32) && ((next >> 5) & 31) == rn) {
        end_reg = (next >> 16) & 31;
        break;
      }
    }
    if (end_reg < 29 && end_reg != rn && !getenv("EOM_NO_PTR_BOUND_FIXUP")) {
      uint64_t value = regs[end_reg];
      uint64_t distance = value > raw_base ? value - raw_base : raw_base - value;
      if (value >= lo && value < hi && distance <= 0x1000 && value <= UINT64_MAX - (uint64_t)bias)
        regs[end_reg] = value + (uint64_t)bias;
    }
  }
  recoveries++;
  if (getenv("ELFONMAC_DEBUG")) {
    char b[192], *p = b;
    memcpy(p, "[RECOVER-PTR] base=", 19);
    p += 19;
    p = eom_hex(p, raw_base);
    memcpy(p, " -> ", 4);
    p += 4;
    p = eom_hex(p, fixed_base);
    memcpy(p, " far=", 5);
    p += 5;
    p = eom_hex(p, far);
    memcpy(p, " pc=", 4);
    p += 4;
    p = eom_hex(p, pc);
    *p++ = '\n';
    (void)write(STDERR_FILENO, b, (size_t)(p - b));
  }
  return 1;
#else
  (void)sig;
  (void)info;
  (void)uc;
#endif
  return 0;
}

/* A call through x18 whose live value was replaced by the platform value on
 * an exception return lands on a NULL/low address. The shadow slot keeps the
 * guest value: retry the call there (the callee returns to LR, which the
 * original branch already set). Only applies when the target is a mapped
 * module, so a deliberate NULL call is not redirected to junk. */
static int valid_uctx(ucontext_t *uc);
static int eom_recover_x18_branch(int sig, siginfo_t *info, ucontext_t *uc) {
#if defined(__aarch64__) || defined(__arm64__)
  if ((sig != SIGSEGV && sig != SIGBUS) || !info || !valid_uctx(uc) ||
      getenv("EOM_NO_X18_RECOVER"))
    return 0;
  uintptr_t pc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
  uintptr_t far = (uintptr_t)info->si_addr;
  if (pc >= 0x10000 || far != pc)
    return 0;
  extern uintptr_t eom_shadow_x18(void);
  extern uintptr_t eom_x18_stub(uintptr_t, uint64_t);
  uintptr_t target = eom_shadow_x18();
  uintptr_t off = 0;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[RECOVER-X18] try pc=%#llx far=%#llx slot=%#llx mod=%s\n",
            (unsigned long long)pc, (unsigned long long)far, (unsigned long long)target,
            target >= 0x10000 && eom_module_name(target, &off) ? "yes" : "no");
  if (target < 0x10000 || !eom_module_name(target, &off))
    return 0;
  uintptr_t stub = eom_x18_stub(target, target);
  if (!stub)
    return 0;
  uc->uc_mcontext->__ss.__pc = stub;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[RECOVER-X18] pc=%#llx target=%#llx (%s+%#llx) stub=%#llx\n",
            (unsigned long long)pc, (unsigned long long)target,
            eom_module_name(target, &off), (unsigned long long)off, (unsigned long long)stub);
  return 1;
#else
  (void)sig;
  (void)info;
  (void)uc;
  return 0;
#endif
}

#if defined(__aarch64__) || defined(__arm64__)
/* Layout ABI do ucontext_t do Linux AArch64 (musl/glibc): campos do
 * sigcontext expostos ao handler do convidado. O handler pode alterar
 * registradores/pc/sp; aplicamos as alteracoes no retorno, como o
 * sigreturn do Linux faria. */
struct eom_linux_sigcontext {
  uint64_t fault_address;
  uint64_t regs[31];
  uint64_t sp;
  uint64_t pc;
  uint64_t pstate;
  uint8_t __reserved[4096] __attribute__((aligned(16)));
};
typedef struct {
  uint64_t uc_flags;
  uint64_t uc_link;
  struct {
    uint64_t ss_sp;
    int32_t ss_flags;
    int32_t __pad;
    uint64_t ss_size;
  } uc_stack;
  uint64_t uc_sigmask[16];
  struct eom_linux_sigcontext uc_mcontext;
} eom_linux_ucontext_t;

static int valid_uctx(ucontext_t *uc) {
  return uc && (uintptr_t)uc >= 0x10000 && uc->uc_mcontext && (uintptr_t)uc->uc_mcontext >= 0x10000;
}

static void eom_guest_altstack_view(void **sp, size_t *size, int *flags);

static void eom_fill_linux_ucontext(eom_linux_ucontext_t *lu, ucontext_t *uc, siginfo_t *info) {
  memset(lu, 0, sizeof(*lu));
  if (!valid_uctx(uc))
    return;
  struct eom_linux_sigcontext *mc = &lu->uc_mcontext;
  mc->fault_address = info ? (uint64_t)(uintptr_t)info->si_addr : 0;
  for (int i = 0; i < 29; i++)
    mc->regs[i] = uc->uc_mcontext->__ss.__x[i];
  mc->regs[29] = uc->uc_mcontext->__ss.__fp;
  mc->regs[30] = uc->uc_mcontext->__ss.__lr;
  mc->sp = uc->uc_mcontext->__ss.__sp;
  mc->pc = uc->uc_mcontext->__ss.__pc;
  mc->pstate = uc->uc_mcontext->__ss.__cpsr;
  /* Linux saves the task's altstack in every RT frame (__save_altstack);
   * handlers such as FEX's recover their thread object from ss_sp. */
  {
    void *sp;
    size_t size;
    int flags;
    eom_guest_altstack_view(&sp, &size, &flags);
    lu->uc_stack.ss_sp = (uint64_t)(uintptr_t)sp;
    lu->uc_stack.ss_size = (uint64_t)size;
    lu->uc_stack.ss_flags = flags;
  }
}

static void eom_apply_linux_ucontext(eom_linux_ucontext_t *lu, ucontext_t *uc) {
  if (!valid_uctx(uc))
    return;
  struct eom_linux_sigcontext *mc = &lu->uc_mcontext;
  for (int i = 0; i < 29; i++)
    uc->uc_mcontext->__ss.__x[i] = mc->regs[i];
  uc->uc_mcontext->__ss.__fp = mc->regs[29];
  uc->uc_mcontext->__ss.__lr = mc->regs[30];
  uc->uc_mcontext->__ss.__sp = mc->sp;
  uc->uc_mcontext->__ss.__pc = mc->pc;
  uc->uc_mcontext->__ss.__cpsr = (uint32_t)mc->pstate;
}

extern uintptr_t eom_resume_stub(uintptr_t pc, uint64_t x10);
extern void eom_guest_sigresume(const uint64_t *state, uintptr_t stub) __attribute__((noreturn));

/* Resume the saved guest context directly instead of returning to Darwin's
 * sigtramp. The kernel may reuse the signal frame while the bridged handler
 * runs, and then __sigreturn restores the wrong context or fails. Returns 0
 * when no resume stub can be placed (the caller then keeps the old path). */
static int eom_guest_resume_ctx(const eom_linux_ucontext_t *lu, int force_x16) {
  const struct eom_linux_sigcontext *mc = &lu->uc_mcontext;
  if (!mc->pc || (mc->pc & 3))
    return 0;
  uintptr_t stub = eom_resume_stub((uintptr_t)mc->pc, mc->regs[10]);
  int clobber_x16 = force_x16 || getenv("EOM_RESUME_CLOBBER_X16") != NULL;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[BRIDGE] resume_ctx pc=%#llx sp=%#llx stub=%p\n", (unsigned long long)mc->pc,
            (unsigned long long)mc->sp, (void *)stub);
  if (!stub && !clobber_x16)
    return 0;
  uint64_t state[34];
  for (int i = 0; i < 31; i++)
    state[i] = mc->regs[i];
  state[31] = mc->sp;
  state[32] = mc->pc;
  state[33] = mc->pstate;
  /* We leave the kernel's handler state without __sigreturn: clear the
   * altstack SS_ONSTACK flag it would have cleared. */
  stack_t sa;
  if (sigaltstack(NULL, &sa) == 0 && (sa.ss_flags & 1)) {
    stack_t clear = {sa.ss_sp, sa.ss_size, 0};
    sigaltstack(&clear, NULL);
  }
  if (stub)
    eom_guest_sigresume(state, stub);
  else {
    extern void eom_guest_sigresume_x16(const uint64_t *, uintptr_t) __attribute__((noreturn));
    eom_guest_sigresume_x16(state, (uintptr_t)mc->pc);
  }
}
/* FPSIMD record in the ucontext reserved area (Linux ARM64 ABI):
 * {magic, size, fpsr, fpcr, vregs[32]}, terminated by {0, 0}. */
#define EOM_FPSIMD_MAGIC 0x46508001u
#define EOM_FPSIMD_SIZE 528u
static void eom_fpsimd_fill(eom_linux_ucontext_t *lu, ucontext_t *uc) {
  uint8_t *r = lu->uc_mcontext.__reserved;
  uint32_t magic = EOM_FPSIMD_MAGIC, size = EOM_FPSIMD_SIZE, fpsr = 0, fpcr = 0;
  /* The Darwin ucontext holds the interrupted NEON state; C code in this
   * bridge may already have clobbered the live q registers. */
  if (valid_uctx(uc)) {
    fpsr = uc->uc_mcontext->__ns.__fpsr;
    fpcr = uc->uc_mcontext->__ns.__fpcr;
  }
  memcpy(r, &magic, 4);
  memcpy(r + 4, &size, 4);
  memcpy(r + 8, &fpsr, 4);
  memcpy(r + 12, &fpcr, 4);
  if (valid_uctx(uc))
    memcpy(r + 16, uc->uc_mcontext->__ns.__v, 32 * 16);
  memset(r + EOM_FPSIMD_SIZE, 0, 8);
}
/* Copy a handler's edits back; returns the fpsr/fpcr it asked for. */
static void eom_fpsimd_apply(const eom_linux_ucontext_t *lu, ucontext_t *uc,
                             uint64_t fpbuf[64], uint32_t *fpcr, uint32_t *fpsr) {
  const uint8_t *r = lu->uc_mcontext.__reserved;
  uint32_t magic = 0, size = 0;
  memcpy(&magic, r, 4);
  memcpy(&size, r + 4, 4);
  if (magic != EOM_FPSIMD_MAGIC || size != EOM_FPSIMD_SIZE)
    return;
  memcpy(fpcr, r + 12, 4);
  memcpy(fpsr, r + 8, 4);
  memcpy(fpbuf, r + 16, 32 * 16);
  /* Returning through the host sigtramp restores the kernel's frame, so the
   * handler's edits must also land in the Darwin ucontext. */
  if (valid_uctx(uc)) {
    memcpy(uc->uc_mcontext->__ns.__v, r + 16, 32 * 16);
    memcpy(&uc->uc_mcontext->__ns.__fpcr, r + 12, 4);
    memcpy(&uc->uc_mcontext->__ns.__fpsr, r + 8, 4);
  }
}
#elif defined(__x86_64__)
/* Layout ABI do ucontext_t do Linux x86-64 (sigcontext do kernel). */
struct eom_linux_sigcontext_x86 {
  uint64_t gregs[23];
  void *fpregs;
  uint64_t __reserved1[8];
};
typedef struct {
  uint64_t uc_flags;
  uint64_t uc_link;
  struct {
    uint64_t ss_sp;
    int32_t ss_flags;
    int32_t __pad;
    uint64_t ss_size;
  } uc_stack;
  struct eom_linux_sigcontext_x86 uc_mcontext;
  uint64_t uc_sigmask[16];
  /* Linux __fpregs_mem: the fxsave image the handler can read and modify. */
  uint8_t fpstate[512] __attribute__((aligned(16)));
} eom_linux_ucontext_t;

/* fxsave layout offsets */
enum {
  EOM_FP_FCW = 0,
  EOM_FP_FSW = 2,
  EOM_FP_FTW = 4,
  EOM_FP_MXCSR = 24,
  EOM_FP_MXCSR_MASK = 28,
  EOM_FP_ST0 = 32,
  EOM_FP_XMM0 = 160
};

/* Indices em gregs, iguais aos REG_* do kernel Linux x86-64. */
enum {
  EOM_X86_R8 = 0,
  EOM_X86_RDI = 8,
  EOM_X86_RSI = 9,
  EOM_X86_RBP = 10,
  EOM_X86_RBX = 11,
  EOM_X86_RDX = 12,
  EOM_X86_RAX = 13,
  EOM_X86_RCX = 14,
  EOM_X86_RSP = 15,
  EOM_X86_RIP = 16,
  EOM_X86_EFL = 17,
  EOM_X86_CSGSFS = 18,
  EOM_X86_ERR = 19,
  EOM_X86_TRAPNO = 20,
  EOM_X86_OLDMASK = 21,
  EOM_X86_CR2 = 22
};

static int valid_uctx(ucontext_t *uc) {
  return uc && (uintptr_t)uc >= 0x10000 && uc->uc_mcontext && (uintptr_t)uc->uc_mcontext >= 0x10000;
}

static void eom_guest_altstack_view(void **sp, size_t *size, int *flags);
static void eom_fill_linux_ucontext(eom_linux_ucontext_t *lu, ucontext_t *uc, siginfo_t *info) {
  memset(lu, 0, sizeof(*lu));
  if (!valid_uctx(uc))
    return;
  const struct __darwin_x86_thread_state64 *ss = &uc->uc_mcontext->__ss;
  uint64_t *g = lu->uc_mcontext.gregs;
  g[0] = ss->__r8;
  g[1] = ss->__r9;
  g[2] = ss->__r10;
  g[3] = ss->__r11;
  g[4] = ss->__r12;
  g[5] = ss->__r13;
  g[6] = ss->__r14;
  g[7] = ss->__r15;
  g[EOM_X86_RDI] = ss->__rdi;
  g[EOM_X86_RSI] = ss->__rsi;
  g[EOM_X86_RBP] = ss->__rbp;
  g[EOM_X86_RBX] = ss->__rbx;
  g[EOM_X86_RDX] = ss->__rdx;
  g[EOM_X86_RAX] = ss->__rax;
  g[EOM_X86_RCX] = ss->__rcx;
  g[EOM_X86_RSP] = ss->__rsp;
  g[EOM_X86_RIP] = ss->__rip;
  g[EOM_X86_EFL] = ss->__rflags;
  g[EOM_X86_CSGSFS] = (uint64_t)(uint16_t)ss->__cs | ((uint64_t)(uint16_t)ss->__gs << 16) |
                      ((uint64_t)(uint16_t)ss->__fs << 32);
  g[EOM_X86_CR2] = info ? (uint64_t)(uintptr_t)info->si_addr : 0;
  {
    void *sp;
    size_t size;
    int flags;
    eom_guest_altstack_view(&sp, &size, &flags);
    lu->uc_stack.ss_sp = (uint64_t)(uintptr_t)sp;
    lu->uc_stack.ss_size = (uint64_t)size;
    lu->uc_stack.ss_flags = flags;
  }
  /* Expose the FP/SIMD state in the Linux fxsave layout so a handler can
   * inspect and modify it. */
  const struct __darwin_x86_float_state64 *fs = &uc->uc_mcontext->__fs;
  uint8_t *fp = lu->fpstate;
  lu->uc_mcontext.fpregs = fp;
  memcpy(fp + EOM_FP_FCW, &fs->__fpu_fcw, 2);
  memcpy(fp + EOM_FP_FSW, &fs->__fpu_fsw, 2);
  fp[EOM_FP_FTW] = fs->__fpu_ftw;
  memcpy(fp + EOM_FP_MXCSR, &fs->__fpu_mxcsr, 4);
  memcpy(fp + EOM_FP_MXCSR_MASK, &fs->__fpu_mxcsrmask, 4);
  const struct __darwin_mmst_reg *st[8] = {&fs->__fpu_stmm0, &fs->__fpu_stmm1, &fs->__fpu_stmm2, &fs->__fpu_stmm3, &fs->__fpu_stmm4, &fs->__fpu_stmm5, &fs->__fpu_stmm6, &fs->__fpu_stmm7};
  const struct __darwin_xmm_reg *xm[16] = {&fs->__fpu_xmm0, &fs->__fpu_xmm1, &fs->__fpu_xmm2, &fs->__fpu_xmm3, &fs->__fpu_xmm4, &fs->__fpu_xmm5, &fs->__fpu_xmm6, &fs->__fpu_xmm7, &fs->__fpu_xmm8, &fs->__fpu_xmm9, &fs->__fpu_xmm10, &fs->__fpu_xmm11, &fs->__fpu_xmm12, &fs->__fpu_xmm13, &fs->__fpu_xmm14, &fs->__fpu_xmm15};
  for (int i = 0; i < 8; i++)
    memcpy(fp + EOM_FP_ST0 + 16 * i, st[i]->__mmst_reg, 10);
  for (int i = 0; i < 16; i++)
    memcpy(fp + EOM_FP_XMM0 + 16 * i, xm[i]->__xmm_reg, 16);
}

static void eom_apply_linux_ucontext(eom_linux_ucontext_t *lu, ucontext_t *uc) {
  if (!valid_uctx(uc))
    return;
  struct __darwin_x86_thread_state64 *ss = &uc->uc_mcontext->__ss;
  const uint64_t *g = lu->uc_mcontext.gregs;
  ss->__r8 = g[0];
  ss->__r9 = g[1];
  ss->__r10 = g[2];
  ss->__r11 = g[3];
  ss->__r12 = g[4];
  ss->__r13 = g[5];
  ss->__r14 = g[6];
  ss->__r15 = g[7];
  ss->__rdi = g[EOM_X86_RDI];
  ss->__rsi = g[EOM_X86_RSI];
  ss->__rbp = g[EOM_X86_RBP];
  ss->__rbx = g[EOM_X86_RBX];
  ss->__rdx = g[EOM_X86_RDX];
  ss->__rax = g[EOM_X86_RAX];
  ss->__rcx = g[EOM_X86_RCX];
  ss->__rsp = g[EOM_X86_RSP];
  ss->__rip = g[EOM_X86_RIP];
  ss->__rflags = g[EOM_X86_EFL];
  /* A handler may have edited fpregs; the host sigreturn restores from the
   * Darwin float state, so copy the (possibly changed) image back. */
  if (lu->uc_mcontext.fpregs) {
    const uint8_t *fp = lu->fpstate;
    struct __darwin_x86_float_state64 *fs = &uc->uc_mcontext->__fs;
    memcpy(&fs->__fpu_fcw, fp + EOM_FP_FCW, 2);
    memcpy(&fs->__fpu_fsw, fp + EOM_FP_FSW, 2);
    fs->__fpu_ftw = fp[EOM_FP_FTW];
    memcpy(&fs->__fpu_mxcsr, fp + EOM_FP_MXCSR, 4);
    memcpy(&fs->__fpu_mxcsrmask, fp + EOM_FP_MXCSR_MASK, 4);
    struct __darwin_mmst_reg *st[8] = {&fs->__fpu_stmm0, &fs->__fpu_stmm1, &fs->__fpu_stmm2, &fs->__fpu_stmm3, &fs->__fpu_stmm4, &fs->__fpu_stmm5, &fs->__fpu_stmm6, &fs->__fpu_stmm7};
    struct __darwin_xmm_reg *xm[16] = {&fs->__fpu_xmm0, &fs->__fpu_xmm1, &fs->__fpu_xmm2, &fs->__fpu_xmm3, &fs->__fpu_xmm4, &fs->__fpu_xmm5, &fs->__fpu_xmm6, &fs->__fpu_xmm7, &fs->__fpu_xmm8, &fs->__fpu_xmm9, &fs->__fpu_xmm10, &fs->__fpu_xmm11, &fs->__fpu_xmm12, &fs->__fpu_xmm13, &fs->__fpu_xmm14, &fs->__fpu_xmm15};
    for (int i = 0; i < 8; i++)
      memcpy(st[i]->__mmst_reg, fp + EOM_FP_ST0 + 16 * i, 10);
    for (int i = 0; i < 16; i++)
      memcpy(xm[i]->__xmm_reg, fp + EOM_FP_XMM0 + 16 * i, 16);
  }
}
#endif

/* Keep nested trampoline save frames away from the interrupted hook's C
 * locals: the save-frame cursor and the C stack share the per-thread JIT
 * slice. A bridged handler that makes syscalls would otherwise allocate a
 * nested frame right on top of the interrupted hook's variables. */
struct bridge_scope {
  int *depth;
  void *previous_lu;
  uintptr_t *jit_cursor;
  uintptr_t old_cursor;
};
static void bridge_scope_restore(struct bridge_scope *scope) {
#if defined(__aarch64__) || defined(__arm64__)
  extern uintptr_t *eom_jit_existing_cursor(void);
  /* If the first hook in the thread occurred in this handler, its newly
   * created slice must return to an empty state as well. */
  uintptr_t *cursor = scope->jit_cursor ? scope->jit_cursor : eom_jit_existing_cursor();
  if (cursor && !(scope->jit_cursor && g_sigret_cursor_keep))
    *cursor = scope->jit_cursor ? scope->old_cursor : (uintptr_t)cursor;
  /* An explicit rt_sigreturn can resume at an edited PC: the guest then
   * keeps running on this slice, so the reserved cursor must stay below
   * its live C frames. Nested trampolines restore the reservation on exit. */
  g_sigret_cursor_keep = 0;
#endif
  g_bridge_lu_cur = scope->previous_lu;
  --*scope->depth;
}
static int g_sig_debug;
static void jit_reserve_below_sp(uintptr_t isp, struct bridge_scope *scope) {
#if defined(__aarch64__) || defined(__arm64__)
  extern uintptr_t *eom_jit_existing_cursor(void);
  uintptr_t *cursor = eom_jit_existing_cursor();
  if (!cursor)
    return;
  uintptr_t old = *cursor;
  scope->jit_cursor = cursor;
  scope->old_cursor = old;
  uintptr_t top = (uintptr_t)cursor + 16;
  if (isp < 0x10000 || isp >= top || top - isp > (1ULL << 20))
    return; /* no host-stack reservation needed */
  uintptr_t want = (isp - 0x8000) & ~(uintptr_t)0xf;
  if (old > want)
    *cursor = want;
  if (g_sig_debug)
    fprintf(stderr, "[BRIDGE] reserve cursor %#llx -> %#llx (isp=%#llx)\n", (unsigned long long)old,
            (unsigned long long)*cursor, (unsigned long long)isp);
#else
  /* x86-64 has no JIT-slice cursor; nested handler hooks are separated by
   * elfonmac_enter_hook_scope() instead. */
  (void)isp;
  (void)scope;
#endif
}

static void rseq_abort_pc(void *uctx);
/* Ultimo sinal entregue ao convidado, no layout de siginfo do Linux. */
static unsigned char g_last_siginfo[128];
static int g_last_sig_valid;
/* getenv() is not async-signal-safe: a signal delivered while the
 * interrupted thread holds libc's environment lock aborts the process
 * (seen as a recursive os_unfair_lock abort). Cache the debug switches
 * before the bridge handler can run; refreshed when it is installed. */
static int g_sig_debug_x18;
static int g_sig_debug_sig;
static int g_sig_debug_abort;
static int g_trace_unhandled;
static int g_sig_guard_uctx;
static int g_sig_skip_handler;
static const char *g_sig_hw_watch_tpoff;

static void sig_bridge_cache_env(void) {
  g_sig_debug = getenv("ELFONMAC_DEBUG") != NULL;
  g_sig_debug_x18 = getenv("EOM_DEBUG_X18") != NULL;
  g_sig_debug_sig = getenv("EOM_DEBUG_SIG") != NULL;
  g_sig_debug_abort = getenv("EOM_DEBUG_ABORT") != NULL;
  g_trace_unhandled = getenv("EOM_TRACE_UNHANDLED") != NULL;
  g_sig_guard_uctx = getenv("EOM_GUARD_UCTX") != NULL;
  g_sig_skip_handler = getenv("EOM_SKIP_HANDLER") != NULL;
  g_sig_hw_watch_tpoff = getenv("EOM_HW_WATCH_TPOFF");
}

void eom_sig_bridge(int sig, siginfo_t *info, void *uctx) {
  static __thread int bridge_depth;
  static __thread uintptr_t bridge_uctx[8];
  uint64_t interrupted_pc = 0;
  if (sig <= 0 || sig > 64)
    return;
  /* Four private Linux contexts are available. Never wrap into an
   * active frame, even when a synchronous fault interrupts a handler. */
  if (bridge_depth >= 4)
    _exit(128 + sig);
  /* A guest handler that returns without fixing the fault resumes at the
   * same instruction and faults again: a livelock that hangs the process
   * and leaves zombie children. Give up after enough repeats at one PC. */
  if (sig == SIGBUS || sig == SIGSEGV || sig == SIGILL || sig == SIGFPE) {
    static __thread uintptr_t last_pc;
    static __thread unsigned repeat;
    uintptr_t pc = 0;
    if (uctx) {
#if defined(__aarch64__) || defined(__arm64__)
      pc = ((ucontext_t *)uctx)->uc_mcontext->__ss.__pc;
#else
      pc = ((ucontext_t *)uctx)->uc_mcontext->__ss.__rip;
#endif
    }
    if (pc && pc == last_pc) {
      if (++repeat >= 10000) {
        fprintf(stderr, "[SIGLOOP] sig=%d pc=%#lx repeats=%u: abortando\n", sig,
                (unsigned long)pc, repeat);
        _exit(128 + sig);
      }
    } else {
      last_pc = pc;
      repeat = 1;
    }
  }
#if defined(__aarch64__) || defined(__arm64__)
  /* Diagnostic brk from EOM_PATCH_FDCHECK: the dump is done, resume so the
   * restored original call runs and crashes as usual. */
  if (sig == SIGTRAP && eom_fdcheck_scan(uctx))
    return;
  /* The handler's own x18 trampolines update the per-thread shadow, but a
   * signal restores the interrupted registers: put the slot back on resume. */
  extern uintptr_t eom_shadow_x18(void);
  extern void eom_shadow_x18_set(uintptr_t);
  uintptr_t saved_x18 = eom_shadow_x18();
  /* ElfOnMac's BRK trap sites (svc sites out of branch range) are emulated
   * here, before the guest handler: a guest SIGTRAP handler must never see
   * them, or it treats an emulated syscall as a crash and the brk is
   * re-executed when the handler returns. */
  {
    extern int eom_arm64_tp_trap(uint64_t, void *);
    ucontext_t *uc = uctx;
    if (sig == SIGTRAP && valid_uctx(uc) &&
        eom_arm64_tp_trap(uc->uc_mcontext->__ss.__pc, uc))
      return;
  }
#endif
  if (g_sig_debug) {
    stack_t sa;
    sigaltstack(NULL, &sa);
    if (g_sem_field_addr)
      fprintf(stderr, "[BRIDGE] sem field %#llx = %#llx (cached)\n",
              (unsigned long long)g_sem_field_addr, (unsigned long long)g_sem_field_val);
    {
      /* Track the word at TP-0x4b8: log every change with the signal
       * context that observed it. */
      extern uintptr_t eom_shadow_tp(uint64_t *);
      static __thread uint32_t last_word;
      uintptr_t tpv = eom_shadow_tp(NULL);
      /* Only probe on the outermost bridge: a fault here must not recurse
       * into another probe of the same address. */
      if (bridge_depth == 0 && tpv > 0x10000) {
        uint32_t word = *(volatile uint32_t *)(tpv - 0x4b8);
        if (word != last_word) {
          fprintf(stderr, "[TPWORD] %#x -> %#x sig=%d intpc=%#llx depth=%d\n", last_word, word, sig,
#if defined(__aarch64__) || defined(__arm64__)
                  (unsigned long long)((ucontext_t *)uctx)->uc_mcontext->__ss.__pc,
#else
                  (unsigned long long)((ucontext_t *)uctx)->uc_mcontext->__ss.__rip,
#endif
                  bridge_depth);
          last_word = word;
        }
      }
    }
    uintptr_t cursp = 0;
    EOM_READ_SP(cursp);
    fprintf(stderr,
            "[BRIDGE] enter sig=%d uctx=%p mc=%p depth=%d altsp=%p altfl=%x"
            " outer=%p sp=%#llx intsp=%#llx\n",
            sig, uctx, uctx ? (void *)((ucontext_t *)uctx)->uc_mcontext : NULL, bridge_depth,
            sa.ss_sp, sa.ss_flags, bridge_depth ? (void *)bridge_uctx[0] : NULL,
            (unsigned long long)cursp,
#if defined(__aarch64__) || defined(__arm64__)
            uctx ? (unsigned long long)((ucontext_t *)uctx)->uc_mcontext->__ss.__sp : 0ULL);
#else
            uctx ? (unsigned long long)((ucontext_t *)uctx)->uc_mcontext->__ss.__rsp : 0ULL);
#endif
  }
  if (bridge_depth < 8)
    bridge_uctx[bridge_depth] = (uintptr_t)uctx;
  if (g_guard_active && info && (uintptr_t)info->si_addr >= g_guard_page &&
      (uintptr_t)info->si_addr < g_guard_page + 0x8000) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    ucontext_t *guc = (ucontext_t *)uctx;
#if defined(__aarch64__) || defined(__arm64__)
    uintptr_t gpc = guc ? (uintptr_t)guc->uc_mcontext->__ss.__pc : 0;
#else
    uintptr_t gpc = guc ? (uintptr_t)guc->uc_mcontext->__ss.__rip : 0;
#endif
    uintptr_t goff = 0;
    const char *gmod = gpc ? eom_module_name(gpc, &goff) : NULL;
    fprintf(stderr, "[GUARD] writer pc=%#llx at=%s+%#llx far=%#llx off_page=%#llx\n",
            (unsigned long long)gpc, gmod ? gmod : "?", (unsigned long long)goff,
            (unsigned long long)(uintptr_t)info->si_addr,
            (unsigned long long)((uintptr_t)info->si_addr - g_guard_page));
    mprotect((void *)g_guard_page, (size_t)sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE);
    g_guard_active = 0;
    return;
  }
  {
    extern int g_hw_watch_active;
    extern uintptr_t eom_shadow_tp(uint64_t *);
  }
  {
    extern __thread int g_hw_watch_on;
    extern __thread uintptr_t g_hw_watch_at;
    extern uintptr_t eom_shadow_tp(uint64_t *);
    const char *wo = g_sig_hw_watch_tpoff;
    if (wo && !g_hw_watch_on) {
      uintptr_t addr = eom_shadow_tp(NULL) + (uintptr_t)(intptr_t)strtoll(wo, NULL, 0);
      if (eom_hw_watch(addr) == 0) {
        g_hw_watch_on = 1;
        g_hw_watch_at = addr;
      }
    }
  }
  bridge_depth++;
  struct bridge_scope scope __attribute__((cleanup(bridge_scope_restore))) = {
      .depth = &bridge_depth, .previous_lu = g_bridge_lu_cur};
  /* A corrupt signal frame cannot be interpreted as a ucontext: bail out
   * instead of faulting again inside the bridge. */
  if (!valid_uctx((ucontext_t *)uctx))
    _exit(128 + sig);
#if defined(__aarch64__) || defined(__arm64__)
  /* Snapshot the interrupted cursor before any successful early return.
   * Otherwise cleanup can mistake an already active stack for a newly
   * created one and reset its cursor over a live trampoline frame. */
  jit_reserve_below_sp((uintptr_t)((ucontext_t *)uctx)->uc_mcontext->__ss.__sp, &scope);
  if (eom_guest_jit_write_fault(sig, info, uctx)) {
    eom_resume_guest(uctx);
    return;
  }
  eom_note_fault((uint64_t)((ucontext_t *)uctx)->uc_mcontext->__ss.__pc);
#else
  eom_note_fault((uint64_t)((ucontext_t *)uctx)->uc_mcontext->__ss.__rip);
  jit_reserve_below_sp((uintptr_t)((ucontext_t *)uctx)->uc_mcontext->__ss.__rsp, &scope);
#endif
  /* rseq: sinal entregue dentro de uma secao critica desvia para abort_ip. */
  rseq_abort_pc(uctx);
  /* sig chega na numeracao do macOS; o slot e indexado pela do Linux e o
   * handler do convidado espera receber o numero Linux. */
  int lsig = mac_to_lin_sig(sig);
  /* Darwin arm64 reports permission faults as SIGBUS/BUS_ADRALN, while
   * Linux reports them as SIGSEGV/SEGV_ACCERR. Guests with Linux fault
   * handling (FEX's interrupt fault page, stack guards) must see the Linux
   * numbering, or they treat the fault as an unaligned access and loop. */
  int segv_from_bus = 0;
  if (sig == SIGBUS && info) {
    uintptr_t rlo = 0, rhi = 0;
    int rprot = 0, rsh = 0, ran = 0;
    if (eom_vm_query_try(info->si_addr, &rlo, &rhi, &rprot, &rsh, &ran) &&
        rprot == PROT_NONE) {
      lsig = SIGSEGV;
      segv_from_bus = 1;
    }
  }
  static __thread eom_rt_sig_t tls_rt_deliver;
  int rt_delivering = 0;
  if (sig == EOM_RT_MUX_SIG) {
    if (getenv("EOM_FUTEX_DEBUG"))
      fprintf(stderr, "[RTMUX t=%.3f] enter tid=%d blocked=%#llx pending=%#llx\n", eom_rt_t(),
              g_guest_tid, (unsigned long long)tls_guest_sig_blocked,
              (unsigned long long)rt_pending_mask_for(g_guest_tid));
    if (!rt_take(~tls_guest_sig_blocked, &tls_rt_deliver)) {
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[RTMUX t=%.3f] pid=%d tid=%d nothing deliverable blocked=%#llx\n",
                eom_rt_t(), (int)getpid(), g_guest_tid,
                (unsigned long long)tls_guest_sig_blocked);
      /* A queued cancellation signal that cannot run its handler (SIGCANCEL
       * is masked after the first delivery) must still release an
       * interrupted futex: on Linux the syscall returns EINTR for the
       * delivery that masked it, and the guest then acts on the cancel flag.
       * Without this the waiter sleeps through the cancellation. */
      if (rt_pending_mask_for(g_guest_tid) & (UINT64_C(1) << (33 - 1)))
        eom_futex_interrupt();
      return; /* blocked or nothing queued: stays queued */
    }
    rt_delivering = 1;
    lsig = tls_rt_deliver.sig;
    if (getenv("EOM_FUTEX_DEBUG"))
      fprintf(stderr, "[RTMUX t=%.3f] pid=%d tid=%d deliver sig=%d\n", eom_rt_t(), (int)getpid(),
              g_guest_tid, lsig);
  }
#if defined(__aarch64__) || defined(__arm64__)
  if (g_sig_debug_abort &&
      (sig == SIGTRAP || sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGABRT)) {
    ucontext_t *uc = uctx;
    uintptr_t pc = uc->uc_mcontext->__ss.__pc, off = 0;
    const char *module = eom_module_name(pc, &off);
    uint32_t ins = 0;
    if (pc > 0x10000 && !(pc & 3))
      mach_vm_read_overwrite(mach_task_self(), pc, sizeof(ins),
                             (mach_vm_address_t)&ins, &(mach_vm_size_t){0});
    fprintf(stderr, "[ABORT] signal pid=%d host=%d guest=%d pc=%p %s+%#lx addr=%p "
            "esr=%#x ins=%08x x0=%#llx x1=%#llx x8=%#llx lr=%#llx sp=%#llx\n",
            getpid(), sig, lsig, (void *)pc, module ? module : "?",
            (unsigned long)off, info ? info->si_addr : NULL,
            uc->uc_mcontext->__es.__esr, ins,
            (unsigned long long)uc->uc_mcontext->__ss.__x[0],
            (unsigned long long)uc->uc_mcontext->__ss.__x[1],
            (unsigned long long)uc->uc_mcontext->__ss.__x[8],
            (unsigned long long)uc->uc_mcontext->__ss.__lr,
            (unsigned long long)uc->uc_mcontext->__ss.__sp);
    /* Name the caller: module-resolved return candidates on the stack,
     * read safely (a guard page below sp must not fault the handler). */
    {
      uint64_t words[256];
      mach_vm_size_t got = 0;
      if (mach_vm_read_overwrite(mach_task_self(), uc->uc_mcontext->__ss.__sp,
                                 sizeof(words), (mach_vm_address_t)words,
                                 &got) == KERN_SUCCESS) {
        fprintf(stderr, "[ABORT] stack returns:");
        for (size_t i = 0, shown = 0; i < got / sizeof(words[0]) && shown < 14; i++) {
          uintptr_t o = 0;
          const char *m = words[i] > 0x10000 ? eom_module_name(words[i] - 4, &o) : NULL;
          if (!m)
            continue;
          fprintf(stderr, " %s+%#lx", m, (unsigned long)o);
          shown++;
        }
        fprintf(stderr, "\n");
      }
    }
    /* Callee-saved registers and raw stack words: a fatal check usually
     * leaves the offending descriptor and owner pointer in them. */
    fprintf(stderr, "[ABORT] x2-x17:");
    for (int k = 2; k <= 17; k++)
      fprintf(stderr, " %#llx", (unsigned long long)uc->uc_mcontext->__ss.__x[k]);
    fprintf(stderr, "\n[ABORT] x19-x28:");
    for (int k = 19; k <= 28; k++)
      fprintf(stderr, " %#llx", (unsigned long long)uc->uc_mcontext->__ss.__x[k]);
    /* ScopedFD objects hold the descriptor as their first int: decode the
     * candidate owner pointers so the colliding fd is visible directly. */
    for (int k = 0; k <= 1; k++) {
      uint64_t q = uc->uc_mcontext->__ss.__x[k];
      uint32_t word[4] = {0};
      mach_vm_size_t got = 0;
      if (q > 0x10000 &&
          mach_vm_read_overwrite(mach_task_self(), q, sizeof(word), (mach_vm_address_t)word,
                                 &got) == KERN_SUCCESS && got == sizeof(word))
        fprintf(stderr, " [x%d->%d %d %d %d]", k, (int)word[0], (int)word[1], (int)word[2],
                (int)word[3]);
    }
    fprintf(stderr, "\n");
    if (info && info->si_addr) {
      /* Guest registry view of the fault address: a range the guest believes
       * it owns with no host mapping behind it points at VM bookkeeping. */
      uintptr_t rlo = 0, rhi = 0;
      int rprot = 0, rsh = 0, ran = 0;
      int reg = eom_vm_query(info->si_addr, &rlo, &rhi, &rprot, &rsh, &ran);
      fprintf(stderr, "[ABORT] addr %p registry=%d %#lx-%#lx prot=%d anon=%d\n",
              info->si_addr, reg, (unsigned long)rlo, (unsigned long)rhi, rprot, ran);
    }
    fprintf(stderr, "\n[ABORT] stack:");
    {
      uint64_t words[32];
      mach_vm_size_t got = 0;
      if (mach_vm_read_overwrite(mach_task_self(), uc->uc_mcontext->__ss.__sp,
                                 sizeof(words), (mach_vm_address_t)words,
                                 &got) == KERN_SUCCESS)
        for (size_t i = 0; i < got / sizeof(words[0]) && i < 32; i++)
          fprintf(stderr, " %llx", (unsigned long long)words[i]);
      fprintf(stderr, "\n");
    }
  }
#endif
  {
    memset(g_last_siginfo, 0, sizeof(g_last_siginfo));
    memcpy(g_last_siginfo, &lsig, 4);
    int code = info ? info->si_code : 0;
    if (segv_from_bus)
      code = 2; /* SEGV_ACCERR */
    memcpy(g_last_siginfo + 8, &code, 4);
    if (info && info->si_code > 0 && info->si_pid) {
      int cpid = (int)info->si_pid;
      memcpy(g_last_siginfo + 16, &cpid, 4);
    } else {
      int spid = getpid();
      memcpy(g_last_siginfo + 16, &spid, 4);
    }
    unsigned suid = eom_guest_uid();
    memcpy(g_last_siginfo + 20, &suid, 4);
    if (info &&
        (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE || sig == SIGTRAP)) {
      uint64_t fa = (uint64_t)(uintptr_t)info->si_addr;
      memcpy(g_last_siginfo + 16, &fa, 8);
    }
    if (info && sig == SIGCHLD)
      memcpy(g_last_siginfo + 24, &info->si_status, 4);
    if (rt_delivering) {
      memcpy(g_last_siginfo, &tls_rt_deliver.sig, 4);
      memcpy(g_last_siginfo + 8, &tls_rt_deliver.code, 4);
      memcpy(g_last_siginfo + 16, &tls_rt_deliver.pid, 4);
      memcpy(g_last_siginfo + 20, &tls_rt_deliver.uid, 4);
      memcpy(g_last_siginfo + 24, &tls_rt_deliver.value, 8);
    }
    g_last_sig_valid = 1;
  }
  if (lsig <= 0 || lsig >= 65)
    return;
  eom_sigslot_t s = g_sigslots[lsig];
#if defined(__aarch64__) || defined(__arm64__)
  if (g_sig_debug_x18) {
    static int seen;
    ucontext_t *uc = (ucontext_t *)uctx;
    if (seen++ < 12) {
      uintptr_t poff = 0, hoff = 0;
      const char *pm = eom_module_name(uc->uc_mcontext->__ss.__pc, &poff);
      const char *hm = eom_module_name((uintptr_t)s.handler, &hoff);
      uint32_t ins = 0;
      memcpy(&ins, (void *)(uintptr_t)uc->uc_mcontext->__ss.__pc, sizeof(ins));
      uintptr_t live_tp = 0;
      EOM_READ_TP(live_tp);
      uint64_t msr_lr = 0;
      extern uintptr_t eom_shadow_tp(uint64_t *);
      uintptr_t shadow_tp = eom_shadow_tp(&msr_lr);
      extern uintptr_t eom_shadow_x18(void);
      uintptr_t shadow_x18 = eom_shadow_x18();
      uintptr_t real_x18 = (uintptr_t)uc->uc_mcontext->__ss.__x[18];
      fprintf(stderr,
              "[X18-BRIDGE] lsig=%d pid=%d pc=%s+%#llx ins=%08x far=%#llx x18=%#llx "
              "shadow_x18=%#llx live_tp=%#llx shadow_tp=%#llx handler=%s+%#llx\n",
              lsig, (int)getpid(), pm ? pm : "?", (unsigned long long)poff, ins,
              (unsigned long long)(uintptr_t)(info ? info->si_addr : 0), (unsigned long long)real_x18,
              (unsigned long long)shadow_x18, (unsigned long long)live_tp,
              (unsigned long long)shadow_tp, hm ? hm : "?", (unsigned long long)hoff);
      /* Coherence invariant: the real x18 and its shadow must agree when
       * guest code is interrupted. Report the first violations with the
       * boundary that observed them. */
      /* Only guest interruptions are meaningful: while host code runs,
       * TPIDR_EL0 holds the host TP (small id) and x18 is not the guest's. */
      if (shadow_x18 != real_x18 && live_tp > 0x10000)
        fprintf(stderr, "[X18-CHECK] signal-entry pid=%d real=%#llx shadow=%#llx pc=%s+%#llx\n",
                (int)getpid(), (unsigned long long)real_x18, (unsigned long long)shadow_x18,
                pm ? pm : "?", (unsigned long long)poff);
      /* Localiza na imagem o slot que contem o valor invalido de x5: se
       * for um ponteiro absoluto nao rebaseado, o slot de origem ainda
       * guarda o mesmo valor sem bias. */
      if (seen <= 3) {
        uint64_t x5 = uc->uc_mcontext->__ss.__x[5];
        eom_module_t *mod = NULL;
        uintptr_t mpc = uc->uc_mcontext->__ss.__pc;
        for (int i = 0; i < g_eom_nmodules; i++)
          if (mpc >= g_eom_modules[i].base && mpc < g_eom_modules[i].base + g_eom_modules[i].size) {
            mod = &g_eom_modules[i];
            break;
          }
        int found = 0;
        if (mod) {
          uint8_t chunk[4096];
          for (uint64_t a = mod->base; a < mod->base + mod->size && found < 8; a += sizeof(chunk)) {
            size_t want = mod->base + mod->size - a < sizeof(chunk)
                              ? (size_t)(mod->base + mod->size - a)
                              : sizeof(chunk);
            mach_vm_size_t got = 0;
            if (mach_vm_read_overwrite(mach_task_self(), a, want,
                                       (mach_vm_address_t)(uintptr_t)chunk, &got) != KERN_SUCCESS ||
                got != want)
              continue;
            for (size_t o = 0; o + 8 <= want; o += 8) {
              uint64_t w;
              memcpy(&w, chunk + o, 8);
              if (w == x5) {
                fprintf(stderr, "[X18-SRC] slot=%s+%#llx\n", mod->name,
                        (unsigned long long)(a + o - mod->base));
                found++;
              }
            }
          }
        }
        if (!found)
          fprintf(stderr, "[X18-SRC] nenhum slot com %#llx\n", (unsigned long long)x5);
      }
      if (seen <= 3)
        fprintf(stderr,
                "[X18-REGS] x0=%#llx x1=%#llx x2=%#llx x3=%#llx x4=%#llx x5=%#llx x6=%#llx "
                "x7=%#llx sp=%#llx lr=%#llx\n",
                (unsigned long long)uc->uc_mcontext->__ss.__x[0],
                (unsigned long long)uc->uc_mcontext->__ss.__x[1],
                (unsigned long long)uc->uc_mcontext->__ss.__x[2],
                (unsigned long long)uc->uc_mcontext->__ss.__x[3],
                (unsigned long long)uc->uc_mcontext->__ss.__x[4],
                (unsigned long long)uc->uc_mcontext->__ss.__x[5],
                (unsigned long long)uc->uc_mcontext->__ss.__x[6],
                (unsigned long long)uc->uc_mcontext->__ss.__x[7],
                (unsigned long long)uc->uc_mcontext->__ss.__sp,
                (unsigned long long)uc->uc_mcontext->__ss.__lr);
    }
  }
#endif
  if (eom_recover_junk_tp_fault(sig, info, (ucontext_t *)uctx)) {
    eom_resume_guest(uctx);
    return;
  }
  if (eom_recover_raw_image_pointer(sig, info, (ucontext_t *)uctx)) {
    eom_resume_guest(uctx);
    return;
  }
  if (eom_recover_x18_branch(sig, info, (ucontext_t *)uctx)) {
    eom_resume_guest(uctx);
    return;
  }
#if defined(__aarch64__) || defined(__arm64__)
  if (g_trace_unhandled && (sig == SIGBUS || sig == SIGSEGV)) {
    ucontext_t *uc = uctx;
    uintptr_t pc = uc->uc_mcontext->__ss.__pc, off = 0;
    const char *mod = eom_module_name(pc, &off);
    fprintf(stderr, "[UNHANDLED] pid=%d %s+%#lx pc=%#lx far=%p lr=%#llx bias=%#llx x18=%#llx x0=%#llx\n",
            getpid(), mod ? mod : "?", off, pc, info ? info->si_addr : NULL,
            uc->uc_mcontext->__ss.__lr, (unsigned long long)guest_bias(),
            uc->uc_mcontext->__ss.__x[18], uc->uc_mcontext->__ss.__x[0]);
  }
  if (g_sig_debug &&
      (sig == 11 || sig == 10 || sig == 4 || sig == 7 || sig == 8 || sig == 6)) {
    ucontext_t *uc = (ucontext_t *)uctx;
    fprintf(stderr, "[BRIDGE] pid=%d\n", getpid());
    {
      Dl_info mi;
      uintptr_t pch = (uintptr_t)uc->uc_mcontext->__ss.__pc;
      uintptr_t lrh = (uintptr_t)uc->uc_mcontext->__ss.__lr;
      if (dladdr((void *)&eom_sig_bridge, &mi) && mi.dli_fbase) {
        uintptr_t base = (uintptr_t)mi.dli_fbase;
        fprintf(stderr, "[BRIDGE] loader_base=%p pc_off=%#llx lr_off=%#llx sp=%#llx\n",
                (void *)base, (unsigned long long)(pch - base), (unsigned long long)(lrh - base),
                (unsigned long long)uc->uc_mcontext->__ss.__sp);
      }
    }
    char b[256], *p = b;
    memcpy(p, "BRIDGE sig=", 11);
    p += 11;
    p = eom_hex(p, (uint64_t)sig);
    memcpy(p, " addr=", 6);
    p += 6;
    p = eom_hex(p, (uint64_t)(uintptr_t)(info ? info->si_addr : 0));
    memcpy(p, " code=", 6);
    p += 6;
    p = eom_hex(p, (uint64_t)(info ? info->si_code : 0));
#if defined(__aarch64__) || defined(__arm64__)
    memcpy(p, " pc=", 4);
    p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__pc);
    memcpy(p, " lr=", 4);
    p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__lr);
    memcpy(p, " sp=", 4);
    p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__sp);
    memcpy(p, " x1=", 4);
    p += 4;
    p = eom_hex(p, (uint64_t)uc->uc_mcontext->__ss.__x[1]);
    memcpy(p, " ins=", 5);
    p += 5;
    uint32_t ins = 0;
    memcpy(&ins, (void *)(uintptr_t)uc->uc_mcontext->__ss.__pc, sizeof(ins));
    p = eom_hex(p, ins);
#endif
    *p++ = '\n';
    ssize_t wr = write(2, b, (size_t)(p - b));
    (void)wr;
    {
      Dl_info di;
      if (dladdr((void *)(uintptr_t)uc->uc_mcontext->__ss.__pc, &di) && di.dli_fname)
        fprintf(stderr, "[BRIDGE] pc in host %s base=%p sym=%s+%#llx lr_sym=%s\n", di.dli_fname,
                di.dli_fbase, di.dli_sname ? di.dli_sname : "?",
                di.dli_saddr ? (unsigned long long)((uintptr_t)uc->uc_mcontext->__ss.__pc -
                                                    (uintptr_t)di.dli_saddr)
                             : 0ULL,
                (dladdr((void *)(uintptr_t)uc->uc_mcontext->__ss.__lr, &di) && di.dli_sname)
                    ? di.dli_sname
                    : "?");
    }
    {
      uintptr_t pc_off = 0;
#if defined(__aarch64__) || defined(__arm64__)
      const char *pc_module = eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__pc, &pc_off);
#else
      const char *pc_module = eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__rip, &pc_off);
#endif
      if (pc_module) {
        p = b;
        memcpy(p, "BRIDGE pc in ", 13);
        p += 13;
        size_t l = strlen(pc_module);
        if (l > 50)
          l = 50;
        memcpy(p, pc_module, l);
        p += l;
        memcpy(p, " + ", 3);
        p += 3;
        p = eom_hex(p, (uint64_t)pc_off);
        *p++ = '\n';
        wr = write(2, b, (size_t)(p - b));
        (void)wr;
      }
      /* Frame chain of the interrupted guest code (fp saved in x29). */
      uint64_t fp = (uint64_t)uc->uc_mcontext->__ss.__x[29];
      for (int d = 0; d < 12 && fp > 0x10000; d++) {
        uint64_t nfp = 0, nlr = 0;
        memcpy(&nfp, (void *)(uintptr_t)fp, 8);
        memcpy(&nlr, (void *)(uintptr_t)(fp + 8), 8);
        uintptr_t foff = 0;
        const char *fmod = nlr ? eom_module_name(nlr - 4, &foff) : NULL;
        fprintf(stderr, "[BRIDGE] bt%d %s+%#llx\n", d, fmod ? fmod : "?", (unsigned long long)foff);
        if (nfp <= fp || nfp - fp > (1ULL << 20))
          break;
        fp = nfp;
      }
      {
        uint64_t spv = (uint64_t)uc->uc_mcontext->__ss.__sp;
        int words = eom_vm_can_read((void *)(uintptr_t)spv, 4096) ? 512 : 0;
        fprintf(stderr, "[BRIDGE] sp=%#llx stack candidates:", (unsigned long long)spv);
        int hit = 0;
        for (int i = 0; i < words && hit < 20; i++) {
          uint64_t v = 0;
          memcpy(&v, (void *)(uintptr_t)(spv + (uint64_t)i * 8), 8);
          uintptr_t moff = 0;
          const char *mn = eom_module_name((uintptr_t)v, &moff);
          if (mn) {
            fprintf(stderr, " %s+%#llx", mn, (unsigned long long)moff);
            hit++;
          }
        }
        fprintf(stderr, "\n");
      }
    }
    /* dump de todos os registos, com modulo+offset quando conhecido */
#if defined(__aarch64__) || defined(__arm64__)
    for (int i = 0; i < 29; i++) {
      uintptr_t v = (uintptr_t)uc->uc_mcontext->__ss.__x[i];
      if (i < 29) {
        p = b;
        memcpy(p, "BRIDGE r", 8);
        p += 8;
        if (i >= 10)
          *p++ = (char)('0' + i / 10);
        *p++ = (char)('0' + i % 10);
        memcpy(p, "=", 1);
        p++;
        p = eom_hex(p, v);
        *p++ = '\n';
        ssize_t wr = write(2, b, (size_t)(p - b));
        (void)wr;
      }
      uintptr_t off = 0;
      const char *mn = eom_module_name(v, &off);
      if (!mn)
        continue;
      p = b;
      memcpy(p, "BRIDGE x", 9);
      p += 9;
      if (i >= 10)
        *p++ = (char)('0' + i / 10);
      *p++ = (char)('0' + i % 10);
      memcpy(p, " in ", 4);
      p += 4;
      size_t l = strlen(mn);
      if (l > 50)
        l = 50;
      memcpy(p, mn, l);
      p += l;
      memcpy(p, " + ", 3);
      p += 3;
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
        memcpy(p, "BRIDGE lr in ", 13);
        p += 13;
        size_t l = strlen(mn);
        if (l > 50)
          l = 50;
        memcpy(p, mn, l);
        p += l;
        memcpy(p, " + ", 3);
        p += 3;
        p = eom_hex(p, (uint64_t)off);
        *p++ = '\n';
        ssize_t wr = write(2, b, (size_t)(p - b));
        (void)wr;
      }
    }
#endif
  }
#endif /* arm64-only register dump */
  if (!s.handler || s.handler == (void *)1) {
    /* No guest handler (or SIG_IGN). For fatal faults Linux terminates the
     * process; returning here would let the kernel redeliver the fault
     * forever and the guest would hang unresponsive. */
    int fatal = lsig == SIGSEGV || lsig == SIGBUS || lsig == SIGILL || lsig == SIGFPE;
    if (!fatal && s.handler == (void *)1)
      return; /* ignored signal */
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    sigset_t un;
    sigemptyset(&un);
    sigaddset(&un, sig);
    sigprocmask(SIG_UNBLOCK, &un, NULL);
    raise(sig);
    return;
  }
  uintptr_t old_tp;
  EOM_READ_TP(old_tp);
  /* Prefer the interrupted guest TP; then this thread's last good guest
   * TP; the process-wide main-thread value is only a last resort. */
  uintptr_t gtp = old_tp > 0x10000                   ? old_tp
                  : g_thread_guest_tp_good > 0x10000 ? g_thread_guest_tp_good
                                                     : g_guest_tp_good;
  /* Guest TP is virtual: TPIDR_EL0 stays on the host TP while the guest
   * handler runs, so a nested signal always finds a valid Darwin TP. */
  unsigned char fake[160];
  memset(fake, 0, sizeof(fake));
  int signo = lsig; /* numeracao Linux no siginfo do convidado */
  int code = info ? info->si_code : 0;
  if (segv_from_bus)
    code = 2; /* SEGV_ACCERR: Darwin reported the permission fault as SIGBUS */
  memcpy(fake, &signo, sizeof(int));
  memcpy(fake + 8, &code, sizeof(int));
  if (info) {
    if (signo == SIGSEGV || signo == SIGBUS || signo == SIGILL || signo == SIGFPE ||
        signo == SIGTRAP) {
      uint64_t addr = (uint64_t)(uintptr_t)info->si_addr;
      memcpy(fake + 16, &addr, sizeof(addr)); /* si_addr na ABI Linux */
    } else {
      /* Sinais de usuario/gerados pelo kernel (SIGCHLD, SIGTERM...): no
       * Linux o campo em 16 e si_pid, nao um ponteiro. */
      int32_t spid = (int32_t)info->si_pid;
      uint32_t suid = (uint32_t)info->si_uid;
      memcpy(fake + 16, &spid, 4);
      memcpy(fake + 20, &suid, 4);
      if (signo == SIGCHLD) {
        int32_t st = (int32_t)info->si_status;
        memcpy(fake + 24, &st, 4);
      }
    }
  }
  if (rt_delivering) { /* SIGEMT carries a queued RT signal, not its own info */
    memset(fake, 0, sizeof(fake));
    memcpy(fake, &tls_rt_deliver.sig, 4);
    memcpy(fake + 8, &tls_rt_deliver.code, 4);
    memcpy(fake + 16, &tls_rt_deliver.pid, 4);
    memcpy(fake + 20, &tls_rt_deliver.uid, 4);
    memcpy(fake + 24, &tls_rt_deliver.value, 8);
  }
  /* Preserve guest FP state across the handler call: kernel signal
   * delivery saves all q0-q31, but host C code (memset/fprintf here)
   * freely clobbers FP caller-saved registers. */
  {
    uint64_t fpbuf[64] __attribute__((aligned(16)));
    /* Heap-free per-depth storage: the Linux ucontext is ~4.4 KB and
     * nested signal invocations would otherwise multiply it on the stack. */
    static __thread eom_linux_ucontext_t bridge_lu[4];
    eom_linux_ucontext_t *lu = &bridge_lu[bridge_depth - 1];
    g_bridge_lu_cur = lu;
#if defined(__aarch64__) || defined(__arm64__)
    __asm__ volatile("stp q0, q1, [%0]; stp q2, q3, [%0, #32]; stp q4, q5, [%0, #64];"
                     "stp q6, q7, [%0, #96]; stp q8, q9, [%0, #128];"
                     "stp q10, q11, [%0, #160]; stp q12, q13, [%0, #192];"
                     "stp q14, q15, [%0, #224]; stp q16, q17, [%0, #256];"
                     "stp q18, q19, [%0, #288]; stp q20, q21, [%0, #320];"
                     "stp q22, q23, [%0, #352]; stp q24, q25, [%0, #384];"
                     "stp q26, q27, [%0, #416]; stp q28, q29, [%0, #448];"
                     "stp q30, q31, [%0, #480]" ::"r"(fpbuf)
                     : "memory");
#endif
    if (g_sig_debug)
      fprintf(stderr, "[BRIDGE] phase fp-saved mc=%p\n", ((ucontext_t *)uctx)->uc_mcontext);
    /* The kernel hands us (interrupted | sa_mask | delivered). Recover the
     * interrupted mask: the Linux ucontext and sigreturn must restore it,
     * otherwise the delivered signal stays blocked after its handler and
     * the next one is never delivered. */
    sigset_t allsig, oldmask;
    pthread_sigmask(SIG_SETMASK, NULL, &oldmask);
    uint64_t interrupted_mask = guest_mask_to_linux(&oldmask);
    interrupted_mask &=
        ~(s.mask | ((s.flags & EOM_LINUX_SA_NODEFER) ? 0 : (1ULL << (lsig - 1))));
    /* Run the handler with the Linux handler mask (interrupted | sa_mask |
     * delivered, unless SA_NODEFER), so nested delivery observes the same
     * mask a Linux handler would and restores it afterwards. The JIT's own
     * traps and synchronous faults stay deliverable. Depth is bounded by
     * the per-depth frames (bridge_lu[4], bridge_uctx[8]). */
    if (bridge_depth < 4) {
      uint64_t hmask = interrupted_mask | s.mask;
      if (!(s.flags & EOM_LINUX_SA_NODEFER))
        hmask |= 1ULL << (lsig - 1);
      uint32_t hb = linux_sigset_to_mac(&hmask);
      sigemptyset(&allsig);
      for (int sig = 1; sig <= 32; sig++)
        if (hb & (1U << (sig - 1)))
          sigaddset(&allsig, sig);
    } else {
      sigfillset(&allsig);
    }
    sigdelset(&allsig, SIGTRAP);
    sigdelset(&allsig, SIGKILL);
    sigdelset(&allsig, SIGSTOP);
    sigdelset(&allsig, SIGSEGV);
    sigdelset(&allsig, SIGBUS);
    sigdelset(&allsig, SIGILL);
    sigdelset(&allsig, SIGFPE);
    sigprocmask(SIG_SETMASK, &allsig, NULL);
    if (g_sig_debug)
      fprintf(stderr, "[BRIDGE] phase mask-set mc=%p mask=%#llx interrupted=%#llx\n",
              ((ucontext_t *)uctx)->uc_mcontext, (unsigned long long)s.mask,
              (unsigned long long)interrupted_mask);
    uint64_t saved_uc[28];
    int debug_uc = g_sig_debug != NULL;
    if (debug_uc)
      memcpy(saved_uc, uctx, sizeof(saved_uc));
    /* Diagnostic: make the ucontext pages read-only while the guest
     * handler runs. A user-space writer then faults with its exact PC;
     * the kernel itself ignores page protection. */
    void *guard_page = NULL;
    size_t guard_len = 0;
    if (g_sig_guard_uctx) {
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      guard_page = (void *)((uintptr_t)uctx & ~(pg - 1));
      guard_len = 3 * pg;
      if (mprotect(guard_page, guard_len, PROT_READ))
        guard_page = NULL;
    }
    /* Linux resets a SA_RESETHAND disposition to SIG_DFL before running
     * the handler, so a second delivery takes the default action. */
    if (s.flags & EOM_LINUX_SA_RESETHAND) {
      g_sigslots[lsig].handler = (void *)0;
      g_sigslots[lsig].flags = 0;
      g_sigslots[lsig].mask = 0;
    }
    {
      eom_fill_linux_ucontext(lu, (ucontext_t *)uctx, info);
#if defined(__aarch64__) || defined(__arm64__)
      eom_fpsimd_fill(lu, (ucontext_t *)uctx);
      /* Linux hands the handler the mask as it was at interruption; a
       * handler that edits it (musl's cancel_handler blocks SIGCANCEL)
       * expects sigreturn to apply the edit. */
      lu->uc_sigmask[0] = interrupted_mask;
#endif
#if defined(__aarch64__) || defined(__arm64__)
      interrupted_pc = lu->uc_mcontext.pc;
#else
      interrupted_pc = lu->uc_mcontext.gregs[EOM_X86_RIP];
#endif
      if (g_sig_debug) {
        uintptr_t hoff = 0;
        const char *hm = eom_module_name((uintptr_t)s.handler, &hoff);
        fprintf(stderr, "[BRIDGE] call handler=%s+%#llx flags=%#x\n", hm ? hm : "?",
                (unsigned long long)hoff, (unsigned)s.flags);
      }
      /* The kernel blocks the delivered signal while its handler runs (the
       * host mask already covers 1-31 here; RT signals live in the shadow).
       * musl's cancel_handler relies on this: it re-raises SIGCANCEL with
       * tkill and only returns to the interrupted syscall because the
       * re-raised copy stays blocked. */
      uint64_t rt_mask_saved = tls_guest_sig_blocked;
      if (rt_delivering && lsig >= 32 && lsig <= 64)
        tls_guest_sig_blocked |= 1ULL << (lsig - 1);
      eom_linux_ucontext_t *prev_lu = scope.previous_lu;
      if (g_sig_skip_handler) {
        /* Diagnostic: does the frame corruption need the handler at all? */
      } else if (s.flags & 0x4UL) {
        void (*fn)(int, void *, void *) = (void (*)(int, void *, void *))s.handler;
        eom_x18_guest_enter();
#if defined(__x86_64__)
        uint64_t hook_saved = elfonmac_enter_hook_scope();
#endif
        jmp_buf jb;
        jmp_buf *prev_jmp = g_sigret_jmp;
        if (!setjmp(jb)) {
          g_sigret_jmp = &jb;
          fn(lsig, fake, lu);
        }
        g_sigret_jmp = prev_jmp;
        g_bridge_lu_cur = prev_lu;
#if defined(__x86_64__)
        elfonmac_leave_hook_scope(hook_saved);
#endif
        eom_x18_guest_leave();
        if (guard_page) {
          mprotect(guard_page, guard_len, PROT_READ | PROT_WRITE);
          guard_page = NULL;
        }
      } else {
        void (*fn)(int) = (void (*)(int))s.handler;
        eom_x18_guest_enter();
#if defined(__x86_64__)
        uint64_t hook_saved = elfonmac_enter_hook_scope();
#endif
        jmp_buf jb;
        jmp_buf *prev_jmp = g_sigret_jmp;
        if (!setjmp(jb)) {
          g_sigret_jmp = &jb;
          fn(lsig);
        }
        g_sigret_jmp = prev_jmp;
        g_bridge_lu_cur = prev_lu;
#if defined(__x86_64__)
        elfonmac_leave_hook_scope(hook_saved);
#endif
        eom_x18_guest_leave();
      }
      tls_guest_sig_blocked = rt_mask_saved;
      /* Linux restarts an interrupted syscall only when the delivered
       * action asked for SA_RESTART; record a non-restartable delivery.
       * A handler that leaves the delivered signal blocked (musl's cancel
       * handler does) must not be restarted: the pending copy could never
       * interrupt the restarted wait again. */
      if (!g_sig_skip_handler &&
          (!(s.flags & 0x10000000UL) ||
           (lu->uc_sigmask[0] & (1ULL << (lsig - 1)))))
        g_sig_bridge_stop++;
#if defined(__aarch64__) || defined(__arm64__)
      /* A plain guest brk (not an ElfOnMac trap: those were emulated before
       * the handler) re-executes forever when the handler returns without
       * moving the pc. Treat it as consumed once and leave a trace. */
      struct eom_linux_sigcontext *mc = &lu->uc_mcontext;
      if (lsig == 5 && interrupted_pc && mc->pc == interrupted_pc) {
        uint32_t ins = 0;
        memcpy(&ins, (const void *)(uintptr_t)mc->pc, sizeof(ins));
        if ((ins & 0xffe0001f) == 0xd4200000 && ((ins >> 5) & 0xffff) < 0xE000) {
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[BRIDGE] plain brk #%u at %#llx survived the handler: advancing pc\n",
                    (ins >> 5) & 0xffff, (unsigned long long)mc->pc);
          mc->pc += 4;
        }
      }
#endif
    }
    /* Like the Linux kernel: a handler ran on this thread, so an
     * interrupted futex wait reports EINTR instead of staying blocked. */
    eom_futex_interrupt();
    if (g_guard_active) {
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      mprotect((void *)g_guard_page, (size_t)sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE);
      g_guard_active = 0;
    }
    /* What the Linux sigreturn would restore: the mask the handler left in
     * the ucontext, not necessarily the one we entered with. */
    guest_mask_from_linux(lu->uc_sigmask[0]);
    /* Darwin's sigreturn restores uc_sigmask from its own frame, so carry
     * the same mask there; otherwise the delivered signal stays blocked
     * after its handler and the next one is never delivered. */
    {
      uint64_t lm = lu->uc_sigmask[0];
      uint32_t hb = linux_sigset_to_mac(&lm);
      sigset_t rs;
      sigemptyset(&rs);
      for (int s = 1; s <= 32; s++)
        if (hb & (1U << (s - 1)))
          sigaddset(&rs, s);
      sigdelset(&rs, SIGTRAP);
      sigdelset(&rs, SIGKILL);
      sigdelset(&rs, SIGSTOP);
      ((ucontext_t *)uctx)->uc_sigmask = rs;
    }
    /* Return through the host signal frame so the kernel restores its
     * signal-stack state and the bridge releases its own scope. Direct
     * resumption abandons active C frames and does not restore all SIMD
     * state; it must not be the normal signal delivery path. */
#if defined(__aarch64__) || defined(__arm64__)
    if (lu->uc_mcontext.pc != interrupted_pc)
      g_sigret_cursor_keep = 1;
#endif
    eom_apply_linux_ucontext(lu, (ucontext_t *)uctx);
    if (g_sig_debug) {
      uintptr_t cursp = 0;
      EOM_READ_SP(cursp);
      fprintf(stderr, "[BRIDGE] post-handler mc=%p sp=%#llx\n", ((ucontext_t *)uctx)->uc_mcontext,
              (unsigned long long)cursp);
    }
    if (debug_uc) {
      const uint64_t *now = uctx;
      for (size_t i = 0; i < sizeof(saved_uc) / 8; i++)
        if (now[i] != saved_uc[i])
          fprintf(stderr, "[BRIDGE] uc word %zu: %#llx -> %#llx\n", i,
                  (unsigned long long)saved_uc[i], (unsigned long long)now[i]);
    }
#if defined(__aarch64__) || defined(__arm64__)
#if defined(__aarch64__) || defined(__arm64__)
    uint32_t rfpcr = 0, rfpsr = 0;
    eom_fpsimd_apply(lu, (ucontext_t *)uctx, fpbuf, &rfpcr, &rfpsr);
#endif
    __asm__ volatile("ldp q0, q1, [%0]; ldp q2, q3, [%0, #32]; ldp q4, q5, [%0, #64];"
                     "ldp q6, q7, [%0, #96]; ldp q8, q9, [%0, #128];"
                     "ldp q10, q11, [%0, #160]; ldp q12, q13, [%0, #192];"
                     "ldp q14, q15, [%0, #224]; ldp q16, q17, [%0, #256];"
                     "ldp q18, q19, [%0, #288]; ldp q20, q21, [%0, #320];"
                     "ldp q22, q23, [%0, #352]; ldp q24, q25, [%0, #384];"
                     "ldp q26, q27, [%0, #416]; ldp q28, q29, [%0, #448];"
                     "ldp q30, q31, [%0, #480]" ::"r"(fpbuf)
                     : "memory");
    __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, %1" ::"r"((uint64_t)rfpcr),
                     "r"((uint64_t)rfpsr));
#endif
  }
  /* Restaura EXATAMENTE o TP interrompido: se era o TP do host (main
   * thread vale 0x200a, <= 0x10000!), voltar com o TP do convidado faz o
   * sigtramp do host ler TLS errado e crashar (era o caso do udhcpc6). */
  if (g_sig_debug)
    fprintf(stderr, "[BRIDGE] resume sig=%d uctx=%p mc=%p old_tp=%p host_tp=%p\n", sig, uctx,
            ((ucontext_t *)uctx)->uc_mcontext, (void *)old_tp, (void *)g_host_tp);
#if defined(__aarch64__) || defined(__arm64__)
  eom_shadow_x18_set(saved_x18);
  {
    /* Resuming at pc 0 re-faults forever: the handler would be re-entered with
     * the same zeroed context (seen as millions of x18-stub bails). Report the
     * original failure once and terminate instead. */
    uintptr_t resume_pc = (uintptr_t)((ucontext_t *)uctx)->uc_mcontext->__ss.__pc;
    if (resume_pc < 0x10000) {
      uintptr_t hoff = 0;
      const char *hm = eom_module_name((uintptr_t)s.handler, &hoff);
      fprintf(stderr,
              "[BRIDGE] invalid resume pc=%#lx sig=%d handler=%s+%#llx interrupted_pc=%#llx "
              "depth=%d\n",
              (unsigned long)resume_pc, sig, hm ? hm : "?", (unsigned long long)hoff,
              (unsigned long long)interrupted_pc, bridge_depth);
      _exit(128 + sig);
    }
  }
#endif
  eom_resume_guest(uctx);
  /* Darwin owns TPIDR_EL0 in custom mode; it contains the x18 mode bit.
   * The signal wrapper restores that mode through the public API. */
  if (eom_x18_strategy() != EOM_X18_STRATEGY_CUSTOM)
    EOM_WRITE_TP(old_tp ? old_tp : g_host_tp);

  g_sig_bridge_seq++;
}

static void eom_sig_bridge_x18(int sig, siginfo_t *info, void *uctx) {
#if defined(__aarch64__) || defined(__arm64__)
  ucontext_t *uc = (ucontext_t *)uctx;
  uint64_t before = uc && uc->uc_mcontext ? uc->uc_mcontext->__ss.__x[18] : 0;
  struct eom_x18_signal_state state = eom_x18_signal_enter();
  if (g_sig_debug_sig &&
      (sig == 11 || sig == 10 || sig == 4 || sig == 5)) { /* Darwin SEGV/BUS/ILL/TRAP */
    uintptr_t hoff = 0, poff = 0;
    /* g_sigslots is indexed by the Linux signal number, but this handler is
     * entered with the macOS one (e.g. Darwin BUS=10 vs Linux BUS=7). */
    int lsig = mac_to_lin_sig(sig);
    void *handler = (lsig > 0 && lsig < 65) ? g_sigslots[lsig].handler : NULL;
    const char *hm = eom_module_name((uintptr_t)handler, &hoff);
    const char *pm = uc && uc->uc_mcontext
                         ? eom_module_name(
                               (uintptr_t)uc->uc_mcontext->__ss.__pc, &poff)
                         : NULL;
    fprintf(stderr,
            "[SIGBRIDGE] enter sig=%d handler=%p %s+%#llx far=%p pc=%s+%#llx\n",
            sig, handler, hm ? hm : "?",
            (unsigned long long)hoff, info ? info->si_addr : NULL,
            pm ? pm : "?", (unsigned long long)poff);
  }
#endif
  eom_sig_bridge(sig, info, uctx);
#if defined(__aarch64__) || defined(__arm64__)
  if (g_sig_debug_sig &&
      (sig == 11 || sig == 10 || sig == 4 || sig == 5)) { /* Darwin SEGV/BUS/ILL/TRAP */
    uintptr_t poff = 0;
    const char *pm =
        uc && uc->uc_mcontext
            ? eom_module_name((uintptr_t)uc->uc_mcontext->__ss.__pc, &poff)
            : NULL;
    fprintf(stderr,
            "[SIGBRIDGE] guest handler returned sig=%d far=%p pc=%s+%#llx\n",
            sig, info ? info->si_addr : NULL, pm ? pm : "?",
            (unsigned long long)poff);
  }
  eom_x18_signal_leave(state);
  if (g_sig_debug_x18 && uc && uc->uc_mcontext) {
    /* The kernel restores this context; a changed x18 would hand the guest a
     * different value than the one the interrupted instruction sequence set. */
    uint64_t after = uc->uc_mcontext->__ss.__x[18];
    if (after != before)
      fprintf(stderr, "[X18-RESUME] pid=%d sig=%d x18 %#llx -> %#llx pc=%#llx\n", (int)getpid(), sig,
              (unsigned long long)before, (unsigned long long)after,
              (unsigned long long)uc->uc_mcontext->__ss.__pc);
  }
#endif
}

long hook_rt_sigaction(int sig, const struct linux_sigaction *act, struct linux_sigaction *old,
                       size_t sigsetsize) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  int host_sig = lin_to_mac_sig(sig);
  if (sigsetsize != 8 || sig < 1 || sig > 64 || (act && (sig == 9 || sig == 19)))
    return fail(22);
  if (host_sig <= 0) {
    /* Linux-only signals (SIGSTKFLT, SIGPWR) have no Darwin equivalent.
     * Record the guest's action so its bookkeeping succeeds; the signal can
     * never be delivered. */
    if (old) {
      memset(old, 0, sizeof(*old));
      old->handler = g_sigslots[sig].handler;
      old->flags = g_sigslots[sig].flags;
    }
    if (act) {
      g_sigslots[sig].handler = act->handler;
      g_sigslots[sig].flags = act->flags;
      g_sigslots[sig].mask = act->mask;
      g_sigslots[sig].used = 1;
    }
    return 0;
  }
  if (sig == 17 && act && getenv("EOM_IGNORE_SIGCHLD")) {
    /* Diagnostic: does fish still reap children without its SIGCHLD handler? */
    struct sigaction ign;
    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    if (sigaction(host_sig, &ign, old ? &((struct sigaction){0}) : NULL) < 0)
      return RET(-1);
    if (old) {
      memset(old, 0, sizeof(*old));
      old->handler = (void *)1;
    }
    return 0;
  }
#if defined(__x86_64__)
  /* SIGTRAP is reserved by the host crash handler. Never replace it with
   * a guest handler. Full guest trap delivery needs explicit chaining. */
  if (sig == 5) {
    if (act) return fail(38);
    if (old) memset(old, 0, sizeof(*old));
    return 0;
  }
#endif
  eom_sigslot_t prior = g_sigslots[sig];
  struct sigaction sa, oldsa;
  memset(&sa, 0, sizeof(sa));
  memset(&oldsa, 0, sizeof(oldsa));
  if (act) {
    g_sigslots[sig].handler = act->handler;
    g_sigslots[sig].flags = act->flags;
    g_sigslots[sig].mask = act->mask;
    g_sigslots[sig].used = 1;
    int bridge_default = 0;
#if defined(__aarch64__) || defined(__arm64__)
    /* Keep first chance at JIT permission faults and out-of-range BRK
     * trampolines even when the guest resets its signal dispositions. */
    bridge_default = (sig == 7 || sig == 5) && !getenv("EOM_NO_BRIDGE");
#endif
    if ((!act->handler && !bridge_default) ||
        (act->handler == (void *)1 && !(sig == 5 && bridge_default))) {
      sa.sa_handler = (void (*)(int))act->handler;
    } else if (getenv("EOM_CRASH_KEEP_SEGV") &&
               (sig == 11 || sig == 7 || sig == 4 || sig == 5)) { /* Linux SEGV/BUS/ILL/TRAP */
      /* diagnostic: keep ElfOnMac crash handler for fatal signals */
      g_sigslots[sig] = prior;
      if (old) {
        memset(old, 0, sizeof(*old));
        old->handler = prior.handler;
        old->flags = prior.flags;
      }
      return 0;
    } else if (getenv("EOM_NO_BRIDGE")) {
      sa.sa_handler = (void (*)(int))act->handler;
    } else {
      sig_bridge_cache_env();
      sa.sa_sigaction = eom_sig_bridge_x18;
    }
    sa.sa_mask = linux_sigset_to_mac(&act->mask);
    /* Entrega o frame do kernel na altstack quando houver: o handler do
     * convidado corre sobre a stack do convidado e pode sobrescrever o
     * ucontext se o frame ficar no meio dos dados dela (ping -c 3). */
    sa.sa_flags = linux_sa_flags_to_mac(act->flags) | SA_SIGINFO | SA_ONSTACK;
  }
  if (getenv("ELFONMAC_VERBOSE")) {
    uintptr_t csp, ctp;
    EOM_READ_SP(csp);
    EOM_READ_TP(ctp);
    fprintf(stderr, "[SIG] enter sig=%d act=%p handler=%p old=%p sp=%#llx tp=%#llx\n", sig,
            (const void *)act, act ? act->handler : NULL, (void *)old, (unsigned long long)csp,
            (unsigned long long)ctp);
  }
  int r = sigaction(host_sig, act ? &sa : NULL, old ? &oldsa : NULL);
  if (r < 0) {
    g_sigslots[sig] = prior;
    return RET(-1);
  }
  if (getenv("EOM_DEBUG_ABORT") && sig == 6)
    fprintf(stderr, "[ABORT] sigaction(6) handler=%p flags=%#lx -> %d\n", act ? act->handler : NULL,
            act ? act->flags : 0, r);
  if (getenv("ELFONMAC_VERBOSE"))
    fprintf(stderr,
            "[SIG] rt_sigaction sig=%d handler=%p flags=%#lx -> %d "
            "(macflags=%#x)\n",
            sig, act ? act->handler : NULL, act ? act->flags : 0, r, sa.sa_flags);
  if (old) {
    if (getenv("ELFONMAC_VERBOSE"))
      fprintf(stderr, "[SIG] old-begin sig=%d old=%p\n", sig, (void *)old);
    old->handler = prior.used ? prior.handler : (oldsa.sa_handler == SIG_IGN ? (void *)1 : NULL);
    old->flags = prior.used ? prior.flags : 0;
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
/* Signals 32-64 have no Darwin counterpart, so their blocked state lives
 * only here; the host mask carries 1-31. */
static __thread uint64_t tls_guest_sig_blocked;
long hook_rt_sigprocmask(int how, const uint64_t *set, uint64_t *old, size_t sigsetsize) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  frame_check("sigprocmask");
  if (sigsetsize != 8)
    return fail(22);
  uint64_t want = set ? *set : 0; /* the guest's full 64-bit intent */
  uint64_t adjusted = 0;
  if (set && !getenv("EOM_BLOCK_SIGCHLD")) {
    /* Keep SIGCHLD deliverable by default: with it blocked the fish reader
     * deadlocks waiting on the topic-monitor semaphore that only the
     * SIGCHLD handler posts. The blocked state observed in fish comes from
     * a restored mask, not from a deliberate long-lived block. Set
     * EOM_BLOCK_SIGCHLD=1 for strict POSIX mask semantics. */
    adjusted = *set & ~(1ULL << (17 - 1));
    set = &adjusted;
  }
  int mh;
  switch (how) {
  case 0:
    mh = SIG_BLOCK;
    break;
  case 1:
    mh = SIG_UNBLOCK;
    break;
  case 2:
    mh = SIG_SETMASK;
    break;
  default:
    return fail(22);
  }
  /* Linux ignores `how` for a query (set == NULL); Darwin still validates
   * it, so use a valid no-op form. */
  if (!set)
    mh = SIG_SETMASK;
  if (!set && !old)
    return 0;
  sigset_t ms, mold;
  if (set) {
    uint32_t bits = linux_sigset_to_mac(set);
    sigemptyset(&ms);
    for (int s = 1; s <= 32; s++)
      if (bits & (1U << (s - 1)))
        sigaddset(&ms, s);
    /* SIGTRAP is reserved by the host crash handler; keep it unblocked.
     * how: 0=BLOCK 2=SETMASK na ABI Linux. */
    if (how == 0 || how == 2) {
      sigdelset(&ms, SIGTRAP);
      /* Linux force-delivers synchronous fault signals even when the guest
       * blocks them; Darwin instead retries the faulting instruction forever
       * with the signal pending. Keep them deliverable on the host: the
       * guest's blocked state is still tracked in tls_guest_sig_blocked. */
      sigdelset(&ms, SIGSEGV);
      sigdelset(&ms, SIGBUS);
      sigdelset(&ms, SIGILL);
      sigdelset(&ms, SIGFPE);
      /* Linux silently ignores attempts to block SIGKILL/SIGSTOP; Darwin's
       * sigprocmask aborts the process instead. */
      sigdelset(&ms, SIGKILL);
      sigdelset(&ms, SIGSTOP);
    }
  }
  int r = sigprocmask(mh, set ? &ms : NULL, old ? &mold : NULL);
  if (elf_debug()) {
    uint64_t *fr = cur_save_frame();
    uint64_t lr = fr ? fr[496 / 8] : 0;
    uintptr_t off = 0;
    const char *mod = lr ? eom_module_name(lr - 4, &off) : NULL;
    sigset_t now;
    pthread_sigmask(SIG_SETMASK, NULL, &now);
    fprintf(stderr, "[MASK] pid=%d th=%p how=%d set=%#llx r=%d chld_now=%d at=%s+%#llx\n", getpid(),
            (void *)pthread_self(), how, set ? (unsigned long long)*set : 0ULL, r,
            sigismember(&now, SIGCHLD), mod ? mod : "?", (unsigned long long)off);
  }
  if (getenv("EOM_DEBUG_ABORT"))
    fprintf(stderr, "[ABORT] sigprocmask how=%d set=%#llx -> %d\n", how,
            set ? (unsigned long long)*set : 0, r);
  if (r == -1) {
    return RET(r);
  }
  if (old) {
    uint32_t bits = 0;
    for (int s = 1; s <= 32; s++)
      if (sigismember(&mold, s) == 1)
        bits |= 1U << (s - 1);
    mac_sigset_to_linux(bits, old);
    uint64_t v;
    memcpy(&v, old, sizeof(v));
    v |= tls_guest_sig_blocked & ~UINT64_C(0xffffffff); /* 32-64 */
    memcpy(old, &v, sizeof(v));
  }
  if (set) { /* keep the real-time part of the mask for GET round-trips */
    if (how == 0)
      tls_guest_sig_blocked |= want;
    else if (how == 1)
      tls_guest_sig_blocked &= ~want;
    else
      tls_guest_sig_blocked = want;
    /* SIGKILL/SIGSTOP are never blockable and SIGTRAP stays unblocked for
     * the host crash handler. */
    tls_guest_sig_blocked &= ~((UINT64_C(1) << (SIGKILL - 1)) |
                               (UINT64_C(1) << (SIGSTOP - 1)) |
                               (UINT64_C(1) << (SIGTRAP - 1)));
    /* A queued RT signal for this thread that just became unblocked must be
     * delivered. Signals queued for another thread are its own pending
     * SIGEMT's job: kicking this thread here would let it steal them. */
    if ((~tls_guest_sig_blocked) & rt_pending_mask_for(g_guest_tid))
      rt_kick(pthread_self());
  }
  return 0;
}
/* Leave the active guest handler through its bridge on both native ISAs.
 * This lets the bridge restore masks, vector state, x18 and nested stack
 * cursors, rather than abandoning the host frames via a direct jump. */
long hook_rt_sigreturn(void) {
  if (g_sigret_jmp) {
    jmp_buf *jb = g_sigret_jmp;
    g_sigret_jmp = NULL;
    g_sigret_cursor_keep = 1;
    longjmp(*jb, 1);
  }
  return -22; /* No active guest signal frame. */
}
/* Linux stack_t: { ss_sp; int ss_flags; pad; size_t ss_size; }
 * Darwin stack_t: { ss_sp; size_t ss_size; int ss_flags; }
 * Passing the guest layout straight through registers a bogus altstack
 * size, which lets a nested signal frame overlap the interrupted one. */
struct linux_stack_t {
  void *ss_sp;
  int ss_flags;
  int __pad;
  size_t ss_size;
};
/* Darwin requires at least MINSIGSTKSZ (32 KiB on arm64) for an alternate
 * signal stack; Linux guests routinely ask for 8 KiB (musl SIGSTKSZ). Give
 * the host a stack of our own in that case and keep the guest's view. */
static void *g_sigalt_host;
static size_t g_sigalt_host_size;
static struct linux_stack_t g_sigalt_guest;
static int g_sigalt_guest_set;
long hook_sigaltstack(const void *ss, void *old) {
  if (getenv("EOM_NO_SIGALTSTACK"))
    return fail(38); /* ENOSYS: forca o convidado a usar a pilha normal */
  stack_t mac_old;
  if (old) {
    if (g_sigalt_guest_set) {
      memcpy(old, &g_sigalt_guest, sizeof(g_sigalt_guest));
    } else {
      if (sigaltstack(NULL, &mac_old) < 0)
        return RET(-1);
      struct linux_stack_t *lout = old;
      lout->ss_sp = mac_old.ss_sp;
      lout->ss_flags = mac_old.ss_flags;
      lout->__pad = 0;
      lout->ss_size = mac_old.ss_size;
    }
  }
  if (!ss)
    return 0;
  const struct linux_stack_t *lin = ss;
  if (lin->ss_flags & ~2)
    return fail(22); /* only SS_DISABLE is settable */
  if (lin->ss_flags & 2) { /* SS_DISABLE */
    stack_t off = {0};
    off.ss_flags = SS_DISABLE;
    int r = sigaltstack(&off, NULL);
    g_sigalt_guest_set = 0;
    if (g_sigalt_host) {
      munmap(g_sigalt_host, g_sigalt_host_size);
      g_sigalt_host = NULL;
      g_sigalt_host_size = 0;
    }
    return r == 0 ? 0 : RET(r);
  }
  stack_t mac_ss = {(void *)lin->ss_sp, lin->ss_size, lin->ss_flags};
  if (lin->ss_size < 32768) {
    if (!g_sigalt_host) {
      size_t sz = 65536;
      void *m = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
      if (m == MAP_FAILED)
        return RET(-1);
      g_sigalt_host = m;
      g_sigalt_host_size = sz;
    }
    mac_ss.ss_sp = g_sigalt_host;
    mac_ss.ss_size = g_sigalt_host_size;
    mac_ss.ss_flags = 0;
  }
  if (sigaltstack(&mac_ss, NULL) < 0)
    return RET(-1);
  g_sigalt_guest = *lin;
  g_sigalt_guest.__pad = 0;
  g_sigalt_guest_set = 1;
  return 0;
}

/* The guest's view of its alternate signal stack, for uc_stack in the Linux
 * ucontext handed to handlers: Linux saves the task's altstack in every RT
 * frame (__save_altstack), with SS_ONSTACK when the handler runs on it.
 * Darwin uses a different SS_DISABLE value and ElfOnMac may have substituted
 * a larger host stack, so report the guest's own registration. */
static void eom_guest_altstack_view(void **sp, size_t *size, int *flags) {
  stack_t mac;
  int onstack = 0, disabled = 1;
  if (sigaltstack(NULL, &mac) == 0) {
    onstack = (mac.ss_flags & SS_ONSTACK) != 0;
    disabled = (mac.ss_flags & SS_DISABLE) != 0 || !mac.ss_sp;
  }
  if (g_sigalt_guest_set) {
    *sp = g_sigalt_guest.ss_sp;
    *size = g_sigalt_guest.ss_size;
    *flags = onstack ? 1 : 0; /* Linux SS_ONSTACK */
  } else if (disabled) {
    *sp = NULL;
    *size = 0;
    *flags = 2; /* Linux SS_DISABLE */
  } else {
    *sp = mac.ss_sp;
    *size = mac.ss_size;
    *flags = onstack ? 1 : 0;
  }
}

/* ============================================================
 *  Time / random
 * ============================================================ */
/* Guest realtime clock: the host clock plus an offset the guest may set.
 * Setting it bumps g_realtime_gen so an armed TFD_TIMER_CANCEL_ON_SET
 * timer reports ECANCELED instead of firing on a stepped clock. */
static _Atomic int64_t g_realtime_off_ns;
static _Atomic unsigned g_realtime_gen;
static int realtime_id(int id) { return id == 0 || id == 5 || id == 8; }
static int64_t realtime_off(void) {
  return atomic_load_explicit(&g_realtime_off_ns, memory_order_acquire);
}
static unsigned realtime_gen(void) {
  return atomic_load_explicit(&g_realtime_gen, memory_order_acquire);
}
static int64_t host_realtime_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts))
    return 0;
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static void realtime_step(int64_t off) {
  atomic_store_explicit(&g_realtime_off_ns, off, memory_order_release);
  atomic_fetch_add_explicit(&g_realtime_gen, 1, memory_order_release);
}
long hook_clock_settime(int id, const struct timespec *tp) {
  if (!tp)
    return fail(14);
  if (tp->tv_sec < 0 || tp->tv_nsec < 0 || tp->tv_nsec >= 1000000000L)
    return fail(22);
  if (!realtime_id(id))
    return fail(22);
  int64_t want = (int64_t)tp->tv_sec * 1000000000 + tp->tv_nsec;
  realtime_step(want - host_realtime_ns());
  return 0;
}
long hook_settimeofday(const struct timeval *tv, void *tz) {
  (void)tz;
  if (!tv)
    return fail(14);
  if (tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000)
    return fail(22);
  int64_t want = (int64_t)tv->tv_sec * 1000000000 + (int64_t)tv->tv_usec * 1000;
  realtime_step(want - host_realtime_ns());
  return 0;
}
/* struct timex, 64-bit Linux layout: modes at 0, time at 72. ADJ_SETOFFSET
 * is a clock step; other adjustments do not cancel timers. */
long hook_adjtimex(void *utx) {
  if (!utx)
    return fail(14);
  int modes = 0;
  memcpy(&modes, utx, sizeof(modes));
  if (modes & 0x0100) { /* ADJ_SETOFFSET */
    struct timeval tv;
    memcpy(&tv, (char *)utx + 72, sizeof(tv));
    int64_t delta = (int64_t)tv.tv_sec * 1000000000 + (int64_t)tv.tv_usec * 1000;
    realtime_step(realtime_off() + delta);
  }
  return 0; /* TIME_OK */
}
long hook_clock_adjtime(int id, void *utx) {
  if (!realtime_id(id))
    return fail(22);
  return hook_adjtimex(utx);
}

static int linux_clk(int id) {
  switch (id) {
  case 0: case 5: return CLOCK_REALTIME; /* coarse is approximated */
  case 1: case 6: case 7: return CLOCK_MONOTONIC; /* coarse/boottime approximation */
  case 2: return CLOCK_PROCESS_CPUTIME_ID;
  case 3: return CLOCK_THREAD_CPUTIME_ID;
  case 4: return CLOCK_MONOTONIC_RAW;
  default: return -1;
  }
}
long hook_clock_gettime(int id, struct timespec *tp) {
  int clock = linux_clk(id);
  if (clock < 0) return fail(22);
  if (!tp) return fail(14);
  long r = RET(clock_gettime(clock, tp));
  if (r == 0 && realtime_id(id)) {
    int64_t ns = (int64_t)tp->tv_sec * 1000000000 + tp->tv_nsec + realtime_off();
    tp->tv_sec = ns / 1000000000;
    tp->tv_nsec = ns % 1000000000;
    if (tp->tv_nsec < 0) { tp->tv_sec--; tp->tv_nsec += 1000000000; }
  }
  return r;
}
long hook_clock_getres(int id, struct timespec *tp) {
  int clock = linux_clk(id);
  if (clock < 0) return fail(22);
  struct timespec ignored;
  return RET(clock_getres(clock, tp ? tp : &ignored));
}
static int valid_sleep_time(const struct timespec *req) {
  return req->tv_sec >= 0 && req->tv_nsec >= 0 && req->tv_nsec < 1000000000L;
}
long hook_clock_nanosleep(int id, int flags, const struct timespec *req,
                          struct timespec *rem) {
  if (!req) return fail(14);
  if ((flags & ~1) || !valid_sleep_time(req)) return fail(22);
  if (id != 0 && id != 1 && id != 7)
    return fail(linux_clk(id) < 0 ? 22 : 95);
  if (flags & 1) {
    struct timespec now, rel;
    if (clock_gettime(linux_clk(id), &now) < 0) return RET(-1);
    if (req->tv_sec < now.tv_sec ||
        (req->tv_sec == now.tv_sec && req->tv_nsec <= now.tv_nsec)) return 0;
    if (now.tv_sec < 0 && req->tv_sec > INT64_MAX + now.tv_sec) return fail(75);
    rel.tv_sec = req->tv_sec - now.tv_sec;
    rel.tv_nsec = req->tv_nsec - now.tv_nsec;
    if (rel.tv_nsec < 0) { rel.tv_sec--; rel.tv_nsec += 1000000000L; }
    /* Linux ignores the remaining-time pointer for TIMER_ABSTIME.
     * Darwin fallback converts to a relative wait; wall-clock changes
     * during this wait are not tracked. */
    return RET(nanosleep(&rel, NULL));
  }
  return RET(nanosleep(req, rem));
}
long hook_nanosleep(const struct timespec *req, struct timespec *rem) {
  if (!req) return fail(14);
  if (!valid_sleep_time(req)) return fail(22);
  return RET(nanosleep(req, rem));
}
long hook_setitimer(int which, const struct itimerval *nw, struct itimerval *old) {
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
  long r = RET(gettimeofday(tv, (struct timezone *)tz));
  if (r == 0 && tv) {
    int64_t us = (int64_t)tv->tv_sec * 1000000 + tv->tv_usec + realtime_off() / 1000;
    tv->tv_sec = us / 1000000;
    tv->tv_usec = us % 1000000;
    if (tv->tv_usec < 0) { tv->tv_sec--; tv->tv_usec += 1000000; }
  }
  return r;
}
long hook_getrandom(void *buf, size_t len, unsigned int flags) {
  if (flags & ~3u)
    return fail(22);
  if (!buf && len)
    return fail(14);
  if (!len)
    return 0;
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
  struct {
    int64_t sec, usec;
  } ru_utime, ru_stime;
  int64_t ru_maxrss, ru_ixrss, ru_idrss, ru_isrss, ru_minflt, ru_majflt;
  int64_t ru_nswap, ru_inblock, ru_oublock, ru_msgsnd, ru_msgrcv;
  int64_t ru_nsignals, ru_nvcsw, ru_nivcsw;
};
static void translate_rusage(struct linux_rusage *out, const struct rusage *in) {
  memset(out, 0, sizeof(*out));
  out->ru_utime.sec = in->ru_utime.tv_sec;
  out->ru_utime.usec = in->ru_utime.tv_usec;
  out->ru_stime.sec = in->ru_stime.tv_sec;
  out->ru_stime.usec = in->ru_stime.tv_usec;
  out->ru_maxrss = in->ru_maxrss / 1024; /* Darwin bytes -> Linux KiB */
#define COPY(field) out->field = in->field
  COPY(ru_ixrss);
  COPY(ru_idrss);
  COPY(ru_isrss);
  COPY(ru_minflt);
  COPY(ru_majflt);
  COPY(ru_nswap);
  COPY(ru_inblock);
  COPY(ru_oublock);
  COPY(ru_msgsnd);
  COPY(ru_msgrcv);
  COPY(ru_nsignals);
  COPY(ru_nvcsw);
  COPY(ru_nivcsw);
#undef COPY
}
long hook_getrusage(int who, struct linux_rusage *buf) {
  if (!buf)
    return fail(14);
  int host;
  if (who == 0)
    host = RUSAGE_SELF;
  else if (who == -1)
    host = RUSAGE_CHILDREN;
  else
    return fail(22);
  struct rusage ru;
  if (getrusage(host, &ru))
    return RET(-1);
  translate_rusage(buf, &ru);
  return 0;
}
long hook_wait4(int pid, int *status, int options, void *rusage) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[WAIT4] self=%d tid=%d pid=%d opts=%#x\n", getpid(),
            g_guest_tid ? g_guest_tid : getpid(), pid, (unsigned)options);
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  int st = 0, host_opts;
  if (eom_wait_options(options, &host_opts))
    return RET(-1);
  struct rusage ru;
  pid_t r = wait4(pid, &st, host_opts, rusage ? &ru : NULL);
  if (r < 0)
    return RET(-1);
  if (!r)
    return 0; /* WNOHANG: leave output buffers unchanged */
  if (WIFEXITED(st) || WIFSIGNALED(st))
    eom_guest_reaped(r);
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[WAIT4] pid=%d reaped -> %d st=%#x exited=%d sig=%d code=%d\n", pid, (int)r,
            st, WIFEXITED(st) ? 1 : 0, WIFSIGNALED(st) ? WTERMSIG(st) : 0,
            WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  if (elf_debug())
    fprintf(stderr, "[DBG] wait4(self=%d,pid=%d,opt=%x) -> %d st=%#x exited=%d sig=%d code=%d\n",
            getpid(), pid, options, (int)r, st, WIFEXITED(st) ? 1 : 0,
            WIFSIGNALED(st) ? WTERMSIG(st) : 0, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  if (status)
    *status = eom_wait_status(st);
  if (rusage)
    translate_rusage(rusage, &ru);
  return r;
}

long hook_capget(void *header, void *data) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (!header)
    return fail(14); /* EFAULT */
  /* Linux cap_user_header_t: version + pid. Report the supported v3 ABI
   * and an empty guest capability set; never expose host capabilities. */
  uint32_t *version = (uint32_t *)header;
  int32_t pid = ((int32_t *)header)[1];
  /* Some capability probes use their own compact version tags. Normalize
   * those to the Linux v3 ABI before returning the guest capability data. */
  if (*version == 1u || *version == 2u)
    *version = 0x20080522u;
  if (*version != 0x20080522u && *version != 0x20071026u && *version != 0x19980330u) {
    *version = 0x20080522u;
    return fail(22); /* EINVAL, as Linux does for an unsupported version. */
  }
  if (pid != 0 && pid != (int32_t)g_guest_tid)
    return fail(3); /* ESRCH */
  if (!data)
    return 0;
  memset(data, 0, 24); /* two linux_cap_user_data_t records */
  return 0;
}
long hook_capset(void *header, void *data) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (!header || !data)
    return fail(14); /* EFAULT */
  const uint32_t *version = (const uint32_t *)header;
  if (*version != 0x20080522u && *version != 0x20071026u && *version != 0x19980330u)
    return fail(22); /* EINVAL */
  int32_t pid = ((const int32_t *)header)[1];
  if (pid != 0 && pid != (int32_t)g_guest_tid)
    return fail(3); /* ESRCH */
  const uint32_t *caps = (const uint32_t *)data;
  for (size_t i = 0; i < 6; i++)
    if (caps[i])
      return fail(1); /* EPERM: never grant host capabilities */
  return 0;           /* dropping to the already-empty guest set is harmless */
}
long hook_getpriority(int which, int who) {
  if (which != 0 || (who != 0 && who != getpid()))
    return fail(1);
  errno = 0;
  int r = getpriority(PRIO_PROCESS, 0);
  return errno ? -to_linux_errno(errno) : 20 - r;
}
long hook_setpriority(int which, int who, int niceval) {
  if (which != 0 || (who != 0 && who != getpid()))
    return fail(1);
  errno = 0;
  int current = getpriority(PRIO_PROCESS, 0);
  if (errno)
    return RET(-1);
  if (niceval < current)
    return fail(1);
  return RET(setpriority(PRIO_PROCESS, 0, niceval));
}
long hook_unshare(int flags) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] unshare flags=%#x\n", flags);
  /* macOS cannot create Linux namespaces. EPERM is a valid Linux result and
   * lets sandbox-aware guests take their documented unavailable fallback. */
  return flags ? fail(1) : 0;
}
long hook_reboot(int magic1, int magic2, int cmd, void *arg) {
  (void)magic1;
  (void)magic2;
  (void)cmd;
  (void)arg;
  return fail(1); /* EPERM: não temos permissão para reboot */
}
long hook_sethostname(const char *name, size_t len) { return RET(sethostname(name, len)); }
long hook_getcpu(unsigned *cpu, unsigned *node, void *cache) {
  if (cpu)
    *cpu = 0;
  if (node)
    *node = 0;
  if (cache)
    memset(cache, 0, 32);
  return 0;
}
long hook_fallocate(int fd, int mode, long off, long len) {
  long fuse_rc = eom_fuse_fallocate(fd, mode, off, len);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (fd == eom_session_fd())
    return fail(9);
  /* Never shrink existing data or silently treat punch/zero/collapse
   * modes as truncation. This is a size-extension fallback, not a
   * physical space reservation on Darwin. */
  if (off < 0 || len <= 0 || (uint64_t)off > INT64_MAX - (uint64_t)len)
    return fail(22);
  if (mode != 0)
    return fail(95);
  struct stat st;
  if (fstat(fd, &st) < 0)
    return RET(-1);
  if (!S_ISREG(st.st_mode))
    return fail(19);
  int status = fcntl(fd, F_GETFL);
  if (status < 0)
    return RET(-1);
  if ((status & O_ACCMODE) == O_RDONLY)
    return fail(9);
  off_t end = (off_t)(off + len);
  if (end <= st.st_size)
    return 0;
  return RET(ftruncate(fd, end));
}
long hook_mknodat(int dirfd, const char *path, int mode, unsigned dev) {
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_mknod_path(fuse_path, (mode_t)mode, dev));
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(mknodat(mac_dirfd(dirfd), path, (mode_t)mode, (dev_t)dev));
}
/* Linux memfd seals (F_ADD_SEALS/F_GET_SEALS) have no Darwin equivalent:
 * the memfd approximation is an unlinked temp file, so track the seals per
 * descriptor. F_SEAL_SEAL is honoured; the other seals are reported back but
 * not enforced on writes. */
#define EOM_SEAL_FDS 4096
#define EOM_SEAL_BITS 0x1f
#define EOM_SEALED_FILES 64
static unsigned char g_memfd_fd[EOM_SEAL_FDS];
static unsigned char g_memfd_seals[EOM_SEAL_FDS];
/* Seals belong to the file, not the descriptor: an fd received over
 * SCM_RIGHTS (Firefox shares sealed memfds between processes) must report the
 * seals added by its creator, or the receiver rejects it as unsafe to map. */
static struct sealed_file {
  dev_t dev;
  ino_t ino;
  unsigned char seals;
} g_sealed_files[EOM_SEALED_FILES];
static size_t g_sealed_file_count;
static pthread_mutex_t g_seal_lock = PTHREAD_MUTEX_INITIALIZER;

/* Seals must survive exec: Firefox creates a sealed memfd in the parent,
 * sends it to a content process and the receiver re-validates it. The temp
 * file carries its seals as an extended attribute so any process holding an
 * fd to it reports the same F_GET_SEALS answer. */
#define EOM_SEAL_XATTR "user.eom.seals"

static int seal_xattr_get(int fd, unsigned char *seals) {
#ifdef __APPLE__
  unsigned char v = 0;
  if (fgetxattr(fd, EOM_SEAL_XATTR, &v, 1, 0, 0) == 1) {
    *seals = v;
    return 1;
  }
#else
  (void)fd;
  (void)seals;
#endif
  return 0;
}

static void seal_xattr_set(int fd, unsigned char seals) {
#ifdef __APPLE__
  (void)fsetxattr(fd, EOM_SEAL_XATTR, &seals, 1, 0, 0);
#else
  (void)fd;
  (void)seals;
#endif
}

static struct sealed_file *sealed_file_find(struct stat *st, int create) {
  for (size_t i = 0; i < g_sealed_file_count; i++)
    if (g_sealed_files[i].dev == st->st_dev && g_sealed_files[i].ino == st->st_ino)
      return &g_sealed_files[i];
  if (!create || g_sealed_file_count == EOM_SEALED_FILES)
    return NULL;
  struct sealed_file *f = &g_sealed_files[g_sealed_file_count++];
  *f = (struct sealed_file){st->st_dev, st->st_ino, 0};
  return f;
}

/* F_SEAL_SHRINK/F_SEAL_GROW are enforced here since the host file has no
 * seal support of its own. */
static int seal_truncate_check(int fd, off_t length) {
  struct stat st;
  if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode))
    return 0;
  pthread_mutex_lock(&g_seal_lock);
  struct sealed_file *sf = sealed_file_find(&st, 0);
  unsigned seals = sf ? sf->seals : 0;
  if (fd < EOM_SEAL_FDS)
    seals |= g_memfd_seals[fd];
  pthread_mutex_unlock(&g_seal_lock);
  if ((seals & 0x2 && length < st.st_size) || (seals & 0x4 && length > st.st_size)) {
    errno = EPERM;
    return 1;
  }
  return 0;
}

static void seal_mark(int fd, int memfd) {
  if (fd < 0 || fd >= EOM_SEAL_FDS)
    return;
  pthread_mutex_lock(&g_seal_lock);
  g_memfd_fd[fd] = (unsigned char)memfd;
  g_memfd_seals[fd] = 0;
  pthread_mutex_unlock(&g_seal_lock);
}
static void seal_copy(int from, int to) {
  if (from < 0 || from >= EOM_SEAL_FDS || to < 0 || to >= EOM_SEAL_FDS)
    return;
  pthread_mutex_lock(&g_seal_lock);
  g_memfd_fd[to] = g_memfd_fd[from];
  g_memfd_seals[to] = g_memfd_seals[from];
  pthread_mutex_unlock(&g_seal_lock);
}
static void seal_close(int fd) {
  if (fd < 0 || fd >= EOM_SEAL_FDS)
    return;
  pthread_mutex_lock(&g_seal_lock);
  g_memfd_fd[fd] = 0;
  g_memfd_seals[fd] = 0;
  pthread_mutex_unlock(&g_seal_lock);
}
static long seal_cmd(int fd, int cmd, long arg) {
  struct stat st;
  if (fd < 0 || fstat(fd, &st))
    return RET(-1);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[SEAL] fd=%d cmd=%d arg=%#lx known=%d seals=%#x\n", fd, cmd, arg,
            fd < EOM_SEAL_FDS ? (int)g_memfd_fd[fd] : -1,
            fd < EOM_SEAL_FDS ? (unsigned)g_memfd_seals[fd] : 0u);
  /* Our memfd is a regular temp file; a descriptor received over
   * SCM_RIGHTS is indistinguishable from one created here, so any regular
   * file is treated as sealable. */
  if (!S_ISREG(st.st_mode))
    return fail(22);
  pthread_mutex_lock(&g_seal_lock);
  struct sealed_file *sf = sealed_file_find(&st, cmd != 1034);
  unsigned char known = fd >= 0 && fd < EOM_SEAL_FDS ? g_memfd_seals[fd] : 0;
  if (sf && sf->seals > known)
    known = sf->seals;
  unsigned char file_seals = 0;
  if (seal_xattr_get(fd, &file_seals) && file_seals > known)
    known = file_seals;
  long r;
  if (cmd == 1034) /* F_GET_SEALS */
    /* A file with no recorded seals is still a stable-size handle for our
     * emulation (shm_open paths have no seals at all); reporting F_SEAL_SHRINK
     * keeps receivers from rejecting it as unsafe to map. Truncation of
     * sealed files is enforced in seal_truncate_check. */
    r = known ? known : 0x2;
  else if (known & 0x1) /* F_SEAL_SEAL */
    r = fail(1);
  else if (arg & ~(long)EOM_SEAL_BITS)
    r = fail(22);
  else {
    known |= (unsigned char)arg;
    if (fd >= 0 && fd < EOM_SEAL_FDS)
      g_memfd_seals[fd] = known;
    if (sf)
      sf->seals = known;
    seal_xattr_set(fd, known);
    r = 0;
  }
  pthread_mutex_unlock(&g_seal_lock);
  return r;
}

long hook_memfd_create(const char *name, unsigned flags) {
  long fd = RET(eom_host_memfd(name, flags));
  if (fd >= 0)
    seal_mark((int)fd, 1);
  return fd;
}
/* Translate Linux signal masks; pselect can install the host mask
 * atomically. poll/kevent fallback uses a temporary pthread mask. */
typedef struct {
  int active;
  sigset_t old;
} tmask_t;
static void tmask_cleanup(tmask_t *t) {
  if (t->active)
    pthread_sigmask(SIG_SETMASK, &t->old, NULL);
}
static int tmask_convert(const void *mask, size_t size, sigset_t *out) {
  if (!mask)
    return 0;
  if (size != 8) {
    errno = EINVAL;
    return -1;
  }
  uint32_t bits = linux_sigset_to_mac(mask);
  sigemptyset(out);
  for (int s = 1; s <= 31; s++)
    if (bits & (1U << (s - 1)))
      sigaddset(out, s);
  return 1;
}
static int tmask_begin(tmask_t *t, const void *mask, size_t size) {
  sigset_t native;
  int r = tmask_convert(mask, size, &native);
  if (r <= 0)
    return r;
  int err = pthread_sigmask(SIG_SETMASK, &native, &t->old);
  if (err) {
    errno = err;
    return -1;
  }
  t->active = 1;
  return 0;
}

long hook_pselect6(int nfds, void *readfds, void *writefds, void *exceptfds,
                   const struct timespec *timeout, const void *sigmask) {
  if (nfds < 0 || nfds > FD_SETSIZE)
    return fail(22);
  sigset_t native, *mask = NULL;
  if (sigmask) {
    struct {
      const void *ss;
      size_t ss_len;
    } pair;
    memcpy(&pair, sigmask, sizeof(pair));
    int r = tmask_convert(pair.ss, pair.ss_len, &native);
    if (r < 0)
      return RET(-1);
    if (r)
      mask = &native;
  }
  uint64_t deadline = 0;
  if (timeout && eom_deadline_start(timeout, &deadline) < 0)
    return RET(-1);
  /* Linux ELF64 fd sets contain only ceil(nfds/64) 64-bit words.
   * Use local host sets to avoid touching memory beyond that extent. */
  size_t bytes = ((size_t)nfds + 63) / 64 * 8;
  fd_set originals[3], result[3];
  void *guest[3] = {readfds, writefds, exceptfds};
  memset(originals, 0, sizeof(originals));
  for (int i = 0; i < 3; i++)
    if (guest[i] && bytes)
      memcpy(&originals[i], guest[i], bytes);
  for (;;) {
    int prime = sfd_any();
    if (prime)
      sfd_prime_all();
    uint64_t rem = UINT64_MAX;
    if (timeout && eom_deadline_remaining(deadline, &rem) < 0)
      return RET(-1);
    uint64_t ns = prime && rem > 10000000 ? 10000000 : rem;
    struct timespec slice = {(time_t)(ns / 1000000000ULL), (long)(ns % 1000000000ULL)};
    memcpy(result, originals, sizeof(result));
    long r = RET(pselect(nfds, readfds ? &result[0] : NULL, writefds ? &result[1] : NULL,
                         exceptfds ? &result[2] : NULL, (timeout || prime) ? &slice : NULL, mask));
    if (r < 0)
      return r;
    if (r == 0 && (prime || timeout)) {
      if (!timeout)
        continue;
      if (eom_deadline_remaining(deadline, &rem) < 0)
        return RET(-1);
      if (rem)
        continue;
    }
    for (int i = 0; i < 3; i++)
      if (guest[i] && bytes)
        memcpy(guest[i], &result[i], bytes);
    return r;
  }
}

long hook_ppoll(void *fds, unsigned nfds, const struct timespec *timeout, const void *sigmask,
                size_t sigsetsize) {
  if (g_engine_is_hvf && sigmask)
    return fail(95);
  uint64_t deadline = 0;
  if (timeout && eom_deadline_start(timeout, &deadline) < 0)
    return RET(-1);
  tmask_t tm __attribute__((cleanup(tmask_cleanup))) = {0};
  if (tmask_begin(&tm, sigmask, sigsetsize) < 0)
    return RET(-1);
  for (;;) {
    int prime = sfd_any();
    if (prime)
      sfd_prime_all();
    uint64_t rem = UINT64_MAX;
    if (timeout && eom_deadline_remaining(deadline, &rem) < 0)
      return RET(-1);
    int ms = timeout ? eom_poll_milliseconds(rem) : -1;
    if (prime && (ms < 0 || ms > 10)) ms = 10;
    long r = RET(eom_host_poll_linux((struct pollfd *)fds, (nfds_t)nfds, ms));
    if (elf_debug() && nfds > 0) {
      struct pollfd *pf = fds;
      fprintf(stderr, "[POLL] n=%u ms=%d -> %ld", nfds, ms, r);
      for (unsigned i = 0; i < nfds && i < 6; i++) {
        fprintf(stderr, " [fd=%d ev=%x rev=%x]", pf[i].fd, pf[i].events, pf[i].revents);
        if (!r && (pf[i].events & 1)) { /* diagnostico: ha dado no socket? */
          char pc;
          errno = 0;
          ssize_t pk = recv(pf[i].fd, &pc, 1, MSG_PEEK | MSG_DONTWAIT);
          fprintf(stderr, "{peek=%zd e=%d}", pk, errno);
        }
      }
      fprintf(stderr, "\n");
    }
    if (r != 0)
      return r;
    if (!timeout) {
      if (prime)
        continue;
      return 0;
    }
    if (eom_deadline_remaining(deadline, &rem) < 0)
      return RET(-1);
    if (!rem)
      return 0;
  }
}
long hook_poll(void *fds, unsigned nfds, int timeout) {
  struct timespec ts = {0, 0};
  if (timeout >= 0) {
    ts.tv_sec = timeout / 1000;
    ts.tv_nsec = (long)(timeout % 1000) * 1000000L;
  }
  return hook_ppoll(fds, nfds, timeout < 0 ? NULL : &ts, NULL, 0);
}
long hook_rt_sigsuspend(const uint64_t *mask, size_t sz) {
  if (sz != 8)
    return fail(22);
  if (!mask)
    return fail(14);
  sigset_t s;
  sigemptyset(&s);
  if (mask) {
    uint32_t bits = linux_sigset_to_mac(mask);
    for (int i = 1; i <= 32; i++)
      if (bits & (1U << (i - 1)))
        sigaddset(&s, i);
  }
  sigsuspend(&s);
  return fail(4); /* EINTR */
}
long hook_rt_sigpending(uint64_t *set, size_t sz) {
  if (sz != 8)
    return fail(22);
  if (!set)
    return fail(14);
  sigset_t s;
  if (sigpending(&s) < 0)
    return RET(-1);
  uint32_t bits = 0;
  for (int sig = 1; sig <= 32; sig++)
    if (sigismember(&s, sig) == 1)
      bits |= 1U << (sig - 1);
  mac_sigset_to_linux(bits, set);
  uint64_t v;
  memcpy(&v, set, sizeof(v));
  v |= rt_pending_mask_for(g_guest_tid);
  memcpy(set, &v, sizeof(v));
  return 0;
}
static int exec_builtin_shell_shebang(eom_exec_plan *plan, const char *path, const char **argv) {
  char mapped[EOM_EXEC_PATH], line[257];
  const char *host = map_guest_path(path, mapped, sizeof(mapped));
  if (!host)
    return 0;
  int fd = open(host, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  ssize_t n = read(fd, line, sizeof(line) - 1);
  close(fd);
  if (n < 3 || line[0] != '#' || line[1] != '!')
    return 0;
  line[n] = 0;
  char *end = strpbrk(line + 2, "\r\n");
  if (end)
    *end = 0;
  char *interp = line + 2;
  while (*interp == ' ' || *interp == '\t')
    interp++;
  char *opt = interp;
  while (*opt && *opt != ' ' && *opt != '\t')
    opt++;
  if (*opt)
    *opt++ = 0;
  while (*opt == ' ' || *opt == '\t')
    opt++;
  char *tail = opt + strlen(opt);
  while (tail > opt && (tail[-1] == ' ' || tail[-1] == '\t'))
    *--tail = 0;
  const char *applet = !strcmp(interp, "/bin/sh")    ? "sh"
                       : !strcmp(interp, "/bin/ash") ? "ash"
                                                     : NULL;
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] shebang path=%s interp=%s opt=%s applet=%s\n", path, interp, opt,
            applet ? applet : "(none)");
  if (!applet || !g_guest_elf || !g_applet_names) {
    /* Shebang generico (ex.: apt-key = #!/bin/sh): executa o proprio
     * interpretador como ELF do convidado, como o kernel faz. */
    static char interp_buf[EOM_EXEC_PATH], opt_buf[EOM_EXEC_PATH];
    snprintf(interp_buf, sizeof(interp_buf), "%s", interp);
    snprintf(opt_buf, sizeof(opt_buf), "%s", opt);
    size_t argc = 0;
    plan->target = interp_buf;
    plan->argv[argc++] = interp_buf;
    if (opt_buf[0])
      plan->argv[argc++] = opt_buf;
    plan->argv[argc++] = path;
    for (size_t i = 1; argv && argv[i]; i++) {
      if (argc == EOM_EXEC_MAX_ARGS)
        return fail(E2BIG);
      plan->argv[argc++] = argv[i];
    }
    plan->argc = argc;
    plan->argv[argc] = NULL;
    return 1;
  }
  int found = 0;
  for (const char *name = g_applet_names; name < g_applet_names_end;) {
    const char *name_end = memchr(name, 0, (size_t)(g_applet_names_end - name));
    if (!name_end)
      break;
    if (!strcmp(name, applet)) {
      found = 1;
      break;
    }
    name = name_end + 1;
  }
  if (!found)
    return 0;
  size_t argc = 0;
  plan->target = g_guest_elf;
  plan->argv[argc++] = applet;
  if (*opt)
    plan->argv[argc++] = opt;
  plan->argv[argc++] = path;
  for (size_t i = argv ? 1 : 0; argv && argv[i]; i++) {
    if (argc == EOM_EXEC_MAX_ARGS)
      return fail(E2BIG);
    plan->argv[argc++] = argv[i];
  }
  plan->argc = argc;
  plan->argv[argc] = NULL;
  return 1;
}
/* Reenter the loader with the Linux argv/envp and all namespace options.
 * Scratch is a bounded anonymous mapping rather than the small Intel
 * hook stack or a host malloc arena inherited by a fork child. */
/* Write end (alto, CLOEXEC) do pipe do vfork da thread atual. */
static __thread int g_vfork_wr_fd = -1;
/* Does the target ELF link one of these libraries? Processes using GL or
 * VideoToolbox must use a real re-exec (CGL/ObjC are not fork-safe), while
 * everything else can keep the in-process path and its session state. */
static int elf_needs_library(const char *guest_path, const char *const *prefixes,
                             size_t prefix_count) {
  char mapped[EOM_EXEC_PATH];
  const char *host = guest_path ? map_guest_path(guest_path, mapped, sizeof(mapped)) : NULL;
  if (!host)
    return 0;
  int fd = open(host, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  Elf64_Ehdr eh;
  int need = 0;
  if (pread(fd, &eh, sizeof(eh), 0) == (ssize_t)sizeof(eh) &&
      !memcmp(eh.e_ident, ELFMAG, SELFMAG) && eh.e_ident[EI_CLASS] == ELFCLASS64 &&
      eh.e_phentsize == sizeof(Elf64_Phdr) && eh.e_phnum > 0 && eh.e_phnum < 512) {
    Elf64_Phdr loads[16], ph;
    int nloads = 0;
    off_t dyn_off = -1;
    size_t dyn_size = 0;
    for (int i = 0; i < eh.e_phnum; i++) {
      if (pread(fd, &ph, sizeof(ph), (off_t)eh.e_phoff + (off_t)i * sizeof(ph)) !=
          (ssize_t)sizeof(ph)) {
        dyn_off = -1;
        break;
      }
      if (ph.p_type == PT_DYNAMIC) {
        dyn_off = (off_t)ph.p_offset;
        dyn_size = (size_t)ph.p_filesz;
      } else if (ph.p_type == PT_LOAD && nloads < 16) {
        loads[nloads++] = ph;
      }
    }
    for (size_t o = 0; dyn_off >= 0 && o + sizeof(Elf64_Dyn) <= dyn_size; o += sizeof(Elf64_Dyn)) {
      Elf64_Dyn dy;
      if (pread(fd, &dy, sizeof(dy), dyn_off + (off_t)o) != (ssize_t)sizeof(dy) ||
          dy.d_tag == DT_NULL)
        break;
      if (dy.d_tag != DT_STRTAB)
        continue;
      uint64_t strtab = dy.d_un.d_ptr;
      off_t str_off = -1;
      for (int i = 0; i < nloads; i++)
        if (strtab >= loads[i].p_vaddr && strtab < loads[i].p_vaddr + loads[i].p_filesz) {
          str_off = (off_t)(loads[i].p_offset + (strtab - loads[i].p_vaddr));
          break;
        }
      for (size_t k = 0; str_off >= 0 && k + sizeof(Elf64_Dyn) <= dyn_size;
           k += sizeof(Elf64_Dyn)) {
        Elf64_Dyn d2;
        if (pread(fd, &d2, sizeof(d2), dyn_off + (off_t)k) != (ssize_t)sizeof(d2) ||
            d2.d_tag == DT_NULL)
          break;
        if (d2.d_tag != DT_NEEDED)
          continue;
        char name[128];
        ssize_t n = pread(fd, name, sizeof(name) - 1, str_off + (off_t)d2.d_un.d_val);
        if (n <= 0)
          continue;
        name[n] = 0;
        for (size_t p = 0; p < prefix_count; p++)
          if (!strncmp(name, prefixes[p], strlen(prefixes[p])))
            need = 1;
      }
      break;
    }
  }
  close(fd);
  return need;
}

static int elf_needs_gl(const char *guest_path) {
  static const char *const prefixes[] = {"libGL", "libEGL", "libGLX", "libOpenGL", "libGLES",
                                         "libvulkan", "libepoxy", "libplacebo", "libgbm"};
  return elf_needs_library(guest_path, prefixes, sizeof(prefixes) / sizeof(prefixes[0]));
}

long hook_execve(const char *path, const char **argv, const char **envp) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] execve pid=%d path=%s\n", getpid(), path ? path : "(null)");
  /* /dev/eom is the launcher node in the guest. Running it with a guest
   * program must stay in the same session (root, binds, credentials), so it
   * behaves like a plain exec of that program. The old re-exec passed argv
   * through without --root, letting /dev/eom /bin/sh start the macOS shell.
   * The target is still inspected like any exec (ELF or shebang), so this
   * node never runs a host Mach-O. */
  if (g_chroot_dir && *g_chroot_dir && path && !strcmp(path, "/dev/eom")) {
    if (!argv || !argv[1])
      return RET(fail(22));
    path = argv[1];
    argv++;
  }
  /* /proc/self/exe is a magic link: a child re-exec must receive the real
   * guest path, or the next loader resolves the link back to itself and
   * loops (ELOOP). Prefer readlink; fall back to the running executable. */
  char exe_target[EOM_EXEC_PATH];
  if (path && !strcmp(path, "/proc/self/exe")) {
    int n = lfs_readlink(path, exe_target, sizeof(exe_target) - 1);
    if (n > 0)
      exe_target[n] = 0;
    if (n > 0 && strcmp(exe_target, "/proc/self/exe"))
      path = exe_target;
    else if (g_guest_elf && strcmp(g_guest_elf, "/proc/self/exe"))
      path = g_guest_elf;
  }
  /* traceroute precisa de socket raw, que o macOS so permite a root. Sem
   * privilegio, executa o traceroute nativo no lugar do convidado (o
   * processo seria substituido pelo execve de qualquer forma). */
  const char *ebase = path ? strrchr(path, '/') : NULL;
  ebase = ebase ? ebase + 1 : path;
  if (ebase && geteuid() != 0 && (!strcmp(ebase, "traceroute") || !strcmp(ebase, "traceroute6"))) {
    const char *args[64];
    int k = 0;
    args[k++] = !strcmp(ebase, "traceroute6") ? "/usr/sbin/traceroute6" : "/usr/sbin/traceroute";
    for (int i = 1; argv && argv[i] && k < 63; i++)
      args[k++] = argv[i];
    args[k] = NULL;
    elf_nethelper(1, args);
    _exit(0);
  }
  /* The replacement loader starts in this host process; it must inherit the
   * host TP, not the guest TP left installed by the syscall trampoline. */
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  extern char **environ;
  typedef struct {
    eom_exec_plan plan;
    char resolved_exe[EOM_EXEC_PATH];
    char *args[EOM_EXEC_MAX_ARGS + 2 * EOM_MAX_BINDS + 8];
    char *env[EOM_EXEC_MAX_ENV + 2];
    char cred[sizeof(EOM_CRED_KEY) + EOM_CRED_WIRE_CAP];
  } exec_scratch;
  exec_scratch *scratch =
      mmap(NULL, sizeof(*scratch), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (scratch == MAP_FAILED)
    return RET(-1);
  if (path == exe_target) {
    /* The in-process loader keeps plan.target for /proc/self/exe. The
     * trampoline stack can be reused by the new image's first syscall. */
    strlcpy(scratch->resolved_exe, exe_target, sizeof(scratch->resolved_exe));
    path = scratch->resolved_exe;
  }
  int rc = eom_exec_prepare(&scratch->plan, path, argv, arch_machine(), map_guest_path);
  if (rc < 0 && (errno == ENOEXEC || errno == ENOENT) && path) {
    int shebang = exec_builtin_shell_shebang(&scratch->plan, path, argv);
    if (shebang > 0)
      rc = 0;
  }
  if (getenv("EOM_DEBUG_EXEC") && rc < 0)
    fprintf(stderr, "[EXECDBG] reject path=%s errno=%d\n", path ? path : "(null)", errno);
  int host_macho = 0;
  if (rc < 0 && errno == ENOEXEC && path && !g_chroot_dir && !eom_bind_count()) {
    char mapped[EOM_EXEC_PATH], magic[4];
    const char *host = map_guest_path(path, mapped, sizeof(mapped));
    int fd = host ? open(host, O_RDONLY | O_CLOEXEC) : -1;
    if (fd >= 0) {
      ssize_t n = read(fd, magic, sizeof(magic));
      close(fd);
      /* A host Mach-O executable is not a Linux guest executable. In the
       * no-root mode, resolve its basename through this BusyBox's applets. */
      host_macho =
          n == 4 &&
          (!memcmp(magic, "\xcf\xfa\xed\xfe", 4) || !memcmp(magic, "\xfe\xed\xfa\xcf", 4) ||
           !memcmp(magic, "\xca\xfe\xba\xbe", 4) || !memcmp(magic, "\xbe\xba\xfe\xca", 4));
    }
  }
  if (rc < 0 && (errno == ENOENT || host_macho) && path && g_applet_names && g_guest_elf &&
      !g_chroot_dir && !eom_bind_count()) {
    /* Never override a real guest executable or a root/bind filesystem. */
    const char *app = strrchr(path, '/');
    app = app ? app + 1 : path;
    const char *name = g_applet_names;
    for (int k = 0; k < 400 && name < g_applet_names_end; k++) {
      const char *end = memchr(name, 0, (size_t)(g_applet_names_end - name));
      if (!end)
        break;
      if (!strcmp(name, app)) {
        rc = eom_exec_prepare(&scratch->plan, g_guest_elf, argv, arch_machine(), map_guest_path);
        if (rc < 0 && errno == EACCES) {
          /* The loader can run an ELF passed as its input even when that
           * file lacks executable mode. Re-entering its already-loaded
           * BusyBox image for an applet must not require host X_OK. */
          scratch->plan.target = g_guest_elf;
          scratch->plan.argc = 0;
          scratch->plan.argv[scratch->plan.argc++] = app;
          for (size_t i = argv ? 1 : 0; argv && argv[i]; i++) {
            if (scratch->plan.argc == EOM_EXEC_MAX_ARGS) {
              rc = fail(E2BIG);
              break;
            }
            scratch->plan.argv[scratch->plan.argc++] = argv[i];
          }
          if (rc < 0 && errno == EACCES)
            rc = 0;
          scratch->plan.argv[scratch->plan.argc] = NULL;
        }
        if (!rc)
          scratch->plan.argv[0] = app;
        break;
      }
      name = end + 1;
    }
  }
  if (rc < 0)
    goto done;
  eom_cred exec_cred;
  cred_enter();
  exec_cred = guest_cred;
  cred_release();
  if (guest_exec_credentials(path, &exec_cred) < 0)
    goto done;
  if (eom_exec_env(envp, (const char *const *)environ, scratch->env, EOM_EXEC_MAX_ENV + 1))
    goto done;
  memcpy(scratch->cred, EOM_CRED_KEY "=", sizeof(EOM_CRED_KEY));
  int cr = eom_cred_encode(&exec_cred, scratch->cred + sizeof(EOM_CRED_KEY), EOM_CRED_WIRE_CAP);
  if (cr < 0)
    goto done;
  size_t ne = 0;
  while (scratch->env[ne])
    ne++;
  scratch->env[ne++] = scratch->cred;
  scratch->env[ne] = NULL;
  size_t k = 0;
  const char *loader = g_loader_abs ? g_loader_abs : g_loader_path;
  if (!loader) {
    errno = ENOENT;
    goto done;
  }
  scratch->args[k++] = (char *)loader;
  if (g_chroot_dir && *g_chroot_dir) {
    scratch->args[k++] = "--root";
    scratch->args[k++] = (char *)g_chroot_dir;
  }
  if (g_guest_forward_user)
    scratch->args[k++] = "--no-root";
  for (size_t b = 0; b < eom_bind_count(); b++) {
    scratch->args[k++] = "--bind";
    scratch->args[k++] = (char *)eom_bind_spec(b);
  }
  const char *net_spec = lfs_net_spec();
  if (net_spec) {
    scratch->args[k++] = "--net";
    scratch->args[k++] = (char *)net_spec;
  }
  scratch->args[k++] = "--exec-argv0";
  scratch->args[k++] = (char *)scratch->plan.target;
  for (size_t a = 0; a < scratch->plan.argc; a++)
    scratch->args[k++] = (char *)scratch->plan.argv[a];
  scratch->args[k] = NULL;

  /* In-process exec is required by native chroot, where the loader binary
   * is not visible in the guest namespace. In an emulated root, a real exec
   * avoids re-entering a fork child's shared process image. EOM_INPROC_EXEC=1
   * opts into in-process exec; EOM_NO_INPROC_EXEC=1 opts out.
   *
   * OpenGL is the exception: CGL and the Objective-C runtime behind it are
   * not fork-safe (a GL child of the launcher crashes in
   * gldChoosePixelFormat). A real exec resets the process image; the
   * exec'd loader rebuilds the forwarded service masks from EOM_*. */
  /* Re-exec only when this process already created a CGL context, or when
   * the target itself links GL: otherwise in-process exec is safe and keeps
   * the guest session state that external helpers (glycin loaders) need. */
  /* VideoToolbox uses the Swift/ObjC runtime. Any fork child of a multi-
   * threaded guest that later initializes those classes aborts, and an
   * in-process exec does not reset that state: --vaapi always re-execs. */
  int uses_graphics_framework =
      eom_host_video_active() || getenv("EOM_VAAPI") ||
      (getenv("EOM_GL_HARDWARE") && (eom_host_gl_active() || elf_needs_gl(scratch->plan.target)));
  int framework_reexec =
      uses_graphics_framework && !getenv("EOM_INPROC_EXEC") && eom_hard_mode() != EOM_HARD_MACOS;
  if (!framework_reexec && !getenv("EOM_NO_INPROC_EXEC") &&
      (eom_hard_mode() == EOM_HARD_MACOS || getenv("EOM_INPROC_EXEC"))) {
    cred_enter();
    guest_cred = exec_cred;
    cred_release();
    /* Exec em processo: as paginas do loader/macOS ja estao mapeadas

     * (herdadas do fork), entao reentramos no main carregado em vez de
     * reexecutar o binario do loader. Isso remove a dependencia do arquivo
     * do loader dentro do chroot nativo. */
    extern int eom_main(int, const char **);
    extern char **environ;
    static const char *inargv[EOM_EXEC_MAX_ARGS + 16];
    int in = 0;
    /* Keep an absolute argv[0]: a later real exec in this process uses
     * g_loader_abs derived from it, and a bare name would not resolve. */
    inargv[in++] = g_loader_abs ? g_loader_abs : g_loader_path ? g_loader_path : "eom";
    inargv[in++] = "--exec-argv0";
    inargv[in++] = (char *)scratch->plan.target;
    for (size_t a = 0; a < scratch->plan.argc; a++)
      inargv[in++] = (char *)scratch->plan.argv[a];
    inargv[in] = NULL;
    /* Emula o fechamento dos fds CLOEXEC que o exec real faria: sem isso o
     * pai de um vfork fica preso esperando o pipe fechar. */
    if (g_vfork_wr_fd >= 0) {
      close(g_vfork_wr_fd);
      g_vfork_wr_fd = -1;
    }
    /* Emula o exec real: fecha fds marcados FD_CLOEXEC. Sem isso pontas de
     * pipe (ex.: stdin do git-upload-pack) sobrevivem no filho e o
     * protocolo do git faz deadlock esperando EOF. O fd de sessao e
     * preservado de proposito. */
    int mojo_fd = -1;
    if (getenv("EOM_DEBUG_EXEC")) {
      for (int fdi = 3; fdi < 256; fdi++) {
        int ffl = fcntl(fdi, F_GETFD);
        if (ffl < 0)
          continue;
        char fp[512] = "?";
        fcntl(fdi, F_GETPATH, fp, sizeof(fp));
        fprintf(stderr, "[EXECDBG] fd=%d cloexec=%d %s\n", fdi, (ffl & FD_CLOEXEC) ? 1 : 0, fp);
      }
      for (size_t a = 0; a < scratch->plan.argc; a++) {
        const char *arg = scratch->plan.argv[a];
        if (arg && strstr(arg, "mojo-platform-channel-handle")) {
          const char *eq = strchr(arg, '=');
          mojo_fd = eq ? atoi(eq + 1) : -1;
          int ffl = mojo_fd >= 0 ? fcntl(mojo_fd, F_GETFD) : -1;
          fprintf(stderr, "[EXECDBG] mojo arg=%s fd=%d getfd=%d cloexec=%d\n", arg, mojo_fd,
                  ffl, ffl >= 0 && (ffl & FD_CLOEXEC) ? 1 : 0);
        }
      }
    }
    {
      int maxfd = getdtablesize();
      int sess = eom_session_fd();
      if (maxfd > 4096)
        maxfd = 4096;
      for (int fdi = 3; fdi < maxfd; fdi++) {
        if (fdi == sess)
          continue;
        int ffl = fcntl(fdi, F_GETFD);
        if (ffl >= 0 && (ffl & FD_CLOEXEC)) {
          if (getenv("EOM_DEBUG_EXEC"))
            fprintf(stderr, "[EXECDBG] close cloexec fd=%d%s\n", fdi,
                    fdi == mojo_fd ? " (MOJO!)" : "");
          (void)hook_close_fd(fdi);
        }
      }
    }
    if (getenv("EOM_DEBUG_EXEC") && mojo_fd >= 0) {
      int ffl = fcntl(mojo_fd, F_GETFD);
      fprintf(stderr, "[EXECDBG] mojo fd=%d after cloexec sweep getfd=%d\n", mojo_fd, ffl);
    }
    char **saved_env = environ;
    environ = (char **)scratch->env;
    /* A real exec would have replaced the whole address space; this path
     * keeps it, so the previous image's VM registrations must go before the
     * new image registers itself (stale entries overlap it otherwise). */
    eom_vm_erase_images();
    int irc = eom_main(in, inargv);
    environ = saved_env;
    return RET(irc ? irc : -1);
  }
  execve(loader, scratch->args, scratch->env);
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] reexec failed path=%s target=%s loader=%s errno=%d\n",
            path ? path : "(null)", scratch->plan.target, loader, errno);
done: {
  int saved = errno;
  munmap(scratch, sizeof(*scratch));
  errno = saved;
}
  return RET(-1);
}
/* Estado por thread do CONVIDADO (as threads host sao pthreads reais). */
__thread int g_in_guest_thread;
__thread int *g_clear_child_tid;
__thread int g_guest_tid; /* 0 on the main guest thread (tid == pid) */
static int g_next_guest_tid;
int eom_allocate_guest_tid(void) { return __sync_add_and_fetch(&g_next_guest_tid, 1) + 1000000; }

/* Guest tid -> host pthread registry (for tkill/tgkill translation). */
#define EOM_MAX_GUEST_THREADS 1024
static struct {
  int tid;
  pthread_t th;
} g_guest_threads[EOM_MAX_GUEST_THREADS];
static pthread_mutex_t g_guest_threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_guest_main_thread;
static pthread_once_t thread_registry_once = PTHREAD_ONCE_INIT;
static void registry_prepare(void) { pthread_mutex_lock(&g_guest_threads_lock); }
static void registry_parent(void) { pthread_mutex_unlock(&g_guest_threads_lock); }
static void registry_child(void) {
  memset(g_guest_threads, 0, sizeof(g_guest_threads));
  g_guest_main_thread = pthread_self();
  g_guest_tid = 0;
  g_in_guest_thread = 0;
  g_clear_child_tid = NULL;
#if defined(__x86_64__)
  extern void eom_x86_hook_stack_after_fork(void);
  eom_x86_hook_stack_after_fork();
#endif
  pthread_mutex_unlock(&g_guest_threads_lock);
}
static void registry_setup(void) {
  g_guest_main_thread = pthread_self();
  pthread_atfork(registry_prepare, registry_parent, registry_child);
}
void eom_guest_threads_init(void) { pthread_once(&thread_registry_once, registry_setup); }
void eom_register_guest_tid(int tid, pthread_t th) {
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
/* Snapshot of the live guest tids of this process (main thread first).
 * Used by /proc/self/task. Returns the number written. */
int eom_guest_thread_list(int *tids, int max) {
  if (!tids || max <= 0)
    return 0;
  int n = 0;
  pthread_mutex_lock(&g_guest_threads_lock);
  tids[n++] = (int)getpid();
  for (int i = 0; i < EOM_MAX_GUEST_THREADS && n < max; i++)
    if (g_guest_threads[i].tid && g_guest_threads[i].tid != (int)getpid())
      tids[n++] = g_guest_threads[i].tid;
  pthread_mutex_unlock(&g_guest_threads_lock);
  return n;
}
int eom_guest_tid_to_pthread(int tid, pthread_t *out) {
  if (tid == getpid()) {
    *out = g_guest_main_thread;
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
  pthread_mutex_t gate;
  void *stack;
  uint64_t tls;
  uint64_t regs[31]; /* x1..x30 + entry */
  int *ctid;
  unsigned long flags;
  int tid;
} thread_start_t;

/* Linux clone flags (asm-generic): */
#define EOM_CLONE_SETTLS 0x00080000UL
#define EOM_CLONE_PARENT_SETTID 0x00100000UL
#define EOM_CLONE_CHILD_CLEARTID 0x00200000UL
#define EOM_CLONE_CHILD_SETTID 0x01000000UL

/* The clone hook reserves a session thread token; return it when the guest
 * thread exits so long-running apps do not exhaust EOM_MAX_THREADS. */
static void thread_token_refund(void *unused) {
  (void)unused;
  eom_thread_refund();
}

/* Return the guest-TP shadow slot of this thread to the fixed table. */
static void thread_tp_release(void *unused) {
  (void)unused;
  extern void arch_unregister_tp(void);
  arch_unregister_tp();
}

/* Live users per guest stack: two threads on one stack corrupt each other. */
static pthread_mutex_t g_stack_use_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uintptr_t stack; int count; } g_stack_use[64];
static int stack_use_add(uintptr_t stack) {
  int count = -1;
  pthread_mutex_lock(&g_stack_use_lock);
  for (size_t i = 0; i < 64 && stack; ++i) {
    if (g_stack_use[i].stack == stack) {
      count = ++g_stack_use[i].count;
      break;
    }
    if (!g_stack_use[i].stack) {
      g_stack_use[i].stack = stack;
      g_stack_use[i].count = 1;
      count = 1;
      break;
    }
  }
  pthread_mutex_unlock(&g_stack_use_lock);
  return count;
}
static void stack_use_remove(uintptr_t stack) {
  pthread_mutex_lock(&g_stack_use_lock);
  for (size_t i = 0; i < 64; ++i)
    if (g_stack_use[i].stack == stack && stack) {
      if (!--g_stack_use[i].count)
        memset(&g_stack_use[i], 0, sizeof(g_stack_use[i]));
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[THR-STACK] pid=%d leave stack=%p active=%d\n", (int)getpid(),
                (void *)stack, g_stack_use[i].count);
      break;
    }
  pthread_mutex_unlock(&g_stack_use_lock);
}
static void stack_use_cleanup(void *arg) { stack_use_remove((uintptr_t)arg); }

static void *thread_starter(void *arg) {
  thread_start_t *start = arg;
  pthread_mutex_lock(&start->gate);
  pthread_mutex_unlock(&start->gate);
  /* Do not copy the pthread mutex object; copy only guest fields. */
  thread_start_t t = {.stack = start->stack,
                      .tls = start->tls,
                      .ctid = start->ctid,
                      .flags = start->flags,
                      .tid = start->tid};
  memcpy(t.regs, start->regs, sizeof(t.regs));
  pthread_mutex_destroy(&start->gate);
  free(start);
  g_in_guest_thread = 1;
  /* Guest threads execute JIT code: a thread left in JIT write mode faults
   * on its first instruction fetch (SIGBUS). */
  if (pthread_jit_write_protect_supported_np())
    pthread_jit_write_protect_np(1);
  if (g_watch_slot)
    (void)eom_hw_watch(g_watch_slot);
  {
    /* Host altstack for the crash handler (see install_crash_handler). */
    void *alt = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (alt != MAP_FAILED) {
      stack_t ss;
      memset(&ss, 0, sizeof(ss));
      ss.ss_sp = alt;
      ss.ss_size = 1 << 16;
      if (sigaltstack(&ss, NULL) == 0)
        eom_native_thread_track_mapping(alt, 1 << 16);
      else
        munmap(alt, 1 << 16);
    }
  }
  /* The JIT stack slice is created lazily by eom_jit_stack_top() on the
   * first trampoline entry of this host thread. */
  if (t.tls > 0x10000)
    g_thread_guest_tp_good = t.tls;
  g_guest_tid = t.tid;
  if ((t.flags & EOM_CLONE_CHILD_SETTID) && t.ctid)
    __atomic_store_n(t.ctid, t.tid, __ATOMIC_RELEASE);
  if (t.flags & EOM_CLONE_CHILD_CLEARTID)
    g_clear_child_tid = t.ctid;
  if (getenv("ELFONMAC_DEBUG")) {
    uint64_t pair0 = 0, pair1 = 0;
    if (t.stack) {
      memcpy(&pair0, t.stack, 8);
      memcpy(&pair1, (char *)t.stack + 8, 8);
    }
    fprintf(stderr, "[THR] start stack=%p tls=%#llx entry=%#llx x1=%#llx pair=[%#llx,%#llx]\n",
            t.stack, (unsigned long long)t.tls, (unsigned long long)t.regs[30],
            (unsigned long long)t.regs[0], (unsigned long long)pair0, (unsigned long long)pair1);
  }
  extern void arch_register_tp(uintptr_t);
  arch_register_tp(t.tls);
  if (getenv("ELFONMAC_DEBUG")) {
    sigset_t cur;
    pthread_sigmask(SIG_SETMASK, NULL, &cur);
    fprintf(stderr, "[THR-MASK] start sigchld=%d sigusr1=%d\n", sigismember(&cur, SIGCHLD),
            sigismember(&cur, SIGUSR1));
    uintptr_t now_tp = 0;
    EOM_READ_TP(now_tp);
    uint64_t msr_lr = 0;
    extern uintptr_t eom_shadow_tp(uint64_t *);
    uintptr_t shadow = eom_shadow_tp(&msr_lr);
    fprintf(stderr, "[TPSTART] pid=%d tid=%d tls=%#llx live_tp=%#llx shadow_tp=%#llx tpro=%#llx\n",
            (int)getpid(), t.tid, (unsigned long long)t.tls, (unsigned long long)now_tp,
            (unsigned long long)shadow, (unsigned long long)msr_lr);
  }
  {
    const char *wo = getenv("EOM_HW_WATCH_TPOFF");
    if (wo && t.tls && !g_hw_watch_on) {
      uintptr_t addr = t.tls + (uintptr_t)(intptr_t)strtoll(wo, NULL, 0);
      int wrc = eom_hw_watch(addr);
      fprintf(stderr, "[HW-WATCH] thread arm %#llx (tls%+lld) rc=%d\n", (unsigned long long)addr,
              (long long)strtoll(wo, NULL, 0), wrc);
      if (wrc == 0) {
        g_hw_watch_on = 1;
        g_hw_watch_at = addr;
      }
    }
  }
  if (getenv("ELFONMAC_DEBUG") && t.stack) {
    /* run_guest_thread's first store targets stack-16: distinguish a stale
     * clone stack pointer (already PROT_NONE here) from a later overwrite. */
    uintptr_t lo = 0, hi = 0;
    int prot = 0, shared = 0, anon = 0;
    int registered = eom_vm_query((void *)((uintptr_t)t.stack - 16), &lo, &hi, &prot, &shared, &anon);
    /* The table is only a view: compare it with the real host mapping. */
    mach_vm_address_t q = (uintptr_t)t.stack - 16;
    mach_vm_size_t span = 0;
    vm_region_basic_info_data_64_t hinfo;
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &q, &span, VM_REGION_BASIC_INFO_64,
                                     (vm_region_info_t)&hinfo, &cnt, &obj);
    if (obj != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), obj);
    int active = stack_use_add((uintptr_t)t.stack);
    fprintf(stderr,
            "[THR-STACK] pid=%d tid=%d self=%p stack=%p active=%d registered=%d [%#llx,%#llx) "
            "prot=%d host kr=%d [%#llx,%#llx) hostprot=%#x\n",
            (int)getpid(), t.tid, (void *)pthread_self(), t.stack, active, registered,
            (unsigned long long)lo, (unsigned long long)hi, prot, (int)kr,
            (unsigned long long)q, (unsigned long long)(q + span),
            kr == KERN_SUCCESS ? (unsigned)hinfo.protection : 0);
  }
  /* pthread_exit unwinds this frame on guest thread exit (os_exit). */
  pthread_cleanup_push(stack_use_cleanup, (void *)(uintptr_t)t.stack);
  pthread_cleanup_push(thread_token_refund, NULL);
  pthread_cleanup_push(thread_tp_release, NULL);
  /* The new thread runs guest code from here on; run_guest_thread never
   * returns while the guest is alive. */
#if defined(__aarch64__) || defined(__arm64__)
  eom_x18_guest_enter();
#endif
  run_guest_thread(t.stack, t.tls, t.regs);
#if defined(__aarch64__) || defined(__arm64__)
  eom_x18_guest_leave();
#endif
  pthread_cleanup_pop(1);
  pthread_cleanup_pop(1);
  pthread_cleanup_pop(0);
  return NULL; /* nao deve acontecer */
}

long hook_clone(unsigned long flags, void *stack, int *ptid, unsigned long tls, int *ctid,
                unsigned long unused_x5, unsigned long resume_pc, void *frame) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  frame_check("clone");
  if (flags & EOM_CLONE_NAMESPACE_FLAGS) {
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] clone namespace flags=%#lx -> EPERM\n", flags);
    return fail(1);
  }
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] clone flags=%#lx stack=%p ptid=%p tls=%#lx ctid=%p\n", flags, stack,
            (void *)ptid, tls, (void *)ctid);
  (void)unused_x5;
  /* Linux clone ABI: x0=flags x1=stack x2=ptid x3=tls x4=ctid.
   * The child resumes at resume_pc (svc+4 in the libc clone wrapper,
   * which pops func/arg from the child stack and calls the start
   * routine) with x0=0 -- NOT at the saved x30 (parent continuation). */
  if ((flags & 0x100UL) && (flags & 0x10000UL)) {
    /* CLONE_VM|CLONE_THREAD: real guest thread on its own host pthread,
     * with the guest stack, guest TLS and svc-time registers. */
    if (getenv("EOM_NO_THREADS"))
      return fail(11); /* diagnostic: EAGAIN */
    if (!stack || !(frame || cur_save_frame()))
      return fail(22);
    if ((flags & EOM_CLONE_PARENT_SETTID) && !ptid)
      return fail(14);
    if ((flags & (EOM_CLONE_CHILD_SETTID | EOM_CLONE_CHILD_CLEARTID)) && !ctid)
      return fail(14);
    if (eom_thread_reserve())
      return RET(-1);
    thread_start_t *t = calloc(1, sizeof(*t));
    if (!t) {
      eom_thread_refund();
      return fail(12);
    }
    t->stack = stack;
    t->tls = (flags & EOM_CLONE_SETTLS) ? tls : 0;
    t->ctid = ctid;
    t->flags = flags;
    t->tid = eom_allocate_guest_tid();
    /* register state at the svc: saved by the trampoline */
    {
      uint64_t *sa = frame ? (uint64_t *)frame : cur_save_frame();
      t->regs[0] = sa[256 / 8]; /* x1 */
      for (int i = 2; i <= 27; i++)
        t->regs[i - 1] = sa[(272 + (i - 2) * 8) / 8];
      t->regs[27] = *(uint64_t *)(uintptr_t)sa[480 / 8]; /* x28 is on the guest stack */
      t->regs[28] = sa[488 / 8];                         /* x29 */
      t->regs[29] = sa[496 / 8];                         /* x30 */
      t->regs[30] = resume_pc;                           /* child entry: svc+4 */
    }
    int child_tid = t->tid;
    if (pthread_mutex_init(&t->gate, NULL)) {
      free(t);
      eom_thread_refund();
      return fail(11);
    }
    pthread_mutex_lock(&t->gate);
    pthread_t th;
    int e = pthread_create(&th, NULL, thread_starter, t);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,
              "[THR] clone tid=%d flags=%#lx stack=%p ptid=%p tls=%#lx ctid=%p resume=%#lx -> %d\n",
              g_guest_tid ? g_guest_tid : (int)getpid(), flags, stack, (void *)ptid, tls,
              (void *)ctid, resume_pc, e);
    if (e) {
      pthread_mutex_unlock(&t->gate);
      pthread_mutex_destroy(&t->gate);
      free(t);
      eom_thread_refund();
      return fail(11);
    }
    eom_register_guest_tid(child_tid, th);
    /* Leave joinable for the native mapping reaper. */
    if ((flags & EOM_CLONE_PARENT_SETTID) && ptid)
      __atomic_store_n(ptid, child_tid, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&t->gate);
    return child_tid;
  }
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] clone fork flags=%#lx stack=%p\n", flags, stack);
  /* vfork (CLONE_VFORK|CLONE_VM): the parent must not resume until the child
   * execs or exits, because the child is expected to have updated state the
   * parent reads afterwards. A CLOEXEC pipe gives exactly that signal: the
   * child holds the write end, which closes on exec or exit. */
  int is_vfork = (flags & 0x4000UL) != 0;
  int vf_pipe[2] = {-1, -1};
  if (is_vfork && pipe(vf_pipe) != 0)
    vf_pipe[0] = vf_pipe[1] = -1;
  pid_t p = fork_with_timerfd_reset();
  if (p == 0) {
    if (vf_pipe[0] >= 0) {
      close(vf_pipe[0]);
      int high = fcntl(vf_pipe[1], F_DUPFD_CLOEXEC, 900);
      close(vf_pipe[1]);
      /* Um exec real fecharia este fd (CLOEXEC); o exec em processo nao,
       * entao guardamos o numero para fecha-lo na reentrada. */
      if (high >= 0)
        g_vfork_wr_fd = high;
    }
    EOM_WRITE_TP(g_host_tp);
    eom_x18_fork_child();
    /* The child returns through the same executable trampoline as the
     * parent. JIT write mode disables instruction fetch on those pages, and
     * the fork inherits the forking thread's per-thread W^X state, so reset
     * it instead of just nesting out of it. */
    eom_jit_reset_after_fork();
    /* Linux clone installs the requested child stack before returning to
     * userspace. fork() does not, so reproduce that part of the ABI in the
     * saved guest frame. The trampoline uses saved x28 as the address of its
     * original-stack marker when restoring SP; move that marker to stack-8
     * while preserving the guest's actual x28 value there. */
    if (stack && frame) {
      uint64_t *saved = (uint64_t *)frame;
      uint64_t marker = saved[480 / sizeof(uint64_t)];
      uintptr_t child_sp = (uintptr_t)stack;
      /* The trampoline stores { x28, x16 } at marker and resumes with
       * SP = marker + 16: place both slots below the child stack. */
      if (marker && child_sp >= 16) {
        uint64_t *child_marker = (uint64_t *)(child_sp - 16);
        child_marker[0] = *(uint64_t *)(uintptr_t)marker;
        child_marker[1] = *(uint64_t *)(uintptr_t)(marker + 8);
        saved[480 / sizeof(uint64_t)] = (uint64_t)(uintptr_t)child_marker;
      }
    }
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] fork child pid=%d stack=%p frame=%p\n", getpid(), stack, frame);
  } else if (p > 0 && vf_pipe[1] >= 0) {
    close(vf_pipe[1]);
    /* vfork real retorna quando o filho imediato executa ou termina. O
     * pipe cobre o exec (CLOEXEC), mas um descendente pode herda-lo - no
     * timeout do BusyBox o neto daemon fica vivo e segurava o pai por
     * segundos. EVFILT_PROC/NOTE_EXIT avisa a saida do filho imediato. */
    int kq = kqueue();
    int watch = 0;
    if (kq >= 0) {
      struct kevent ev;
      EV_SET(&ev, (uintptr_t)p, EVFILT_PROC, EV_ADD | EV_ENABLE | EV_ONESHOT, NOTE_EXIT, 0, 0);
      if (kevent(kq, &ev, 1, NULL, 0, NULL) == 0)
        watch = 1;
      else
        watch = -1; /* filho ja saiu: nao ha o que esperar */
    }
    if (watch != -1) {
      struct pollfd pf[2];
      int n = 0;
      pf[n].fd = vf_pipe[0];
      pf[n].events = POLLIN;
      n++;
      if (watch) {
        pf[n].fd = kq;
        pf[n].events = POLLIN;
        n++;
      }
      while (poll(pf, (nfds_t)n, -1) < 0 && errno == EINTR)
        ;
      if (getenv("EOM_DEBUG_EXEC"))
        fprintf(stderr, "[VFDBG] poll n=%d rev=%d/%d child=%d\n", n, pf[0].revents,
                n > 1 ? pf[1].revents : -1, (int)p);
    }
    if (kq >= 0)
      close(kq);
    close(vf_pipe[0]);
    if (getenv("EOM_DEBUG_EXEC"))
      fprintf(stderr, "[EXECDBG] vfork parent resumed pid=%d child=%d\n", getpid(), (int)p);
  }
  return p == -1 ? RET(p) : (long)p;
}
#else
long hook_clone(unsigned long flags, void *stack, int *ptid, unsigned long tls, int *ctid,
                unsigned long unused_x5, unsigned long resume_pc, void *frame) {
  (void)flags;
  (void)stack;
  (void)ptid;
  (void)tls;
  (void)ctid;
  (void)unused_x5;
  (void)resume_pc;
  (void)frame;
  return -38; /* x86-64 uses do_clone in its architecture dispatcher. */
}
#endif
/* O convidado fala Linux: AF_INET6 e 10; no Darwin e 30. */
static int lin_domain_to_mac(int d) { return d == 10 ? AF_INET6 : d; }

/* ------------------------------------------------------------------
 * --net: o acesso IP fica limitado as interfaces permitidas.
 * Sem nenhuma interface, sockets IP sao negados; com exatamente uma, o
 * socket e preso a ela (IP_BOUND_IF/IPV6_BOUND_IF). Com varias, bind de
 * endereco e connect/sendto sao conferidos pela interface de origem.
 * ------------------------------------------------------------------ */
static int net_ip_domain(int domain) { return domain == AF_INET || domain == 10; }

static const char *net_addr_iface(const struct sockaddr *sa) {
  struct ifaddrs *ifap = lfs_ifaddrs();
  if (!sa || !ifap)
    return NULL;
  for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != sa->sa_family)
      continue;
    if (sa->sa_family == AF_INET) {
      if (!memcmp(&((struct sockaddr_in *)i->ifa_addr)->sin_addr,
                  &((const struct sockaddr_in *)sa)->sin_addr, 4))
        return i->ifa_name;
    } else if (sa->sa_family == AF_INET6) {
      struct sockaddr_in6 *a = (struct sockaddr_in6 *)i->ifa_addr;
      const struct sockaddr_in6 *b = (const struct sockaddr_in6 *)sa;
      if (!memcmp(&a->sin6_addr, &b->sin6_addr, 16) &&
          (!b->sin6_scope_id || a->sin6_scope_id == b->sin6_scope_id))
        return i->ifa_name;
    }
  }
  return NULL;
}

/* Interface que o kernel escolheria para dst: connect UDP e olha a origem. */
static const char *net_dst_iface(const struct sockaddr *dst, socklen_t len) {
  int fd = socket(dst->sa_family, SOCK_DGRAM, 0);
  if (fd < 0)
    return NULL;
  const char *name = NULL;
  if (connect(fd, dst, len) == 0) {
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &sl) == 0)
      name = net_addr_iface((struct sockaddr *)&ss);
  }
  close(fd);
  return name;
}

static int net_wildcard(const struct sockaddr *sa) {
  if (sa->sa_family == AF_INET)
    return ((const struct sockaddr_in *)sa)->sin_addr.s_addr == 0;
  if (sa->sa_family == AF_INET6) {
    static const struct in6_addr zero;
    return !memcmp(&((const struct sockaddr_in6 *)sa)->sin6_addr, &zero, 16);
  }
  return 0;
}

static int net_bind_allowed(const struct sockaddr *sa) {
  if (!sa || (sa->sa_family != AF_INET && sa->sa_family != AF_INET6))
    return 1;
  if (lfs_net_all())
    return 1;
  /* A wildcard listener cannot be constrained to several interfaces at once.
   * A single-interface socket is pinned in hook_socket(); multiple-interface
   * allow-lists must bind an address owned by one of their allowed interfaces.
   * An ephemeral-port wildcard bind (port 0) is not a listener: it only picks a
   * source port, and outbound destinations are still checked per packet, so
   * resolvers and UDP clients must be allowed to do it. */
  if (net_wildcard(sa)) {
    if (sa->sa_family == AF_INET &&
        ((const struct sockaddr_in *)sa)->sin_port == 0)
      return 1;
    if (sa->sa_family == AF_INET6 &&
        ((const struct sockaddr_in6 *)sa)->sin6_port == 0)
      return 1;
    return lfs_net_count() == 1;
  }
  const char *owner = net_addr_iface(sa);
  if (!owner)
    return 1; /* endereco inexistente: o kernel recusa depois */
  return lfs_iface_allowed(owner);
}

static int net_dst_allowed(const struct sockaddr *sa, socklen_t len) {
  if (!sa || (sa->sa_family != AF_INET && sa->sa_family != AF_INET6))
    return 1;
  if (lfs_net_all())
    return 1;
  if (!lfs_net_count())
    return 0;
  const char *iface = net_dst_iface(sa, len);
  if (!iface)
    return 0; /* sem interface de saída identificável: fail closed */
  return lfs_iface_allowed(iface);
}

static int net_pin_iface(int fd, int mac_domain) {
  if (lfs_net_count() != 1)
    return 0;
  const char *name = lfs_net_iface(0);
  unsigned idx = name ? if_nametoindex(name) : 0;
  if (!idx)
    return -1;
  if (mac_domain == AF_INET)
    return setsockopt(fd, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof(idx));
  if (mac_domain == AF_INET6)
    return setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &idx, sizeof(idx));
  return 0;
}

/* Linux socket/accept flags are not native Darwin socket type flags. */
static int socket_host_flags(int flags) {
  if (flags & ~(0x800 | 0x80000))
    return -1;
  return (flags & 0x800 ? O_NONBLOCK : 0) | (flags & 0x80000 ? O_CLOEXEC : 0);
}

static long close_socket_error(int fd) {
  int saved = errno;
  close(fd);
  return fail(to_linux_errno(saved));
}

long hook_socket(int domain, int type, int protocol) {
  int host_flags = socket_host_flags(type & ~0xf);
  if (host_flags < 0)
    return fail(22);
  if (domain == 16 /* AF_NETLINK */) {
    int fd = nl_socket();
    if (elf_debug())
      fprintf(stderr, "[DBG] netlink socket -> %d\n", fd);
    return fd < 0 ? fail(97) : fd;
  }
  if (net_ip_domain(domain) && !lfs_net_all() && !lfs_net_count())
    return fail(13); /* EACCES: chroot sem --net */
  int mac_domain = lin_domain_to_mac(domain);
  long r = RET(socket(mac_domain, type & 0xf, protocol));
  if (r >= 0) {
    /* Linux mete SOCK_CLOEXEC (0x80000) e SOCK_NONBLOCK (0x800) no type;
     * o Darwin nao os aceita ali. */
    if (eom_host_fd_flags((int)r, host_flags) < 0)
      return close_socket_error((int)r);
    if (net_ip_domain(domain) && net_pin_iface((int)r, mac_domain) < 0) {
      close((int)r);
      return fail(13);
    }
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] socket(dom=%d,type=%x,proto=%d) -> %ld\n", domain, type, protocol, r);
  return r;
}
long hook_socket_stub(void) { return fail(97); /* EAFNOSUPPORT */ }
long hook_shutdown(int fd, int how) { return RET(shutdown(fd, how)); }

/* ------------------------------------------------------------------
 * Traducao de sockaddr Linux <-> Darwin.
 * Linux: sa_family (2 bytes) + dados. Darwin: sa_len (1) + sa_family (1)
 * + dados. Os offsets de porta/endereco coincidem a partir do byte 2.
 * ------------------------------------------------------------------ */
static socklen_t lin_to_mac_sockaddr(const void *sa, long salen, struct sockaddr_storage *ss) {
  memset(ss, 0, sizeof(*ss));
  if (!sa || salen < 2)
    return 0;
  uint16_t fam;
  memcpy(&fam, sa, sizeof(fam));
  const uint8_t *b = (const uint8_t *)sa;
  if (fam == AF_UNIX) {
    struct sockaddr_un *u = (struct sockaddr_un *)ss;
    u->sun_family = AF_UNIX;
    size_t plen = (salen > 2) ? (size_t)salen - 2 : 0;
    size_t max = sizeof(u->sun_path) - 1;
    if (plen > max)
      plen = max;
    memcpy(u->sun_path, b + 2, plen);
    u->sun_path[plen] = 0;
    /* Abstract names are length-delimited on Linux (a trailing NUL is part of
     * the name when the guest passes one). Keep the exact guest byte count so
     * map_unix_sockaddr_ex does not invent a NUL; a pathname needs the NUL. */
    u->sun_len = (uint8_t)(offsetof(struct sockaddr_un, sun_path) + plen +
                          (plen && b[2] == 0 ? 0 : 1));
    return u->sun_len;
  }
  if (fam == AF_INET) {
    if (salen < 16)
      return 0;
    struct sockaddr_in *in = (struct sockaddr_in *)ss;
    in->sin_len = sizeof(*in);
    in->sin_family = AF_INET;
    memcpy(&in->sin_port, b + 2, 2);
    memcpy(&in->sin_addr, b + 4, 4);
    return sizeof(*in);
  }
  if (fam == 10) {
    if (salen < 28)
      return 0;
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
  if (n > sizeof(*ss))
    n = sizeof(*ss);
  memcpy(ss, sa, n);
  ss->ss_family = (sa_family_t)fam;
  ss->ss_len = (uint8_t)n;
  return (socklen_t)n;
}

/* Caminhos de sockets AF_UNIX precisam ser resolvidos dentro da raiz do
 * convidado: o bind/connect do screen, por exemplo, usa /root/.screen/...,
 * que so existe no chroot. Sockets abstratos (sun_path[0] == 0) nao existem
 * no Darwin: o nome vira um socket de arquivo no namespace da sessao
 * (abstract_unix.c) e owner_path devolve esse caminho para o bind registrar
 * a posse. */
static socklen_t map_unix_sockaddr_ex(struct sockaddr_storage *ss, socklen_t sl,
                                     char *owner_path, size_t owner_cap) {
  struct sockaddr_un *u = (struct sockaddr_un *)ss;
  if (owner_path && owner_cap)
    owner_path[0] = 0;
  if (!sl || u->sun_family != AF_UNIX)
    return sl;
  if (!u->sun_path[0]) {
    size_t plen = sl > offsetof(struct sockaddr_un, sun_path)
                      ? (size_t)sl - offsetof(struct sockaddr_un, sun_path)
                      : 0;
    if (!plen || plen > sizeof(u->sun_path))
      return sl;
    char path[EOM_PATH_CAP];
    if (eom_abstract_path((const uint8_t *)u->sun_path + 1, plen - 1, path, sizeof(path)))
      return sl;
    size_t n = strlen(path);
    if (n >= sizeof(u->sun_path))
      return sl;
    memcpy(u->sun_path, path, n);
    u->sun_path[n] = 0;
    u->sun_len = (uint8_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
    if (owner_path && owner_cap)
      snprintf(owner_path, owner_cap, "%s", path);
    if (elf_debug())
      fprintf(stderr, "[ABS] bind/connect name=%zu -> %s\n", plen - 1, path);
    return (socklen_t)u->sun_len;
  }
  char mapped[EOM_PATH_CAP];
  const char *p = map_guest_path_at(-100, u->sun_path, 0, mapped, sizeof(mapped));
  if (!p)
    return sl;
  size_t n = strlen(p);
  if (n >= sizeof(u->sun_path))
    n = sizeof(u->sun_path) - 1;
  memcpy(u->sun_path, p, n);
  u->sun_path[n] = 0;
  u->sun_len = (uint8_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
  return (socklen_t)u->sun_len;
}

static socklen_t map_unix_sockaddr(struct sockaddr_storage *ss, socklen_t sl) {
  return map_unix_sockaddr_ex(ss, sl, NULL, 0);
}

static long mac_to_lin_sockaddr(const struct sockaddr *sa, socklen_t salen, void *out,
                                long outlen) {
  if (!sa || salen < 2 || outlen < 0)
    return 0;
  /* Build the Linux address separately, then copy only the caller's
   * capacity. Linux reports the complete address length on truncation. */
  uint8_t b[128] = {0};
  size_t n;
  uint16_t family = sa->sa_family;
  if (sa->sa_family == AF_INET && salen >= sizeof(struct sockaddr_in)) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
    memcpy(b + 2, &in->sin_port, 2);
    memcpy(b + 4, &in->sin_addr, 4);
    n = 16;
  } else if (sa->sa_family == AF_INET6 && salen >= sizeof(struct sockaddr_in6)) {
    const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
    family = 10;
    memcpy(b + 2, &in6->sin6_port, 2);
    memcpy(b + 4, &in6->sin6_flowinfo, 4);
    memcpy(b + 8, &in6->sin6_addr, 16);
    memcpy(b + 24, &in6->sin6_scope_id, 4);
    n = 28;
  } else if (sa->sa_family == AF_UNIX) {
    const struct sockaddr_un *u = (const struct sockaddr_un *)sa;
    int aname = eom_abstract_is_path(u->sun_path)
                    ? eom_abstract_name(u->sun_path, b + 3, sizeof(b) - 3)
                    : -1;
    if (aname >= 0) { /* abstract socket: Linux reports the leading NUL */
      b[2] = 0;
      n = 3 + (size_t)aname;
      if (elf_debug())
        fprintf(stderr, "[ABS] reverse %s -> name=%d\n", u->sun_path, aname);
    } else {
      size_t plen = salen > offsetof(struct sockaddr_un, sun_path)
                        ? (size_t)salen - offsetof(struct sockaddr_un, sun_path)
                        : 0;
      if (plen > sizeof(u->sun_path))
        plen = sizeof(u->sun_path);
      /* The guest bound a guest path; Darwin knows the host path behind it. */
      char back[EOM_PATH_CAP];
      if (plen && u->sun_path[0] &&
          eom_path_reverse(g_chroot_dir, NULL, u->sun_path, back, sizeof(back)) == 0) {
        size_t bl = strlen(back);
        if (bl > sizeof(b) - 2)
          bl = sizeof(b) - 2;
        memcpy(b + 2, back, bl);
        n = bl + 2;
      } else {
        memcpy(b + 2, u->sun_path, plen);
        n = plen + 2;
      }
    }
  } else {
    n = salen < sizeof(b) ? (size_t)salen : sizeof(b);
    memcpy(b, sa, n);
  }
  memcpy(b, &family, sizeof(family));
  if (out && outlen)
    memcpy(out, b, (size_t)outlen < n ? (size_t)outlen : n);
  return (long)n;
}

long hook_connect(int fd, const void *sa, long salen) {
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  if (!sl)
    return fail(sa ? 22 : 14);
  char abstract_path[EOM_PATH_CAP];
  sl = map_unix_sockaddr_ex(&ss, sl, abstract_path, sizeof(abstract_path));
  if (!net_dst_allowed((struct sockaddr *)&ss, sl))
    return fail(101);
  long r = RET(connect(fd, (struct sockaddr *)&ss, sl));
  /* Linux: nothing listening on an abstract name -> ECONNREFUSED. Darwin
   * only knows the socket file is gone: ENOENT. */
  if (r == -2 /* ENOENT */ && abstract_path[0])
    r = fail(111);
  if (elf_debug())
    fprintf(stderr, "[DBG] connect(fd=%d,fam=%d,salen=%ld) -> %ld\n", fd,
            sl ? ((struct sockaddr *)&ss)->sa_family : -1, salen, r);
  return r;
}
long hook_bind(int fd, const void *sa, long salen) {
  if (nl_is_fd(fd))
    return 0;
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  if (!sl)
    return fail(sa ? 22 : 14);
  char abstract_path[EOM_PATH_CAP];
  sl = map_unix_sockaddr_ex(&ss, sl, abstract_path, sizeof(abstract_path));
  if (!net_bind_allowed((struct sockaddr *)&ss))
    return fail(99); /* EADDRNOTAVAIL */
  long r = RET(bind(fd, (struct sockaddr *)&ss, sl));
  if (r == 0 && abstract_path[0])
    eom_abstract_owner_add(fd, abstract_path);
  return r;
}
long hook_accept(int fd, void *sa, void *salenp) {
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  long r = RET(accept(fd, (struct sockaddr *)&ss, &sl));
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa, *(int *)salenp);
  return r;
}
long hook_accept4(int fd, void *sa, void *salenp, int flags) {
  int host_flags = socket_host_flags(flags);
  if (host_flags < 0)
    return fail(22);
  long r = hook_accept(fd, sa, salenp);
  if (r >= 0 && eom_host_fd_flags((int)r, host_flags) < 0)
    return close_socket_error((int)r);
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
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa, *(int *)salenp);
  return r;
}
long hook_getpeername(int fd, void *sa, void *salenp) {
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  long r = RET(getpeername(fd, (struct sockaddr *)&ss, &sl));
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa, *(int *)salenp);
  return r;
}
static uint16_t g_icmp_id[1024];

long hook_sendto(int fd, const void *buf, size_t len, int flags, const void *sa, long salen) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (nl_is_fd(fd))
    return nl_sendto(fd, buf, len);
  struct sockaddr_storage ss;
  socklen_t sl = lin_to_mac_sockaddr(sa, salen, &ss);
  if (sa && !sl)
    return fail(22);
  if (sl)
    sl = map_unix_sockaddr(&ss, sl);
  if (sl && !net_dst_allowed((struct sockaddr *)&ss, sl))
    return fail(101);
  long r;
  /* ping: guarda o id ICMP enviado -- o kernel do macOS reescreve o id
   * no wire; no Linux ele e restaurado na recepcao. */
  if (len >= 8 && fd >= 0 && fd < 1024) {
    const unsigned char *b = (const unsigned char *)buf;
    if (b[0] == 8 && b[1] == 0)
      g_icmp_id[fd] = (uint16_t)((b[4] << 8) | b[5]);
  }
  if (!sl)
    r = RET(send(fd, buf, len, eom_host_msg_flags(flags)));
  else
    r = RET(sendto(fd, buf, len, eom_host_msg_flags(flags), (struct sockaddr *)&ss, sl));
  if (elf_debug()) {
    const unsigned char *b = (const unsigned char *)buf;
    fprintf(stderr,
            "[DBG] sendto(fd=%d,len=%zu,sa=%p,salen=%ld) -> %ld hdr=%02x %02x"
            " %02x%02x id=%02x%02x seq=%02x%02x\n",
            fd, len, sa, salen, r, len > 0 ? b[0] : 0, len > 1 ? b[1] : 0, len > 2 ? b[2] : 0,
            len > 3 ? b[3] : 0, len > 4 ? b[4] : 0, len > 5 ? b[5] : 0, len > 6 ? b[6] : 0,
            len > 7 ? b[7] : 0);
  }
  return r;
}
/* Flags de mensagem: Linux e Darwin usam bits diferentes para os mesmos
 * conceitos (DONTWAIT 0x40/0x80, WAITALL 0x100/0x40, TRUNC 0x20/0x10...). */
long hook_recvfrom(int fd, void *buf, size_t len, int flags, void *sa, void *salenp) {
  if (nl_is_fd(fd)) {
    int native = (flags & 2 ? MSG_PEEK : 0) | (flags & 0x40 ? MSG_DONTWAIT : 0);
    if (elf_debug())
      fprintf(stderr, "[DBG] nl recv fd=%d len=%zu flags=%x\n", fd, len, flags);
    if (!(native & MSG_DONTWAIT)) {
      /* Responses are generated synchronously by sendto; once the queue is
       * empty nothing can arrive later. Wait briefly for a signal instead
       * of blocking the guest forever. */
      struct pollfd wp = {fd, POLLIN, 0};
      if (poll(&wp, 1, 50) <= 0)
        return fail(11); /* EAGAIN */
    }
    if ((flags & 0x22) == 0x22 && len == 0)
      return (long)nl_pending(fd);
    long n = RET(recv(fd, buf, len, native));
    if (n > 0 && !(flags & 2))
      nl_consumed(fd, (size_t)n);
    if (elf_debug())
      fprintf(stderr, "[DBG] nl received %ld\n", n);
    if (n >= 0 && sa && salenp) {
      uint32_t *cap = salenp;
      uint16_t sender[6] = {16}; /* sockaddr_nl: kernel port zero */
      memcpy(sa, sender, *cap < sizeof(sender) ? *cap : sizeof(sender));
      *cap = sizeof(sender);
    }
    return n;
  }
  struct sockaddr_storage ss;
  socklen_t sl = sizeof(ss);
  if (elf_debug())
    fprintf(stderr, "[DBG] recvfrom-in fd=%d len=%zu flags=%x\n", fd, len, flags);
  /* Sem timeout curto: no Linux um recvfrom bloqueante so sai por dados
   * ou por sinal (EINTR). O handler do convidado roda no bridge; quando
   * isso acontece devolvemos EINTR como o kernel Linux faria. */
  int mflags = eom_host_msg_flags(flags);
  int nowait = (mflags & MSG_DONTWAIT) != 0;
  if (!nowait) {
    /* O_NONBLOCK vem do fcntl (o c-ares faz assim), nao de MSG_DONTWAIT:
     * nesse caso o poll nao pode esperar nem esconder o EAGAIN. */
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0 && (fl & O_NONBLOCK))
      nowait = 1;
  }
  struct pollfd pfd = {fd, POLLIN, 0};
  int pr;
  /* SO_RCVTIMEO vale para o recv inteiro, nao para cada fatia de poll. */
  uint64_t deadline = 0;
  if (!nowait) {
    struct timeval rto;
    socklen_t rl = sizeof(rto);
    if (getsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rto, &rl) == 0 && (rto.tv_sec || rto.tv_usec)) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      deadline = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec +
                 (uint64_t)rto.tv_sec * 1000000000ull + (uint64_t)rto.tv_usec * 1000ull;
    }
  }
  unsigned bridge_seq = g_sig_bridge_seq, bridge_stop = g_sig_bridge_stop;
  for (;;) {
    if (g_sig_bridge_seq != bridge_seq) {
      if (g_sig_bridge_stop != bridge_stop)
        return fail(4); /* EINTR: a non-restartable handler ran */
      bridge_seq = g_sig_bridge_seq; /* SA_RESTART: keep waiting */
      bridge_stop = g_sig_bridge_stop;
    }
    if (g_guest_sig_interrupt && g_guest_sig_interrupt())
      return fail(4); /* HVF: pending signal without SA_RESTART */
    int slice = nowait ? 0 : 50;
    if (deadline) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      uint64_t n = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      if (n >= deadline)
        return fail(11); /* EAGAIN: timeout do socket */
      int rem = (int)((deadline - n) / 1000000);
      if (rem < slice)
        slice = rem;
      if (slice < 0)
        slice = 0;
    }
    pr = poll(&pfd, 1, slice);
    if (pr > 0)
      break;
    if (pr == 0 && nowait)
      return fail(11); /* EAGAIN, como MSG_DONTWAIT */
    if (pr < 0 && errno == EINTR)
      continue;
    if (pr < 0)
      return fail(4);
  }
  long r = RET(recvfrom(fd, buf, len, mflags, (struct sockaddr *)&ss, &sl));
  if (r >= 20) {
    /* Sockets ICMP SOCK_DGRAM: o macOS entrega o header IPv4, o Linux
     * nao. Confirmamos o tipo para nunca tocar em UDP/TCP. */
    unsigned char *b = (unsigned char *)buf;
    int st = 0;
    socklen_t stl = sizeof(st);
    if ((b[0] >> 4) == 4 && b[9] == 1 /* ICMP */ &&
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &st, &stl) == 0 && st == SOCK_DGRAM) {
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
      for (long i = 0; i < r && i < 96; i++)
        fprintf(stderr, " %02x", b[i]);
      fprintf(stderr, "\n");
    }
    fprintf(stderr,
            "[DBG] recvfrom(fd=%d) -> %ld ip_type=%02x icmp_type=%d id=%02x%02x"
            " seq=%02x%02x saved_id=%04x\n",
            fd, r, r > 0 ? b[0] : -1, ic + 1 < r ? b[ic] : -1, ic + 5 < r ? b[ic + 4] : 0,
            ic + 5 < r ? b[ic + 5] : 0, ic + 7 < r ? b[ic + 6] : 0, ic + 7 < r ? b[ic + 7] : 0,
            fd >= 0 && fd < 1024 ? g_icmp_id[fd] : 0);
  }
  if (r >= 0 && salenp)
    *(int *)salenp = (int)mac_to_lin_sockaddr((struct sockaddr *)&ss, sl, sa, *(int *)salenp);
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
    if (name) {
      sl = lin_to_mac_sockaddr((void *)(uintptr_t)name, namelen, &ss);
      if (!sl) {
        last = fail(22);
        break;
      }
      if (!net_dst_allowed((struct sockaddr *)&ss, sl)) {
        last = fail(101);
        break;
      }
    }
    struct msghdr dm;
    memset(&dm, 0, sizeof(dm));
    dm.msg_iov = (struct iovec *)(uintptr_t)iov;
    dm.msg_iovlen = (int)iovlen;
    if (sl) {
      dm.msg_name = &ss;
      dm.msg_namelen = sl;
    }
    long r = RET(sendmsg(fd, &dm, eom_host_msg_flags(flags)));
    if (r < 0) {
      last = r;
      break;
    }
    *(uint32_t *)(p + 56) = (uint32_t)r;
    sent++;
  }
  return sent ? sent : last;
}

/* msghdr/cmsghdr do Linux AArch64 usam size_t (8 bytes) para
 * msg_iovlen/msg_controllen/cmsg_len e alinhamento 8; o Darwin usa
 * int/socklen_t e alinhamento 4. Traduzimos campo a campo. */
struct linux_msghdr {
  void *msg_name;
  unsigned int msg_namelen;
  unsigned int __pad0;
  void *msg_iov;
  unsigned long msg_iovlen;
  void *msg_control;
  unsigned long msg_controllen;
  int msg_flags;
  int __pad1;
};
struct linux_cmsghdr {
  size_t cmsg_len;
  int cmsg_level;
  int cmsg_type;
};
#define LIN_CMSG_ALIGN(n) (((n) + 7) & ~(size_t)7)
#define MAC_CMSG_ALIGN(n) (((n) + 3) & ~(size_t)3)

/* SO_PASSCRED (Linux SOL_SOCKET opt 16): Darwin has no SCM_CREDENTIALS, so
 * remember which sockets asked for the sender credentials and synthesize the
 * cmsg on recvmsg from the socket peer. Chromium's zygote pid oracle depends
 * on it: without the sender pid the browser never acknowledges the forked
 * child and the zygote kills it (no renderer, blank window). */
#define EOM_PASSCRED_MAX 4096
static unsigned char g_passcred[EOM_PASSCRED_MAX];
static int passcred_fd(long fd) {
  return fd >= 0 && fd < EOM_PASSCRED_MAX && g_passcred[fd];
}

static size_t cmsg_lin_to_mac(const void *lin, size_t linlen, void *mac, size_t maclen) {
  size_t off = 0, used = 0;
  while (off + sizeof(struct linux_cmsghdr) <= linlen) {
    const struct linux_cmsghdr *lc = (const struct linux_cmsghdr *)((const char *)lin + off);
    if (lc->cmsg_len < sizeof(*lc) || off + lc->cmsg_len > linlen)
      break;
    /* Darwin has no SCM_CREDENTIALS (Linux SOL_SOCKET=1, type 2); passing it
     * to sendmsg fails with EINVAL and breaks clients that send creds. */
    if (lc->cmsg_level == 1 && lc->cmsg_type == 2) {
      off += LIN_CMSG_ALIGN(lc->cmsg_len);
      continue;
    }
    size_t data = lc->cmsg_len - sizeof(*lc);
    /* The caller may size the buffer with CMSG_LEN (no trailing padding);
     * only the next header needs the aligned space. */
    if (used + CMSG_LEN(data) > maclen)
      break;
    struct cmsghdr *mc = (struct cmsghdr *)((char *)mac + used);
    mc->cmsg_len = CMSG_LEN(data);
    /* Linux SOL_SOCKET = 1; Darwin = 0xffff (SCM_RIGHTS idem). */
    mc->cmsg_level = lc->cmsg_level == 1 ? SOL_SOCKET : lc->cmsg_level;
    mc->cmsg_type = lc->cmsg_type;
    memcpy(CMSG_DATA(mc), (const char *)lc + sizeof(*lc), data);
    used = MAC_CMSG_ALIGN(used + mc->cmsg_len);
    off += LIN_CMSG_ALIGN(lc->cmsg_len);
  }
  return used;
}

/* EOM_DEBUG_FD: a close() that fails with EBADF means someone closed the
 * descriptor twice. Remember recent successful closes to name the first. */
static struct { int fd, pid; uintptr_t pc; } g_close_ring[64];
static unsigned g_close_ring_pos;
static void close_note(int fd, uintptr_t pc) {
  g_close_ring[g_close_ring_pos++ % 64] = (typeof(g_close_ring[0])){fd, getpid(), pc};
}
static void close_report_ebadf(int fd) {
  for (unsigned i = 1; i <= 64; i++) {
    typeof(g_close_ring[0]) *e = &g_close_ring[(g_close_ring_pos - i) % 64];
    if (e->fd == fd && e->pid == getpid()) {
      uintptr_t off = 0;
      const char *m = e->pc ? eom_module_name(e->pc - 4, &off) : NULL;
      fprintf(stderr, "[FD] close(%d) EBADF; earlier close from %s+%#llx\n", fd,
              m ? m : "?", (unsigned long long)off);
      return;
    }
  }
  fprintf(stderr, "[FD] close(%d) EBADF; no earlier close recorded\n", fd);
}
static size_t cmsg_mac_to_lin(const void *mac, size_t maclen, void *lin, size_t linlen) {
  size_t off = 0, used = 0;
  while (off + sizeof(struct cmsghdr) <= maclen) {
    const struct cmsghdr *mc = (const struct cmsghdr *)((const char *)mac + off);
    if (mc->cmsg_len < sizeof(*mc) || off + mc->cmsg_len > maclen)
      break;
    size_t data = mc->cmsg_len - sizeof(*mc);
    size_t lin_cmsg = sizeof(struct linux_cmsghdr) + data;
    if (used + lin_cmsg > linlen)
      break;
    struct linux_cmsghdr *lc = (struct linux_cmsghdr *)((char *)lin + used);
    lc->cmsg_len = lin_cmsg;
    lc->cmsg_level = mc->cmsg_level == SOL_SOCKET ? 1 : mc->cmsg_level;
    lc->cmsg_type = mc->cmsg_type;
    memcpy((char *)lc + sizeof(*lc), CMSG_DATA(mc), data);
    if (mc->cmsg_level == SOL_SOCKET && mc->cmsg_type == SCM_RIGHTS &&
        getenv("EOM_DEBUG_FD")) {
      /* EOM_DEBUG_FD: track fds handed to this process over a socket. A
       * number arriving again while its earlier close is recent points at
       * a descriptor closed behind the guest's back. */
      const int *fds = (const int *)(const void *)CMSG_DATA(mc);
      for (size_t k = 0; k < data / sizeof(int); k++) {
        fprintf(stderr, "[FD] recv pid=%d fd=%d", (int)getpid(), fds[k]);
        for (unsigned r = 1; r <= 64; r++) {
          typeof(g_close_ring[0]) *e = &g_close_ring[(g_close_ring_pos - r) % 64];
          if (e->fd != fds[k] || e->pid != getpid())
            continue;
          uintptr_t o = 0;
          const char *m = e->pc ? eom_module_name(e->pc - 4, &o) : NULL;
          fprintf(stderr, " (closed from %s+%#llx)", m ? m : "?", (unsigned long long)o);
          break;
        }
      }
      fprintf(stderr, "\n");
    }
    used = LIN_CMSG_ALIGN(used + lin_cmsg);
    off += MAC_CMSG_ALIGN(mc->cmsg_len);
  }
  return used;
}

/* Flags de saida do recvmsg: os bits de truncamento/EOR diferem. */
long hook_sendmsg(int fd, const void *msg, int flags) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  const struct linux_msghdr *m = (const struct linux_msghdr *)msg;
  if (nl_is_fd(fd)) {
    unsigned char tmp[16384];
    size_t n = 0;
    for (size_t i = 0; i < m->msg_iovlen && n < sizeof(tmp); i++) {
      const struct iovec *iv = &((const struct iovec *)m->msg_iov)[i];
      size_t c = iv->iov_len;
      if (c > sizeof(tmp) - n)
        c = sizeof(tmp) - n;
      memcpy(tmp + n, iv->iov_base, c);
      n += c;
    }
    return nl_sendto(fd, tmp, n);
  }
  struct msghdr mm;
  memset(&mm, 0, sizeof(mm));
  mm.msg_iov = m->msg_iov;
  mm.msg_iovlen = (int)m->msg_iovlen;
  struct sockaddr_storage ss;
  if (m->msg_name) {
    mm.msg_namelen = lin_to_mac_sockaddr(m->msg_name, m->msg_namelen, &ss);
    if (!mm.msg_namelen)
      return fail(22);
    mm.msg_namelen = map_unix_sockaddr(&ss, mm.msg_namelen);
    mm.msg_name = &ss;
    if (!net_dst_allowed((struct sockaddr *)&ss, mm.msg_namelen))
      return fail(101);
  }
  unsigned char cbuf[2048];
  if (m->msg_control && m->msg_controllen) {
    size_t n = cmsg_lin_to_mac(m->msg_control, m->msg_controllen, cbuf, sizeof(cbuf));
    if (n) {
      mm.msg_control = cbuf;
      mm.msg_controllen = (socklen_t)n;
    }
  }
  if (elf_debug()) {
    const struct iovec *iv = (const struct iovec *)m->msg_iov;
    const unsigned char *head = iv && iv->iov_base && iv->iov_len ? iv->iov_base : NULL;
    fprintf(stderr, "[MSG] send pid=%d tid=%d fd=%d iov=%zu ctl=%zu head=%02x%02x%02x%02x", (int)getpid(),
            g_guest_tid, fd, (size_t)m->msg_iovlen, (size_t)m->msg_controllen, head ? head[0] : 0,
            head ? head[1] : 0, head ? head[2] : 0, head ? head[3] : 0);
    if (m->msg_control && m->msg_controllen >= sizeof(struct linux_cmsghdr)) {
      const struct linux_cmsghdr *lc = (const struct linux_cmsghdr *)m->msg_control;
      if (lc->cmsg_level == 1 && lc->cmsg_type == 1) {
        int nf = (int)((lc->cmsg_len - sizeof(*lc)) / sizeof(int));
        const int *fds = (const int *)((const char *)lc + sizeof(*lc));
        fprintf(stderr, " fds=");
        for (int k = 0; k < nf && k < 4; k++)
          fprintf(stderr, "%d,", fds[k]);
      }
    }
    fprintf(stderr, "\n");
  }
  int host_flags = eom_host_msg_flags(flags);
  ssize_t sent = sendmsg(fd, &mm, host_flags);
  if (sent < 0 && getenv("EOM_DEBUG_FD"))
    fprintf(stderr, "[MSG] send failed pid=%d fd=%d ctl=%zu errno=%d\n",
            (int)getpid(), fd, (size_t)mm.msg_controllen, errno);
  if (sent < 0 && errno == EMSGSIZE && mm.msg_controllen) {
    /* A full Darwin UNIX stream can reject SCM_RIGHTS with EMSGSIZE even
     * though draining the peer would let the same nonblocking send succeed. */
    const struct cmsghdr *control = CMSG_FIRSTHDR(&mm);
    struct sockaddr_storage local;
    socklen_t local_len = sizeof(local);
    int type;
    socklen_t type_len = sizeof(type);
    int status = (host_flags & MSG_DONTWAIT) ? O_NONBLOCK : fcntl(fd, F_GETFL);
    if (control && control->cmsg_level == SOL_SOCKET && control->cmsg_type == SCM_RIGHTS &&
        status >= 0 && (status & O_NONBLOCK) &&
        getsockname(fd, (struct sockaddr *)&local, &local_len) == 0 &&
        local.ss_family == AF_UNIX &&
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len) == 0 && type == SOCK_STREAM)
      return fail(11); /* Linux EAGAIN */
    errno = EMSGSIZE;
  }
  return RET(sent);
}
static void eventfd_adopt(int fd);
long hook_recvmsg(int fd, void *msg, int flags) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  struct linux_msghdr *m = (struct linux_msghdr *)msg;
  struct sockaddr_storage ss;
  if (nl_is_fd(fd)) {
    /* netlink emulado: o remetente e sempre o kernel (sockaddr_nl) */
    if (m->msg_name && m->msg_namelen >= 12) {
      unsigned char *p = m->msg_name;
      memset(p, 0, 12);
      *(uint16_t *)p = 16;
      m->msg_namelen = 12;
    }
    struct msghdr mm;
    memset(&mm, 0, sizeof(mm));
    mm.msg_iov = m->msg_iov;
    mm.msg_iovlen = (int)m->msg_iovlen;
    const struct iovec *iv = (const struct iovec *)m->msg_iov;
    size_t iovtot = 0;
    for (unsigned i = 0; i < m->msg_iovlen && iv; i++)
      iovtot += iv[i].iov_len;
    /* libnetlink dimensiona o buffer com recvmsg(MSG_PEEK|MSG_TRUNC, iov=0).
     * O Darwin devolve 0 nesse caso; informamos o que esta pendente. */
    if ((flags & 0x22) == 0x22 && iovtot == 0)
      return (long)nl_pending(fd);
    /* The synthetic netlink peer can never send more after the generated
     * reply: a blocking recvmsg would sleep forever. Bound the wait and
     * report EAGAIN, like a non-blocking socket (same rule as recvfrom). */
    if (!(flags & 0x40)) { /* !MSG_DONTWAIT */
      struct pollfd wp = {fd, POLLIN, 0};
      if (poll(&wp, 1, 50) <= 0)
        return fail(11);
    }
    long r = RET(recvmsg(fd, &mm, eom_host_msg_flags(flags)));
    if (r > 0 && !(flags & 2))
      nl_consumed(fd, (size_t)r);
    if (elf_debug())
      fprintf(stderr, "[DBG] nl recvmsg -> %ld\n", r);
    return r;
  }
  struct msghdr mm;
  memset(&mm, 0, sizeof(mm));
  mm.msg_iov = m->msg_iov;
  mm.msg_iovlen = (int)m->msg_iovlen;
  mm.msg_name = &ss;
  mm.msg_namelen = sizeof(ss);
  unsigned char cbuf[2048];
  size_t guest_ctrl = m->msg_control ? m->msg_controllen : 0;
  if (guest_ctrl) {
    mm.msg_control = cbuf;
    mm.msg_controllen = guest_ctrl < sizeof(cbuf) ? (socklen_t)guest_ctrl : (socklen_t)sizeof(cbuf);
  }
  long r = RET(recvmsg(fd, &mm, eom_host_msg_flags(flags)));
  if (r >= 0) {
    if (getenv("EOM_DEBUG_CRED")) {
      struct sockaddr_un su;
      socklen_t sl = sizeof(su);
      if (getsockname(fd, (struct sockaddr *)&su, &sl) == 0 && su.sun_family == AF_UNIX) {
        pid_t pp = -1, ep = -1;
        socklen_t pl = sizeof(pp), el = sizeof(ep);
        getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pp, &pl);
        getsockopt(fd, SOL_LOCAL, LOCAL_PEEREPID, &ep, &el);
        fprintf(stderr, "[CRED] recv fd=%d self=%d peerpid=%d peerepid=%d ctrl=%zu r=%ld\n", fd,
                getpid(), (int)pp, (int)ep, mm.msg_controllen, r);
      }
    }
    if (m->msg_name)
      m->msg_namelen = (unsigned int)mac_to_lin_sockaddr((struct sockaddr *)&ss, mm.msg_namelen,
                                                         m->msg_name, m->msg_namelen);
    if (m->msg_control)
      m->msg_controllen = cmsg_mac_to_lin(cbuf, mm.msg_controllen, m->msg_control, guest_ctrl);
    /* Re-identify eventfds received through SCM_RIGHTS: the kernel gave us
     * the same kqueue object, so the shared registry can reconnect it. */
    if (m->msg_control && m->msg_controllen) {
      size_t off = 0;
      while (off + sizeof(struct linux_cmsghdr) <= m->msg_controllen) {
        struct linux_cmsghdr *lc =
            (struct linux_cmsghdr *)((char *)m->msg_control + off);
        if (lc->cmsg_len < sizeof(*lc) || off + lc->cmsg_len > m->msg_controllen)
          break;
        if (lc->cmsg_level == 1 && lc->cmsg_type == 1) { /* SCM_RIGHTS */
          size_t nf = (lc->cmsg_len - sizeof(*lc)) / sizeof(int);
          int *fds = (int *)((char *)lc + sizeof(*lc));
          for (size_t k = 0; k < nf; k++)
            eventfd_adopt(fds[k]);
        }
        off += LIN_CMSG_ALIGN(lc->cmsg_len);
      }
    }
    if (elf_debug()) {
      const struct iovec *iv = (const struct iovec *)m->msg_iov;
      const unsigned char *head = iv && iv->iov_base && iv->iov_len ? iv->iov_base : NULL;
      fprintf(stderr, "[MSG] recv pid=%d tid=%d fd=%d r=%ld ctl=%zu head=%02x%02x%02x%02x", (int)getpid(),
              g_guest_tid, fd, r, (size_t)m->msg_controllen, head ? head[0] : 0,
              head ? head[1] : 0, head ? head[2] : 0, head ? head[3] : 0);
      if (m->msg_control && m->msg_controllen >= sizeof(struct linux_cmsghdr)) {
        const struct linux_cmsghdr *lc = (const struct linux_cmsghdr *)m->msg_control;
        if (lc->cmsg_level == 1 && lc->cmsg_type == 1) {
          int nf = (int)((lc->cmsg_len - sizeof(*lc)) / sizeof(int));
          const int *fds = (const int *)((const char *)lc + sizeof(*lc));
          fprintf(stderr, " fds=");
          for (int k = 0; k < nf && k < 4; k++)
            fprintf(stderr, "%d,", fds[k]);
        }
      }
      if (r > 0 && r <= 16) {
        fprintf(stderr, " bytes:");
        for (long k = 0; k < r; k++)
          fprintf(stderr, " %02x", ((const unsigned char *)iv->iov_base)[k]);
      }
      fprintf(stderr, "\n");
    }
    /* SO_PASSCRED: synthesize the Linux SCM_CREDENTIALS cmsg from the peer,
     * since Darwin never reports sender credentials. */
    if (r > 0 && passcred_fd(fd) && m->msg_control) {
      size_t used = m->msg_controllen;
      size_t need = LIN_CMSG_ALIGN(sizeof(struct linux_cmsghdr) + 12);
      if (used + need <= guest_ctrl) {
        int pid = 0;
        socklen_t pl = sizeof(pid);
        if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &pl) != 0)
          pid = 0;
        struct linux_cmsghdr *lc = (struct linux_cmsghdr *)((char *)m->msg_control + used);
        lc->cmsg_len = sizeof(struct linux_cmsghdr) + 12;
        lc->cmsg_level = 1; /* Linux SOL_SOCKET */
        lc->cmsg_type = 2;  /* SCM_CREDENTIALS */
        int uc[3] = {pid, (int)eom_guest_uid(), (int)eom_guest_gid()};
        memcpy((char *)lc + sizeof(*lc), uc, sizeof(uc));
        m->msg_controllen = used + need;
      }
    }
    m->msg_flags = eom_guest_msg_flags(mm.msg_flags);
  }
  return r;
}
long hook_socketpair(int domain, int type, int protocol, int *sv) {
  int host_flags = socket_host_flags(type & ~0xf);
  if (host_flags < 0)
    return fail(22);
  if (!sv)
    return fail(14);
  int pair[2];
  int host_type = type & 0xf;
  long r = RET(socketpair(lin_domain_to_mac(domain), host_type, protocol, pair));
  /* Darwin has no AF_UNIX SOCK_SEQPACKET. Use a stream pair: it is
   * connection-oriented and reliable, reports EOF when the peer execs or
   * exits, and supports SCM_RIGHTS. A datagram pair would turn the peer's
   * close into ECONNRESET, which breaks Rust's CLOEXEC spawn pipe. Message
   * boundaries are not preserved; callers needing them must frame their
   * messages. */
  if (r < 0 && errno == EPROTONOSUPPORT && host_type == 5 && lin_domain_to_mac(domain) == AF_UNIX)
    r = RET(socketpair(AF_UNIX, SOCK_STREAM, protocol, pair));
  if (r < 0)
    return r;
  if (eom_host_fd_flags(pair[0], host_flags) < 0 || eom_host_fd_flags(pair[1], host_flags) < 0) {
    int saved = errno;
    close(pair[0]);
    close(pair[1]);
    return fail(to_linux_errno(saved));
  }
  sv[0] = pair[0];
  sv[1] = pair[1];
  return 0;
}
/* IPPROTO_IP: numeros Linux -> Darwin */
static int map_ip_opt(int opt) {
  switch (opt) {
  case 1:
    return 3; /* IP_TOS */
  case 2:
    return 4; /* IP_TTL */
  case 4:
    return 1; /* IP_OPTIONS */
  case 12:
    return 24; /* IP_RECVTTL */
  case 32:
    return 9; /* IP_MULTICAST_IF */
  case 33:
    return 10; /* IP_MULTICAST_TTL */
  case 34:
    return 11; /* IP_MULTICAST_LOOP */
  case 35:
    return 12; /* IP_ADD_MEMBERSHIP */
  case 36:
    return 13; /* IP_DROP_MEMBERSHIP */
  default:
    return -1;
  }
}

/* IPPROTO_TCP: numeracao Linux -> Darwin. */
static int map_tcp_opt(int opt) {
  switch (opt) {
  case 3:
    return 0x04; /* TCP_CORK -> TCP_NOPUSH */
  case 4:
    return 0x10; /* TCP_KEEPIDLE -> TCP_KEEPALIVE */
  case 5:
    return 0x101; /* TCP_KEEPINTVL */
  case 6:
    return 0x102; /* TCP_KEEPCNT */
  default:
    return -1;
  }
}

long hook_setsockopt(int fd, int level, int opt, const void *val, long len) {
  if (level == 1)
    level = SOL_SOCKET;
  if (level == 6) { /* IPPROTO_TCP */
    int m = map_tcp_opt(opt);
    if (m > 0)
      opt = m;
  }
  if (level == SOL_SOCKET && opt == 16) { /* SO_PASSCRED */
    int on = 1;
    if (val && len >= (long)sizeof(on))
      memcpy(&on, val, sizeof(on));
    if (fd >= 0 && fd < EOM_PASSCRED_MAX)
      g_passcred[fd] = on != 0;
    return 0;
  }
  /* SO_BINDTODEVICE (Linux 25): traduz para IP_BOUND_IF/IPV6_BOUND_IF. */
  if (level == SOL_SOCKET && opt == 25) {
    char name[IFNAMSIZ] = {0};
    if (!val || len <= 0)
      return fail(14);
    size_t n = (size_t)len < sizeof(name) ? (size_t)len : sizeof(name) - 1;
    memcpy(name, val, n);
    name[n] = 0;
    if (!name[0]) {
      int zero = 0;
      setsockopt(fd, IPPROTO_IP, IP_BOUND_IF, &zero, sizeof(zero));
      setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &zero, sizeof(zero));
      return 0;
    }
    if (!strcmp(name, "lo"))
      snprintf(name, sizeof(name), "lo0");
    if (!lfs_iface_allowed(name))
      return fail(1); /* EPERM */
    unsigned idx = if_nametoindex(name);
    if (!idx)
      return fail(19); /* ENODEV */
    int ok = setsockopt(fd, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof(idx)) == 0;
    int ok6 = setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &idx, sizeof(idx)) == 0;
    return ok || ok6 ? 0 : RET(-1);
  }
  if (level == 0) {
    int m = map_ip_opt(opt);
    if (opt == 8)
      return 0; /* IP_PKTINFO: inexistente no Darwin */
    if (m > 0)
      opt = m;
  }
  if (level == SOL_SOCKET) {
    switch (opt) {
    case 1:
      opt = SO_DEBUG;
      break;
    case 2:
      opt = SO_REUSEADDR;
      break;
    case 5:
      opt = SO_DONTROUTE;
      break;
    case 6:
      opt = SO_BROADCAST;
      break;
    case 9:
      opt = SO_KEEPALIVE;
      break;
    case 10:
      opt = SO_OOBINLINE;
      break;
    case 13:
      opt = SO_LINGER;
      break;
    case 15:
      opt = SO_REUSEPORT;
      break;
    case 18:
      opt = SO_RCVLOWAT;
      break;
    case 19:
      opt = SO_SNDLOWAT;
      break;
    case 20:
      opt = SO_RCVTIMEO;
      break;
    case 21:
      opt = SO_SNDTIMEO;
      break;
    case 29:
      opt = SO_TIMESTAMP;
      break;
    case 7:
    case 32:
      opt = SO_SNDBUF;
      break;
    case 8:
    case 33:
      opt = SO_RCVBUF;
      break;
    }
    /* Timeouts de socket seguem o pedido do convidado: o layout de
     * struct timeval e o mesmo no Linux e no Darwin (64-bit). */
  }
  if (level == 41) { /* IPPROTO_IPV6 */
    if (opt == 26)
      opt = 27; /* IPV6_V6ONLY */
    else if (opt == 67)
      opt = 36; /* IPV6_TCLASS */
  }
  if (elf_debug()) {
    int iv = 0;
    if (val && len >= 4 && len <= 8)
      memcpy(&iv, val, 4);
    fprintf(stderr, "[SETSOCKOPT] fd=%ld lvl=%d opt=%d len=%ld v=%d\n", fd, level, opt, len, iv);
  }
  long r = RET(setsockopt(fd, level, opt, val, (socklen_t)len));
  if (r < 0 && elf_debug())
    fprintf(stderr, "[DBG] setsockopt fd=%ld lvl=%d opt=%d len=%ld -> %ld errno=%d\n", fd, level,
            opt, len, r, errno);
  /* Options without a Darwin equivalent are advisory: the guest does not
   * require them to succeed (sshd, curl and friends continue anyway). */
  if (r < 0 && (level == 0 || level == 6 || level == SOL_SOCKET || level == 41))
    return 0;
  return r;
}
long hook_getsockopt(int fd, int level, int opt, void *val, void *lenp) {
  if (level == 1)
    level = SOL_SOCKET;
  if (level == 6) { /* IPPROTO_TCP */
    int m = map_tcp_opt(opt);
    if (m > 0)
      opt = m;
  }
  if (level == SOL_SOCKET && (opt == 38 || opt == 39)) {
    /* SO_PROTOCOL (38) / SO_DOMAIN (39): nao existem no Darwin. */
    if (!val || !lenp)
      return fail(14);
    int v = 0;
    if (opt == 39) {
      struct sockaddr_storage ss;
      socklen_t sl = sizeof(ss);
      if (getsockname(fd, (struct sockaddr *)&ss, &sl) < 0)
        return RET(-1);
      v = ss.ss_family;
      if (v == AF_INET6)
        v = 10; /* numeracao Linux */
    } else {
      int t = 0;
      socklen_t tl = sizeof(t);
      struct sockaddr_storage ss;
      socklen_t sl = sizeof(ss);
      int dom = getsockname(fd, (struct sockaddr *)&ss, &sl) == 0 ? ss.ss_family : 0;
      if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &t, &tl) < 0)
        return RET(-1);
      v = dom == AF_UNIX ? 0 : t == SOCK_STREAM ? 6 : t == SOCK_DGRAM ? 17 : 0;
    }
    memcpy(val, &v, 4);
    *(socklen_t *)lenp = 4;
    return 0;
  }
  if (level == SOL_SOCKET && opt == 17) { /* SO_PEERCRED */
    /* O Darwin devolve as credenciais do processo host em
     * SOL_LOCAL/LOCAL_PEERCRED. O convidado espera struct ucred
     * {pid,uid,gid} e, dentro do chroot, ve os ids virtuais. */
    if (!val || !lenp)
      return fail(14);
    struct xucred xu;
    socklen_t xl = sizeof(xu);
    struct {
      int pid;
      unsigned int uid, gid;
    } uc = {0, 0, 0};
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERCRED, &xu, &xl) == 0) {
      uc.uid = (unsigned int)xu.cr_uid;
      uc.gid = (unsigned int)xu.cr_gid;
    }
    int pid = 0;
    socklen_t pl = sizeof(pid);
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &pl) == 0)
      uc.pid = pid;
    if (elf_debug())
      fprintf(stderr, "[PEERCRED] caller=%d fd=%d peer=%d uid=%u gid=%u\n", (int)getpid(), fd,
              uc.pid, uc.uid, uc.gid);
    if (g_chroot_dir && *g_chroot_dir && !g_guest_forward_user) {
      if (uc.uid == (unsigned int)getuid())
        uc.uid = 0;
      if (uc.gid == (unsigned int)getgid())
        uc.gid = 0;
      if (eom_hard_mode() == EOM_HARD_MACOS) {
        if (eom_hard_owner_uid() >= 0 && uc.uid == (unsigned int)eom_hard_owner_uid())
          uc.uid = 0;
        if (eom_hard_owner_gid() >= 0 && uc.gid == (unsigned int)eom_hard_owner_gid())
          uc.gid = 0;
      }
    }
    socklen_t want = sizeof(uc);
    if (*(socklen_t *)lenp < want)
      want = *(socklen_t *)lenp;
    memcpy(val, &uc, want);
    *(socklen_t *)lenp = sizeof(uc);
    return 0;
  }
  if (level == SOL_SOCKET && opt == 25) { /* SO_BINDTODEVICE */
    if (!val || !lenp)
      return fail(14);
    const char *name = lfs_net_count() == 1 ? lfs_net_iface(0) : "";
    size_t n = strlen(name) + 1;
    if (n > *(socklen_t *)lenp)
      n = *(socklen_t *)lenp;
    memcpy(val, name, n);
    *(socklen_t *)lenp = (socklen_t)n;
    return 0;
  }
  if (level == 0) {
    int m = map_ip_opt(opt);
    if (m > 0)
      opt = m;
  }
  if (level == SOL_SOCKET) {
    switch (opt) {
    case 3:
      opt = SO_TYPE;
      break;
    case 4:
      opt = SO_ERROR;
      break;
    case 2:
      opt = SO_REUSEADDR;
      break;
    case 9:
      opt = SO_KEEPALIVE;
      break;
    case 6:
      opt = SO_BROADCAST;
      break;
    case 13:
      opt = SO_LINGER;
      break;
    case 15:
      opt = SO_REUSEPORT;
      break;
    case 18:
      opt = SO_RCVLOWAT;
      break;
    case 19:
      opt = SO_SNDLOWAT;
      break;
    case 20:
      opt = SO_RCVTIMEO;
      break;
    case 21:
      opt = SO_SNDTIMEO;
      break;
    case 7:
    case 32:
      opt = SO_SNDBUF;
      break;
    case 8:
    case 33:
      opt = SO_RCVBUF;
      break;
    }
  }
  if (level == 41) {
    if (opt == 26)
      opt = 27;
    else if (opt == 67)
      opt = 36;
  }
#ifndef TCP_CONNECTION_INFO
#define TCP_CONNECTION_INFO 0x106
#endif
  if (level == 6 && opt == 11) { /* TCP_INFO: Darwin has no Linux struct */
    if (!val || !lenp)
      return fail(14);
    struct tcp_connection_info ci;
    socklen_t cl = sizeof(ci);
    if (getsockopt(fd, IPPROTO_TCP, TCP_CONNECTION_INFO, &ci, &cl) < 0)
      return RET(-1);
    /* Linux `struct tcp_info' starts with eight u8 fields followed by
     * u32 fields; the offsets below are the ones callers read (rto, MSS,
     * rtt, rttvar, snd_ssthresh, snd_cwnd). Darwin reports ms. */
    uint8_t ti[256];
    memset(ti, 0, sizeof(ti));
    ti[0] = ci.tcpi_state;
    ti[5] = (uint8_t)ci.tcpi_options;
    ti[6] = (uint8_t)((ci.tcpi_snd_wscale & 0xf) |
                     ((ci.tcpi_rcv_wscale & 0xf) << 4));
    uint32_t v;
#define TI_PUT(off, value) (v = (uint32_t)(value), memcpy(ti + (off), &v, 4))
    TI_PUT(8, ci.tcpi_rto * 1000);
    TI_PUT(16, ci.tcpi_maxseg);
    TI_PUT(68, ci.tcpi_srtt * 1000);
    TI_PUT(72, ci.tcpi_rttvar * 1000);
    TI_PUT(76, ci.tcpi_snd_ssthresh);
    TI_PUT(80, ci.tcpi_snd_cwnd);
#undef TI_PUT
    socklen_t want = *(socklen_t *)lenp;
    if (want > sizeof(ti))
      want = sizeof(ti);
    memcpy(val, ti, want);
    *(socklen_t *)lenp = want;
    return 0;
  }
  return RET(getsockopt(fd, level, opt, val, (socklen_t *)lenp));
}

long hook_sysinfo(void *buf) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  struct linux_sysinfo *si = buf;
  memset(si, 0, sizeof(*si));
  struct timeval bt;
  size_t len = sizeof(bt);
  if (sysctlbyname("kern.boottime", &bt, &len, NULL, 0) == 0)
    si->uptime = (long)(time(NULL) - bt.tv_sec);
  double la[3] = {0, 0, 0};
  getloadavg(la, 3);
  for (int i = 0; i < 3; i++)
    si->loads[i] = (unsigned long)(la[i] * 65536.0); /* SI_LOAD_SHIFT=16 */
  uint64_t mem = 0;
  len = sizeof(mem);
  if (sysctlbyname("hw.memsize", &mem, &len, NULL, 0) == 0)
    si->totalram = mem;
  si->freeram = si->totalram / 4;
  si->mem_unit = 1;
  {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t n = 0;
    if (sysctl(mib, 4, NULL, &n, NULL, 0) == 0)
      si->procs = (unsigned short)(n / sizeof(struct kinfo_proc));
  }
  return 0;
}

long hook_sendfile(int out_fd, int in_fd, long *offset, size_t count) {
  int out_flags = fcntl(out_fd, F_GETFL);
  if (out_flags == -1)
    return RET(-1);
  if ((out_flags & O_ACCMODE) == O_RDONLY)
    return fail(9); /* EBADF */
  if (out_flags & O_APPEND)
    return fail(22); /* EINVAL */
  int in_flags = fcntl(in_fd, F_GETFL);
  if (in_flags == -1)
    return RET(-1);
  if ((in_flags & O_ACCMODE) == O_WRONLY)
    return fail(9); /* EBADF, including zero-length transfers */
  off_t start = offset ? (off_t)*offset : lseek(in_fd, 0, SEEK_CUR);
  if (start < 0)
    return offset ? fail(22) : RET(-1);
  if (!count)
    return 0;
  if (count > 0x7ffff000)
    count = 0x7ffff000;

  struct stat out_stat;
  if (fstat(out_fd, &out_stat) == -1)
    return RET(-1);
  long sent;
  if (S_ISSOCK(out_stat.st_mode)) {
    off_t bytes = (off_t)count;
    if (sendfile(in_fd, out_fd, start, &bytes, NULL, 0) == -1 &&
        ((errno != EAGAIN && errno != EINTR) || bytes == 0))
      return RET(-1);
    sent = (long)bytes;
  } else {
    /* Darwin only supports sockets as sendfile destinations. An explicit
     * input offset keeps unread bytes available after a short write. */
    long long position = start;
    sent = hook_copy_file_range(in_fd, &position, out_fd, NULL, count, 0);
    if (sent < 0)
      return sent;
  }
  if (offset)
    *offset = start + sent;
  else if (sent > 0)
    lseek(in_fd, start + sent, SEEK_SET);
  return sent;
}

long hook_times(void *buf) { /* Linux struct tms is 4x long -- same as macOS */
  clock_t r = times((struct tms *)buf);
  return r == (clock_t)-1 ? RET(r) : (long)r;
}

/* ============================================================
 *  File system
 * ============================================================ */
/* /dev/full emulado: le como /dev/zero, escritas falham com ENOSPC. */
static unsigned char g_eom_full_fds[1024];
static int eom_is_full_fd(int fd) { return fd >= 0 && fd < 1024 && g_eom_full_fds[fd]; }

/* O macOS expoe os slaves de pty como /dev/ttysNNN, mas o userland Linux
 * espera /dev/pts/N. O TIOCGPTN preenche esta tabela para que o
 * open("/dev/pts/N") seguinte (feito pelo openpty) chegue ao slave certo. */
#define EOM_PTY_SLOTS 128
static struct {
  unsigned int n;
  char path[128];
} g_eom_ptys[EOM_PTY_SLOTS];
static void eom_pty_register(unsigned int n, const char *path) {
  for (int i = 0; i < EOM_PTY_SLOTS; i++) {
    if (g_eom_ptys[i].path[0] && g_eom_ptys[i].n != n)
      continue;
    g_eom_ptys[i].n = n;
    snprintf(g_eom_ptys[i].path, sizeof(g_eom_ptys[i].path), "%s", path);
    return;
  }
}
static int eom_pty_fd_number(int fd, unsigned int *out);
static const char *eom_pty_lookup(unsigned int n) {
  for (int i = 0; i < EOM_PTY_SLOTS; i++)
    if (g_eom_ptys[i].path[0] && g_eom_ptys[i].n == n)
      return g_eom_ptys[i].path;
  /* O pty pode ter sido alocado noutro processo (monitor do sshd): procura
   * entre os fds herdados deste processo e registra o caminho encontrado. */
  for (int fd = 0; fd < 1024; fd++) {
    unsigned int fn;
    if (eom_pty_fd_number(fd, &fn) == 0 && fn == n) {
      for (int i = 0; i < EOM_PTY_SLOTS; i++)
        if (g_eom_ptys[i].path[0] && g_eom_ptys[i].n == n)
          return g_eom_ptys[i].path;
    }
  }
  /* Sem fd aberto (ex.: o processo fechou o slave antes de stat), o nome
   * Darwin segue a numeracao do minor: /dev/ttysNNN. */
  static char fallback[32];
  snprintf(fallback, sizeof(fallback), "/dev/ttys%03u", n);
  return fallback;
}
/* Descobre o numero do pty de um fd (master via TIOCPTYGNAME, slave pelo
 * minor de st_rdev) e registra o caminho Darwin correspondente. */
static int eom_pty_fd_number(int fd, unsigned int *out) {
  char name[128] = {0};
  struct stat st;
  unsigned int n;
  if (ioctl(fd, TIOCPTYGNAME, name) == 0 && sscanf(name, "/dev/ttys%u", &n) == 1) {
    eom_pty_register(n, name);
    *out = n;
    return 0;
  }
  if (fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && (st.st_rdev >> 24) == 16) {
    n = (unsigned int)(st.st_rdev & 0xffffff);
    snprintf(name, sizeof(name), "/dev/ttys%03u", n);
    eom_pty_register(n, name);
    *out = n;
    return 0;
  }
  return -1;
}
/* Devolve o caminho Darwin do slave para um caminho Linux /dev/pts/N,
 * ou NULL quando nao e desse formato. */
static const char *eom_pty_slave_path(const char *path) {
  unsigned int n;
  char tail;
  if (!path || strncmp(path, "/dev/pts/", 9))
    return NULL;
  if (sscanf(path + 9, "%u%c", &n, &tail) != 1)
    return NULL;
  return eom_pty_lookup(n);
}

/* /etc/passwd e /etc/group sinteticos a partir do host (getpwent/getgrent):
 * sem isto, getpwuid do convidado leia o arquivo do macOS (sem o usuario).
 * Dentro de --root vale o banco do rootfs; com --no-root as entradas do
 * usuario encaminhado vem primeiro (getpwuid/getgrgid param na primeira
 * correspondencia), preservando o restante do rootfs. */
static void etc_put_passwd(FILE *f, const struct passwd *pw) {
  fprintf(f, "%s:x:%d:%d:%s:%s:%s\n", pw->pw_name, (int)pw->pw_uid, (int)pw->pw_gid,
          pw->pw_gecos ? pw->pw_gecos : "", pw->pw_dir ? pw->pw_dir : "/",
          pw->pw_shell ? pw->pw_shell : "");
}
static void etc_put_group(FILE *f, const struct group *gr) {
  fprintf(f, "%s:x:%d:", gr->gr_name, (int)gr->gr_gid);
  for (int i = 0; gr->gr_mem && gr->gr_mem[i]; i++)
    fprintf(f, "%s%s", i ? "," : "", gr->gr_mem[i]);
  fprintf(f, "\n");
}
static int eom_open_virtual_etc(const char *path, int flags) {
  int is_passwd = !strcmp(path, "/etc/passwd");
  int is_group = !strcmp(path, "/etc/group");
  if (!is_passwd && !is_group)
    return -2;
  if ((flags & 0x3) != 0 || (flags & 0x40) || (flags & 0x200))
    return -2; /* nao-O_RDONLY/O_CREAT/O_TRUNC: nao servir virtual */
  int rooted = g_chroot_dir && *g_chroot_dir;
  if (rooted && !g_guest_forward_user)
    return -2;
  FILE *tf = tmpfile();
  if (!tf)
    return -2;
  if (rooted) {
    if (is_passwd) {
      struct passwd *pw = getpwuid((uid_t)eom_guest_uid());
      if (pw) {
        struct passwd e = *pw;
        char home[EOM_PATH_CAP];
        if (e.pw_dir && !strncmp(e.pw_dir, "/Users", 6) &&
            (!e.pw_dir[6] || e.pw_dir[6] == '/')) {
          snprintf(home, sizeof(home), "/home%s", e.pw_dir + 6);
          e.pw_dir = home;
        }
        etc_put_passwd(tf, &e);
      }
    } else {
      gid_t groups[EOM_GROUP_MAX];
      int n = forwarded_groups(groups, EOM_GROUP_MAX);
      for (int i = 0; i < n; i++) {
        struct group *gr = getgrgid(groups[i]);
        if (gr)
          etc_put_group(tf, gr);
      }
    }
    char mapped[EOM_PATH_CAP];
    const char *host = map_guest_path(path, mapped, sizeof(mapped));
    FILE *rf = host ? fopen(host, "r") : NULL;
    if (rf) {
      char line[1024];
      while (fgets(line, sizeof(line), rf))
        fputs(line, tf);
      fclose(rf);
    }
  } else if (is_passwd) {
    struct passwd *pw;
    setpwent();
    while ((pw = getpwent()) != NULL)
      etc_put_passwd(tf, pw);
    endpwent();
  } else {
    struct group *gr;
    setgrent();
    while ((gr = getgrent()) != NULL)
      etc_put_group(tf, gr);
    endgrent();
  }
  fflush(tf);
  int fd = fileno(tf);
  lseek(fd, 0, SEEK_SET);
  return fd;
}

static void inotify_note_open(int fd, const char *host, int writable);
static void inotify_note_access(int fd);
static void inotify_note_close(int fd);
long impl_openat(int dirfd, const char *path, int flags, int mode) {
  if (path && !strcmp(path, "/dev/fuse"))
    return RET(eom_fuse_open_device(flags));
  if (eom_gamepad_path(path))
    return RET(eom_gamepad_open(path, flags));
  if (eom_usb_device_path(path))
    return RET(eom_usb_open(path, flags));
  if (eom_serial_path(path))
    return RET(eom_serial_open(path, flags));
  /* O rootfs nao tem os device nodes de pty: /dev/ptmx e o multiplexador
   * real do host, e /dev/pts/N e traduzido para o slave /dev/ttysNNN que o
   * TIOCGPTN registrou. */
  if (path && (!strcmp(path, "/dev/ptmx") || !strcmp(path, "/dev/pts/ptmx")))
    return RET(open("/dev/ptmx", linux_to_mac_open_flags(flags), mode));
  if (path && !strcmp(path, "/dev/tty"))
    return RET(open("/dev/tty", linux_to_mac_open_flags(flags), mode));
  if (path && !strncmp(path, "/dev/pts/", 9)) {
    const char *slave = eom_pty_slave_path(path);
    if (!slave)
      return fail(2); /* ENOENT */
    return RET(open(slave, linux_to_mac_open_flags(flags), mode));
  }
  /* Extracted root filesystems may contain regular placeholders. Never
   * let redirected output become input to the next guest process. */
  if (path && !strcmp(path, "/dev/null"))
    return RET(open("/dev/null", linux_to_mac_open_flags(flags), mode));
  /* /dev/tty is the process's controlling terminal, not a filesystem
   * object: resolve it to the host node even inside a chroot (where the
   * extracted rootfs has no device nodes). Without this an interactive
   * shell reads EIO from a placeholder and believes it is orphaned. */
  if (path && !strcmp(path, "/dev/tty"))
    return RET(open("/dev/tty", linux_to_mac_open_flags(flags), mode));
  /* Rootfs extraidos nao tem device nodes: /dev/urandom e /dev/random
   * leem a entropia do /dev/urandom do host. */
  if (path && (!strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random"))) {
    int mflags = linux_to_mac_open_flags(flags) & ~(O_WRONLY | O_RDWR);
    return RET(open("/dev/urandom", mflags, mode));
  }
  if (path && (dirfd == -100 || path[0] == '/')) {
    int vfd = eom_open_virtual_etc(path, flags);
    if (vfd >= 0)
      return vfd;
  }
  if (path && !strcmp(path, "/dev/full")) {
    int fd = open("/dev/zero", linux_to_mac_open_flags(flags) & 0x3);
    if (fd >= 0 && fd < 1024)
      g_eom_full_fds[fd] = 1;
    return RET(fd);
  }
  /* /proc é suportado por um diretório temporário real: assim o
   * parser de mtab/proc do BusyBox usa stdio normal, sem código especial.
   * O mapeamento vem antes do lfs para que opendir/chdir vejam o mesmo
   * conjunto de arquivos. */
  char mapped[EOM_PATH_CAP];
  char proc_relative_path[EOM_PATH_CAP] = {0};
  if (!path)
    return fail(14);
  int was_proc = path && (strcmp(path, "/proc") == 0 || strncmp(path, "/proc/", 6) == 0);
  if (was_proc && g_chroot_dir && *g_chroot_dir && isdigit((unsigned char)path[6])) {
    char *end = NULL;
    long proc_pid = strtol(path + 6, &end, 10);
    if (proc_pid > 0 && (*end == 0 || *end == '/') && proc_pid != 1 &&
        !eom_guest_pid_visible((pid_t)proc_pid))
      return fail(2); /* ENOENT: do not fall through to a host /proc entry */
  }
  if (was_proc && (flags & 0x3) == 0) /* O_RDONLY: renova conteudo real */
    proc_refresh(path);
  else if (path && path[0] != '/' && (g_proc_root[0] || g_sys_root[0]) && (flags & 0x3) == 0) {
    /* relativo a um diretorio /proc (dirfd ou chdir previo do convidado) */
    char hostdir[1024];
    const char *hd = NULL;
    if (dirfd >= 0 && fcntl(dirfd, F_GETPATH, hostdir) == 0)
      hd = hostdir;
    else if (dirfd == -100 && getcwd(hostdir, sizeof(hostdir)))
      hd = hostdir;
    if (hd) {
      /* getcwd devolve o path real (/private/tmp/...); a raiz usa /tmp/... */
      char root_real[1024];
      const char *root = g_proc_root;
      size_t rootlen = strlen(root);
      if (realpath(g_proc_root, root_real)) {
        root = root_real;
        rootlen = strlen(root);
      }
      if (!strncmp(hd, root, rootlen)) {
        char guest[1200];
        if (!strcmp(path, "."))
          snprintf(guest, sizeof(guest), "/proc%s", hd + rootlen);
        else
          snprintf(guest, sizeof(guest), "/proc%s/%s", hd + rootlen, path);
        if (!strncmp(guest, "/proc/sys/", 10) && !strchr(guest + 10, '/') &&
            strchr(guest + 10, '.')) {
          for (char *q = guest + 10; *q; q++)
            if (*q == '.')
              *q = '/';
        }
        if (elf_debug())
          fprintf(stderr, "[PROC] relative open hd=%s root=%s guest=%s\n", hd, root, guest);
        proc_refresh(guest);
        snprintf(proc_relative_path, sizeof(proc_relative_path), "%s%s", g_proc_root, guest + 5);
      } else if (g_sys_root[0] && realpath(g_sys_root, root_real) &&
                 !strncmp(hd, root_real, strlen(root_real))) {
        /* relativo a um diretorio /sys: reconstroi o caminho do convidado */
        char guest[1200];
        size_t rl = strlen(root_real);
        if (!strcmp(path, "."))
          snprintf(guest, sizeof(guest), "/sys%s", hd + rl);
        else
          snprintf(guest, sizeof(guest), "/sys%s/%s", hd + rl, path);
        snprintf(proc_relative_path, sizeof(proc_relative_path), "%s%s", g_sys_root, guest + 4);
      } else if (elf_debug()) {
        fprintf(stderr, "[PROC] relative open outside proc hd=%s root=%s\n", hd, root);
      }
    }
  }
  /* Virtual files see the original guest name. /sys vem da arvore real
   * materializada: fds virtuais nao suportam dup/fcntl que ferramentas
   * como lsblk usam ao abrir diretorios. */
  int is_sys = path[0] == '/' && !strncmp(path, "/sys", 4) && (path[4] == 0 || path[4] == '/');
  /* hwmon attributes stay live: the rest of /sys is a startup snapshot, but
   * monitoring tools keep one process reading temperatures and fans. Only
   * regular attribute files take the virtual fd path (directories keep the
   * materialized tree, which supports dup/fcntl). */
  if (is_sys && !strncmp(path, "/sys/class/hwmon/", 17) && path[17]) {
    char *data = NULL;
    size_t len = 0;
    int dir = 0;
    int known = lfs_generate(path, &data, &len, &dir) == 0;
    free(data);
    if (known && !dir) {
      int vfd = lfs_open(path, flags);
      if (vfd >= 0)
        return vfd;
    }
  }
  if (!was_proc && !proc_relative_path[0] && !is_sys) {
    int vfd = lfs_open(path, flags);
    if (vfd >= 0)
      return vfd;
  }
  if (proc_relative_path[0]) {
    int mflags = linux_to_mac_open_flags(flags);
    return RET(openat(AT_FDCWD, proc_relative_path, mflags, (mode_t)mode));
  }
  const char *original = path;
  /* /proc/self/exe e um "magic link" no Linux: abrir com O_NOFOLLOW
   * funciona la; como aqui e um symlink normal, removemos o bit. */
  if (was_proc)
    flags &= ~LINUX_O_NOFOLLOW;
  /* /proc/self/exe (magic link): abre o ELF real no host. */
  if (was_proc && g_guest_elf &&
      (!strcmp(original, "/proc/self/exe") || !strcmp(original, "/proc/thread-self/exe") ||
       (!strncmp(original, "/proc/", 6) && original[6] >= '0' && original[6] <= '9' &&
        strstr(original, "/exe") && strstr(original, "/exe")[4] == 0))) {
    char hostelf[EOM_PATH_CAP];
    const char *hp = map_guest_path(g_guest_elf, hostelf, sizeof(hostelf));
    if (!hp)
      return RET(-1);
    int mfl = linux_to_mac_open_flags(flags & ~LINUX_O_NOFOLLOW);
    return RET(openat(AT_FDCWD, hp, mfl, (mode_t)mode));
  }
  path = map_guest_path_at(dirfd, original, !(flags & LINUX_O_NOFOLLOW), mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  /* Um symlink do rootfs pode terminar em /proc (ex.: /etc/mtab ->
   * ../proc/self/mounts): o open original nao parecia /proc, mas o alvo
   * materializado precisa ser regenerado antes de abrir. */
  if (g_proc_root[0] && !strncmp(path, g_proc_root, strlen(g_proc_root))) {
    char guest_proc[EOM_PATH_CAP];
    if (!eom_path_reverse(g_chroot_dir, g_proc_root, path, guest_proc, sizeof(guest_proc)))
      proc_refresh(guest_proc);
  }
  int mflags = linux_to_mac_open_flags(flags);
  long r = RET(openat(mac_dirfd(dirfd), path, mflags, (mode_t)mode));
  if (r >= 0)
    inotify_note_open((int)r, path, (flags & 3) != 0);
  if (elf_debug())
    fprintf(stderr, "[DBG] openat(dir=%d,'%s',flags=%x->%x) -> %ld\n", dirfd, path, flags, mflags,
            r);
  return r;
}
/* Per-thread ring of failed opens: ENOENT seen by Xlib or a missing
 * library path is otherwise invisible after the fact. Dumped next to the
 * syscall ring on abort/exit. */
#define EOM_OPEN_FAIL_RING 32
typedef struct {
  int err;
  char path[96];
} eom_open_fail_t;
static __thread eom_open_fail_t g_open_fails[EOM_OPEN_FAIL_RING];
static __thread unsigned g_open_fail_pos, g_open_fail_count;
void eom_open_fail_dump(void) {
  if (!g_open_fail_count)
    return;
  fprintf(stderr, "[OPENFAIL] last %u failed opens:\n", g_open_fail_count);
  unsigned start =
      (g_open_fail_pos + EOM_OPEN_FAIL_RING - g_open_fail_count) % EOM_OPEN_FAIL_RING;
  for (unsigned i = 0; i < g_open_fail_count; i++) {
    eom_open_fail_t *e = &g_open_fails[(start + i) % EOM_OPEN_FAIL_RING];
    fprintf(stderr, "[OPENFAIL] errno=%d %s\n", e->err, e->path);
  }
}
/* /proc/self/fd/N can refer to an unlinked file, so the materialized symlink
 * is not enough. Returns -1 for other paths, otherwise a descriptor or a
 * negative Linux errno. */
static long proc_self_fd_reopen(const char *path, int flags) {
  if (!path || strncmp(path, "/proc/", 6))
    return -1;
  const char *p = path + 6;
  if (!strncmp(p, "self/fd/", 8))
    p += 8;
  else if (!strncmp(p, "thread-self/fd/", 15))
    p += 15;
  else {
    char *end;
    long pid = strtol(p, &end, 10);
    if (end == p || pid != (long)getpid() || strncmp(end, "/fd/", 4))
      return -1;
    p = end + 4;
  }
  char *end;
  long n = strtol(p, &end, 10);
  if (end == p || *end || n < 0 || n > INT_MAX)
    return -1;
  char host[64];
  snprintf(host, sizeof(host), "/dev/fd/%ld", n);
  int access_mode = flags & O_ACCMODE;
  if (access_mode == O_ACCMODE)
    return fail(22);
  int nfd = open(host, access_mode | O_CLOEXEC);
  if (nfd < 0)
    nfd = fcntl((int)n, F_DUPFD_CLOEXEC, 0);
  if (nfd < 0)
    return fail(to_linux_errno(errno));
  /* Darwin's /dev/fd duplicates the open file description. In particular,
   * opening an O_RDWR memfd with O_RDONLY still gives an O_RDWR descriptor.
   * Report the unsupported reopen so callers can use a file-backed fallback
   * instead of handing out a writable descriptor as read-only. */
  int status = fcntl(nfd, F_GETFL);
  if (status < 0 || (status & O_ACCMODE) != access_mode) {
    int err = status < 0 ? to_linux_errno(errno) : 95; /* EOPNOTSUPP */
    close(nfd);
    return fail(err);
  }
  if (!(flags & LINUX_O_CLOEXEC)) {
    int f = fcntl(nfd, F_GETFD);
    if (f >= 0)
      fcntl(nfd, F_SETFD, f & ~FD_CLOEXEC);
  }
  return nfd;
}
long hook_openat(int dirfd, const char *path, int flags, int mode) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (path && !strcmp(path, "/dev/fuse"))
    return RET(eom_fuse_open_device(flags));
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_open_path(fuse_path, flags, mode));
  if (on_fuse < 0)
    return RET(-1);
  long r = proc_self_fd_reopen(path, flags);
  if (r == -1)
    r = impl_openat(dirfd, path, flags, mode);
  if (r < 0 && r > -4096) {
    eom_open_fail_t *e = &g_open_fails[g_open_fail_pos];
    e->err = (int)-r;
    snprintf(e->path, sizeof(e->path), "%s", path ? path : "(null)");
    g_open_fail_pos = (g_open_fail_pos + 1) % EOM_OPEN_FAIL_RING;
    if (g_open_fail_count < EOM_OPEN_FAIL_RING)
      g_open_fail_count++;
  }
  return r;
}
long hook_creat(const char *path, int mode) {
  return hook_openat(-100, path, LINUX_O_CREAT | LINUX_O_TRUNC | 1, mode);
}
/* ---- timerfd sobre kqueue ------------------------------------------
 * O fd entregue ao convidado e um kqueue do host com um EVFILT_TIMER
 * one-shot. kqueue e pollable, entao poll/epoll funcionam; read() e
 * interceptado para esperar a expiracao e devolver o contador de 8 bytes. */
#define EOM_TIMERFD_MAX 1024
typedef struct {
  int kq;
  int clockid; /* numeracao Linux */
  uint64_t value_ns, interval_ns, next_ns;
  int armed;
  int cancel_on_set;   /* TFD_TIMER_CANCEL_ON_SET && realtime */
  unsigned cancel_gen; /* realtime generation when armed */
} eom_timerfd_t;
static eom_timerfd_t g_timerfds[EOM_TIMERFD_MAX];
static unsigned char g_timerfd_valid[EOM_TIMERFD_MAX];
static pthread_mutex_t g_timerfd_lock = PTHREAD_MUTEX_INITIALIZER;

static void eventfd_after_fork(void);

static pid_t fork_with_timerfd_reset(void) {
  pid_t pid = eom_guest_fork();
  if (pid == 0) {
    /* Darwin does not inherit kqueues. A reused fd must reach read(2),
     * even when the child execs in process and keeps our static tables. */
    memset(g_timerfd_valid, 0, sizeof(g_timerfd_valid));
    g_timerfd_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    /* eventfd state is shared through the inherited MAP_SHARED pool; every
     * inherited descriptor is a new reference in the child. */
    eventfd_after_fork();
  }
  return pid;
}

static int timerfd_host_clock(int lin) {
  return (lin == 0 || lin == 8) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
}
static uint64_t timerfd_now(int lin) {
  struct timespec ts;
  clock_gettime(timerfd_host_clock(lin), &ts);
  uint64_t ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
  if (lin == 0 || lin == 8)
    ns = (uint64_t)((int64_t)ns + realtime_off());
  return ns;
}
static uint64_t timespec_ns(const struct timespec *ts) {
  return ts ? (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec : 0;
}
static void ns_timespec(uint64_t ns, struct timespec *ts) {
  ts->tv_sec = (time_t)(ns / 1000000000ull);
  ts->tv_nsec = (long)(ns % 1000000000ull);
}
static int timerfd_entry(int fd) { return fd >= 0 && fd < EOM_TIMERFD_MAX && g_timerfd_valid[fd]; }
long hook_timerfd_create(int clockid, int flags) {
  if (!(clockid == 0 || clockid == 1 || clockid == 7 || clockid == 8 || clockid == 9))
    return fail(22);
  int kq = kqueue();
  if (kq < 0)
    return RET(-1);
  if (kq >= EOM_TIMERFD_MAX) {
    close(kq);
    return fail(24);
  }
  pthread_mutex_lock(&g_timerfd_lock);
  memset(&g_timerfds[kq], 0, sizeof(g_timerfds[kq]));
  g_timerfds[kq].kq = kq;
  g_timerfds[kq].clockid = clockid;
  g_timerfd_valid[kq] = 1;
  pthread_mutex_unlock(&g_timerfd_lock);
  if (flags & 0x800) /* TFD_NONBLOCK */
    fcntl(kq, F_SETFL, fcntl(kq, F_GETFL) | O_NONBLOCK);
  if (flags & 0x80000) /* TFD_CLOEXEC */
    fcntl(kq, F_SETFD, FD_CLOEXEC);
  return kq;
}
long hook_timerfd_settime(int fd, int flags, const void *new_value, void *old_value) {
  if (!timerfd_entry(fd))
    return fail(9);
  if (!new_value)
    return fail(14);
  /* Linux accepts only these two flags; CANCEL_ON_SET is meaningful for an
   * absolute realtime timer (clock ids 0 and 8 here). Actual cancellation on
   * a clock step is not implemented, but invalid requests are refused. */
  if (flags & ~(1 | 2))
    return fail(22);
  if ((flags & 2) && (!(flags & 1) || (g_timerfds[fd].clockid != 0 &&
                                      g_timerfds[fd].clockid != 8)))
    return fail(22);
  /* struct itimerspec: it_interval, depois it_value. */
  const struct timespec *nv = (const struct timespec *)new_value;
  if (nv[0].tv_sec < 0 || nv[0].tv_nsec < 0 || nv[0].tv_nsec >= 1000000000L ||
      nv[1].tv_sec < 0 || nv[1].tv_nsec < 0 || nv[1].tv_nsec >= 1000000000L)
    return fail(22);
  uint64_t int_ns = timespec_ns(&nv[0]);
  uint64_t val_ns = timespec_ns(&nv[1]);
  pthread_mutex_lock(&g_timerfd_lock);
  eom_timerfd_t *t = &g_timerfds[fd];
  uint64_t now = timerfd_now(t->clockid);
  if (old_value) {
    struct timespec *ov = old_value;
    ns_timespec(t->armed && t->next_ns > now ? t->next_ns - now : 0, &ov[1]);
    ns_timespec(t->armed ? t->interval_ns : 0, &ov[0]);
  }
  struct kevent ev;
  long rc = 0;
  if (!val_ns) {
    EV_SET(&ev, 1, EVFILT_TIMER, EV_DELETE, 0, 0, 0);
    kevent(t->kq, &ev, 1, NULL, 0, NULL);
    t->armed = 0;
    t->value_ns = t->interval_ns = 0;
    t->cancel_on_set = 0;
  } else {
    uint64_t target = (flags & 1) ? val_ns : now + val_ns; /* ABSTIME */
    if (target < now)
      target = now;
    EV_SET(&ev, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, NOTE_NSECONDS,
           (intptr_t)(target - now), 0);
    if (kevent(t->kq, &ev, 1, NULL, 0, NULL) < 0)
      rc = -to_linux_errno(errno);
    else {
      t->armed = 1;
      t->value_ns = val_ns;
      t->interval_ns = int_ns;
      t->next_ns = target;
      t->cancel_on_set = (flags & 2) != 0;
      t->cancel_gen = realtime_gen();
    }
  }
  pthread_mutex_unlock(&g_timerfd_lock);
  return rc;
}
long hook_timerfd_gettime(int fd, void *value) {
  if (!timerfd_entry(fd))
    return fail(9);
  if (!value)
    return fail(14);
  struct timespec *ov = value;
  pthread_mutex_lock(&g_timerfd_lock);
  eom_timerfd_t *t = &g_timerfds[fd];
  uint64_t now = timerfd_now(t->clockid);
  ns_timespec(t->armed && t->next_ns > now ? t->next_ns - now : 0, &ov[1]);
  ns_timespec(t->armed ? t->interval_ns : 0, &ov[0]);
  pthread_mutex_unlock(&g_timerfd_lock);
  return 0;
}
static long timerfd_read(int fd, void *buf, size_t n) {
  if (n < 8)
    return fail(22);
  pthread_mutex_lock(&g_timerfd_lock);
  if (!g_timerfd_valid[fd]) {
    pthread_mutex_unlock(&g_timerfd_lock);
    return fail(9);
  }
  int kq = g_timerfds[fd].kq;
  int nonblock = (fcntl(fd, F_GETFL) & O_NONBLOCK) != 0;
  int cancel = g_timerfds[fd].cancel_on_set && g_timerfds[fd].armed;
  unsigned cancel_gen = g_timerfds[fd].cancel_gen;
  pthread_mutex_unlock(&g_timerfd_lock);
  struct kevent ev;
  struct timespec zero = {0, 0};
  int r;
  for (;;) {
    /* TFD_TIMER_CANCEL_ON_SET: a guest clock step cancels the timer instead
     * of letting the absolute deadline fire on the new clock. Realtime
     * steps do not touch the kqueue timer, so poll in short slices while a
     * cancellable timer is armed. */
    if (cancel && realtime_gen() != cancel_gen) {
      pthread_mutex_lock(&g_timerfd_lock);
      eom_timerfd_t *t = &g_timerfds[fd];
      if (g_timerfd_valid[fd]) {
        struct kevent del;
        EV_SET(&del, 1, EVFILT_TIMER, EV_DELETE, 0, 0, 0);
        kevent(t->kq, &del, 1, NULL, 0, NULL);
        t->armed = 0;
        t->cancel_on_set = 0;
      }
      pthread_mutex_unlock(&g_timerfd_lock);
      return fail(125); /* ECANCELED */
    }
    struct timespec slice = {0, 20000000};
    r = kevent(kq, NULL, 0, &ev, 1,
               nonblock ? &zero : (cancel ? &slice : NULL));
    if (r == 0 && cancel && !nonblock)
      continue;
    break;
  }
  if (r < 0)
    return RET(-1);
  if (r == 0) {
    errno = EAGAIN;
    return RET(-1);
  }
  /* kqueue reports its own timer data; a Linux one-shot always expires
   * exactly once, and a periodic timer is counted below. */
  uint64_t count = 1;
  pthread_mutex_lock(&g_timerfd_lock);
  eom_timerfd_t *t = &g_timerfds[fd];
  if (g_timerfd_valid[fd] && t->armed && t->interval_ns) {
    uint64_t now = timerfd_now(t->clockid);
    count = (uint64_t)(ev.data > 0 ? ev.data : 1);
    t->next_ns += t->interval_ns;
    /* A periodic timer keeps its period: when the reader is slower than the
     * interval, count the missed expirations instead of re-arming with zero
     * delay, which would keep the fd readable forever and spin the caller. */
    while (t->next_ns <= now) {
      t->next_ns += t->interval_ns;
      count++;
    }
    uint64_t wait = t->next_ns - now;
    struct kevent nev;
    EV_SET(&nev, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, NOTE_NSECONDS, (intptr_t)wait,
           0);
    kevent(t->kq, &nev, 1, NULL, 0, NULL);
  } else if (t->armed) {
    t->armed = 0;
  }
  pthread_mutex_unlock(&g_timerfd_lock);
  memcpy(buf, &count, 8);
  return 8;
}
static void timerfd_close(int fd) {
  if (fd < 0 || fd >= EOM_TIMERFD_MAX)
    return;
  pthread_mutex_lock(&g_timerfd_lock);
  g_timerfd_valid[fd] = 0;
  pthread_mutex_unlock(&g_timerfd_lock);
}
/* dup: os dois fds apontam para o mesmo kqueue; a tabela acompanha. */
static long timerfd_duplicate(int src, long dst) {
  if (dst < 0 || dst >= EOM_TIMERFD_MAX || src == dst) return dst;
  pthread_mutex_lock(&g_timerfd_lock);
  g_timerfd_valid[dst] = 0;
  if (src >= 0 && src < EOM_TIMERFD_MAX && g_timerfd_valid[src]) {
    g_timerfds[dst] = g_timerfds[src];
    g_timerfds[dst].kq = (int)dst;
    g_timerfd_valid[dst] = 1;
  }
  pthread_mutex_unlock(&g_timerfd_lock);
  return dst;
}

/* ---- inotify sobre kqueue (EVFILT_VNODE) ----------------------------- */
#define IN_ACCESS 0x00000001u
#define IN_MODIFY 0x00000002u
#define IN_ATTRIB 0x00000004u
#define IN_CLOSE_WRITE 0x00000008u
#define IN_CLOSE_NOWRITE 0x00000010u
#define IN_OPEN 0x00000020u
#define IN_MOVED_FROM 0x00000040u
#define IN_MOVED_TO 0x00000080u
#define IN_CREATE 0x00000100u
#define IN_DELETE 0x00000200u
#define IN_DELETE_SELF 0x00000400u
#define IN_MOVE_SELF 0x00000800u
#define IN_UNMOUNT 0x00002000u
#define IN_Q_OVERFLOW 0x00004000u
#define IN_IGNORED 0x00008000u
#define IN_ONLYDIR 0x01000000u
#define IN_DONT_FOLLOW 0x02000000u
#define IN_MASK_CREATE 0x10000000u
#define IN_MASK_ADD 0x20000000u
#define IN_ONESHOT 0x80000000u
#define IN_ALL_EVENTS 0x00000fffu

struct eom_inotify_event {
  int32_t wd;
  uint32_t mask, cookie, len;
};

#define EOM_INOTIFY_MAX 256
#define EOM_INOTIFY_WATCH 128
#define EOM_INOTIFY_QCAP 16384
typedef struct {
  int wd, ffd, isdir;
  uint32_t mask, ctl;
  char host[EOM_PATH_CAP];
} eom_iwatch_t;
typedef struct {
  int refs, kq, next_wd, nw, nonblock;
  eom_iwatch_t w[EOM_INOTIFY_WATCH];
  char q[EOM_INOTIFY_QCAP];
  size_t qlen;
} eom_inotify_t;
static eom_inotify_t *g_inotify[EOM_INOTIFY_MAX];
static pthread_mutex_t g_inotify_lock = PTHREAD_MUTEX_INITIALIZER;

static eom_inotify_t *inotify_get(int fd) {
  return fd >= 0 && fd < EOM_INOTIFY_MAX ? g_inotify[fd] : NULL;
}
static eom_iwatch_t *inotify_watch_by_wd(eom_inotify_t *c, int wd) {
  for (int i = 0; i < c->nw; i++)
    if (c->w[i].wd == wd)
      return &c->w[i];
  return NULL;
}
static void inotify_queue(eom_inotify_t *c, int wd, uint32_t mask, uint32_t cookie,
                          const char *name) {
  uint32_t nlen = name ? (uint32_t)strlen(name) + 1 : 0;
  uint32_t nlen4 = (nlen + 3) & ~3u;
  size_t total = 16 + nlen4;
  if (c->qlen + total > sizeof(c->q)) {
    if (c->qlen + 16 <= sizeof(c->q)) {
      struct eom_inotify_event ov = {-1, IN_Q_OVERFLOW, 0, 0};
      memcpy(c->q + c->qlen, &ov, 16);
      c->qlen += 16;
    }
    return;
  }
  struct eom_inotify_event ev = {wd, mask, cookie, nlen4};
  memcpy(c->q + c->qlen, &ev, 16);
  c->qlen += 16;
  if (nlen4) {
    memset(c->q + c->qlen, 0, nlen4);
    if (nlen)
      memcpy(c->q + c->qlen, name, nlen);
    c->qlen += nlen4;
  }
}
static void inotify_drop(eom_inotify_t *c, eom_iwatch_t *w) {
  struct kevent del;
  EV_SET(&del, w->ffd, EVFILT_VNODE, EV_DELETE, 0, 0, 0);
  kevent(c->kq, &del, 1, NULL, 0, NULL);
  close(w->ffd);
  *w = c->w[--c->nw];
}
static void inotify_process(eom_inotify_t *c, struct kevent *evs, int n) {
  for (int i = 0; i < n; i++) {
    int wd = (int)(intptr_t)evs[i].udata;
    eom_iwatch_t *w = inotify_watch_by_wd(c, wd);
    if (!w)
      continue;
    uint32_t ff = (uint32_t)evs[i].fflags, m = 0;
    if (ff & NOTE_WRITE) {
      if (!w->isdir) {
        m |= IN_MODIFY | IN_CLOSE_WRITE;
      } else if (w->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)) {
        /* kqueue reports a directory change without a child name or move
         * cookie. Report lost detail rather than inventing child events. */
        inotify_queue(c, -1, IN_Q_OVERFLOW, 0, NULL);
      }
    }
    if (ff & NOTE_EXTEND)
      m |= IN_MODIFY;
    if (ff & NOTE_ATTRIB)
      m |= IN_ATTRIB;
    if (ff & NOTE_LINK)
      m |= IN_ATTRIB;
    if (ff & NOTE_RENAME)
      m |= IN_MOVE_SELF;
    if (ff & NOTE_REVOKE)
      m |= IN_UNMOUNT;
    m &= w->mask;
    if (ff & NOTE_DELETE)
      m |= IN_IGNORED;
    if (m)
      inotify_queue(c, wd, m, 0, NULL);
    if ((ff & NOTE_DELETE) || (w->ctl & IN_ONESHOT)) {
      if (!(m & IN_IGNORED))
        inotify_queue(c, wd, IN_IGNORED, 0, NULL);
      inotify_drop(c, w);
    }
  }
}
static long inotify_read(int fd, void *buf, size_t n) {
  eom_inotify_t *c = inotify_get(fd);
  if (!c)
    return fail(9);
  int nonblock = c->nonblock;
  for (;;) {
    pthread_mutex_lock(&g_inotify_lock);
    if (c->qlen) {
      size_t off = 0;
      while (off + 16 <= c->qlen) {
        struct eom_inotify_event ev;
        memcpy(&ev, c->q + off, 16);
        size_t esz = 16 + ev.len;
        if (off + esz > c->qlen || off + esz > n)
          break;
        off += esz;
      }
      if (!off) {
        pthread_mutex_unlock(&g_inotify_lock);
        return fail(22); /* buffer menor que um evento */
      }
      memcpy(buf, c->q, off);
      memmove(c->q, c->q + off, c->qlen - off);
      c->qlen -= off;
      pthread_mutex_unlock(&g_inotify_lock);
      return (long)off;
    }
    pthread_mutex_unlock(&g_inotify_lock);
    struct kevent evs[16];
    struct timespec zero = {0, 0};
    int r = kevent(c->kq, NULL, 0, evs, 16, nonblock ? &zero : NULL);
    if (r < 0)
      return RET(-1);
    if (r == 0) {
      errno = EAGAIN;
      return RET(-1);
    }
    pthread_mutex_lock(&g_inotify_lock);
    inotify_process(c, evs, r);
    pthread_mutex_unlock(&g_inotify_lock);
  }
}
long hook_inotify_init1(int flags) {
  int kq = kqueue();
  if (kq < 0)
    return RET(-1);
  if (kq >= EOM_INOTIFY_MAX) {
    close(kq);
    return fail(24);
  }
  eom_inotify_t *c = calloc(1, sizeof(*c));
  if (!c) {
    close(kq);
    return fail(12);
  }
  c->refs = 1;
  c->kq = kq;
  c->next_wd = 1;
  pthread_mutex_lock(&g_inotify_lock);
  g_inotify[kq] = c;
  pthread_mutex_unlock(&g_inotify_lock);
  /* Darwin rejects F_SETFL on a kqueue fd: keep the flag virtual. */
  c->nonblock = (flags & 0x800) != 0; /* IN_NONBLOCK */
  if (flags & 0x80000) /* IN_CLOEXEC */
    fcntl(kq, F_SETFD, FD_CLOEXEC);
  return kq;
}
long hook_inotify_init(void) { return hook_inotify_init1(0); }
long hook_inotify_add_watch(int fd, const char *path, uint32_t mask) {
  eom_inotify_t *c = inotify_get(fd);
  if (!c)
    return fail(9);
  if (!path)
    return fail(14);
  if (!mask)
    return fail(22);
  char hp[EOM_PATH_CAP];
  int follow = !(mask & IN_DONT_FOLLOW);
  const char *host = map_guest_path_at(-100, path, follow, hp, sizeof(hp));
  if (!host)
    return RET(-1);
  struct stat st;
  if (stat(host, &st) < 0)
    return RET(-1);
  if ((mask & IN_ONLYDIR) && !S_ISDIR(st.st_mode))
    return fail(20);
  pthread_mutex_lock(&g_inotify_lock);
  eom_iwatch_t *w = NULL;
  for (int i = 0; i < c->nw; i++)
    if (!strcmp(c->w[i].host, host)) {
      w = &c->w[i];
      break;
    }
  if (w) {
    if (mask & IN_MASK_CREATE) {
      pthread_mutex_unlock(&g_inotify_lock);
      return fail(17); /* EEXIST */
    }
    uint32_t ev = mask & IN_ALL_EVENTS;
    w->mask = (mask & IN_MASK_ADD) ? (w->mask | ev) : ev;
    w->ctl = mask & ~IN_ALL_EVENTS;
    int wd = w->wd;
    pthread_mutex_unlock(&g_inotify_lock);
    return wd;
  }
  if (c->nw >= EOM_INOTIFY_WATCH) {
    pthread_mutex_unlock(&g_inotify_lock);
    return fail(28); /* ENOSPC */
  }
  int ffd = open(host, O_EVTONLY);
  if (ffd < 0)
    ffd = open(host, O_RDONLY);
  if (ffd < 0) {
    pthread_mutex_unlock(&g_inotify_lock);
    return RET(-1);
  }
  w = &c->w[c->nw];
  memset(w, 0, sizeof(*w));
  w->wd = c->next_wd++;
  if (c->next_wd <= 0)
    c->next_wd = 1;
  w->ffd = ffd;
  w->isdir = S_ISDIR(st.st_mode);
  w->mask = mask & IN_ALL_EVENTS;
  w->ctl = mask & ~IN_ALL_EVENTS;
  snprintf(w->host, sizeof(w->host), "%s", host);
  struct kevent ev;
  EV_SET(&ev, ffd, EVFILT_VNODE, EV_ADD | EV_ENABLE | EV_CLEAR,
         NOTE_DELETE | NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_LINK | NOTE_RENAME |
             NOTE_REVOKE,
         0, (void *)(intptr_t)w->wd);
  if (kevent(c->kq, &ev, 1, NULL, 0, NULL) < 0) {
    int e = errno;
    close(ffd);
    pthread_mutex_unlock(&g_inotify_lock);
    errno = e;
    return RET(-1);
  }
  c->nw++;
  int wd = w->wd;
  pthread_mutex_unlock(&g_inotify_lock);
  return wd;
}
long hook_inotify_rm_watch(int fd, int wd) {
  eom_inotify_t *c = inotify_get(fd);
  if (!c)
    return fail(9);
  pthread_mutex_lock(&g_inotify_lock);
  eom_iwatch_t *w = inotify_watch_by_wd(c, wd);
  if (!w) {
    pthread_mutex_unlock(&g_inotify_lock);
    return fail(22);
  }
  inotify_queue(c, wd, IN_IGNORED, 0, NULL);
  inotify_drop(c, w);
  pthread_mutex_unlock(&g_inotify_lock);
  return 0;
}
static void inotify_close(int fd) {
  pthread_mutex_lock(&g_inotify_lock);
  eom_inotify_t *c = inotify_get(fd);
  if (c) {
    g_inotify[fd] = NULL;
    if (--c->refs <= 0) {
      for (int i = 0; i < c->nw; i++)
        close(c->w[i].ffd);
      free(c);
    }
  }
  pthread_mutex_unlock(&g_inotify_lock);
}
/* Eventos de open/access/close por fd: o kqueue nao os fornece. */
static int g_ino_fd_wd[1024];
static unsigned char g_ino_fd_wr[1024];
static void inotify_note_open(int fd, const char *host, int writable) {
  if (fd < 0 || fd >= 1024 || !host)
    return;
  pthread_mutex_lock(&g_inotify_lock);
  for (int i = 0; i < EOM_INOTIFY_MAX; i++) {
    eom_inotify_t *c = g_inotify[i];
    if (!c)
      continue;
    for (int j = 0; j < c->nw; j++) {
      eom_iwatch_t *w = &c->w[j];
      if (strcmp(w->host, host))
        continue;
      if (w->mask & IN_OPEN)
        inotify_queue(c, w->wd, IN_OPEN, 0, NULL);
      g_ino_fd_wd[fd] = w->wd;
      g_ino_fd_wr[fd] = (unsigned char)writable;
    }
  }
  pthread_mutex_unlock(&g_inotify_lock);
}
static void inotify_note_access(int fd) {
  if (fd < 0 || fd >= 1024 || !g_ino_fd_wd[fd])
    return;
  pthread_mutex_lock(&g_inotify_lock);
  for (int i = 0; i < EOM_INOTIFY_MAX; i++) {
    eom_inotify_t *c = g_inotify[i];
    if (!c)
      continue;
    eom_iwatch_t *w = inotify_watch_by_wd(c, g_ino_fd_wd[fd]);
    if (!w)
      continue;
    if (w->mask & IN_ACCESS)
      inotify_queue(c, w->wd, IN_ACCESS, 0, NULL);
    break;
  }
  pthread_mutex_unlock(&g_inotify_lock);
}
static void inotify_note_close(int fd) {
  if (fd < 0 || fd >= 1024 || !g_ino_fd_wd[fd])
    return;
  int wd = g_ino_fd_wd[fd], wr = g_ino_fd_wr[fd];
  g_ino_fd_wd[fd] = 0;
  g_ino_fd_wr[fd] = 0;
  pthread_mutex_lock(&g_inotify_lock);
  for (int i = 0; i < EOM_INOTIFY_MAX; i++) {
    eom_inotify_t *c = g_inotify[i];
    if (!c)
      continue;
    eom_iwatch_t *w = inotify_watch_by_wd(c, wd);
    if (!w)
      continue;
    uint32_t ev = wr ? IN_CLOSE_WRITE : IN_CLOSE_NOWRITE;
    if (w->mask & ev)
      inotify_queue(c, wd, ev, 0, NULL);
    break;
  }
  pthread_mutex_unlock(&g_inotify_lock);
}
static long inotify_duplicate(int src, long dst) {
  if (dst < 0 || dst >= EOM_INOTIFY_MAX || dst == src)
    return dst;
  pthread_mutex_lock(&g_inotify_lock);
  eom_inotify_t *c = inotify_get(src), *old = g_inotify[dst];
  if (old != c) {
    if (c) c->refs++;
    g_inotify[dst] = c;
    if (old && --old->refs <= 0) {
      for (int i = 0; i < old->nw; i++) close(old->w[i].ffd);
      free(old);
    }
  }
  pthread_mutex_unlock(&g_inotify_lock);
  return dst;
}

/* ---- tee: duplica dados de um pipe sem consumir --------------------
 * O Darwin nao tem MSG_PEEK em pipes, entao o tee le do pipe de entrada e
 * guarda o que leu num buffer de "devolucao" consultado por read/readv/
 * splice antes do fd real. */
#define EOM_PEEK_MAX 1024
typedef struct {
  unsigned char *buf;
  size_t len, off;
} eom_peek_t;
static eom_peek_t g_peek[EOM_PEEK_MAX];
static pthread_mutex_t g_peek_lock = PTHREAD_MUTEX_INITIALIZER;

/* -2 = sem buffer de devolucao; senao devolve o que copiou. */
static ssize_t peek_take(int fd, void *buf, size_t n) {
  if (fd < 0 || fd >= EOM_PEEK_MAX)
    return -2;
  pthread_mutex_lock(&g_peek_lock);
  eom_peek_t *p = &g_peek[fd];
  if (!p->buf) {
    pthread_mutex_unlock(&g_peek_lock);
    return -2;
  }
  size_t avail = p->len - p->off;
  size_t c = n < avail ? n : avail;
  if (buf && c)
    memcpy(buf, p->buf + p->off, c);
  p->off += c;
  if (p->off == p->len) {
    free(p->buf);
    memset(p, 0, sizeof(*p));
  }
  pthread_mutex_unlock(&g_peek_lock);
  return (ssize_t)c;
}
static void peek_close(int fd) {
  if (fd < 0 || fd >= EOM_PEEK_MAX)
    return;
  pthread_mutex_lock(&g_peek_lock);
  free(g_peek[fd].buf);
  memset(&g_peek[fd], 0, sizeof(g_peek[fd]));
  pthread_mutex_unlock(&g_peek_lock);
}
static ssize_t write_nonblock(int fd, const void *b, size_t n) {
  int fl = fcntl(fd, F_GETFL);
  if (fl < 0)
    return -1;
  int nb = fl & O_NONBLOCK;
  if (!nb)
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  ssize_t w = write(fd, b, n);
  int e = errno;
  if (!nb)
    fcntl(fd, F_SETFL, fl);
  errno = e;
  return w;
}
long hook_tee(int fd_in, int fd_out, size_t len, unsigned flags) {
  (void)flags;
  struct stat si, so;
  if (fstat(fd_in, &si) < 0 || fstat(fd_out, &so) < 0)
    return RET(-1);
  if (!S_ISFIFO(si.st_mode) || !S_ISFIFO(so.st_mode))
    return fail(22);
  if (!len)
    return 0;
  if (len > (1u << 20))
    len = 1u << 20;
  pthread_mutex_lock(&g_peek_lock);
  eom_peek_t *p = &g_peek[fd_in];
  long ret;
  if (p->buf) {
    size_t avail = p->len - p->off;
    size_t c = len < avail ? len : avail;
    ssize_t w = write_nonblock(fd_out, p->buf + p->off, c);
    ret = w < 0 ? RET(-1) : (long)w;
  } else {
    unsigned char *tmp = malloc(len);
    if (!tmp) {
      pthread_mutex_unlock(&g_peek_lock);
      return fail(12);
    }
    ssize_t r = read(fd_in, tmp, len);
    if (r <= 0) {
      free(tmp);
      pthread_mutex_unlock(&g_peek_lock);
      return r == 0 ? 0 : RET(-1);
    }
    ssize_t w = write_nonblock(fd_out, tmp, (size_t)r);
    if (w < 0)
      w = 0;
    p->buf = tmp;
    p->len = (size_t)r;
    p->off = 0;
    ret = (long)w;
  }
  pthread_mutex_unlock(&g_peek_lock);
  return ret;
}

/* ---- perf_event_open: contadores de software -----------------------
 * O fd e o read end de um pipe; read() devolve o valor do contador escolhido
 * (task-clock, page-faults, context-switches...) no formato de leitura do
 * perf, e ioctl ENABLE/DISABLE controla a coleta. Hardware -> EPERM. */
#define EOM_PERF_MAX 256
typedef struct {
  int valid, enabled;
  uint32_t type, config;
  uint64_t read_format, id;
  int pid, cpu;
} eom_perf_t;
static eom_perf_t g_perf[EOM_PERF_MAX];
static uint64_t g_perf_next_id = 1;

static uint64_t perf_value(const eom_perf_t *p) {
  struct rusage ru;
  struct timespec ts;
  switch (p->config) {
  case 0: /* PERF_COUNT_SW_CPU_CLOCK */
  case 1: /* PERF_COUNT_SW_TASK_CLOCK */
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
  case 2: /* PAGE_FAULTS */
    return getrusage(RUSAGE_SELF, &ru) ? 0 : (uint64_t)(ru.ru_minflt + ru.ru_majflt);
  case 3: /* CONTEXT_SWITCHES */
    return getrusage(RUSAGE_SELF, &ru) ? 0 : (uint64_t)(ru.ru_nvcsw + ru.ru_nivcsw);
  case 5: /* PAGE_FAULTS_MIN */
    return getrusage(RUSAGE_SELF, &ru) ? 0 : (uint64_t)ru.ru_minflt;
  case 6: /* PAGE_FAULTS_MAJ */
    return getrusage(RUSAGE_SELF, &ru) ? 0 : (uint64_t)ru.ru_majflt;
  default:
    return 0;
  }
}
static long perf_read(int fd, void *buf, size_t n) {
  eom_perf_t *p = &g_perf[fd];
  uint64_t v = p->enabled ? perf_value(p) : 0;
  uint64_t te = 0, tr = 0;
  size_t k = 0;
  if (k + 8 <= n)
    memcpy((char *)buf + k, &v, 8);
  k += 8;
  if (p->read_format & 1) { /* TOTAL_TIME_ENABLED */
    if (k + 8 <= n)
      memcpy((char *)buf + k, &te, 8);
    k += 8;
  }
  if (p->read_format & 2) { /* TOTAL_TIME_RUNNING */
    if (k + 8 <= n)
      memcpy((char *)buf + k, &tr, 8);
    k += 8;
  }
  if (p->read_format & 4) { /* ID */
    if (k + 8 <= n)
      memcpy((char *)buf + k, &p->id, 8);
    k += 8;
  }
  return (long)k;
}
/* -2 = nao e um fd de perf; chamado no inicio de hook_ioctl. */
static long perf_ioctl(int fd, unsigned long req, unsigned long arg) {
  if (fd < 0 || fd >= EOM_PERF_MAX || !g_perf[fd].valid)
    return -2;
  (void)arg;
  switch (req & 0xffffffffu) {
  case 0x2400: /* ENABLE */
    g_perf[fd].enabled = 1;
    return 0;
  case 0x2401: /* DISABLE */
    g_perf[fd].enabled = 0;
    return 0;
  case 0x2402: /* REFRESH */
  case 0x2403: /* RESET */
  case 0x2404: /* SET_OUTPUT */
    return 0;
  default:
    return fail(25); /* ENOTTY */
  }
}

static long eventfd_read(int fd, void *buf, size_t n);
long hook_read_g(int fd, void *buf, size_t n) {
  if (fd == eom_session_fd())
    return fail(9);
  ssize_t fuse_rc = eom_fuse_read(fd, buf, n);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (eom_usb_is_fd(fd))
    return eom_usb_read(fd, buf, n);
  inotify_note_access(fd);
  {
    long ev = eventfd_read(fd, buf, n);
    if (ev != -2)
      return ev;
  }
  if (fd >= 0 && fd < EOM_PERF_MAX && g_perf[fd].valid)
    return perf_read(fd, buf, n);
  ssize_t pk = peek_take(fd, buf, n);
  if (pk != -2)
    return (long)pk;
  if (sfd_get(fd))
    return sfd_read(fd, buf, n);
  if (timerfd_entry(fd))
    return timerfd_read(fd, buf, n);
  if (inotify_get(fd))
    return inotify_read(fd, buf, n);
  if (fd >= LFS_FD_BASE)
    return RET(lfs_read(fd, buf, n));
  /* A blocking pipe/socket/tty read must stay interruptible: the guest
   * signal handler runs in the bridge, and returning EINTR afterwards is what
   * lets musl act on pthread_cancel (a plain host read restarts under
   * SA_RESTART and the cancelled thread never dies). */
  {
    struct stat st;
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0 && !(fl & O_NONBLOCK) && fstat(fd, &st) == 0 &&
        (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode))) {
      int wait_first = 1;
      if (S_ISCHR(st.st_mode)) {
        /* In non-canonical mode with VMIN=0 the kernel read never blocks:
         * it returns available bytes or 0. Waiting for POLLIN here would
         * ignore that contract and hang guests that read until 0 (btop's
         * input loop after a keypress). */
        struct termios tio;
        if (tcgetattr(fd, &tio) == 0 && !(tio.c_lflag & ICANON) && tio.c_cc[VMIN] == 0)
          wait_first = 0;
      }
      if (wait_first) {
        unsigned seq = g_sig_bridge_seq, stop = g_sig_bridge_stop;
        for (;;) {
          if (g_sig_bridge_seq != seq) {
            if (g_sig_bridge_stop != stop)
              return fail(4); /* EINTR: a non-restartable handler ran */
            seq = g_sig_bridge_seq; /* SA_RESTART: keep waiting */
            stop = g_sig_bridge_stop;
          }
          if (g_guest_sig_interrupt && g_guest_sig_interrupt())
            return fail(4); /* HVF: pending signal without SA_RESTART */
          int pr;
          /* Darwin poll misses EOF on drained named FIFOs (GNU make
           * jobserver). select reports the final read as ready. */
          if (S_ISFIFO(st.st_mode) && fd < FD_SETSIZE) {
            fd_set readers;
            FD_ZERO(&readers);
            FD_SET(fd, &readers);
            struct timeval tv = {0, 50000};
            pr = select(fd + 1, &readers, NULL, NULL, &tv);
          } else {
            struct pollfd p = {fd, POLLIN, 0};
            pr = poll(&p, 1, 50);
          }
          if (pr < 0 && errno == EINTR && elf_debug())
            fprintf(stderr, "[READ] poll EINTR pending=%d\n",
                    g_guest_sig_interrupt ? g_guest_sig_interrupt() : -1);
          if (pr > 0)
            break;
          if (pr == 0 || errno == EINTR)
            continue;
          return fail(4);
        }
      }
    }
  }
  long _r = RET(read(fd, buf, n));
  if (elf_debug()) {
    uintptr_t tp;
    EOM_READ_TP(tp);
    struct stat _st;
    int _fs = fstat(fd, &_st) == 0 ? 1 : 0;
    fprintf(stderr, "[DBG] read pid=%d tid=%d (%d,%p,%zu) -> %ld tp=%#llx ident=%s:%llu", (int)getpid(),
            g_guest_tid, fd, buf, n, _r, (unsigned long long)tp,
            !_fs ? "?" : S_ISSOCK(_st.st_mode) ? "sock" : S_ISFIFO(_st.st_mode) ? "fifo" : S_ISREG(_st.st_mode) ? "reg" : "other",
            _fs ? (unsigned long long)_st.st_ino : 0ULL);
    if (_r > 0 && _r <= 8) {
      fprintf(stderr, " bytes:");
      for (long i = 0; i < _r; i++)
        fprintf(stderr, " %02x", ((unsigned char *)buf)[i]);
    }
    fprintf(stderr, "\n");
  }
  return _r;
}
/* eventfd2: the guest fd is an unlinked FIFO opened O_RDWR, so the same
 * descriptor is both readable and writable (a token written by any holder
 * makes it readable) and can travel over SCM_RIGHTS, which a kqueue fd
 * cannot. The 64-bit counter lives in a file-backed MAP_SHARED registry
 * keyed by the FIFO's (device, inode), so dup, fork and transferred
 * descriptors share one Linux-style file description. */
#define EOM_EVENTFD_MAX 1024
#define EOM_EVENTFD_POOL EOM_EVENTFD_MAX
typedef struct {
  _Atomic uint64_t count;
  _Atomic int refs;
  _Atomic int nonblock;
  _Atomic uint64_t ino, dev; /* identity of the backing kqueue fd */
  int sem;                  /* immutable after creation */
} eom_eventfd_state;
static eom_eventfd_state *g_eventfd_pool;
static eom_eventfd_state *g_eventfd_state[EOM_EVENTFD_MAX];
/* AIO contexts still use a pipe write end; that is not an eventfd. */
static int g_eventfd_wr[EOM_EVENTFD_MAX];
static unsigned char g_eventfd_valid[EOM_EVENTFD_MAX];

static eom_eventfd_state *eventfd_pool(void) {
  if (g_eventfd_pool)
    return g_eventfd_pool;
  const char *tmp = eom_tmp_root();
  if ((!tmp || !*tmp) && eom_tmp_init(NULL) == 0)
    tmp = eom_tmp_root();
  if (!tmp || !*tmp)
    tmp = "/tmp";
  char path[1200];
  snprintf(path, sizeof(path), "%s/eom-eventfd-%u.shm", tmp, (unsigned)getuid());
  int fd = open(path, O_RDWR | O_CREAT, 0600);
  if (fd < 0)
    return NULL;
  if (flock(fd, LOCK_EX) < 0) {
    close(fd);
    return NULL;
  }
  size_t size = sizeof(eom_eventfd_state) * EOM_EVENTFD_POOL;
  struct stat st;
  void *m = MAP_FAILED;
  if (fstat(fd, &st) == 0) {
    if ((size_t)st.st_size != size && ftruncate(fd, (off_t)size) < 0)
      m = MAP_FAILED;
    else
      m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  }
  flock(fd, LOCK_UN);
  close(fd);
  if (m == MAP_FAILED)
    return NULL;
  g_eventfd_pool = m;
  return g_eventfd_pool;
}
static eom_eventfd_state *eventfd_state_new(int sem, int nonblock, uint64_t init,
                                            uint64_t ino, uint64_t dev) {
  eom_eventfd_state *pool = eventfd_pool();
  if (!pool)
    return NULL;
  for (int i = 0; i < EOM_EVENTFD_POOL; i++) {
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&pool[i].refs, &expected, 1,
                                                memory_order_acquire, memory_order_relaxed))
      continue;
    pool[i].sem = sem;
    atomic_store_explicit(&pool[i].count, init, memory_order_relaxed);
    atomic_store_explicit(&pool[i].nonblock, nonblock, memory_order_relaxed);
    atomic_store_explicit(&pool[i].ino, ino, memory_order_relaxed);
    atomic_store_explicit(&pool[i].dev, dev, memory_order_relaxed);
    return &pool[i];
  }
  return NULL;
}
static void eventfd_state_ref(eom_eventfd_state *s) {
  if (s)
    atomic_fetch_add_explicit(&s->refs, 1, memory_order_relaxed);
}
static void eventfd_state_unref(eom_eventfd_state *s) {
  if (s && atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) == 1) {
    atomic_store_explicit(&s->count, 0, memory_order_relaxed);
    atomic_store_explicit(&s->ino, 0, memory_order_relaxed);
    atomic_store_explicit(&s->dev, 0, memory_order_relaxed);
  }
}
/* fork() duplicates every inherited descriptor: each one is a new reference
 * to the same (shared) eventfd state. */
static void eventfd_after_fork(void) {
  for (int fd = 0; fd < EOM_EVENTFD_MAX; fd++)
    eventfd_state_ref(g_eventfd_state[fd]);
}
static int eom_eventfd_write_end(int fd) {
  if (fd < 0 || fd >= EOM_EVENTFD_MAX || !g_eventfd_valid[fd])
    return -1;
  return g_eventfd_wr[fd];
}
/* Leave one token in the FIFO: it only wakes poll(). A full FIFO is fine,
 * the counter is authoritative and readers drain stale tokens. */
static void eventfd_trigger(int fd) {
  uint64_t one = 1;
  (void)write(fd, &one, sizeof(one));
}
static void eventfd_clear(int fd) {
  uint64_t junk;
  while (read(fd, &junk, sizeof(junk)) == (ssize_t)sizeof(junk)) {
  }
}
/* A descriptor received through SCM_RIGHTS is the same kqueue object: find
 * its state by (device, inode) so the receiver shares the counter. */
static void eventfd_adopt(int fd) {
  if (fd < 0 || fd >= EOM_EVENTFD_MAX || g_eventfd_state[fd])
    return;
  struct stat st;
  if (fstat(fd, &st))
    return;
  eom_eventfd_state *pool = eventfd_pool();
  if (!pool)
    return;
  for (int i = 0; i < EOM_EVENTFD_POOL; i++) {
    if (atomic_load_explicit(&pool[i].refs, memory_order_acquire) > 0 &&
        atomic_load_explicit(&pool[i].ino, memory_order_relaxed) == (uint64_t)st.st_ino &&
        atomic_load_explicit(&pool[i].dev, memory_order_relaxed) == (uint64_t)st.st_dev) {
      g_eventfd_state[fd] = &pool[i];
      eventfd_state_ref(&pool[i]);
      return;
    }
  }
}
static long eventfd_write(int fd, const void *buf, size_t n) {
  if (fd < 0 || fd >= EOM_EVENTFD_MAX || !g_eventfd_state[fd])
    return -2;
  if (n != 8)
    return fail(22);
  uint64_t v;
  memcpy(&v, buf, 8);
  if (v == UINT64_MAX)
    return fail(22);
  eom_eventfd_state *s = g_eventfd_state[fd];
  uint64_t old = atomic_load_explicit(&s->count, memory_order_relaxed);
  for (;;) {
    if (old > UINT64_MAX - 1 - v)
      return fail(11);
    if (atomic_compare_exchange_weak_explicit(&s->count, &old, old + v,
                                             memory_order_release, memory_order_relaxed))
      break;
  }
  eventfd_trigger(fd);
  return 8;
}
/* -2 = not an eventfd. */
static long eventfd_read(int fd, void *buf, size_t n) {
  if (fd < 0 || fd >= EOM_EVENTFD_MAX || !g_eventfd_state[fd])
    return -2;
  if (n < 8)
    return fail(22);
  eom_eventfd_state *s = g_eventfd_state[fd];
  for (;;) {
    uint64_t c = atomic_load_explicit(&s->count, memory_order_acquire);
    if (c) {
      uint64_t take = s->sem ? 1 : c;
      if (!atomic_compare_exchange_weak_explicit(&s->count, &c, c - take,
                                                memory_order_acq_rel, memory_order_acquire))
        continue;
      if (c == take) {
        eventfd_clear(fd);
        /* A writer may have added to the counter while we drained. */
        if (atomic_load_explicit(&s->count, memory_order_relaxed))
          eventfd_trigger(fd);
      } else if (s->sem) {
        eventfd_trigger(fd); /* keep the remaining count discoverable */
      }
      memcpy(buf, &take, 8);
      return 8;
    }
    if (atomic_load_explicit(&s->nonblock, memory_order_relaxed))
      return fail(11);
    struct pollfd p = {fd, POLLIN, 0};
    int pr = poll(&p, 1, -1);
    if (pr < 0) {
      if (errno == EINTR)
        continue;
      return fail(4);
    }
    /* Consume stale readiness so a wakeup without a counter cannot spin. */
    if (!atomic_load_explicit(&s->count, memory_order_relaxed))
      eventfd_clear(fd);
  }
}
/* dup()/dup2()/fcntl(F_DUPFD) share the same kqueue object and state. */
static long eventfd_duplicate(int src, long dst) {
  if (dst < 0 || dst == src)
    return dst;
  if (dst < EOM_EVENTFD_MAX && g_eventfd_state[dst]) {
    eventfd_state_unref(g_eventfd_state[dst]);
    g_eventfd_state[dst] = NULL;
  }
  int writer = eom_eventfd_write_end(src);
  int old = eom_eventfd_write_end((int)dst);
  if (old >= 0) {
    close(old);
    g_eventfd_valid[dst] = 0;
  }
  if (src >= 0 && src < EOM_EVENTFD_MAX && g_eventfd_state[src] && dst < EOM_EVENTFD_MAX) {
    g_eventfd_state[dst] = g_eventfd_state[src];
    eventfd_state_ref(g_eventfd_state[dst]);
  }
  if (writer < 0 || dst >= EOM_EVENTFD_MAX)
    return dst;
  int copy = fcntl(writer, F_DUPFD_CLOEXEC, 0);
  if (copy < 0) {
    close((int)dst);
    return -to_linux_errno(errno);
  }
  g_eventfd_wr[dst] = copy;
  g_eventfd_valid[dst] = 1;
  return dst;
}
long hook_eventfd2(unsigned int initval, int flags) {
  if (flags & ~(1 | LINUX_O_CLOEXEC | LINUX_O_NONBLOCK))
    return fail(22);
  const char *tmp = eom_tmp_root();
  if ((!tmp || !*tmp) && eom_tmp_init(NULL) == 0)
    tmp = eom_tmp_root();
  if (!tmp || !*tmp)
    tmp = "/tmp";
  static _Atomic unsigned fifo_seq;
  unsigned seq = atomic_fetch_add(&fifo_seq, 1) + 1;
  char path[1200];
  snprintf(path, sizeof(path), "%s/eom-eventfd-%d-%u.fifo", tmp, (int)getpid(), seq);
  unlink(path);
  if (mkfifo(path, 0600) < 0)
    return RET(-1);
  int fd = open(path, O_RDWR | O_NONBLOCK);
  int saved = errno;
  unlink(path);
  if (fd < 0) {
    errno = saved;
    return RET(-1);
  }
  if (fd >= EOM_EVENTFD_MAX) {
    close(fd);
    return fail(24); /* EMFILE */
  }
  struct stat st;
  eom_eventfd_state *s = NULL;
  if (fstat(fd, &st) == 0)
    s = eventfd_state_new((flags & 1) != 0, (flags & LINUX_O_NONBLOCK) != 0,
                          initval, (uint64_t)st.st_ino, (uint64_t)st.st_dev);
  if (!s) {
    close(fd);
    return fail(24);
  }
  if (fcntl(fd, F_SETFD, (flags & LINUX_O_CLOEXEC) ? FD_CLOEXEC : 0) < 0) {
    int e = errno;
    eventfd_state_unref(s);
    close(fd);
    return fail(to_linux_errno(e));
  }
  g_eventfd_state[fd] = s;
  if (initval)
    eventfd_trigger(fd);
  return fd;
}
/* AIO do Linux emulado sobre um pipe: io_setup devolve o read end (que o
 * nginx registra no epoll) e guarda o write end na tabela do eventfd.
 * io_submit executa a operacao de forma sincrona e enfileira o io_event;
 * cada evento deixa um byte no pipe para acordar poll/epoll. */
#define EOM_AIO_MAX 1024
typedef struct {
  uint64_t data, obj;
  int64_t res, res2;
} eom_io_event_t;
typedef struct {
  unsigned cap, head, count;
  eom_io_event_t *ring;
} eom_aio_ctx_t;
static eom_aio_ctx_t *g_aio[EOM_AIO_MAX];
static pthread_mutex_t g_aio_lock = PTHREAD_MUTEX_INITIALIZER;

static eom_aio_ctx_t *aio_get(int fd) { return fd >= 0 && fd < EOM_AIO_MAX ? g_aio[fd] : NULL; }
static void aio_ctx_close(int fd) {
  if (fd < 0 || fd >= EOM_AIO_MAX)
    return;
  pthread_mutex_lock(&g_aio_lock);
  eom_aio_ctx_t *c = g_aio[fd];
  g_aio[fd] = NULL;
  pthread_mutex_unlock(&g_aio_lock);
  if (c) {
    free(c->ring);
    free(c);
  }
}
static void aio_push(eom_aio_ctx_t *c, const eom_io_event_t *ev) {
  if (c->count == c->cap) {
    unsigned ncap = c->cap ? c->cap * 2 : 64;
    eom_io_event_t *nr = realloc(c->ring, ncap * sizeof(*nr));
    if (!nr)
      return;
    for (unsigned i = 0; i < c->count; i++)
      nr[i] = c->ring[(c->head + i) % c->cap];
    free(c->ring);
    c->ring = nr;
    c->cap = ncap;
    c->head = 0;
  }
  c->ring[(c->head + c->count) % c->cap] = *ev;
  c->count++;
}
static int aio_pop(eom_aio_ctx_t *c, eom_io_event_t *ev) {
  if (!c->count)
    return 0;
  *ev = c->ring[c->head];
  c->head = (c->head + 1) % c->cap;
  c->count--;
  return 1;
}
static void aio_signal(int ctx) {
  int wr = eom_eventfd_write_end(ctx);
  if (wr < 0)
    return;
  char b = 0;
  ssize_t n = write(wr, &b, 1);
  (void)n;
}
long hook_io_setup(unsigned nr_events, void *ctxp) {
  if (!ctxp)
    return fail(14);
  if (!nr_events || nr_events > 65536)
    return fail(22);
  int p[2];
  if (eom_host_pipe2(p, O_CLOEXEC) < 0)
    return RET(-1);
  if (p[0] >= EOM_EVENTFD_MAX || p[0] >= EOM_AIO_MAX) {
    close(p[0]);
    close(p[1]);
    return fail(24); /* EMFILE */
  }
  eom_aio_ctx_t *c = calloc(1, sizeof(*c));
  if (!c) {
    close(p[0]);
    close(p[1]);
    return fail(12);
  }
  c->cap = nr_events;
  c->ring = calloc(c->cap, sizeof(eom_io_event_t));
  if (!c->ring) {
    free(c);
    close(p[0]);
    close(p[1]);
    return fail(12);
  }
  g_aio[p[0]] = c;
  g_eventfd_wr[p[0]] = p[1];
  g_eventfd_valid[p[0]] = 1;
  /* O convidado so faz poll/epoll no contexto; leitura/escrita internas
   * nao podem bloquear. */
  fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
  fcntl(p[1], F_SETFL, fcntl(p[1], F_GETFL) | O_NONBLOCK);
  *(unsigned long *)ctxp = (unsigned long)p[0];
  return 0;
}
long hook_io_destroy(unsigned long ctx) { return hook_close_fd((int)ctx) < 0 ? fail(9) : 0; }

struct linux_iocb {
  uint64_t data;
  uint32_t key, rw_flags;
  uint16_t opcode;
  int16_t reqprio;
  uint32_t fildes;
  uint64_t buf, nbytes;
  int64_t offset;
  uint64_t reserved2;
  uint32_t flags, resfd;
};
struct linux_io_event {
  uint64_t data, obj;
  int64_t res, res2;
};
long hook_io_submit(unsigned long ctx, long nr, void *iocbpp) {
  int cfd = (int)ctx;
  eom_aio_ctx_t *c = aio_get(cfd);
  if (!c)
    return fail(22);
  if (nr < 0 || (nr && !iocbpp))
    return fail(22);
  struct linux_iocb **ios = iocbpp;
  long done = 0;
  for (long i = 0; i < nr; i++) {
    struct linux_iocb *io = ios[i];
    if (!io)
      continue;
    int fd = (int)io->fildes;
    int64_t res;
    int err = 0;
    switch (io->opcode) {
    case 0: /* PREAD */
      res = pread(fd, (void *)(uintptr_t)io->buf, (size_t)io->nbytes, (off_t)io->offset);
      err = errno;
      break;
    case 1: /* PWRITE */
      res = pwrite(fd, (void *)(uintptr_t)io->buf, (size_t)io->nbytes, (off_t)io->offset);
      err = errno;
      break;
    case 2: /* FSYNC */
    case 3: /* FDSYNC */
      res = fsync(fd);
      err = errno;
      break;
    case 5: /* POLL */
    case 6: /* NOOP */
      res = 0;
      break;
    case 7: /* PREADV */
      res =
          preadv(fd, (const struct iovec *)(uintptr_t)io->buf, (int)io->nbytes, (off_t)io->offset);
      err = errno;
      break;
    case 8: /* PWRITEV */
      res =
          pwritev(fd, (const struct iovec *)(uintptr_t)io->buf, (int)io->nbytes, (off_t)io->offset);
      err = errno;
      break;
    default:
      res = -22;
      break;
    }
    if (res < 0 && io->opcode != 6)
      res = -to_linux_errno(err);
    eom_io_event_t ev = {io->data, (uint64_t)(uintptr_t)io, res, 0};
    pthread_mutex_lock(&g_aio_lock);
    aio_push(c, &ev);
    pthread_mutex_unlock(&g_aio_lock);
    aio_signal(cfd);
    if ((io->flags & 1) && io->resfd) { /* IOCB_FLAG_RESFD */
      int wr = eom_eventfd_write_end((int)io->resfd);
      if (wr >= 0) {
        uint64_t one = 1;
        ssize_t n = write(wr, &one, 8);
        (void)n;
      }
    }
    done++;
  }
  return done;
}
long hook_io_getevents(unsigned long ctx, long min_nr, long nr, void *events,
                       struct timespec *timeout) {
  int cfd = (int)ctx;
  eom_aio_ctx_t *c = aio_get(cfd);
  if (!c)
    return fail(22);
  if (nr < 0 || (nr && !events))
    return fail(22);
  struct linux_io_event *out = events;
  long got = 0;
  if (min_nr < 0)
    min_nr = 0;
  if (min_nr > nr)
    min_nr = nr;
  uint64_t deadline = 0;
  int has_deadline = 0;
  if (timeout) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    deadline = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec +
               (uint64_t)timeout->tv_sec * 1000000000ull + (uint64_t)timeout->tv_nsec;
    has_deadline = 1;
  }
  for (;;) {
    pthread_mutex_lock(&g_aio_lock);
    while (got < nr) {
      eom_io_event_t ev;
      if (!aio_pop(c, &ev))
        break;
      if (out) {
        out[got].data = ev.data;
        out[got].obj = ev.obj;
        out[got].res = ev.res;
        out[got].res2 = ev.res2;
      }
      got++;
      char tok;
      ssize_t rd = read(cfd, &tok, 1); /* drena o sinal do pipe */
      (void)rd;
    }
    pthread_mutex_unlock(&g_aio_lock);
    if (got >= min_nr)
      return got;
    int ms = -1;
    if (has_deadline) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      uint64_t n = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      if (n >= deadline)
        return got;
      ms = (int)((deadline - n) / 1000000);
    }
    struct pollfd p = {cfd, POLLIN, 0};
    int pr = poll(&p, 1, ms);
    if (pr == 0)
      return got;
    if (pr < 0 && errno != EINTR)
      return got ? got : RET(-1);
  }
}
long hook_io_cancel(unsigned long ctx, void *iocb, void *result) {
  int cfd = (int)ctx;
  eom_aio_ctx_t *c = aio_get(cfd);
  if (!c || !iocb)
    return fail(22);
  long rc = 2; /* AIO_ALLDONE */
  pthread_mutex_lock(&g_aio_lock);
  for (unsigned i = 0; i < c->count; i++) {
    unsigned pos = (c->head + i) % c->cap;
    if (c->ring[pos].obj != (uint64_t)(uintptr_t)iocb)
      continue;
    eom_io_event_t ev = c->ring[pos];
    ev.res = -125; /* ECANCELED */
    if (result)
      memcpy(result, &ev, sizeof(ev));
    for (unsigned j = i; j + 1 < c->count; j++) {
      unsigned a = (c->head + j) % c->cap;
      unsigned b = (c->head + j + 1) % c->cap;
      c->ring[a] = c->ring[b];
    }
    c->count--;
    rc = 0; /* AIO_CANCELED */
    break;
  }
  pthread_mutex_unlock(&g_aio_lock);
  if (rc == 0) {
    char tok;
    ssize_t rd = read(cfd, &tok, 1); /* remove o sinal do evento cancelado */
    (void)rd;
  }
  return rc;
}
long hook_io_pgetevents(unsigned long ctx, long min_nr, long nr, void *events,
                        struct timespec *timeout, void *sigmask) {
  (void)sigmask;
  return hook_io_getevents(ctx, min_nr, nr, events, timeout);
}
/* epoll emulado sobre kqueue: o fd entregue ao convidado e um kqueue do
 * host e o udata de cada kevent carrega o data do epoll_event. */
#define EOM_EPOLLIN 0x001u
#define EOM_EPOLLOUT 0x004u
#define EOM_EPOLLERR 0x008u
#define EOM_EPOLLHUP 0x010u
#define EOM_EPOLLRDHUP 0x2000u
#define EOM_EPOLLEXCLUSIVE 0x10000000u
#define EOM_EPOLLONESHOT 0x40000000u
#define EOM_EPOLLET 0x80000000u
/* struct epoll_event e "packed" so no x86-64; no arm64 o data fica no
 * offset 8. Acessa por memcpy para nao depender do alinhamento. */
#if defined(__x86_64__)
#define EOM_EPOLL_EVENT_SIZE 12
#define EOM_EPOLL_DATA_OFF 4
#else
#define EOM_EPOLL_EVENT_SIZE 16
#define EOM_EPOLL_DATA_OFF 8
#endif
struct eom_epoll_event {
  uint32_t events;
  uint64_t data;
};
static struct eom_epoll_event epoll_event_get(const void *p) {
  struct eom_epoll_event ev;
  memcpy(&ev.events, p, 4);
  memcpy(&ev.data, (const char *)p + EOM_EPOLL_DATA_OFF, 8);
  return ev;
}
static void epoll_event_put(void *p, uint32_t events, uint64_t data) {
  memcpy(p, &events, 4);
  memcpy((char *)p + EOM_EPOLL_DATA_OFF, &data, 8);
}
/* kqueue silently updates an existing filter and only reports ENOENT for a
 * delete, so a bounded (epfd, fd) list backs Linux's EEXIST/ENOENT contract.
 * It is a hint, never authority for deletes: the kevent result still counts.
 * EPOLLEXCLUSIVE registrations arbitrate ownership of the kqueue filter: one
 * exclusive registration per fd is "applied" at a time and hands off after
 * its event is consumed. */
#define EOM_EPOLL_REG_MAX 4096
static struct {
  int epfd, fd;
  int exclusive, applied;
  uint32_t events;
  uint64_t data;
} g_epoll_regs[EOM_EPOLL_REG_MAX];
static int g_epoll_reg_count;
static pthread_mutex_t g_epoll_reg_lock = PTHREAD_MUTEX_INITIALIZER;
static void epoll_drop_filters(int epfd, int fd);
static int epoll_reg_apply(int i);
static void epoll_reg_unapply(int i);
static int epoll_excl_served(int epfd, int fd);

static int epoll_reg_find(int epfd, int fd) {
  for (int i = 0; i < g_epoll_reg_count; i++)
    if (g_epoll_regs[i].epfd == epfd && g_epoll_regs[i].fd == fd)
      return i;
  return -1;
}
/* Next exclusive registration for fd, cyclically after `after` (or from the
 * start when after < 0). */
static int epoll_reg_find_exclusive(int fd, int after) {
  if (!g_epoll_reg_count)
    return -1;
  for (int k = 1; k <= g_epoll_reg_count; k++) {
    int i = (after + k + g_epoll_reg_count) % g_epoll_reg_count;
    if (g_epoll_regs[i].fd == fd && g_epoll_regs[i].exclusive)
      return i;
  }
  return -1;
}
static void epoll_reg_remove_at(int i) {
  int fd = g_epoll_regs[i].fd;
  int epfd = g_epoll_regs[i].epfd;
  int exclusive = g_epoll_regs[i].exclusive;
  int handoff = exclusive && g_epoll_regs[i].applied;
  if (g_epoll_regs[i].applied)
    epoll_reg_unapply(i);
  g_epoll_regs[i] = g_epoll_regs[--g_epoll_reg_count];
  if (exclusive)
    (void)epoll_excl_served(epfd, fd);
  if (handoff) {
    int next = epoll_reg_find_exclusive(fd, -1);
    if (next >= 0)
      (void)epoll_reg_apply(next);
  }
}
static int epoll_reg_add(int epfd, int fd, int exclusive, uint32_t events,
                         uint64_t data) {
  if (g_epoll_reg_count >= EOM_EPOLL_REG_MAX)
    return -1;
  int i = g_epoll_reg_count++;
  g_epoll_regs[i].epfd = epfd;
  g_epoll_regs[i].fd = fd;
  g_epoll_regs[i].exclusive = exclusive;
  g_epoll_regs[i].applied = 0;
  g_epoll_regs[i].events = events;
  g_epoll_regs[i].data = data;
  return i;
}
/* Remove one registration; 1 when it existed. */
static int epoll_reg_del(int epfd, int fd) {
  pthread_mutex_lock(&g_epoll_reg_lock);
  int i = epoll_reg_find(epfd, fd);
  if (i >= 0)
    epoll_reg_remove_at(i);
  pthread_mutex_unlock(&g_epoll_reg_lock);
  return i >= 0;
}
/* The fd goes away (or an epoll instance does): forget every use of it. */
static void epoll_reg_close(int fd) {
  pthread_mutex_lock(&g_epoll_reg_lock);
  for (int i = 0; i < g_epoll_reg_count;)
    if (g_epoll_regs[i].epfd == fd || g_epoll_regs[i].fd == fd)
      epoll_reg_remove_at(i);
    else
      i++;
  pthread_mutex_unlock(&g_epoll_reg_lock);
}
static void epoll_reg_dup(int oldfd, int newfd) {
  pthread_mutex_lock(&g_epoll_reg_lock);
  int n = 1;
  for (int i = 0; n && i < g_epoll_reg_count; i++)
    if (g_epoll_regs[i].fd == oldfd) {
      int ri = epoll_reg_add(g_epoll_regs[i].epfd, newfd,
                             g_epoll_regs[i].exclusive, g_epoll_regs[i].events,
                             g_epoll_regs[i].data);
      if (ri >= 0 &&
          (!g_epoll_regs[ri].exclusive ||
           epoll_reg_find_exclusive(newfd, -1) == ri))
        (void)epoll_reg_apply(ri);
      n = g_epoll_reg_count;
    }
  pthread_mutex_unlock(&g_epoll_reg_lock);
}
/* The owner consumed an event: rotate the exclusive ownership so another
 * epoll instance registered on the same fd is woken next. */
static void epoll_reg_served(int epfd, int fd) {
  pthread_mutex_lock(&g_epoll_reg_lock);
  int i = epoll_reg_find(epfd, fd);
  if (i >= 0 && g_epoll_regs[i].exclusive && g_epoll_regs[i].applied) {
    epoll_reg_unapply(i);
    if (!epoll_excl_served(epfd, fd)) {
      /* No shared registry: hand the filter to the next local registration. */
      int next = epoll_reg_find_exclusive(fd, i);
      if (next >= 0)
        (void)epoll_reg_apply(next);
    }
  }
  pthread_mutex_unlock(&g_epoll_reg_lock);
}
static void epoll_drop_filters(int epfd, int fd) {
  struct kevent kev;
  EV_SET(&kev, (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
  (void)kevent(epfd, &kev, 1, NULL, 0, NULL);
  EV_SET(&kev, (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
  (void)kevent(epfd, &kev, 1, NULL, 0, NULL);
}
static int epoll_reg_apply(int i) {
  struct {
    int epfd, fd;
    int exclusive, applied;
    uint32_t events;
    uint64_t data;
  } *g = &g_epoll_regs[i];
  struct kevent kev[2];
  int n = 0;
  uint16_t kflags = EV_ADD | EV_ENABLE;
  if (g->events & EOM_EPOLLET)
    kflags |= EV_CLEAR;
  if (g->events & EOM_EPOLLONESHOT)
    kflags |= EV_ONESHOT;
  void *ud = (void *)(uintptr_t)g->data;
  if (g->events & (EOM_EPOLLIN | 0x002 | 0x040 | 0x080 | EOM_EPOLLRDHUP))
    EV_SET(&kev[n++], (uintptr_t)g->fd, EVFILT_READ, kflags, 0, 0, ud);
  if (g->events & (EOM_EPOLLOUT | 0x100 | 0x200))
    EV_SET(&kev[n++], (uintptr_t)g->fd, EVFILT_WRITE, kflags, 0, 0, ud);
  if (n && kevent(g->epfd, kev, n, NULL, 0, NULL) < 0)
    return -1;
  g->applied = 1;
  return 0;
}
static void epoll_reg_unapply(int i) {
  epoll_drop_filters(g_epoll_regs[i].epfd, g_epoll_regs[i].fd);
  g_epoll_regs[i].applied = 0;
}
/* Cross-process EPOLLEXCLUSIVE ownership. The local table above decides
 * which kqueue holds the filter, but several guest processes may watch the
 * same object. A session-shared registry keyed by the target fd's
 * (device, inode) holds one claim token per object: the claimer installs the
 * filter, and after it serves an event (or closes the registration) the
 * token is released and the next epoll_wait claims it lazily. A kqueue
 * filter cannot be installed into another process's kqueue, so ownership
 * moves only when that process next calls epoll_wait. */
#define EOM_EXCL_ENTRIES 128
typedef struct {
  _Atomic uint64_t key;
  _Atomic int32_t owner_pid;
  _Atomic int32_t owner_epfd;
} eom_excl_entry;
typedef struct {
  _Atomic uint32_t magic;
  _Atomic uint32_t lock;
  eom_excl_entry e[EOM_EXCL_ENTRIES];
} eom_excl_registry;
#define EOM_EXCL_MAGIC 0x454f4d45u /* "EOME" */
static eom_excl_registry *g_excl_reg;
static int g_excl_reg_state;

static void excl_lock(_Atomic uint32_t *l) {
  uint32_t self = (uint32_t)getpid() + 1;
  for (;;) {
    uint32_t expected = 0;
    if (atomic_compare_exchange_weak_explicit(l, &expected, self,
                                              memory_order_acquire,
                                              memory_order_relaxed))
      return;
    if (expected) {
      pid_t owner = (pid_t)(expected - 1);
      if (kill(owner, 0) < 0 && errno == ESRCH &&
          atomic_compare_exchange_strong_explicit(l, &expected, self,
                                                 memory_order_acquire,
                                                 memory_order_relaxed))
        return;
    }
    sched_yield();
  }
}
static void excl_unlock(_Atomic uint32_t *l) {
  atomic_store_explicit(l, 0, memory_order_release);
}
static eom_excl_registry *excl_registry(void) {
  if (g_excl_reg_state)
    return g_excl_reg_state > 0 ? g_excl_reg : NULL;
  const char *tmp = eom_tmp_root();
  if ((!tmp || !*tmp) && eom_tmp_init(NULL) == 0)
    tmp = eom_tmp_root();
  if (!tmp || !*tmp)
    tmp = "/tmp";
  char path[1200];
  snprintf(path, sizeof(path), "%s/eom-epoll-excl-%u.shm", tmp, (unsigned)getuid());
  int fd = open(path, O_RDWR | O_CREAT, 0600);
  if (fd < 0) {
    g_excl_reg_state = -1;
    return NULL;
  }
  if (flock(fd, LOCK_EX) < 0) {
    close(fd);
    g_excl_reg_state = -1;
    return NULL;
  }
  size_t size = sizeof(eom_excl_registry);
  struct stat st;
  void *m = MAP_FAILED;
  if (fstat(fd, &st) == 0) {
    if ((size_t)st.st_size != size && ftruncate(fd, (off_t)size) < 0)
      m = MAP_FAILED;
    else
      m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  }
  flock(fd, LOCK_UN);
  close(fd);
  if (m == MAP_FAILED) {
    g_excl_reg_state = -1;
    return NULL;
  }
  g_excl_reg = m;
  if (atomic_load_explicit(&g_excl_reg->magic, memory_order_acquire) !=
      EOM_EXCL_MAGIC)
    atomic_store_explicit(&g_excl_reg->magic, EOM_EXCL_MAGIC, memory_order_release);
  g_excl_reg_state = 1;
  return g_excl_reg;
}
static uint64_t excl_key(int fd) {
  struct stat st;
  if (fd < 0 || fstat(fd, &st))
    return 0;
  uint64_t key = (uint64_t)st.st_ino * 0x9e3779b97f4a7c15ULL ^
                 (uint64_t)(uint32_t)st.st_dev;
  return key ? key : 1;
}
/* Registry lock held. */
static eom_excl_entry *excl_find(eom_excl_registry *r, uint64_t key, int create) {
  eom_excl_entry *free_slot = NULL;
  for (int i = 0; i < EOM_EXCL_ENTRIES; i++) {
    uint64_t k = atomic_load_explicit(&r->e[i].key, memory_order_relaxed);
    if (k == key)
      return &r->e[i];
    if (!k && !free_slot)
      free_slot = &r->e[i];
  }
  if (!create || !free_slot)
    return NULL;
  atomic_store_explicit(&free_slot->key, key, memory_order_relaxed);
  atomic_store_explicit(&free_slot->owner_pid, 0, memory_order_relaxed);
  atomic_store_explicit(&free_slot->owner_epfd, 0, memory_order_relaxed);
  return free_slot;
}
static void excl_purge(eom_excl_entry *e) {
  int pid = atomic_load_explicit(&e->owner_pid, memory_order_relaxed);
  if (pid && kill(pid, 0) < 0 && errno == ESRCH) {
    atomic_store_explicit(&e->owner_pid, 0, memory_order_relaxed);
    atomic_store_explicit(&e->owner_epfd, 0, memory_order_relaxed);
  }
}
static int excl_is_owner(eom_excl_entry *e, int epfd) {
  return atomic_load_explicit(&e->owner_pid, memory_order_relaxed) == getpid() &&
         atomic_load_explicit(&e->owner_epfd, memory_order_relaxed) == epfd;
}
static int excl_claim(eom_excl_entry *e, int epfd) {
  int32_t expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&e->owner_pid, &expected,
                                              (int32_t)getpid(),
                                              memory_order_acq_rel,
                                              memory_order_relaxed))
    return 0;
  atomic_store_explicit(&e->owner_epfd, (int32_t)epfd, memory_order_relaxed);
  return 1;
}
static void excl_release(eom_excl_entry *e, int epfd) {
  if (!excl_is_owner(e, epfd))
    return;
  atomic_store_explicit(&e->owner_epfd, 0, memory_order_relaxed);
  atomic_store_explicit(&e->owner_pid, 0, memory_order_release);
}
/* Rotate one served/released registration. Registry lock held. */
static void excl_served(eom_excl_registry *r, int epfd, int fd) {
  uint64_t key = excl_key(fd);
  eom_excl_entry *e = key ? excl_find(r, key, 0) : NULL;
  if (e)
    excl_release(e, epfd);
}
/* Release the claim of one registration. Returns 1 when the shared registry
 * handled it, 0 when unavailable. The caller holds g_epoll_reg_lock. */
static int epoll_excl_served(int epfd, int fd) {
  eom_excl_registry *r = excl_registry();
  if (!r)
    return 0;
  excl_lock(&r->lock);
  excl_served(r, epfd, fd);
  excl_unlock(&r->lock);
  return 1;
}
/* Lazy ownership re-application: a process that becomes the owner while it
 * was not waiting applies the kqueue filter here, at its next epoll_wait. */
static void epoll_excl_sync(void) {
  eom_excl_registry *r = excl_registry();
  if (!r)
    return;
  pthread_mutex_lock(&g_epoll_reg_lock);
  excl_lock(&r->lock);
  for (int i = 0; i < g_epoll_reg_count; i++) {
    if (!g_epoll_regs[i].exclusive)
      continue;
    uint64_t key = excl_key(g_epoll_regs[i].fd);
    eom_excl_entry *e = key ? excl_find(r, key, 1) : NULL;
    if (!e) {
      if (g_epoll_regs[i].applied)
        epoll_reg_unapply(i);
      continue;
    }
    excl_purge(e);
    int mine = excl_is_owner(e, g_epoll_regs[i].epfd);
    if (!mine && atomic_load_explicit(&e->owner_pid, memory_order_relaxed) == 0)
      mine = excl_claim(e, g_epoll_regs[i].epfd);
    if (mine) {
      if (!g_epoll_regs[i].applied)
        (void)epoll_reg_apply(i);
    } else if (g_epoll_regs[i].applied) {
      epoll_reg_unapply(i);
    }
  }
  excl_unlock(&r->lock);
  pthread_mutex_unlock(&g_epoll_reg_lock);
}
static pthread_once_t epoll_reg_once = PTHREAD_ONCE_INIT;
static void epoll_reg_child(void) {
  /* The child shares kqueues with the parent but must not unapply the
   * parent's filters; it rebuilds its own bookkeeping. */
  g_epoll_reg_count = 0;
  g_epoll_reg_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}
static void epoll_reg_atfork(void) { pthread_atfork(NULL, NULL, epoll_reg_child); }
long hook_epoll_create1(int flags) {
  if (flags & ~LINUX_O_CLOEXEC)
    return fail(22);
  pthread_once(&epoll_reg_once, epoll_reg_atfork);
  int kq = kqueue();
  if (kq < 0)
    return RET(-1);
  if ((flags & LINUX_O_CLOEXEC) && eom_host_fd_flags(kq, O_CLOEXEC) < 0) {
    int saved = errno;
    close(kq);
    return fail(to_linux_errno(saved));
  }
  return kq;
}
long hook_epoll_ctl(int epfd, int op, int fd, void *event) {
  if (op == 2) { /* EPOLL_CTL_DEL: event pode ser NULL */
    int registered = epoll_reg_del(epfd, fd);
    struct kevent kev[2];
    EV_SET(&kev[0], (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    EV_SET(&kev[1], (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
    int dropped = 0;
    for (int i = 0; i < 2; i++)
      if (kevent(epfd, &kev[i], 1, NULL, 0, NULL) == 0)
        dropped = 1;
    return registered || dropped ? 0 : fail(2); /* ENOENT */
  }
  if (!event)
    return fail(14);
  struct eom_epoll_event _ev = epoll_event_get(event);
  struct eom_epoll_event *ev = &_ev;
  int excl = (ev->events & EOM_EPOLLEXCLUSIVE) != 0;
  /* Linux: exclusive wakeup is an ADD-time attribute and cannot be
   * combined with EPOLLONESHOT. */
  if (excl && (op != 1 || (ev->events & EOM_EPOLLONESHOT)))
    return fail(22);
  if (op == 3) { /* EPOLL_CTL_MOD */
    pthread_mutex_lock(&g_epoll_reg_lock);
    int i = epoll_reg_find(epfd, fd);
    if (i < 0) {
      pthread_mutex_unlock(&g_epoll_reg_lock);
      return fail(2); /* ENOENT */
    }
    epoll_reg_unapply(i);
    g_epoll_regs[i].events = ev->events;
    g_epoll_regs[i].data = ev->data;
    int rc = epoll_reg_apply(i);
    pthread_mutex_unlock(&g_epoll_reg_lock);
    return rc < 0 ? RET(-1) : 0;
  }
  if (op != 1)
    return fail(22);
  pthread_mutex_lock(&g_epoll_reg_lock);
  if (epoll_reg_find(epfd, fd) >= 0) {
    pthread_mutex_unlock(&g_epoll_reg_lock);
    return fail(17); /* EEXIST */
  }
  int i = epoll_reg_add(epfd, fd, excl, ev->events, ev->data);
  int rc = 0;
  if (i < 0) {
    rc = -1;
  } else if (!excl) {
    rc = epoll_reg_apply(i);
  } else {
    uint64_t key = excl_key(fd);
    eom_excl_registry *R = excl_registry();
    if (!R || !key) {
      rc = epoll_reg_apply(i);
    } else {
      excl_lock(&R->lock);
      eom_excl_entry *e = excl_find(R, key, 1);
      excl_purge(e);
      int mine = excl_is_owner(e, epfd);
      if (!mine && atomic_load_explicit(&e->owner_pid, memory_order_relaxed) == 0)
        mine = excl_claim(e, epfd);
      if (mine)
        rc = epoll_reg_apply(i);
      excl_unlock(&R->lock);
    }
  }
  pthread_mutex_unlock(&g_epoll_reg_lock);
  if (i < 0)
    return fail(12); /* ENOMEM: registration table full */
  return rc < 0 ? RET(-1) : 0;
}
static long epoll_wait_common(int epfd, void *events, int maxevents,
                              const struct timespec *timeout) {
  if (maxevents <= 0)
    return fail(22);
  if (!events)
    return fail(14);
  epoll_excl_sync();
  char *out = events;
  int total = 0;
  uint64_t deadline = 0;
  if (timeout && eom_deadline_start(timeout, &deadline) < 0)
    return RET(-1);
  while (total < maxevents) {
    struct kevent kev[64];
    int want = maxevents - total;
    if (want > 64)
      want = 64;
    int prime = sfd_any();
    if (prime)
      sfd_prime_all();
    uint64_t rem = UINT64_MAX;
    if (total)
      rem = 0;
    else if (timeout && eom_deadline_remaining(deadline, &rem) < 0)
      return RET(-1);
    uint64_t ns = prime && rem > 10000000 ? 10000000 : rem;
    struct timespec slice = {(time_t)(ns / 1000000000ULL), (long)(ns % 1000000000ULL)};
    int n = kevent(epfd, NULL, 0, kev, want, (total || timeout || prime) ? &slice : NULL);
    if (n < 0)
      return total ? total : RET(-1);
    if (n == 0) {
      if (total)
        return total;
      if (!timeout) {
        if (prime)
          continue;
        return 0;
      }
      if (eom_deadline_remaining(deadline, &rem) < 0)
        return RET(-1);
      if (rem)
        continue;
      return 0;
    }
    for (int i = 0; i < n; i++) {
      uint32_t ev = 0;
      if (kev[i].filter == EVFILT_READ)
        ev |= EOM_EPOLLIN;
      else if (kev[i].filter == EVFILT_WRITE)
        ev |= EOM_EPOLLOUT;
      if (kev[i].flags & EV_ERROR)
        ev |= EOM_EPOLLERR;
      if (kev[i].flags & EV_EOF) {
        ev |= EOM_EPOLLHUP;
        if (kev[i].filter == EVFILT_READ)
          ev |= EOM_EPOLLRDHUP;
      }
      epoll_event_put(out + (size_t)(total + i) * EOM_EPOLL_EVENT_SIZE, ev,
                      (uint64_t)(uintptr_t)kev[i].udata);
      epoll_reg_served(epfd, (int)kev[i].ident);
    }
    total += n;
    if (n < want)
      break; /* nada mais pronto neste instante */
  }
  return total;
}
long hook_epoll_pwait(int epfd, void *events, int maxevents, int timeout, const void *sigmask,
                      size_t sigsetsize) {
  tmask_t tm __attribute__((cleanup(tmask_cleanup))) = {0};
  if (tmask_begin(&tm, sigmask, sigsetsize) < 0)
    return RET(-1);
  struct timespec ts;
  const struct timespec *tsp = NULL;
  if (timeout >= 0) {
    ts.tv_sec = timeout / 1000;
    ts.tv_nsec = (long)(timeout % 1000) * 1000000L;
    tsp = &ts;
  }
  return epoll_wait_common(epfd, events, maxevents, tsp);
}
long hook_epoll_pwait2(int epfd, void *events, int maxevents, const struct timespec *timeout,
                       const void *sigmask, size_t sigsetsize) {
  tmask_t tm __attribute__((cleanup(tmask_cleanup))) = {0};
  if (tmask_begin(&tm, sigmask, sigsetsize) < 0)
    return RET(-1);
  return epoll_wait_common(epfd, events, maxevents, timeout);
}
long hook_write_g(int fd, const void *buf, size_t n) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (fd == eom_session_fd())
    return fail(9);
  long fuse_rc = eom_fuse_device_write(fd, buf, n);
  if (fuse_rc == EOM_FUSE_NOT_HANDLED)
    fuse_rc = eom_fuse_write(fd, buf, n);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (eom_usb_is_fd(fd))
    return eom_usb_write(fd, buf, n);
  if (eom_is_full_fd(fd))
    return fail(28); /* ENOSPC: /dev/full */
  long r;
  if (nl_is_fd(fd))
    r = nl_sendto(fd, buf, n);
  else if (fd >= 0 && fd < EOM_EVENTFD_MAX && g_eventfd_state[fd])
    r = eventfd_write(fd, buf, n);
  else
    r = RET(write(fd, buf, n));
  if (elf_debug()) {
    struct stat _wst;
    int _wfs = fstat(fd, &_wst) == 0 ? 1 : 0;
    fprintf(stderr, "[DBG] write pid=%d tid=%d (%d,%zu) -> %ld nl=%d ident=%s:%llu", (int)getpid(),
            g_guest_tid, fd, n, r, nl_is_fd(fd),
            !_wfs ? "?" : S_ISSOCK(_wst.st_mode) ? "sock" : S_ISFIFO(_wst.st_mode) ? "fifo" : S_ISREG(_wst.st_mode) ? "reg" : "other",
            _wfs ? (unsigned long long)_wst.st_ino : 0ULL);
    if (r > 0 && r <= 8 && buf) {
      fprintf(stderr, " bytes:");
      for (long i = 0; i < r; i++)
        fprintf(stderr, " %02x", ((const unsigned char *)buf)[i]);
    }
    fprintf(stderr, "\n");
  }
  return r;
}
/* ---- pidfd sobre kqueue (EVFILT_PROC/NOTE_EXIT) --------------------- */
#define EOM_PIDFD_MAX 1024
static int g_pidfd_pid[EOM_PIDFD_MAX];
static unsigned char g_pidfd_valid[EOM_PIDFD_MAX];
static void pidfd_close(int fd) {
  if (fd >= 0 && fd < EOM_PIDFD_MAX)
    g_pidfd_valid[fd] = 0;
}
static int pidfd_pid(int fd) {
  return fd >= 0 && fd < EOM_PIDFD_MAX && g_pidfd_valid[fd] ? g_pidfd_pid[fd] : -1;
}
/* Cria um pidfd (kqueue com EVFILT_PROC/NOTE_EXIT) para pid. */
int eom_pidfd_make(int pid) {
  int kq = kqueue();
  if (kq < 0)
    return -1;
  if (kq >= EOM_PIDFD_MAX) {
    close(kq);
    errno = EMFILE;
    return -1;
  }
  struct kevent ev;
  EV_SET(&ev, (uintptr_t)pid, EVFILT_PROC, EV_ADD | EV_ENABLE, NOTE_EXIT, 0, 0);
  if (kevent(kq, &ev, 1, NULL, 0, NULL) < 0) {
    int e = errno;
    close(kq);
    errno = e;
    return -1;
  }
  g_pidfd_pid[kq] = pid;
  g_pidfd_valid[kq] = 1;
  return kq;
}
static void io_uring_close(int fd);
static void bpf_close(int fd);
long hook_close_fd(int fd) {
  if (elf_debug())
    fprintf(stderr, "[DBG] close(%d) pid=%d\n", fd, getpid());
  eom_abstract_owner_close(fd);
  long fuse_rc = eom_fuse_close_fd(fd);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  eom_gamepad_close_fd(fd);
  eom_serial_close_fd(fd);
  (void)eom_usb_close_fd(fd);
  epoll_reg_close(fd);
  if (fd >= 0 && fd < EOM_PASSCRED_MAX)
    g_passcred[fd] = 0;
  if (fd == eom_session_fd())
    return fail(9);
  seal_close(fd);
  if (eom_is_full_fd(fd))
    g_eom_full_fds[fd] = 0;
  timerfd_close(fd);
  pidfd_close(fd);
  inotify_note_close(fd);
  inotify_close(fd);
  peek_close(fd);
  sfd_close(fd);
  aio_ctx_close(fd);
  bpf_close(fd);
  if (fd >= 0 && fd < EOM_PERF_MAX)
    g_perf[fd].valid = 0;
  io_uring_close(fd);
  if (fd >= 0 && fd < EOM_EVENTFD_MAX) {
    if (g_eventfd_state[fd]) {
      eventfd_state_unref(g_eventfd_state[fd]);
      g_eventfd_state[fd] = NULL;
    }
    if (g_eventfd_valid[fd]) {
      close(g_eventfd_wr[fd]);
      g_eventfd_wr[fd] = -1;
      g_eventfd_valid[fd] = 0;
    }
  }
  if (nl_is_fd(fd))
    return nl_close(fd);
  if (fd >= LFS_FD_BASE)
    return RET(lfs_close(fd));
  if (fd >= 0 && fd < MAX_DIRFDS && g_dirs[fd]) {
    closedir(g_dirs[fd]);
    g_dirs[fd] = NULL;
  }
  int rc = close(fd);
  if (getenv("EOM_DEBUG_FD")) {
    uintptr_t lr = (uintptr_t)guest_lr(), off = 0;
    const char *m = lr ? eom_module_name(lr - 4, &off) : NULL;
    fprintf(stderr, "[FDCLOSE] pid=%d fd=%d rc=%d caller=%s+%#llx\n", (int)getpid(), fd, rc,
            m ? m : "?", (unsigned long long)off);
    if (rc < 0 && errno == EBADF)
      close_report_ebadf(fd);
    else if (!rc)
      close_note(fd, lr);
  }
  return RET(rc);
}
long hook_pread64(int fd, void *buf, size_t count, long off) {
  ssize_t fuse_rc = eom_fuse_pread(fd, buf, count, (off_t)off);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (fd == eom_session_fd())
    return fail(9);
  return RET(pread(fd, buf, count, (off_t)off));
}
long hook_pwrite64(int fd, const void *buf, size_t count, long off) {
  ssize_t fuse_rc = eom_fuse_pwrite(fd, buf, count, (off_t)off);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (fd == eom_session_fd())
    return fail(9);
  return RET(pwrite(fd, buf, count, (off_t)off));
}
long hook_readv(int fd, const struct iovec *iov, int iovcnt) {
  if (fd == eom_session_fd()) return fail(9);
  int valid = eom_iov_validate(iov, iovcnt, NULL);
  if (valid < 0) return valid;
  /* One logical read preserves record and virtual-file semantics. */
  if (fd >= LFS_FD_BASE || eom_fuse_is_file_fd(fd) || sfd_get(fd) || timerfd_entry(fd) ||
      inotify_get(fd) || (fd >= 0 && fd < EOM_PERF_MAX && g_perf[fd].valid))
    return eom_iov_read_linear(fd, iov, iovcnt, hook_read_g);
  ssize_t pk = iovcnt > 0 ? peek_take(fd, iov[0].iov_base, iov[0].iov_len) : -2;
  if (pk >= 0) {
    size_t total = (size_t)pk;
    for (int i = 1; i < iovcnt && (size_t)pk == iov[i - 1].iov_len; i++) {
      ssize_t k = peek_take(fd, iov[i].iov_base, iov[i].iov_len);
      if (k <= 0)
        break;
      total += (size_t)k;
      pk = k;
    }
    return (long)total;
  }
  return RET(readv(fd, iov, iovcnt));
}
static int g_writev_dbg;
long hook_writev(int fd, const struct iovec *iov, int iovcnt) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (fd == eom_session_fd()) return fail(9);
  int valid = eom_iov_validate(iov, iovcnt, NULL);
  if (valid < 0) return valid;
  if (eom_fuse_is_device_fd(fd) || eom_fuse_is_file_fd(fd)) {
    size_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
      if (iov[i].iov_len > 128u * 1024u - total)
        return fail(22);
      total += iov[i].iov_len;
    }
    unsigned char *buf = total ? malloc(total) : NULL;
    if (total && !buf)
      return fail(12);
    size_t off = 0;
    for (int i = 0; i < iovcnt; i++) {
      memcpy(buf + off, iov[i].iov_base, iov[i].iov_len);
      off += iov[i].iov_len;
    }
    long rc = eom_fuse_device_write(fd, buf, total);
    if (rc == EOM_FUSE_NOT_HANDLED)
      rc = eom_fuse_write(fd, buf, total);
    free(buf);
    return RET(rc);
  }
  if (eom_is_full_fd(fd)) return fail(28); /* ENOSPC: /dev/full */
  if (nl_is_fd(fd)) {
    unsigned char tmp[16384];
    size_t n = 0;
    for (int i = 0; i < iovcnt && n < sizeof(tmp); i++) {
      size_t c = iov[i].iov_len;
      if (c > sizeof(tmp) - n) c = sizeof(tmp) - n;
      if (c) memcpy(tmp + n, iov[i].iov_base, c);
      n += c;
    }
    return nl_sendto(fd, tmp, n);
  }
  long r = RET(writev(fd, iov, iovcnt));
  if (elf_debug() && g_writev_dbg++ < 12 && iovcnt > 0) {
    unsigned char c = iov[0].iov_len ? *(unsigned char *)iov[0].iov_base : 0;
    fprintf(stderr, "[DBG] writev fd=%d n=%d len=%zu len2=%zu first=%#x -> %ld [", fd, iovcnt,
            iov[0].iov_len, iovcnt > 1 ? iov[1].iov_len : 0, c, r);
    for (size_t k = 0; k < 16 && k < iov[0].iov_len; k++)
      fprintf(stderr, "%02x", ((unsigned char *)iov[0].iov_base)[k]);
    fprintf(stderr, "]\n");
  }
  return r;
}
long hook_preadv(int fd, const struct iovec *iov, int iovcnt, long off) {
  if (fd == eom_session_fd())
    return fail(9);
  ssize_t fuse_rc = eom_fuse_preadv(fd, iov, iovcnt, (off_t)off);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  return RET(preadv(fd, iov, iovcnt, (off_t)off));
}
long hook_pwritev(int fd, const struct iovec *iov, int iovcnt, long off) {
  if (fd == eom_session_fd())
    return fail(9);
  ssize_t fuse_rc = eom_fuse_pwritev(fd, iov, iovcnt, (off_t)off);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  return RET(pwritev(fd, iov, iovcnt, (off_t)off));
}
long hook_pipe2(int fds[2], int flags) {
  if (getenv("EOM_DEBUG_EXEC"))
    fprintf(stderr, "[EXECDBG] pipe2 flags=%x\n", flags);
  if (elf_debug())
    fprintf(stderr, "[DBG] pipe2 pid=%d flags=%x\n", getpid(), flags);
  if (!fds)
    return fail(14); /* EFAULT */
  if (flags & ~(LINUX_O_NONBLOCK | LINUX_O_CLOEXEC))
    return fail(22); /* EINVAL */
  int mflags = 0;
  int dbg_pipe = elf_debug();
  if (flags & LINUX_O_NONBLOCK)
    mflags |= O_NONBLOCK;
  if (flags & LINUX_O_CLOEXEC)
    mflags |= O_CLOEXEC;
  long r = RET(eom_host_pipe2(fds, mflags));
  if (dbg_pipe)
    fprintf(stderr, "[DBG] pipe2 pid=%d -> %ld fds=%d,%d\n", getpid(), r, r ? -1 : fds[0],
            r ? -1 : fds[1]);
  return r;
}
long hook_dup(int fd) {
  if (fd == eom_session_fd())
    return fail(9);
  long r = RET(dup(fd));
  if (r >= 0) {
    eom_fuse_dup_fd(fd, (int)r);
    eom_usb_dup_fd(fd, (int)r);
    eom_gamepad_dup_fd(fd, (int)r);
    eom_serial_dup_fd(fd, (int)r);
    seal_copy(fd, (int)r);
    if (r < 1024 && eom_is_full_fd(fd))
      g_eom_full_fds[r] = 1;
  }
  long d = eventfd_duplicate(fd, r);
  timerfd_duplicate(fd, d);
  inotify_duplicate(fd, d);
  sfd_duplicate(fd, d);
  eom_abstract_owner_dup(fd, (int)d);
  epoll_reg_dup(fd, (int)d);
  return d;
}
long hook_dup3(int oldfd, int newfd, int flags) {
  if (oldfd == eom_session_fd() || newfd == eom_session_fd())
    return fail(9);
  if (oldfd == newfd || flags & ~LINUX_O_CLOEXEC)
    return fail(22);
  int was_full = eom_is_full_fd(oldfd);
  int r = dup2(oldfd, newfd);
  if (r == -1) return RET(r);
  eom_fuse_replace_fd(newfd);
  eom_fuse_dup_fd(oldfd, newfd);
  eom_usb_dup_fd(oldfd, newfd);
  eom_gamepad_dup_fd(oldfd, newfd);
  eom_serial_dup_fd(oldfd, newfd);
  seal_copy(oldfd, newfd);
  if (newfd >= 0 && newfd < 1024) g_eom_full_fds[newfd] = was_full ? 1 : 0;
  if ((flags & LINUX_O_CLOEXEC) && eom_host_fd_flags(newfd, O_CLOEXEC) < 0) {
    int saved = errno; hook_close_fd(newfd); return fail(to_linux_errno(saved));
  }
  if (newfd >= 0 && newfd < MAX_DIRFDS && g_dirs[newfd]) {
    closedir(g_dirs[newfd]); g_dirs[newfd] = NULL;
  }
  peek_close(newfd);
  long d = eventfd_duplicate(oldfd,r);
  timerfd_duplicate(oldfd,d);
  inotify_duplicate(oldfd,d);
  sfd_duplicate(oldfd,d);
  eom_abstract_owner_close(newfd);
  eom_abstract_owner_dup(oldfd, newfd);
  epoll_reg_close(newfd);
  epoll_reg_dup(oldfd, newfd);
  return d;
}
long hook_dup2(int oldfd, int newfd) {
  if (elf_debug())
    fprintf(stderr, "[DBG] dup2(%d,%d) pid=%d\n", oldfd, newfd, getpid());
  if (oldfd == eom_session_fd() || newfd == eom_session_fd())
    return fail(9);
  int was_full = eom_is_full_fd(oldfd);
  long r = RET(dup2(oldfd, newfd));
  if (r < 0 || oldfd == newfd) return r;
  eom_fuse_replace_fd(newfd);
  eom_fuse_dup_fd(oldfd, newfd);
  eom_usb_dup_fd(oldfd, newfd);
  eom_gamepad_dup_fd(oldfd, newfd);
  eom_serial_dup_fd(oldfd, newfd);
  seal_copy(oldfd, newfd);
  if (newfd >= 0 && newfd < MAX_DIRFDS && g_dirs[newfd]) {
    closedir(g_dirs[newfd]); g_dirs[newfd] = NULL;
  }
  peek_close(newfd);
  if (newfd >= 0 && newfd < 1024)
    g_eom_full_fds[newfd] = was_full ? 1 : 0;
  long d = eventfd_duplicate(oldfd,r);
  timerfd_duplicate(oldfd,d);
  inotify_duplicate(oldfd,d);
  sfd_duplicate(oldfd,d);
  eom_abstract_owner_close(newfd);
  eom_abstract_owner_dup(oldfd, newfd);
  epoll_reg_close(newfd);
  epoll_reg_dup(oldfd, newfd);
  return d;
}
long hook_fcntl_cmd(int fd, int cmd, long arg) {
  if (fd == eom_session_fd())
    return fail(9);
  long fuse_rc = eom_fuse_fcntl(fd, cmd, arg);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (eom_usb_is_fd(fd)) {
    long usb_rc = eom_usb_fcntl(fd, cmd, arg);
    if (usb_rc != -2)
      return usb_rc;
  }
  if (eom_serial_is_fd(fd)) {
    long serial_rc = eom_serial_fcntl(fd, cmd, arg);
    if (serial_rc != -2)
      return serial_rc < 0 ? -to_linux_errno((int)-serial_rc) : serial_rc;
  }
  if (fd >= 0 && fd < EOM_EVENTFD_MAX && g_eventfd_state[fd]) {
    if (cmd == 3) /* F_GETFL */
      return atomic_load_explicit(&g_eventfd_state[fd]->nonblock, memory_order_relaxed)
                 ? O_NONBLOCK
                 : 0;
    if (cmd == 4) { /* F_SETFL */
      atomic_store_explicit(&g_eventfd_state[fd]->nonblock,
                            (arg & O_NONBLOCK) != 0, memory_order_relaxed);
      return 0;
    }
  }
  if (inotify_get(fd)) {
    /* A kqueue fd rejects F_SETFL on Darwin: keep O_NONBLOCK virtual. */
    if (cmd == 3) /* F_GETFL */
      return inotify_get(fd)->nonblock ? 0x800 : 0;
    if (cmd == 4) { /* F_SETFL */
      inotify_get(fd)->nonblock = (arg & 0x800) != 0;
      return 0;
    }
  }
  if (cmd == 1033 || cmd == 1034) /* F_ADD_SEALS / F_GET_SEALS */
    return seal_cmd(fd, cmd, arg);
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (cmd == 8 && (arg < 0 || arg > INT32_MAX))
    return fail(1);
  if (cmd == 8 && arg && eom_guest_kill((pid_t)arg, 0) < 0)
    return RET(-1);
  errno = 0;
  long rc = eom_fcntl(fd, cmd, arg);
  if (elf_debug())
    fprintf(stderr, "[DBG] fcntl(fd=%d,cmd=%d,arg=%ld) -> %ld errno=%d\n", fd, cmd, arg, rc,
            rc == -1 ? errno : 0);
  if (rc == -1 && errno)
    return RET(-1);
  if (cmd == 0 || cmd == 1030) {
    if (rc >= 0)
      seal_copy(fd, (int)rc);
    if (rc >= 0)
      eom_fuse_dup_fd(fd, (int)rc);
    eom_usb_dup_fd(fd, (int)rc);
    eom_gamepad_dup_fd(fd, (int)rc);
    eom_serial_dup_fd(fd, (int)rc);
    long d = eventfd_duplicate(fd, rc);
    timerfd_duplicate(fd, d);
    inotify_duplicate(fd, d);
    sfd_duplicate(fd, d);
    eom_abstract_owner_dup(fd, (int)d);
    epoll_reg_dup(fd, (int)d);
    return d;
  }
  return rc;
}
long hook_flock(int fd, int operation) {
  int op = operation & ~4; /* Linux LOCK_NB */
  if (operation & ~15)
    return fail(22);
  if (op != 1 && op != 2 && op != 8)
    return fail(22);
  long fuse_rc = eom_fuse_flock(fd, operation);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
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
#define LIN_INPCK 0x10
#define LIN_ISTRIP 0x20
#define LIN_INLCR 0x40
#define LIN_IGNCR 0x80
#define LIN_ICRNL 0x100
#define LIN_IXON 0x400
#define LIN_IXANY 0x800
#define LIN_IXOFF 0x1000
#define LIN_IMAXBEL 0x2000
#define LIN_IUTF8 0x4000
#define LIN_OPOST 0x1
#define LIN_OLCUC 0x2
#define LIN_ONLCR 0x4
#define LIN_OCRNL 0x8
#define LIN_ONOCR 0x10
#define LIN_ONLRET 0x20
#define LIN_OFILL 0x40
#define LIN_OFDEL 0x80
#define LIN_CSIZE 0x30
#define LIN_CS6 0x10
#define LIN_CS7 0x20
#define LIN_CSTOPB 0x40
#define LIN_CREAD 0x80
#define LIN_PARENB 0x100
#define LIN_PARODD 0x200
#define LIN_HUPCL 0x400
#define LIN_CLOCAL 0x800
#define LIN_ISIG 0x1
#define LIN_ICANON 0x2
#define LIN_XCASE 0x4
#define LIN_ECHO 0x8
#define LIN_ECHOE 0x10
#define LIN_ECHOK 0x20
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

#define MAP_BIT(l, d, LB, DB)                                                                      \
  do {                                                                                             \
    if ((l) & (LB))                                                                                \
      (d) |= (DB);                                                                                 \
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
  if ((l->c_cflag & LIN_CSIZE) == LIN_CS6)
    m->c_cflag |= CS6;
  else if ((l->c_cflag & LIN_CSIZE) == LIN_CS7)
    m->c_cflag |= CS7;
  else
    m->c_cflag |= CS8;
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
  static const struct {
    int lin, mac;
  } cc[] = {
      {0 /*VINTR*/, VINTR},        {1 /*VQUIT*/, VQUIT},      {2 /*VERASE*/, VERASE},
      {3 /*VKILL*/, VKILL},        {4 /*VEOF*/, VEOF},        {5 /*VTIME*/, VTIME},
      {6 /*VMIN*/, VMIN},          {8 /*VSTART*/, VSTART},    {9 /*VSTOP*/, VSTOP},
      {10 /*VSUSP*/, VSUSP},       {11 /*VEOL*/, VEOL},       {12 /*VREPRINT*/, VREPRINT},
      {13 /*VDISCARD*/, VDISCARD}, {14 /*VWERASE*/, VWERASE}, {15 /*VLNEXT*/, VLNEXT},
      {16 /*VEOL2*/, VEOL2},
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
  if ((m->c_cflag & CSIZE) == CS6)
    l->c_cflag |= LIN_CS6;
  else if ((m->c_cflag & CSIZE) == CS7)
    l->c_cflag |= LIN_CS7;
  else
    l->c_cflag |= LIN_CSIZE;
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
  static const struct {
    int lin, mac;
  } cc[] = {
      {0 /*VINTR*/, VINTR},        {1 /*VQUIT*/, VQUIT},      {2 /*VERASE*/, VERASE},
      {3 /*VKILL*/, VKILL},        {4 /*VEOF*/, VEOF},        {5 /*VTIME*/, VTIME},
      {6 /*VMIN*/, VMIN},          {8 /*VSTART*/, VSTART},    {9 /*VSTOP*/, VSTOP},
      {10 /*VSUSP*/, VSUSP},       {11 /*VEOL*/, VEOL},       {12 /*VREPRINT*/, VREPRINT},
      {13 /*VDISCARD*/, VDISCARD}, {14 /*VWERASE*/, VWERASE}, {15 /*VLNEXT*/, VLNEXT},
      {16 /*VEOL2*/, VEOL2},
  };
  for (size_t i = 0; i < sizeof(cc) / sizeof(cc[0]); i++)
    l->c_cc[cc[i].lin] = m->c_cc[cc[i].mac];
}

/* --net: nega ifreq de interfaces que o chroot nao expoe. */
static int ioctl_iface_allowed(unsigned long req, unsigned long arg) {
  switch (req) {
  case 0x8913:
  case 0x8915:
  case 0x8917:
  case 0x8919:
  case 0x891b:
  case 0x891d:
  case 0x8921:
  case 0x8927:
  case 0x8933:
  case 0x8942:
    break;
  default:
    return 1;
  }
  if (!arg)
    return 1;
  char name[IFNAMSIZ + 1];
  memcpy(name, (void *)arg, IFNAMSIZ);
  name[IFNAMSIZ] = 0;
  if (!strcmp(name, "lo")) /* nome Linux do loopback; o host usa lo0 */
    snprintf(name, sizeof(name), "lo0");
  return lfs_iface_allowed(name);
}

/* Aplica termios do convidado no tty Darwin. Ptys reais as vezes recusam o
 * request (ENOTTY no master, por exemplo) e o apt/debconf trata isso como
 * fatal; nesse caso devolvemos sucesso. Um terminal que aceita o request (o
 * tty do usuario, slave) recebe a mudanca de verdade -- engolir TCSETS ali
 * deixa o tty em modo canonico e quebra setas/readline do shell do convidado. */
static long set_guest_termios(int fd, unsigned long mac_req,
                              const struct linux_termios *lt) {
  struct termios mt;
  if (!lt)
    return fail(14); /* EFAULT */
  lin2mac_termios(lt, &mt);
  if (ioctl(fd, mac_req, &mt) == 0)
    return 0;
  int e = errno;
  unsigned int pn;
  if (eom_pty_fd_number(fd, &pn) == 0)
    return 0;
  return -to_linux_errno(e);
}

long hook_ioctl(int fd, unsigned long req, unsigned long arg) {
  unsigned long r;
  struct termios mt;
  struct linux_termios *lt = (struct linux_termios *)arg;
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long out;
  if (eom_gamepad_is_fd(fd))
    return eom_gamepad_ioctl(fd, req, arg);
  if (eom_usb_is_fd(fd))
    return eom_usb_ioctl(fd, req, arg);
  {
    long pv = perf_ioctl((int)fd, req, arg);
    if (pv != -2)
      return pv;
  }
  if (!ioctl_iface_allowed(req, arg))
    return fail(19); /* ENODEV */
  /* Virtual DRM device/PRIME descriptors (type 'd'). */
  if (((req >> 8) & 0xff) == 0x64 && eom_drm_owns_fd((int)fd))
    return eom_drm_ioctl((int)fd, req, arg);
  switch (req) {
  case 0xffffffff80086601UL: /* FS_IOC_GETFLAGS sign-extended by AArch64. */
    if (!arg)
      return fail(14); /* EFAULT */
    *(int *)(uintptr_t)arg = 0;
    return 0;
  case 0x5413:
    r = TIOCGWINSZ;
    break;
  case 0x5414: {
    /* Guest ptys are emulated (socketpair based), not Darwin ttys: terminal
     * ioctls would fail with ENOTTY and break apt/debconf's pty setup. */
    unsigned pn;
    if (eom_pty_fd_number((int)fd, &pn) == 0)
      return 0;
    r = TIOCSWINSZ;
    break;
  }
  case 0x5401: /* TCGETS */
    out = ioctl(fd, TIOCGETA, &mt);
    if (out == 0)
      mac2lin_termios(&mt, lt);
    return RET(out);
  case 0x5402: /* TCSETS */
    return set_guest_termios((int)fd, TIOCSETA, lt);
  case 0x5403: /* TCSETSW */
    return set_guest_termios((int)fd, TIOCSETAW, lt);
  case 0x5404: /* TCSETSF: ncurses usa TCSAFLUSH */
    return set_guest_termios((int)fd, TIOCSETAF, lt);
  case 0x540B: { /* TCFLSH */
    int q = (int)arg;
    int mq = q == 0 ? 1 : q == 1 ? 2 : 3; /* FREAD/FWRITE */
    return RET(ioctl(fd, TIOCFLUSH, &mq));
  }
  case 0x540F:
    r = TIOCGPGRP;
    break; /* TCGETPGRP */
  case 0x8913:
    r = SIOCGIFFLAGS;
    break; /* SIOCGIFFLAGS */
  case 0x8915:
    r = SIOCGIFADDR;
    break; /* SIOCGIFADDR */
  case 0x8917:
    r = SIOCGIFDSTADDR;
    break; /* SIOCGIFDSTADDR */
  case 0x8919:
    r = SIOCGIFBRDADDR;
    break; /* SIOCGIFBRDADDR */
  case 0x891b:
    r = SIOCGIFNETMASK;
    break; /* SIOCGIFNETMASK */
  case 0x891d:
    r = SIOCGIFMETRIC;
    break; /* SIOCGIFMETRIC */
  case 0x8921:
    r = SIOCGIFMTU;
    break;       /* SIOCGIFMTU */
  case 0x8933: { /* SIOCGIFINDEX */
    char name[IFNAMSIZ + 1];
    memcpy(name, (void *)arg, IFNAMSIZ);
    name[IFNAMSIZ] = 0;
    if (!strcmp(name, "lo"))
      strcpy(name, "lo0"); /* nome Linux -> Darwin */
    unsigned idx = if_nametoindex(name);
    if (!idx)
      return fail(19);                              /* ENODEV */
    *(int *)((unsigned char *)arg + 16) = (int)idx; /* ifru_ivalue */
    return 0;
  }
  case 0x8914:
  case 0x8916:
  case 0x8918:
  case 0x891a:
  case 0x891c:
  case 0x8922:
  case 0x8924:
    return fail(1); /* SIOCS*: EPERM (sem privilegio p/ mudar iface) */
  case 0x8942: {    /* SIOCGIFTXQLEN: o Darwin nao tem equivalente */
    if (!arg)
      return fail(14);
    int qlen = 1000;
    memcpy((unsigned char *)arg + 16, &qlen, sizeof(qlen)); /* ifr_qlen */
    return 0;
  }
  case 0x8927: { /* SIOCGIFHWADDR (Linux) */
    struct ifaddrs *ifap = NULL;
    char name[IFNAMSIZ + 1];
    memcpy(name, (void *)arg, IFNAMSIZ);
    name[IFNAMSIZ] = 0;
    if (!strcmp(name, "lo"))
      strcpy(name, "lo0"); /* nome Linux -> Darwin */
    unsigned char mac[6] = {0};
    unsigned short hwtype = 1; /* ARPHRD_ETHER */
    if ((ifap = lfs_ifaddrs())) {
      for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
        if (strcmp(i->ifa_name, name) || !i->ifa_addr || i->ifa_addr->sa_family != AF_LINK)
          continue;
        struct sockaddr_dl *dl = (struct sockaddr_dl *)i->ifa_addr;
        if (dl->sdl_type == 24 /* IFT_LOOP; IFT_ETHER e 6 */)
          hwtype = 772;
        if (dl->sdl_alen >= 6)
          memcpy(mac, LLADDR(dl), 6);
        break;
      }
    }
    unsigned char *out = (unsigned char *)arg;
    *(unsigned short *)(out + 16) = hwtype;
    memcpy(out + 18, mac, 6);
    return 0;
  }
  case 0x8912: { /* SIOCGIFCONF: lista de interfaces via os_ioctl (os.c) */
    int r2 = os_ioctl(fd, req, arg);
    return r2 < 0 ? -to_linux_errno(errno) : 0;
  }
  case 0x5410: { /* TCSETPGRP */
    int pgid = arg ? *(int *)(uintptr_t)arg : 0;
    if (arg && pgid > 0 && pgid != getpgrp() && !eom_guest_pid_visible(pgid))
      return fail(1); /* nao entrega o terminal a um grupo de fora da raiz */
    r = TIOCSPGRP;
    break;
  }
  case 0x540E:
    r = TIOCSCTTY;
    break;           /* TIOCSCTTY */
  case 0x40045431: { /* TIOCSPTLCK: o grantpt do musl e no-op */
    int lock = arg ? *(int *)(uintptr_t)arg : 0;
    if (lock)
      return 0;                 /* o macOS nao mantem lock no pty */
    ioctl(fd, TIOCPTYGRANT, 0); /* dono do slave passa a ser o chamador */
    return RET(ioctl(fd, TIOCPTYUNLK, 0));
  }
  case 0x80045430:           /* TIOCGPTN -> TIOCPTYGNAME */
  case 0xffffffff80045430UL: /* pedido sign-extended pela ABI do convidado */
  {
    unsigned int n;
    if (eom_pty_fd_number(fd, &n) < 0)
      return fail(25); /* ENOTTY */
    if (!arg)
      return fail(14);
    *(unsigned int *)(uintptr_t)arg = n;
    return 0;
  }
  case 0x541B:
    r = FIONREAD;
    break;
  case 0x5420: /* TIOCPKT: packet mode on the pty master */
    r = TIOCPKT;
    break;
  case 0x5452:
    r = FIOASYNC;
    break;       /* FIOASYNC: valor difere no Darwin */
  case 0x5421: { /* FIONBIO: o valor do request difere no Darwin */
    int *on = (int *)(uintptr_t)arg;
    if (!on)
      return fail(14);
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0)
      return RET(-1);
    fl = *on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK);
    return RET(fcntl(fd, F_SETFL, fl));
  }
  default:
    r = req;
    break;
  }
  /* BusyBox chama a interface de loopback de "lo" (nome Linux); o host
   * conhece "lo0". Ajusta so durante a chamada e restaura depois. */
  int fix_lo = arg &&
               (req == 0x8913 || req == 0x8915 || req == 0x8917 || req == 0x8919 || req == 0x891b ||
                req == 0x891d || req == 0x8921) &&
               !memcmp((void *)arg, "lo\0", 3);
  if (fix_lo)
    ((char *)arg)[2] = '0';
  out = RET(ioctl(fd, r, (void *)arg));
  if (fix_lo)
    ((char *)arg)[2] = 0;
  if (out == 0 && arg && (req == 0x8915 || req == 0x8917 || req == 0x8919 || req == 0x891b)) {
    /* sockaddr do Darwin: len@0 fam@1; Linux: family u16@0. Porta/addr
     * ficam nos mesmos offsets (2/4). AF_INET6: Darwin 30 -> Linux 10. */
    unsigned char *a = (unsigned char *)arg + 16;
    uint16_t fam = a[1];
    if (fam == 30)
      fam = 10;
    *(uint16_t *)a = fam;
  }
  if (out == -1 && req == 0x5413 && arg) {
    struct winsize *ws = (struct winsize *)arg;
    ws->ws_row = 24;
    ws->ws_col = 80;
    ws->ws_xpixel = ws->ws_ypixel = 0;
    out = 0;
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] ioctl(%d,%#lx) -> %ld\n", fd, req, out);
  return out;
}
long hook_faccessat2(int dirfd, const char *path, int mode, int flags) {
  return hook_faccessat(dirfd, path, mode, flags);
}
long hook_faccessat(int dirfd, const char *path, int mode, int flags) {
  int mflags = 0;
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1) {
    uint32_t uid =
        (flags & LINUX_AT_EACCESS) ? eom_guest_euid() : eom_guest_ruid();
    uint32_t gid =
        (flags & LINUX_AT_EACCESS) ? eom_guest_egid() : eom_guest_rgid();
    return RET(eom_fuse_access_path(fuse_path, mode, uid, gid));
  }
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  if (flags & LINUX_AT_SYMLINK_NOFOLLOW)
    mflags |= AT_SYMLINK_NOFOLLOW;
  if (flags & LINUX_AT_EACCESS)
    mflags |= AT_EACCESS;
  path =
      map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(faccessat(mac_dirfd(dirfd), path, mode, mflags));
}
long hook_chdir(const char *path) {
  char mapped[EOM_PATH_CAP];
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(-100, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1) {
    linux_stat_t st;
    if (eom_fuse_stat_path(fuse_path, &st))
      return RET(-1);
    if (!S_ISDIR(st.mode))
      return fail(20);
    eom_fuse_setcwd(fuse_path);
    return 0;
  }
  if (on_fuse < 0)
    return RET(-1);
  const char *host = map_guest_path(path, mapped, sizeof(mapped));
  if (!host)
    return RET(-1);
  long r = RET(chdir(host));
  if (r == 0) {
    /* Keep the lfs view in sync: after cd /dev/x11, "." must list the
     * masked entries instead of the empty host directory. */
    char real[EOM_PATH_CAP], guest[EOM_PATH_CAP];
    if (realpath(host, real) &&
        !eom_path_reverse(g_chroot_dir, g_proc_root, real, guest, sizeof(guest))) {
      lfs_setcwd(guest);
      eom_fuse_setcwd(guest);
    }
  }
  return r;
}
long hook_chroot(const char *path) {
  char mapped[EOM_PATH_CAP];
  char real[EOM_PATH_CAP];
  char guest[EOM_PATH_CAP];
  if (eom_hard_mode() == EOM_HARD_MACOS) {
    /* Ja estamos num chroot(2) nativo: o pedido do convidado vira um
     * chroot real relativo a raiz atual (o processo roda como root). */
    if (!path)
      return fail(14);
    if (chroot(path))
      return RET(-1);
    return RET(chdir("/"));
  }
  if (!path)
    return fail(14);
  const char *p = map_guest_path(path, mapped, sizeof(mapped));
  if (!p)
    return RET(-1);
  if (!realpath(p, real))
    return fail(2); /* ENOENT */
  /* Visao do convidado da nova raiz no namespace atual: e por ela que
   * binds e mascaras ancorados na raiz antiga sao rebaseados. */
  if (eom_path_reverse(g_chroot_dir, g_proc_root, real, guest, sizeof(guest)))
    return fail(2);
  /* Emulacao: nao mudamos a raiz do processo host, so a traducao de
   * caminhos do convidado (chroot aninhado permitido, inclusive dentro de
   * bind mounts). */
  const char *newroot = eom_chroot_enter(real, guest);
  if (!newroot)
    return RET(-1);
  g_chroot_dir = newroot;
  return 0;
}
long hook_fchdir(int fd) {
  char fuse_path[EOM_PATH_CAP];
  if (!eom_fuse_fd_path(fd, fuse_path, sizeof(fuse_path))) {
    linux_stat_t st;
    if (eom_fuse_fstat(fd, &st) || !S_ISDIR(st.mode))
      return fail(20);
    eom_fuse_setcwd(fuse_path);
    return 0;
  }
  if (fd >= LFS_FD_BASE) {
    char guest[EOM_PATH_CAP], host[EOM_PATH_CAP];
    if (lfs_fd_path(fd, guest, sizeof(guest)))
      return fail(9); /* EBADF */
    const char *p = map_guest_path(guest, host, sizeof(host));
    return p ? RET(chdir(p)) : RET(-1);
  }
  return RET(fchdir(fd));
}
long hook_lseek(int fd, long offset, int whence) {
  long fuse_rc = eom_fuse_lseek(fd, (off_t)offset, whence);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (fd >= LFS_FD_BASE) return RET(lfs_lseek(fd, offset, whence));
  int native = eom_host_seek_whence(whence);
  if (native < 0) return RET(-1);
  long r = RET(lseek(fd, offset, native));
  if (r >= 0 && fd >= 0 && fd < MAX_DIRFDS && g_dirs[fd]) {
    closedir(g_dirs[fd]);
    g_dirs[fd] = NULL;
    g_serial_dir_pos[fd] = 0;
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] lseek(%d,%ld,%d) -> %ld\n", fd, offset, whence, r);
  return r;
}
/* Serializes materializing and reading /proc/<pid>/fd links: the lazy
 * refresh rebuilds the whole fd directory, so a link can disappear between
 * creation and readlink without it. */
static pthread_mutex_t proc_link_lock = PTHREAD_MUTEX_INITIALIZER;
long hook_readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz) {
  char mapped[EOM_PATH_CAP];
  if (!path)
    return fail(14);
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_readlink_path(fuse_path, buf, bufsiz));
  if (on_fuse < 0)
    return RET(-1);
  /* Estes caminhos sao devices (nao symlinks) do ponto de vista do
   * convidado: readlink deve dar EINVAL, senao o realpath do screen
   * desiste ao tentar resolver /dev/pts/N. */
  if (!strcmp(path, "/dev/ptmx") || !strcmp(path, "/dev/pts/ptmx") || !strcmp(path, "/dev/tty") ||
      !strncmp(path, "/dev/pts/", 9))
    return fail(22);
  /* /proc/self/fd/N: o ttyname compara o stat do alvo com fstat(fd).
   * Para ptys devolvemos /dev/pts/N, que o resto dos hooks resolve. */
  const char *fdp = NULL;
  if (!strncmp(path, "/proc/self/fd/", 14))
    fdp = path + 14;
  else if (!strncmp(path, "/proc/thread-self/fd/", 21))
    fdp = path + 21;
  else if (!strncmp(path, "/proc/", 6)) {
    char *end;
    strtoul(path + 6, &end, 10);
    if (end != path + 6 && !strncmp(end, "/fd/", 4))
      fdp = end + 4;
  }
  if (fdp && *fdp) {
    char *end;
    long fd = strtol(fdp, &end, 10);
    if (!*end && fd >= 0 && fd <= 0x7fffffff) {
      unsigned int n;
      if (eom_pty_fd_number((int)fd, &n) == 0) {
        if (!bufsiz)
          return fail(22);
        char tmp[32];
        int len = snprintf(tmp, sizeof(tmp), "/dev/pts/%u", n);
        size_t c = (size_t)len < bufsiz ? (size_t)len : bufsiz;
        memcpy(buf, tmp, c);
        return (long)c;
      }
      /* The fd directory is refreshed lazily (proc_pid_recent) and rebuilt
       * by unlinking every entry: a freshly opened fd may be absent exactly
       * when gdk-pixbuf resolves it from a glycin loader thread. Create the
       * link for this fd directly instead of relying on the refresh. */
      char tgt[1024];
      if (fcntl((int)fd, F_GETPATH, tgt) == 0) {
        char view[EOM_PATH_CAP];
        const char *t = tgt;
        if (g_chroot_dir && *g_chroot_dir &&
            !eom_path_guest_view(g_chroot_dir, tgt, view, sizeof(view)))
          t = view;
        char lp[EOM_PATH_CAP];
        snprintf(lp, sizeof(lp), "%s/%d/fd/%ld", g_proc_root, getpid(), fd);
        pthread_mutex_lock(&proc_link_lock);
        struct stat st;
        if (lstat(lp, &st) != 0)
          symlink(t, lp);
        pthread_mutex_unlock(&proc_link_lock);
      }    }
  }
  long v = lfs_readlink(path, buf, bufsiz);
  if (v >= 0)
    return v;
  /* /proc entries are materialized on open; refresh them here too so
   * readlink("/proc/self/fd/N") finds the symlink. The materialization is
   * not thread-safe (concurrent loads recreate the same fd links), so hold a
   * lock across refresh + read: gdk-pixbuf resolves "the filename" this way
   * from glycin loader threads and got ENOENT without it. */
  int locked = path[0] == '/';
  if (locked)
    pthread_mutex_lock(&proc_link_lock);
  if (path[0] == '/')
    proc_refresh(path);
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) {
    if (locked)
      pthread_mutex_unlock(&proc_link_lock);
    return RET(-1);
  }
  char target[EOM_PATH_CAP];
  ssize_t n = readlinkat(mac_dirfd(dirfd), path, target, sizeof(target) - 1);
  if (n < 0) {
    if (locked)
      pthread_mutex_unlock(&proc_link_lock);
    return RET(n);
  }
  target[n] = 0;
  /* The proc tree links to host paths; report the guest view instead so
   * callers can reopen the result through the VFS. Ordinary symlinks store
   * guest-namespace targets (for example /usr/bin/sha256sum -> /bin/busybox):
   * those must be returned unchanged, never masked to /dev/eom. */
  char guest[EOM_PATH_CAP];
  int guest_ns = 0;
  if (g_chroot_dir && *g_chroot_dir && target[0] == '/') {
    char inside[EOM_PATH_CAP];
    if (snprintf(inside, sizeof(inside), "%s%s", g_chroot_dir, target) <
            (int)sizeof(inside) &&
        access(inside, F_OK) == 0)
      guest_ns = 1;
  }
  if (guest_ns)
    memcpy(guest, target, (size_t)n + 1);
  else if (eom_path_guest_view(g_chroot_dir, target, guest, sizeof(guest)))
    memcpy(guest, target, (size_t)n + 1);
  n = (ssize_t)strlen(guest);
  size_t c = (size_t)n < bufsiz ? (size_t)n : bufsiz;
  if (c)
    memcpy(buf, guest, c);
  if (locked)
    pthread_mutex_unlock(&proc_link_lock);
  return (long)c;
}
long hook_getcwd(char *buf, size_t size) {
  if (!buf)
    return fail(14);
  char host[EOM_PATH_CAP];
  if (!getcwd(host, sizeof(host)))
    return RET(-1);
  if (eom_path_reverse(g_chroot_dir, g_proc_root, host, buf, size)) {
    /* Fora da raiz do chroot: o convidado ve a raiz, nunca o caminho do host. */
    if (g_chroot_dir && *g_chroot_dir) {
      buf[0] = '/';
      buf[1] = 0;
      return 2;
    }
    return RET(-1);
  }
  return strlen(buf) + 1;
}
long hook_mkdirat(int dirfd, const char *path, int mode) {
  char mapped[EOM_PATH_CAP];
  char clean[EOM_PATH_CAP];
  const char *guest = path;
  /* O Linux aceita mkdir("novo/") (barra final no componente que esta sendo
   * criado); o resolvedor de caminhos trata a barra final como "precisa
   * existir". Removemos as barras finais so para o mkdir. */
  if (path) {
    size_t n = strlen(path);
    if (n >= sizeof(clean))
      return fail(36); /* ENAMETOOLONG */
    memcpy(clean, path, n + 1);
    while (n > 1 && clean[n - 1] == '/')
      clean[--n] = 0;
    path = clean;
  }
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_mkdir_path(fuse_path, mode));
  if (on_fuse < 0)
    return RET(-1);
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path) {
    if (elf_debug())
      fprintf(stderr, "[DBG] mkdirat(dir=%d,'%s') map failed errno=%d\n", dirfd,
              guest ? guest : "?", errno);
    return RET(-1);
  }
  long rc = RET(mkdirat(mac_dirfd(dirfd), path, (mode_t)mode));
  if (elf_debug())
    fprintf(stderr, "[DBG] mkdirat(dir=%d,'%s'->'%s') -> %ld\n", dirfd, guest ? guest : "?", path,
            rc);
  return rc;
}
long hook_unlinkat(int dirfd, const char *path, int flags) {
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_unlink_path(fuse_path, flags));
  if (on_fuse < 0)
    return RET(-1);
  int mflags = (flags & LINUX_AT_REMOVEDIR) ? AT_REMOVEDIR : 0;
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, 0, mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(unlinkat(mac_dirfd(dirfd), path, mflags));
}
long hook_renameat(int olddir, const char *oldpath, int newdir, const char *newpath) {
  char old_fuse[EOM_PATH_CAP], new_fuse[EOM_PATH_CAP];
  int old_on_fuse =
      eom_fuse_resolve_path(olddir, oldpath, old_fuse, sizeof(old_fuse));
  int new_on_fuse =
      eom_fuse_resolve_path(newdir, newpath, new_fuse, sizeof(new_fuse));
  if (old_on_fuse < 0 || new_on_fuse < 0)
    return RET(-1);
  if (old_on_fuse || new_on_fuse) {
    if (old_on_fuse && new_on_fuse)
      return RET(eom_fuse_rename_path(old_fuse, new_fuse, 0));
    return fail(18);
  }
  char m1[EOM_PATH_CAP], m2[EOM_PATH_CAP];
  oldpath = map_guest_path_at(olddir, oldpath, 0, m1, sizeof(m1));
  if (!oldpath)
    return RET(-1);
  newpath = map_guest_path_at(newdir, newpath, 0, m2, sizeof(m2));
  if (!newpath)
    return RET(-1);
  return RET(renameat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath));
}
long hook_renameat2(int olddir, const char *oldpath, int newdir, const char *newpath,
                    unsigned flags) {
  char old_fuse[EOM_PATH_CAP], new_fuse[EOM_PATH_CAP];
  int old_on_fuse =
      eom_fuse_resolve_path(olddir, oldpath, old_fuse, sizeof(old_fuse));
  int new_on_fuse =
      eom_fuse_resolve_path(newdir, newpath, new_fuse, sizeof(new_fuse));
  if (old_on_fuse < 0 || new_on_fuse < 0)
    return RET(-1);
  if (old_on_fuse || new_on_fuse) {
    if (old_on_fuse && new_on_fuse)
      return RET(eom_fuse_rename_path(old_fuse, new_fuse, flags));
    if (old_on_fuse || new_on_fuse)
      return fail(flags ? 95 : 18);
  }
  char m1[EOM_PATH_CAP], m2[EOM_PATH_CAP];
  oldpath = map_guest_path_at(olddir, oldpath, 0, m1, sizeof(m1));
  if (!oldpath)
    return RET(-1);
  newpath = map_guest_path_at(newdir, newpath, 0, m2, sizeof(m2));
  if (!newpath)
    return RET(-1);
  if (!flags)
    return RET(renameat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath));
#ifdef RENAME_EXCL
  if (flags == 1) /* RENAME_NOREPLACE */
    return RET(renamex_np(oldpath, newpath, RENAME_EXCL));
  if (flags == 2) /* RENAME_EXCHANGE */
    return RET(renamex_np(oldpath, newpath, RENAME_SWAP));
#endif
  return fail(22); /* EINVAL: RENAME_WHITEOUT nao existe no Darwin */
}
long hook_fadvise64(int fd, long long off, long long len, int advice) {
  (void)fd;
  (void)off;
  (void)len;
  (void)advice;
  /* Darwin nao tem posix_fadvise; a dica nao pode virar erro. */
  return 0;
}
long hook_syncfs(int fd) {
  (void)fd;
  sync();
  return 0;
}
long hook_mlock(const void *addr, size_t len) { return RET(mlock(addr, len)); }
long hook_mlock2(const void *addr, size_t len, int flags) {
  (void)flags; /* MLOCK_ONFAULT: o Darwin trava tudo, semantica mais forte */
  return RET(mlock(addr, len));
}
long hook_munlock(const void *addr, size_t len) { return RET(munlock(addr, len)); }
long hook_mlockall(int flags) {
  (void)flags; /* nao trava as paginas do loader inteiro */
  return 0;
}
long hook_munlockall(void) { return 0; }
long hook_membarrier(int cmd, unsigned flags, int cpu) {
  (void)cmd;
  (void)flags;
  (void)cpu;
  /* Barreiras de memoria sao dicas de desempenho: o Darwin ja garante a
   * coerencia. QUERY responde "nenhum comando" e os demais viram no-op. */
  return 0;
}
long hook_pkey_mprotect(void *addr, size_t len, int prot, int pkey) {
  (void)pkey;
  return RET(mprotect(addr, len, prot));
}
long hook_pkey_alloc(unsigned flags, unsigned long init_val) {
  (void)flags;
  (void)init_val;
  return 1; /* chave ficticia; pkey_free aceita qualquer valor */
}
long hook_pkey_free(int pkey) {
  (void)pkey;
  return 0;
}

/* ---- xattr: ABI Linux -> API Darwin ---------------------------------- */
enum { XA_SET, XA_GET, XA_LIST, XA_REMOVE };
static int xattr_fuse_operation(int op) {
  switch (op) {
  case XA_SET:
    return EOM_FUSE_XATTR_SET;
  case XA_GET:
    return EOM_FUSE_XATTR_GET;
  case XA_LIST:
    return EOM_FUSE_XATTR_LIST;
  default:
    return EOM_FUSE_XATTR_REMOVE;
  }
}

static long xattr_do(int op, int fd, const char *path, const char *name, void *value, size_t size,
                     int flags, int nofollow) {
  int mflags = nofollow ? XATTR_NOFOLLOW : 0;
  char mapped[EOM_PATH_CAP];
  const char *hp = path;
  if (fd < 0) {
    if (!path)
      return fail(14);
    char fuse_path[EOM_PATH_CAP];
    int on_fuse = eom_fuse_resolve_path(-100, path, fuse_path, sizeof(fuse_path));
    if (on_fuse == 1) {
      return RET(eom_fuse_xattr(-1, fuse_path, xattr_fuse_operation(op), name,
                                value, size, flags, nofollow));
    }
    if (on_fuse < 0)
      return RET(-1);
    hp = map_guest_path_at(-100, path, !nofollow, mapped, sizeof(mapped));
    if (!hp)
      return RET(-1);
  } else if (eom_fuse_is_file_fd(fd)) {
    return RET(eom_fuse_xattr(fd, NULL, xattr_fuse_operation(op), name, value,
                              size, flags, nofollow));
  }
  switch (op) {
  case XA_SET:
    if (flags & 1)
      mflags |= XATTR_CREATE; /* XATTR_CREATE */
    if (flags & 2)
      mflags |= XATTR_REPLACE; /* XATTR_REPLACE */
    if (fd >= 0)
      return RET(fsetxattr(fd, name, value, size, 0, mflags));
    return RET(setxattr(hp, name, value, size, 0, mflags));
  case XA_GET:
    if (fd >= 0)
      return RET(fgetxattr(fd, name, value, size, 0, mflags));
    return RET(getxattr(hp, name, value, size, 0, mflags));
  case XA_LIST:
    if (fd >= 0)
      return RET(flistxattr(fd, value, size, mflags));
    return RET(listxattr(hp, value, size, mflags));
  default:
    if (fd >= 0)
      return RET(fremovexattr(fd, name, mflags));
    return RET(removexattr(hp, name, mflags));
  }
}
long hook_setxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
  return xattr_do(XA_SET, -1, path, name, (void *)value, size, flags, 0);
}
long hook_lsetxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
  return xattr_do(XA_SET, -1, path, name, (void *)value, size, flags, 1);
}
long hook_fsetxattr(int fd, const char *name, const void *value, size_t size, int flags) {
  return xattr_do(XA_SET, fd, NULL, name, (void *)value, size, flags, 0);
}
long hook_getxattr(const char *path, const char *name, void *value, size_t size) {
  return xattr_do(XA_GET, -1, path, name, value, size, 0, 0);
}
long hook_lgetxattr(const char *path, const char *name, void *value, size_t size) {
  return xattr_do(XA_GET, -1, path, name, value, size, 0, 1);
}
long hook_fgetxattr(int fd, const char *name, void *value, size_t size) {
  return xattr_do(XA_GET, fd, NULL, name, value, size, 0, 0);
}
long hook_listxattr(const char *path, char *list, size_t size) {
  return xattr_do(XA_LIST, -1, path, NULL, list, size, 0, 0);
}
long hook_llistxattr(const char *path, char *list, size_t size) {
  return xattr_do(XA_LIST, -1, path, NULL, list, size, 0, 1);
}
long hook_flistxattr(int fd, char *list, size_t size) {
  return xattr_do(XA_LIST, fd, NULL, NULL, list, size, 0, 0);
}
long hook_removexattr(const char *path, const char *name) {
  return xattr_do(XA_REMOVE, -1, path, name, NULL, 0, 0, 0);
}
long hook_lremovexattr(const char *path, const char *name) {
  return xattr_do(XA_REMOVE, -1, path, name, NULL, 0, 0, 1);
}
long hook_fremovexattr(int fd, const char *name) {
  return xattr_do(XA_REMOVE, fd, NULL, name, NULL, 0, 0, 0);
}

/* ---- splice/vmsplice: copia entre fds (pipes inclusos) ---------------- */
long hook_splice(int fd_in, long long *off_in, int fd_out, long long *off_out, size_t len,
                 unsigned flags) {
  (void)flags;
  if (len > (1u << 20))
    len = 1u << 20;
  char *b = malloc(len ? len : 1);
  if (!b)
    return fail(12);
  ssize_t r;
  if (!off_in) {
    ssize_t pk = peek_take(fd_in, b, len);
    r = pk >= 0 ? pk : read(fd_in, b, len);
  } else {
    r = pread(fd_in, b, len, (off_t)*off_in);
  }
  if (r <= 0) {
    free(b);
    return r == 0 ? 0 : RET(-1);
  }
  ssize_t w = off_out ? pwrite(fd_out, b, (size_t)r, (off_t)*off_out) : write(fd_out, b, (size_t)r);
  if (w > 0) {
    /* Only bytes committed to the destination advance explicit offsets.
     * A short write must leave the remaining input available for retry. */
    if (off_in)
      *off_in += w;
    if (off_out)
      *off_out += w;
  }
  free(b);
  return w < 0 ? RET(-1) : (long)w;
}
long hook_vmsplice(int fd, const void *iov, unsigned long nr, unsigned flags) {
  (void)flags;
  return RET(writev(fd, (const struct iovec *)iov, (int)nr));
}

/* ---- seccomp: sem sandbox equivalente, aceita o filtro como no-op ---- */
long hook_seccomp(unsigned op, unsigned flags, const void *args) {
  (void)flags;
  switch (op) {
  case 0: /* SECCOMP_SET_MODE_STRICT */
  case 1: /* SECCOMP_SET_MODE_FILTER */
    return 0;
  case 2: /* SECCOMP_GET_ACTION_AVAIL */
    return 0;
  case 3: /* SECCOMP_GET_NOTIF_SIZES */
    if (args) {
      unsigned short *s = (unsigned short *)args;
      s[0] = 80; /* seccomp_notif */
      s[1] = 32; /* seccomp_notif_resp */
      s[2] = 64; /* seccomp_data */
    }
    return 0;
  }
  return fail(22);
}

/* ---- waitid: siginfo_t do Linux preenchido via waitpid ---------------- */
typedef struct {
  int si_signo, si_errno, si_code, __pad0;
  int si_pid;
  unsigned si_uid;
  int si_status, __pad1;
  long si_utime, si_stime;
  char __rest[128 - 48];
} linux_siginfo_t;
long hook_waitid(int idtype, int id, void *infop, int options) {
  if (!infop)
    return fail(14);
  linux_siginfo_t *si = (linux_siginfo_t *)infop;
  memset(si, 0, sizeof(*si));
  int pid;
  switch (idtype) {
  case 0:
    pid = -1;
    break; /* P_ALL */
  case 1:
    pid = id;
    break; /* P_PID */
  case 2:
    pid = -id;
    break;  /* P_PGID */
  case 3: { /* P_PIDFD */
    int p = pidfd_pid(id);
    if (p < 0)
      return fail(9);
    pid = p;
    break;
  }
  default:
    return fail(22);
  }
  int wopt = 0;
  if (options & 1)
    wopt |= WNOHANG; /* WNOHANG */
  if (options & 2)
    wopt |= WUNTRACED; /* WSTOPPED */
  int status = 0;
  pid_t r = waitpid(pid, &status, wopt);
  if (r < 0)
    return RET(-1);
  if (r == 0)
    return 0;
  si->si_signo = 17; /* SIGCHLD */
  if (WIFEXITED(status)) {
    si->si_code = 1;
    si->si_status = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    si->si_code = WCOREDUMP(status) ? 3 : 2;
    si->si_status = WTERMSIG(status);
  } else if (WIFSTOPPED(status)) {
    si->si_code = 5;
    si->si_status = WSTOPSIG(status);
  }
#ifdef WIFCONTINUED
  else if (WIFCONTINUED(status)) {
    si->si_code = 6;
  }
#endif
  si->si_pid = (int)r;
  si->si_uid = eom_guest_uid();
  return 0;
}

/* ---- execveat -------------------------------------------------------- */
long hook_execveat(int dirfd, const char *path, const char **argv, const char **envp, int flags) {
  if (!path)
    return fail(14);
  char host[EOM_PATH_CAP], guest[EOM_PATH_CAP];
  if (!*path) {
    if (!(flags & 0x1000))
      return fail(2); /* AT_EMPTY_PATH */
    if (fcntl(dirfd, F_GETPATH, host) < 0)
      return RET(-1);
    if (eom_path_reverse(g_chroot_dir, g_proc_root, host, guest, sizeof(guest)))
      return fail(2);
    return hook_execve(guest, argv, envp);
  }
  if (dirfd == -100)
    return hook_execve(path, argv, envp);
  if (fcntl(dirfd, F_GETPATH, host) < 0)
    return RET(-1);
  if (eom_path_reverse(g_chroot_dir, g_proc_root, host, guest, sizeof(guest)))
    return fail(2);
  char full[EOM_PATH_CAP];
  if (snprintf(full, sizeof(full), "%s/%s", guest, path) >= (int)sizeof(full))
    return fail(36);
  return hook_execve(full, argv, envp);
}

typedef struct {
  uint64_t flags, mode, resolve;
} linux_open_how_t;
long hook_openat2(int dirfd, const char *path, const void *how, size_t size) {
  if (!path)
    return fail(14);
  if (!how || size < sizeof(linux_open_how_t))
    return fail(22);
  const linux_open_how_t *h = how;
  /* RESOLVE_* nao tem equivalente: o mapeamento de caminhos ja resolve
   * symlinks no namespace do convidado. */
  return hook_openat(dirfd, path, (int)h->flags, (int)h->mode);
}
long hook_eperm(void) { return fail(1); }
long hook_noop(void) { return 0; }

/* ---- close_range ----------------------------------------------------- */
long hook_close_range(unsigned first, unsigned last, unsigned flags) {
  if (first > last)
    return fail(22);
  if (flags & ~(2u | 4u))
    return fail(22);
  int maxfd = getdtablesize();
  if (maxfd < 0)
    maxfd = 1024;
  if (last >= (unsigned)maxfd)
    last = (unsigned)maxfd - 1;
  for (unsigned fd = first; fd <= last; fd++) {
    if (flags & 4) { /* CLOSE_RANGE_CLOEXEC */
      fcntl((int)fd, F_SETFD, FD_CLOEXEC);
    } else {
      if ((int)fd == eom_session_fd())
        continue;
      hook_close_fd((int)fd);
    }
  }
  return 0;
}

/* ---- name_to_handle_at / open_by_handle_at ---------------------------
 * O "file handle" guarda o caminho do convidado; open_by_handle_at reabre
 * pelo mesmo mapeamento de root/binds. mount_id e sempre 1. */
#define EOM_HANDLE_MAGIC 0x454f4d48 /* EOMH */
struct linux_file_handle {
  unsigned int handle_bytes;
  int handle_type;
  unsigned char f_handle[];
};
long hook_name_to_handle_at(int dirfd, const char *path, void *handle, int *mount_id, int flags) {
  if (!handle)
    return fail(14);
  int usb_handle = eom_usb_name_to_handle(path, handle, mount_id);
  if (usb_handle != 0)
    return usb_handle < 0 ? RET(-1) : 0;
  struct linux_file_handle *fh = handle;
  char hp[EOM_PATH_CAP], gp[EOM_PATH_CAP];
  const char *host;
  if (path && !*path && (flags & 0x1000)) { /* AT_EMPTY_PATH */
    if (fcntl(dirfd, F_GETPATH, hp) < 0)
      return RET(-1);
    host = hp;
  } else {
    host = map_guest_path_at(dirfd, path, !(flags & 0x100), hp, sizeof(hp));
    if (!host)
      return RET(-1);
  }
  if (eom_path_reverse(g_chroot_dir, g_proc_root, host, gp, sizeof(gp)))
    snprintf(gp, sizeof(gp), "%s", host);
  size_t need = strlen(gp) + 1;
  if (fh->handle_bytes < need) {
    fh->handle_bytes = (unsigned)need;
    return fail(75); /* EOVERFLOW */
  }
  memcpy(fh->f_handle, gp, need);
  fh->handle_bytes = (unsigned)need;
  fh->handle_type = EOM_HANDLE_MAGIC;
  if (mount_id)
    *mount_id = 1;
  return 0;
}
long hook_open_by_handle_at(int mount_fd, void *handle, int flags) {
  (void)mount_fd;
  struct linux_file_handle *fh = handle;
  if (!fh || fh->handle_type != EOM_HANDLE_MAGIC)
    return fail(22);
  const char *p = (const char *)fh->f_handle;
  if (!memchr(p, 0, fh->handle_bytes))
    return fail(22);
  return hook_openat(-100, p, flags, 0);
}

/* ---- process_vm_readv/writev ---------------------------------------- */
/* ---- cross-process memory service ---------------------------------
 * Each guest process publishes an AF_UNIX endpoint under the session temp
 * dir. A caller is served only when it has the same uid and is a live member
 * of this root session (start token validated by eom_root_pid_visible). */
static char g_peer_dir[EOM_PATH_CAP];
static int peer_dir(void) {
  if (g_peer_dir[0])
    return 0;
  const char *tmp = eom_tmp_root();
  if ((!tmp || !*tmp) && eom_tmp_init(NULL) == 0)
    tmp = eom_tmp_root();
  if (!tmp || !*tmp)
    tmp = "/tmp";
  snprintf(g_peer_dir, sizeof(g_peer_dir), "%s/eom-peers-%u", tmp, (unsigned)getuid());
  if (mkdir(g_peer_dir, 0700) && errno != EEXIST) {
    g_peer_dir[0] = 0;
    return -1;
  }
  (void)chmod(g_peer_dir, 0700);
  return 0;
}
static int peer_socket_path(int pid, char *out, size_t cap) {
  if (peer_dir())
    return -1;
  snprintf(out, cap, "%s/%d.sock", g_peer_dir, pid);
  return 0;
}
/* Maps of another guest process of this session, through its authorized
 * peer service. Returns -ESRCH when the pid has no service (or is not a
 * guest process). */
long eom_peer_proc_for_pid(int pid, uint32_t kind, uint32_t arg, char **out,
                           size_t *len) {
  char path[EOM_PATH_CAP];
  if (pid <= 0 || peer_socket_path(pid, path, sizeof(path)) || access(path, F_OK))
    return -ESRCH;
  int fd = eom_peer_connect(path);
  if (fd < 0)
    return -ESRCH;
  long r = eom_peer_proc_arg(fd, kind, arg, out, len);
  eom_peer_close(fd);
  return r;
}
static int g_peer_listen_fd = -1;
static int g_peer_started;
static pthread_mutex_t g_peer_start_lock = PTHREAD_MUTEX_INITIALIZER;
static void peer_after_fork_child(void) {
  /* Threads do not survive fork: the child republishes under its own pid. */
  g_peer_started = 0;
  g_peer_listen_fd = -1;
  g_peer_dir[0] = 0;
  g_peer_start_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}
extern int eom_proc_maps_string(int pid, int smaps, char **out, size_t *len);
extern int eom_proc_status_string(int pid, char **out, size_t *len);
extern int eom_proc_stat_string(int pid, char **out, size_t *len);
extern int eom_proc_statm_string(int pid, char **out, size_t *len);
extern int eom_proc_task_stat_string(int pid, int tid, char **out, size_t *len);
extern int eom_proc_task_status_string(int pid, int tid, char **out, size_t *len);
extern int eom_proc_fdinfo_string(int fd, char **out, size_t *len);
extern int eom_proc_fdinfo_list(char **out, size_t *len);
static int peer_proc_out(uint32_t kind, uint32_t arg, char **out, size_t *len) {
  switch (kind) {
  case EOM_PEER_KIND_MAPS:
  case EOM_PEER_KIND_SMAPS:
    return eom_proc_maps_string(getpid(), kind == EOM_PEER_KIND_SMAPS, out, len)
               ? -EIO
               : 0;
  case EOM_PEER_KIND_STATUS:
    return eom_proc_status_string(getpid(), out, len) ? -EIO : 0;
  case EOM_PEER_KIND_STAT:
    return eom_proc_stat_string(getpid(), out, len) ? -EIO : 0;
  case EOM_PEER_KIND_STATM:
    return eom_proc_statm_string(getpid(), out, len) ? -EIO : 0;
  case EOM_PEER_KIND_TASK_STAT:
  case EOM_PEER_KIND_TASK_STATUS: {
    pthread_t thread;
    int tid = (int)arg;
    if (tid <= 0 || (tid != getpid() && eom_guest_tid_to_pthread(tid, &thread)))
      return -ESRCH;
    return (kind == EOM_PEER_KIND_TASK_STAT
                ? eom_proc_task_stat_string(getpid(), tid, out, len)
                : eom_proc_task_status_string(getpid(), tid, out, len))
               ? -EIO
               : 0;
  }
  case EOM_PEER_KIND_FDINFO:
    return eom_proc_fdinfo_string((int)arg, out, len) ? -EBADF : 0;
  case EOM_PEER_KIND_FDINFO_DIR:
    return eom_proc_fdinfo_list(out, len) ? -EIO : 0;
  case EOM_PEER_KIND_TASK: {
    extern int eom_guest_thread_list(int *tids, int max);
    int tids[256];
    int n = eom_guest_thread_list(tids, 256);
    char *data = malloc((size_t)(n > 0 ? n : 1) * 16);
    if (!data)
      return -ENOMEM;
    size_t k = 0;
    for (int i = 0; i < n; i++)
      k += (size_t)snprintf(data + k, (size_t)(n > 0 ? n : 1) * 16 - k, "%d\n", tids[i]);
    *out = data;
    *len = k;
    return 0;
  }
  default:
    return -EINVAL;
  }
}
static void *peer_server_main(void *arg) {
  int lfd = (int)(intptr_t)arg;
  for (;;) {
    pid_t ppid = -1;
    uid_t puid = (uid_t)-1;
    int cfd = eom_peer_accept(lfd, &ppid, &puid);
    if (cfd < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (!eom_peer_authorized(ppid, puid, getuid(), eom_root_pid_visible)) {
      int32_t status = EOM_PEER_VM_EPERM;
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[PEER] denied pid=%d uid=%u\n", (int)ppid, (unsigned)puid);
      /* Tell the caller why instead of leaving it with a truncated reply. */
      (void)eom_peer_send(cfd, &status, sizeof(status));
      eom_peer_close(cfd);
      continue;
    }
    while (eom_peer_serve_vm(cfd, eom_proc_vm_addr_ok, peer_proc_out) == 0) {
    }
    eom_peer_close(cfd);
  }
  return NULL;
}
void eom_peer_server_start(void) {
  static int atfork;
  pthread_mutex_lock(&g_peer_start_lock);
  if (!atfork) {
    atfork = 1;
    pthread_atfork(NULL, NULL, peer_after_fork_child);
  }
  if (g_peer_started || g_engine_is_hvf) {
    pthread_mutex_unlock(&g_peer_start_lock);
    return;
  }
  g_peer_started = 1;
  char path[EOM_PATH_CAP];
  if (peer_socket_path(getpid(), path, sizeof(path))) {
    pthread_mutex_unlock(&g_peer_start_lock);
    return;
  }
  int lfd = eom_peer_listen(path);
  if (lfd < 0) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[PEER] listen %s failed: %s\n", path, strerror(errno));
    pthread_mutex_unlock(&g_peer_start_lock);
    return;
  }
  g_peer_listen_fd = lfd;
  pthread_t th;
  if (pthread_create(&th, NULL, peer_server_main, (void *)(intptr_t)lfd)) {
    eom_peer_close(lfd);
    g_peer_listen_fd = -1;
  } else {
    pthread_detach(th);
  }
  pthread_mutex_unlock(&g_peer_start_lock);
}

/* ---- cross-process transfer --------------------------------------- */
static long peer_transfer(int fd, const struct iovec *liov, unsigned long liovcnt,
                          const struct iovec *riov, unsigned long riovcnt,
                          int to_remote) {
  char buf[EOM_PEER_MSG_MAX];
  size_t done = 0;
  unsigned long li = 0, ri = 0;
  size_t loff = 0, roff = 0;
  while (li < liovcnt && ri < riovcnt) {
    size_t lrem = liov[li].iov_len - loff;
    size_t rrem = riov[ri].iov_len - roff;
    size_t n = lrem < rrem ? lrem : rrem;
    if (n > sizeof(buf))
      n = sizeof(buf);
    if (!n) {
      if (!lrem) { li++; loff = 0; }
      if (!rrem) { ri++; roff = 0; }
      continue;
    }
    char *lb = (char *)liov[li].iov_base + loff;
    uintptr_t ra = (uintptr_t)riov[ri].iov_base + roff;
    long r;
    if (to_remote) {
      memcpy(buf, lb, n);
      r = eom_peer_vm_write(fd, ra, buf, n);
    } else {
      r = eom_peer_vm_read(fd, ra, buf, n);
      if (r > 0)
        memcpy(lb, buf, (size_t)r);
    }
    if (r <= 0)
      return done ? (long)done : r;
    done += (size_t)r;
    loff += (size_t)r;
    roff += (size_t)r;
  }
  return (long)done;
}
static long process_vm_peer(int pid, const struct iovec *liov, unsigned long liovcnt,
                            const struct iovec *riov, unsigned long riovcnt,
                            int to_remote) {
  char path[EOM_PATH_CAP];
  int no_service = peer_socket_path(pid, path, sizeof(path)) || access(path, F_OK);
  int fd = no_service ? -1 : eom_peer_connect(path);
  if (fd < 0) {
    /* Linux distinguishes a pid that does not exist (ESRCH) from one that
     * exists but may not be inspected (EPERM). The guest pid is the host pid
     * on the native engine, so probe it directly. */
    if (kill(pid, 0) == 0 || errno == EPERM)
      return fail(1); /* EPERM: exists, but is not an authorized guest peer */
    return fail(3);   /* ESRCH: no such process */
  }
  long r = peer_transfer(fd, liov, liovcnt, riov, riovcnt, to_remote);
  eom_peer_close(fd);
  return r;
}

/* Real address-space check for process_vm: the VM registry only knows
 * mappings created through the guest mmap hook, not the initial stack. */
int eom_proc_vm_addr_ok(uintptr_t addr, size_t len, int write) {
  if (!len)
    return 1;
  if (addr + len < addr)
    return 0;
  mach_vm_address_t a = addr;
  uintptr_t end = addr + len;
  while (a < end) {
    mach_vm_size_t span = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &a, &span, VM_REGION_BASIC_INFO_64,
                                     (vm_region_info_t)&info, &cnt, &obj);
    if (obj != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), obj);
    if (kr != KERN_SUCCESS || a > addr)
      return 0;
    unsigned need = VM_PROT_READ | (write ? VM_PROT_WRITE : 0);
    if ((info.protection & need) != need)
      return 0;
    a += span;
    addr = (uintptr_t)a;
  }
  return 1;
}

static long process_vm_copy(int pid, const struct iovec *liov, unsigned long liovcnt,
                            const struct iovec *riov, unsigned long riovcnt, int to_remote) {
  if (pid < 0)
    return fail(22);
  /* Threads of this process share the address space; anything else would
   * need the authorized peer channel (not implemented). */
  if (pid && pid != getpid()) {
    pthread_t peer;
    if (eom_guest_tid_to_pthread(pid, &peer))
      return process_vm_peer(pid, liov, liovcnt, riov, riovcnt, to_remote);
  }
  if (liovcnt > 1024 || riovcnt > 1024)
    return fail(22);
  if ((!liov && liovcnt) || (!riov && riovcnt))
    return fail(14);
  if (!liovcnt || !riovcnt)
    return 0;
  if (!eom_proc_vm_addr_ok((uintptr_t)liov, liovcnt * sizeof(*liov), 0) ||
      !eom_proc_vm_addr_ok((uintptr_t)riov, riovcnt * sizeof(*riov), 0))
    return fail(14);
  size_t done = 0;
  unsigned long li = 0, ri = 0;
  size_t loff = 0, roff = 0;
  while (li < liovcnt && ri < riovcnt) {
    size_t lrem = liov[li].iov_len - loff;
    size_t rrem = riov[ri].iov_len - roff;
    size_t n = lrem < rrem ? lrem : rrem;
    char *l = (char *)liov[li].iov_base + loff;
    char *r = (char *)riov[ri].iov_base + roff;
    /* The local side is the caller's buffer, the remote side the target
     * address space; both must be usable before the copy touches them. */
    int ok = to_remote ? (eom_proc_vm_addr_ok((uintptr_t)l, n, 0) && eom_proc_vm_addr_ok((uintptr_t)r, n, 1))
                       : (eom_proc_vm_addr_ok((uintptr_t)l, n, 1) && eom_proc_vm_addr_ok((uintptr_t)r, n, 0));
    if (!ok)
      return done ? (long)done : fail(14);
    if (to_remote)
      memcpy(r, l, n);
    else
      memcpy(l, r, n);
    done += n;
    loff += n;
    roff += n;
    if (loff == liov[li].iov_len) {
      li++;
      loff = 0;
    }
    if (roff == riov[ri].iov_len) {
      ri++;
      roff = 0;
    }
  }
  return (long)done;
}
long hook_process_vm_readv(int pid, const struct iovec *liov, unsigned long liovcnt,
                           const struct iovec *riov, unsigned long riovcnt, unsigned long flags) {
  if (flags)
    return fail(22);
  return process_vm_copy(pid, liov, liovcnt, riov, riovcnt, 0);
}
long hook_process_vm_writev(int pid, const struct iovec *liov, unsigned long liovcnt,
                            const struct iovec *riov, unsigned long riovcnt, unsigned long flags) {
  if (flags)
    return fail(22);
  return process_vm_copy(pid, liov, liovcnt, riov, riovcnt, 1);
}

/* ---- get_mempolicy (NUMA nao existe no Darwin: default) -------------- */
long hook_get_mempolicy(int *mode, unsigned long *nodemask, unsigned long maxnode, void *addr,
                        unsigned long flags) {
  (void)addr;
  (void)flags;
  if (mode)
    *mode = 0; /* MPOL_DEFAULT */
  if (nodemask && maxnode) {
    unsigned long bytes = (maxnode + 7) / 8;
    if (bytes > 128)
      bytes = 128;
    memset(nodemask, 0, bytes);
  }
  return 0;
}

/* ---- sched_getattr/setattr ------------------------------------------ */
struct linux_sched_attr {
  uint32_t size, sched_policy;
  uint64_t sched_flags;
  int32_t sched_nice;
  uint32_t sched_priority;
  uint64_t sched_runtime, sched_deadline, sched_period;
  uint64_t sched_util_min, sched_util_max;
};
long hook_sched_getattr(int pid, void *attr, unsigned size, unsigned flags) {
  (void)flags;
  if (!attr || size < 48)
    return fail(22);
  struct linux_sched_attr *a = attr;
  unsigned copy = size < sizeof(*a) ? size : (unsigned)sizeof(*a);
  memset(a, 0, copy);
  a->size = copy;
  a->sched_policy = 0; /* SCHED_OTHER */
  a->sched_nice = getpriority(PRIO_PROCESS, pid);
  return 0;
}
long hook_sched_setattr(int pid, void *attr, unsigned flags) {
  (void)flags;
  if (!attr)
    return fail(14);
  struct linux_sched_attr *a = attr;
  if (a->size < 48)
    return fail(22);
  setpriority(PRIO_PROCESS, pid, a->sched_nice);
  return 0;
}

/* ---- pidfd ----------------------------------------------------------- */
long hook_pidfd_open(int pid, unsigned flags) {
  if (flags)
    return fail(22);
  if (pid <= 0)
    return fail(22);
  /* Mesma visibilidade do /proc: dentro de um chroot, um pidfd so pode
   * apontar para processos da raiz (propria sessao ou irmaos). */
  if (g_chroot_dir && *g_chroot_dir && !eom_guest_pid_visible(pid))
    return fail(3);
  if (kill(pid, 0) < 0 && errno != EPERM)
    return RET(-1);
  int pfd = eom_pidfd_make(pid);
  return pfd < 0 ? RET(-1) : pfd;
}
long hook_pidfd_send_signal(int pidfd, int sig, void *info, unsigned flags) {
  (void)info;
  int pid = pidfd_pid(pidfd);
  if (elf_debug())
    fprintf(stderr, "[DBG] pidfd_send_signal(fd=%d sig=%d flags=%u pid=%d)\n",
            pidfd, sig, flags, pid);
  if (pid < 0)
    return fail(9);
  if (flags)
    return fail(22);
  if (g_chroot_dir && *g_chroot_dir && !eom_guest_pid_visible(pid))
    return fail(3);
  return RET(kill(pid, sig));
}
long hook_pidfd_getfd(int pidfd, int targetfd, unsigned flags) {
  (void)targetfd;
  (void)flags;
  if (pidfd_pid(pidfd) < 0)
    return fail(9);
  return fail(1); /* sem task port para duplicar fd de outro processo */
}
long hook_sync_file_range(int fd, long long off, long long nbytes, unsigned flags) {
  (void)off;
  (void)nbytes;
  if (flags & 4) /* SYNC_FILE_RANGE_WAIT_AFTER */
    return RET(fsync(fd));
  return 0;
}
long hook_remap_file_pages(void *addr, size_t size, int prot, size_t pgoff, int flags) {
  (void)addr;
  (void)size;
  (void)prot;
  (void)pgoff;
  (void)flags;
  return 0; /* obsoleto no Linux; o mapeamento atual permanece */
}
long hook_sched_rr_get_interval(int pid, struct timespec *tp) {
  (void)pid;
  if (!tp)
    return fail(14);
  tp->tv_sec = 0;
  tp->tv_nsec = 1000000; /* fatia round-robin ficticia de 1 ms */
  return 0;
}
long hook_kcmp(int pid1, int pid2, int type, unsigned long idx1, unsigned long idx2) {
  (void)type;
  (void)idx1;
  (void)idx2;
  if (pid1 == pid2)
    return 0;     /* mesmos recursos */
  return fail(1); /* EPERM: sem task port para inspecionar outro */
}
long hook_mbind(void *addr, unsigned long len, int mode, unsigned long *nodemask,
                unsigned long maxnode, unsigned flags) {
  (void)addr;
  (void)len;
  (void)mode;
  (void)nodemask;
  (void)maxnode;
  (void)flags;
  return 0; /* NUMA nao existe no host: politica e dica */
}
long hook_set_mempolicy(int mode, unsigned long *nodemask, unsigned long maxnode) {
  (void)mode;
  (void)nodemask;
  (void)maxnode;
  return 0;
}
long hook_select(int nfds, void *rfds, void *wfds, void *efds, struct timeval *tv) {
  struct timespec ts, *tsp = NULL;
  if (tv) {
    if (tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000)
      return fail(22);
    ts.tv_sec = tv->tv_sec;
    ts.tv_nsec = tv->tv_usec * 1000;
    tsp = &ts;
  }
  return hook_pselect6(nfds, rfds, wfds, efds, tsp, NULL);
}
long hook_utime(const char *path, const void *times) {
  if (!times)
    return hook_utimensat(-100, path, NULL, 0);
  const long *t = times; /* struct utimbuf { time_t actime, modtime } */
  struct timespec ts[2];
  ts[0].tv_sec = t[0];
  ts[0].tv_nsec = 0;
  ts[1].tv_sec = t[1];
  ts[1].tv_nsec = 0;
  return hook_utimensat(-100, path, ts, 0);
}
long hook_copy_file_range(int fd_in, long long *off_in, int fd_out, long long *off_out, size_t len,
                          unsigned flags) {
  if (flags)
    return fail(22); /* EINVAL */
  if (len > 0x7ffff000)
    len = 0x7ffff000;
  off_t position = off_in ? (off_t)*off_in : lseek(fd_in, 0, SEEK_CUR);
  if (position < 0)
    return off_in ? fail(22) : RET(-1);
  if ((uint64_t)position > INT64_MAX - len ||
      (off_out && (*off_out < 0 || (uint64_t)*off_out > INT64_MAX - len)))
    return fail(22);
  char b[65536];
  size_t total = 0;
  while (total < len) {
    size_t want = len - total;
    if (want > sizeof(b))
      want = sizeof(b);
    /* Positioned reads leave uncommitted bytes available on short writes. */
    ssize_t r = pread(fd_in, b, want, position);
    if (r < 0) {
      if (!total)
        return RET(-1);
      break;
    }
    if (r == 0)
      break;
    ssize_t w =
        off_out ? pwrite(fd_out, b, (size_t)r, (off_t)*off_out) : write(fd_out, b, (size_t)r);
    if (w < 0) {
      if (!total)
        return RET(-1);
      break;
    }
    position += w;
    if (off_in)
      *off_in = position;
    else if (w > 0)
      (void)lseek(fd_in, position, SEEK_SET);
    if (off_out)
      *off_out += w;
    total += (size_t)w;
    if (w < r)
      break;
  }
  return (long)total;
}
long hook_preadv2(int fd, const struct iovec *iov, int iovcnt, long off, long off_hi, int flags) {
  (void)off_hi;
  (void)flags;
  if (off == -1)
    return RET(readv(fd, iov, iovcnt));
  return hook_preadv(fd, iov, iovcnt, off);
}
long hook_pwritev2(int fd, const struct iovec *iov, int iovcnt, long off, long off_hi, int flags) {
  (void)off_hi;
  (void)flags;
  if (off == -1)
    return RET(writev(fd, iov, iovcnt));
  return hook_pwritev(fd, iov, iovcnt, off);
}
struct linux_mmsghdr {
  struct linux_msghdr msg_hdr;
  unsigned int msg_len;
  unsigned int __pad;
};
long hook_recvmmsg(int fd, void *vec, unsigned vlen, unsigned flags, struct timespec *timeout) {
  struct linux_mmsghdr *mm = vec;
  unsigned done = 0;
  int waitforone = (flags & 0x10000) != 0;             /* MSG_WAITFORONE */
  unsigned gflags = flags & ~(0x10000u | 0x40000000u); /* + MSG_CMSG_CLOEXEC */
  for (unsigned i = 0; i < vlen; i++) {
    if (timeout) {
      int ms = (int)(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000);
      struct pollfd p = {fd, POLLIN, 0};
      int pr = poll(&p, 1, ms);
      if (pr == 0) {
        if (!done)
          return fail(11); /* EAGAIN */
        break;
      }
      if (pr < 0) {
        if (!done)
          return RET(-1);
        break;
      }
    }
    long r = hook_recvmsg(fd, &mm[i].msg_hdr, (int)gflags);
    if (r < 0) {
      if (!done)
        return r;
      break;
    }
    mm[i].msg_len = (unsigned)r;
    done++;
    if (waitforone)
      break;
  }
  return (long)done;
}
long hook_fchmodat2(int dirfd, const char *path, int mode, int flags) {
  if (flags & ~0x100)
    return fail(22);
  char fuse_path[EOM_PATH_CAP];
  int on_fuse =
      eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_chmod_path_flags(fuse_path, (mode_t)mode,
                                         !!(flags & 0x100)));
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  path = map_guest_path_at(dirfd, path, !(flags & 0x100), mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(
      fchmodat(mac_dirfd(dirfd), path, (mode_t)mode, flags & 0x100 ? AT_SYMLINK_NOFOLLOW : 0));
}
long hook_cachestat(int fd, unsigned long cstart, unsigned long clen, void *cstat, unsigned flags) {
  (void)fd;
  (void)cstart;
  (void)clen;
  (void)flags;
  if (cstat)
    memset(cstat, 0, 32); /* struct cachestat: hits/misses/evicted/recent */
  return 0;
}
long hook_mseal(void *addr, size_t len, unsigned long flags) {
  (void)addr;
  (void)len;
  (void)flags;
  return 0; /* selagem e uma protecao extra: nao ha equivalente no Darwin */
}
long hook_process_madvise(int pidfd, const struct iovec *iov, size_t vlen, int advice,
                          unsigned flags) {
  (void)flags;
  int pid = pidfd_pid(pidfd);
  if (pid < 0)
    return fail(9);
  if (pid != getpid())
    return fail(1);
  long total = 0;
  for (size_t i = 0; i < vlen; i++) {
    if (madvise(iov[i].iov_base, iov[i].iov_len, advice) < 0)
      return RET(-1);
    total += (long)iov[i].iov_len;
  }
  return total;
}
long hook_sched_setparam(int pid, const void *param) {
  int policy = (int)hook_sched_getscheduler(pid);
  if (policy < 0)
    return policy;
  return hook_sched_setscheduler(pid, policy, (void *)param);
}

/* ---- mq_*: filas POSIX em arquivos de /dev/mqueue ---------------------
 * Cada fila e um arquivo com cabecalho + slots de tamanho fixo. flock
 * serializa processos; pread/pwrite nao dependem do offset compartilhado. */
#define EOM_MQ_MAGIC 0x454f4d51u /* EOMQ */
typedef struct {
  uint32_t magic, maxmsg, msgsize, head, tail, count, pad[2];
} eom_mq_hdr_t;

static unsigned mq_slot(const eom_mq_hdr_t *h) { return (8u + h->msgsize + 7u) & ~7u; }
static int mq_host_path(const char *name, char *out, size_t n) {
  if (!name || name[0] != '/' || !name[1]) {
    errno = EINVAL;
    return -1;
  }
  for (const char *p = name + 1; *p; p++)
    if (*p == '/') {
      errno = EINVAL;
      return -1;
    }
  if (strlen(name + 1) > 255) {
    errno = ENAMETOOLONG;
    return -1;
  }
  const char *dev = eom_dev_root();
  if (!dev || !*dev) {
    errno = ENOENT;
    return -1;
  }
  char qdir[EOM_PATH_CAP];
  snprintf(qdir, sizeof(qdir), "%s/mqueue", dev);
  if (mkdir(qdir, 01777) && errno != EEXIST)
    return -1;
  if (snprintf(out, n, "%s%s", qdir, name) >= (int)n) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}
static int mq_init_file(int fd, const void *attr) {
  unsigned maxmsg = 10, msgsize = 8192;
  if (attr) {
    const long *a = attr; /* mq_attr: flags, maxmsg, msgsize, curmsgs */
    if (a[1] > 0)
      maxmsg = (unsigned)a[1];
    if (a[2] > 0)
      msgsize = (unsigned)a[2];
  }
  if (maxmsg > 65536)
    maxmsg = 65536;
  if (msgsize > (1u << 20))
    msgsize = 1u << 20;
  eom_mq_hdr_t h;
  memset(&h, 0, sizeof(h));
  h.magic = EOM_MQ_MAGIC;
  h.maxmsg = maxmsg;
  h.msgsize = msgsize;
  unsigned slot = mq_slot(&h);
  if (ftruncate(fd, (off_t)sizeof(h) + (off_t)maxmsg * slot) < 0)
    return -1;
  return pwrite(fd, &h, sizeof(h), 0) == (ssize_t)sizeof(h) ? 0 : -1;
}
static int mq_expired(const struct timespec *abs) {
  if (!abs)
    return 0;
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  return now.tv_sec > abs->tv_sec || (now.tv_sec == abs->tv_sec && now.tv_nsec >= abs->tv_nsec);
}
static int mq_lock(int fd, const struct timespec *abs, int nonblock) {
  for (;;) {
    if (flock(fd, LOCK_EX | LOCK_NB) == 0)
      return 0;
    if (errno != EWOULDBLOCK && errno != EAGAIN)
      return -1;
    if (nonblock || mq_expired(abs)) {
      errno = EAGAIN;
      return -1;
    }
    usleep(1000);
  }
}
static int mq_read_hdr(int fd, eom_mq_hdr_t *h) {
  if (pread(fd, h, sizeof(*h), 0) != (ssize_t)sizeof(*h) || h->magic != EOM_MQ_MAGIC) {
    errno = EBADF;
    return -1;
  }
  return 0;
}
long hook_mq_open(const char *name, int oflag, int mode, void *attr) {
  char path[EOM_PATH_CAP];
  if (mq_host_path(name, path, sizeof(path)) < 0)
    return RET(-1);
  int acc = oflag & 3;
  int nbf = (oflag & 0x800) ? O_NONBLOCK : 0;
  int cef = (oflag & 0x80000) ? O_CLOEXEC : 0;
  int fd;
  if (oflag & 0x40) { /* O_CREAT */
    /* O dono real e o usuario do host: garante rw para ele mesmo quando o
     * convidado pede modo 0 (la ele seria root). */
    mode_t cmode = (mode_t)(((unsigned)mode & 0777u) | 0600u);
    fd = open(path, O_RDWR | O_CREAT | ((oflag & 0x80) ? O_EXCL : 0), cmode);
    if (fd < 0 && errno == EEXIST && !(oflag & 0x80))
      fd = open(path, O_RDWR);
  } else {
    return RET(open(path, acc | nbf | cef));
  }
  if (fd < 0)
    return RET(-1);
  if (flock(fd, LOCK_EX) == 0) {
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size == 0 && mq_init_file(fd, attr) < 0) {
      int e = errno;
      flock(fd, LOCK_UN);
      close(fd);
      errno = e;
      return RET(-1);
    }
    flock(fd, LOCK_UN);
  }
  if (acc != O_RDWR) {
    int nf = open(path, acc | nbf | cef);
    close(fd);
    fd = nf;
  } else {
    if (nbf)
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (cef)
      fcntl(fd, F_SETFD, FD_CLOEXEC);
  }
  return RET(fd);
}
long hook_mq_unlink(const char *name) {
  char path[EOM_PATH_CAP];
  if (mq_host_path(name, path, sizeof(path)) < 0)
    return RET(-1);
  return RET(unlink(path));
}
long hook_mq_timedsend(int mqd, const char *msg, size_t len, unsigned prio,
                       const struct timespec *abs) {
  if (!msg && len)
    return fail(14);
  int nonblock = (fcntl(mqd, F_GETFL) & O_NONBLOCK) != 0;
  for (;;) {
    if (mq_lock(mqd, abs, nonblock) < 0)
      return RET(-1);
    eom_mq_hdr_t h;
    if (mq_read_hdr(mqd, &h) < 0) {
      flock(mqd, LOCK_UN);
      return RET(-1);
    }
    if (len > h.msgsize) {
      flock(mqd, LOCK_UN);
      return fail(90); /* EMSGSIZE */
    }
    if (h.count < h.maxmsg) {
      uint32_t rh[2] = {prio, (uint32_t)len};
      off_t off = (off_t)sizeof(h) + (off_t)h.tail * mq_slot(&h);
      if (pwrite(mqd, rh, sizeof(rh), off) != (ssize_t)sizeof(rh) ||
          (len && pwrite(mqd, msg, len, off + 8) != (ssize_t)len)) {
        flock(mqd, LOCK_UN);
        return RET(-1);
      }
      /* mq_notify: avisa uma vez quando a mensagem entra em fila vazia. */
      int was_empty = h.count == 0;
      int notify_pid = was_empty ? (int)h.pad[0] : 0;
      int notify_sig = was_empty ? (int)h.pad[1] : 0;
      if (notify_pid)
        h.pad[0] = h.pad[1] = 0;
      h.tail = (h.tail + 1) % h.maxmsg;
      h.count++;
      pwrite(mqd, &h, sizeof(h), 0);
      flock(mqd, LOCK_UN);
      if (notify_pid) {
        int hs = lin_to_mac_sig(notify_sig);
        if (hs > 0)
          kill(notify_pid, hs);
      }
      return 0;
    }
    flock(mqd, LOCK_UN);
    if (nonblock || mq_expired(abs))
      return fail(11); /* EAGAIN */
    usleep(1000);
  }
}
long hook_mq_timedreceive(int mqd, char *msg, size_t len, unsigned *prio,
                          const struct timespec *abs) {
  if (!msg)
    return fail(14);
  int nonblock = (fcntl(mqd, F_GETFL) & O_NONBLOCK) != 0;
  for (;;) {
    if (mq_lock(mqd, abs, nonblock) < 0)
      return RET(-1);
    eom_mq_hdr_t h;
    if (mq_read_hdr(mqd, &h) < 0) {
      flock(mqd, LOCK_UN);
      return RET(-1);
    }
    if (h.count) {
      if (len < h.msgsize) {
        flock(mqd, LOCK_UN);
        return fail(90); /* EMSGSIZE: buffer menor que mq_msgsize */
      }
      uint32_t rh[2];
      off_t off = (off_t)sizeof(h) + (off_t)h.head * mq_slot(&h);
      if (pread(mqd, rh, sizeof(rh), off) != (ssize_t)sizeof(rh) || rh[1] > len ||
          (rh[1] && pread(mqd, msg, rh[1], off + 8) != (ssize_t)rh[1])) {
        flock(mqd, LOCK_UN);
        return RET(-1);
      }
      if (prio)
        *prio = rh[0];
      h.head = (h.head + 1) % h.maxmsg;
      h.count--;
      pwrite(mqd, &h, sizeof(h), 0);
      flock(mqd, LOCK_UN);
      return (long)rh[1];
    }
    flock(mqd, LOCK_UN);
    if (nonblock || mq_expired(abs))
      return fail(11);
    usleep(1000);
  }
}
long hook_mq_notify(int mqd, const void *sevp) {
  if (mq_lock(mqd, NULL, 0) < 0)
    return RET(-1);
  eom_mq_hdr_t h;
  if (mq_read_hdr(mqd, &h) < 0) {
    flock(mqd, LOCK_UN);
    return RET(-1);
  }
  if (!sevp) { /* cancela o registro */
    h.pad[0] = h.pad[1] = 0;
    pwrite(mqd, &h, sizeof(h), 0);
    flock(mqd, LOCK_UN);
    return 0;
  }
  /* sigevent do Linux (64-bit): sigev_value@0, sigev_signo@8, notify@12. */
  const unsigned char *se = sevp;
  int32_t signo = 0, notify = 0;
  memcpy(&signo, se + 8, 4);
  memcpy(&notify, se + 12, 4);
  if (notify != 0 && notify != 1) { /* so SIGEV_SIGNAL/SIGEV_NONE */
    flock(mqd, LOCK_UN);
    return fail(22);
  }
  if (h.pad[0]) { /* ja registrado (qualquer processo) */
    flock(mqd, LOCK_UN);
    return fail(16); /* EBUSY */
  }
  h.pad[0] = (uint32_t)getpid();
  h.pad[1] = notify == 0 ? (uint32_t)signo : 0;
  pwrite(mqd, &h, sizeof(h), 0);
  flock(mqd, LOCK_UN);
  return 0;
}
/* rt_sigtimedwait: o Darwin so tem sigwait (sem timeout nem siginfo), entao
 * consultamos sigpending e usamos sigwait quando o sinal esta pendente. O
 * convidado ja bloqueou o conjunto via rt_sigprocmask. */
long hook_rt_sigtimedwait(const uint64_t *set, void *info, const struct timespec *timeout,
                          size_t sigsetsize) {
  if (!set)
    return fail(14);
  if (sigsetsize != 8)
    return fail(22);
  uint32_t m = linux_sigset_to_mac(set);
  sigset_t ms;
  sigemptyset(&ms);
  for (int s = 1; s <= 31; s++)
    if (m & (1u << (s - 1)))
      sigaddset(&ms, s);
  uint64_t deadline = 0;
  int has_deadline = 0;
  if (timeout) {
    if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L)
      return fail(22);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    deadline = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec +
               (uint64_t)timeout->tv_sec * 1000000000ull + (uint64_t)timeout->tv_nsec;
    has_deadline = 1;
  }
  for (;;) {
    eom_rt_sig_t rt;
    if (rt_take(*set, &rt)) { /* queued real-time signal */
      if (info) {
        linux_siginfo_t *li = info;
        memset(li, 0, sizeof(*li));
        li->si_signo = rt.sig;
        li->si_code = rt.code;
        li->si_pid = rt.pid;
        li->si_uid = rt.uid;
        memcpy((char *)li + 24, &rt.value, 8);
      }
      return rt.sig;
    }
    sigset_t pending;
    sigpending(&pending);
    int ready = 0;
    for (int s = 1; s <= 31 && !ready; s++)
      if (sigismember(&ms, s) && sigismember(&pending, s))
        ready = 1;
    if (ready) {
      int sig = 0;
      if (sigwait(&ms, &sig) == 0) {
        if (info) {
          linux_siginfo_t *li = info;
          memset(li, 0, sizeof(*li));
          li->si_signo = mac_to_lin_sig(sig);
          li->si_code = 0; /* SI_USER */
          li->si_pid = getpid();
          li->si_uid = eom_guest_uid();
        }
        return mac_to_lin_sig(sig);
      }
    }
    if (has_deadline) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      uint64_t n = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      if (n >= deadline)
        return fail(11); /* EAGAIN */
    }
    usleep(1000);
  }
}

long hook_mq_getsetattr(int mqd, const void *newattr, void *oldattr) {
  if (mq_lock(mqd, NULL, 0) < 0)
    return RET(-1);
  eom_mq_hdr_t h;
  if (mq_read_hdr(mqd, &h) < 0) {
    flock(mqd, LOCK_UN);
    return RET(-1);
  }
  long *oa = oldattr;
  if (oa) {
    oa[0] = (fcntl(mqd, F_GETFL) & O_NONBLOCK) ? 0x800 : 0;
    oa[1] = h.maxmsg;
    oa[2] = h.msgsize;
    oa[3] = h.count;
  }
  if (newattr) {
    const long *na = newattr; /* mq_attr: flags, maxmsg, msgsize, curmsgs */
    if ((na[1] && (unsigned)na[1] != h.maxmsg) || (na[2] && (unsigned)na[2] != h.msgsize)) {
      flock(mqd, LOCK_UN);
      return fail(22);
    }
    int fl = fcntl(mqd, F_GETFL);
    if (na[0] & 0x800)
      fl |= O_NONBLOCK;
    else
      fl &= ~O_NONBLOCK;
    fcntl(mqd, F_SETFL, fl);
  }
  flock(mqd, LOCK_UN);
  return 0;
}
long hook_symlinkat(const char *target, int dirfd, const char *linkpath) {
  char fuse_path[EOM_PATH_CAP];
  int on_fuse =
      eom_fuse_resolve_path(dirfd, linkpath, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_symlink_path(target, fuse_path));
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  linkpath = map_guest_path_at(dirfd, linkpath, 0, mapped, sizeof(mapped));
  if (!linkpath)
    return RET(-1);
  return RET(symlinkat(target, mac_dirfd(dirfd), linkpath));
}
long hook_linkat(int olddir, const char *oldpath, int newdir, const char *newpath, int flags) {
  char old_fuse[EOM_PATH_CAP], new_fuse[EOM_PATH_CAP];
  int old_on_fuse =
      eom_fuse_resolve_path(olddir, oldpath, old_fuse, sizeof(old_fuse));
  int new_on_fuse =
      eom_fuse_resolve_path(newdir, newpath, new_fuse, sizeof(new_fuse));
  if (old_on_fuse < 0 || new_on_fuse < 0)
    return RET(-1);
  if (old_on_fuse || new_on_fuse) {
    if (old_on_fuse && new_on_fuse)
      return RET(eom_fuse_link_path(old_fuse, new_fuse, flags));
    return fail(18);
  }
  char m1[EOM_PATH_CAP], m2[EOM_PATH_CAP];
  oldpath = map_guest_path_at(olddir, oldpath, !!(flags & 0x400), m1, sizeof(m1));
  if (!oldpath)
    return RET(-1);
  newpath = map_guest_path_at(newdir, newpath, 0, m2, sizeof(m2));
  if (!newpath)
    return RET(-1);
  return RET(linkat(mac_dirfd(olddir), oldpath, mac_dirfd(newdir), newpath, flags));
}
long hook_fchmod(int fd, int mode) {
  long fuse_rc = eom_fuse_fchmod(fd, (mode_t)mode);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  return RET(fchmod(fd, (mode_t)mode));
}
long hook_fchmodat(int dirfd, const char *path, int mode, int flags) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  /* Linux AArch64 fchmodat is a three-argument syscall; x3 is unspecified. */
  flags = 0;
  const char *slave = eom_pty_slave_path(path);
  if (slave)
    return RET(fchmodat(AT_FDCWD, slave, (mode_t)mode, 0));
  char fuse_path[EOM_PATH_CAP];
  int on_fuse =
      eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_chmod_path(fuse_path, (mode_t)mode));
  if (on_fuse < 0)
    return RET(-1);
  char mapped[EOM_PATH_CAP];
  path =
      map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(fchmodat(mac_dirfd(dirfd), path, (mode_t)mode, flags));
}
long hook_fchown(int fd, int uid, int gid) {
  long fuse_rc = eom_fuse_fchown(fd, uid, gid);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  if (g_chroot_dir && *g_chroot_dir) {
    /* Credenciais do convidado sao virtuais; o dono real no host e o
     * usuario que executa o ElfOnMac. */
    if (uid >= 0)
      uid = getuid();
    if (gid >= 0)
      gid = getgid();
  }
  return RET(fchown(fd, (uid_t)uid, (gid_t)gid));
}
long hook_fchownat(int dirfd, const char *path, int uid, int gid, int flags) {
  char mapped[PATH_MAX];
  if (flags & ~LINUX_AT_SYMLINK_NOFOLLOW)
    return fail(22);
  const char *slave = eom_pty_slave_path(path);
  if (slave)
    return RET(fchownat(AT_FDCWD, slave, (uid_t)uid, (gid_t)gid, 0));
  char fuse_path[EOM_PATH_CAP];
  int on_fuse =
      eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_chown_path(fuse_path, uid, gid,
                                   !!(flags & LINUX_AT_SYMLINK_NOFOLLOW)));
  if (on_fuse < 0)
    return RET(-1);
  if (g_chroot_dir && *g_chroot_dir) {
    if (uid >= 0)
      uid = getuid();
    if (gid >= 0)
      gid = getgid();
  }
  path = map_guest_path_at(dirfd, path, !flags, mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  return RET(
      fchownat(mac_dirfd(dirfd), path, (uid_t)uid, (gid_t)gid, flags ? AT_SYMLINK_NOFOLLOW : 0));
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
  if (!path)
    return fail(14);
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(-100, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1)
    return RET(eom_fuse_statfs_path(fuse_path, buf));
  if (on_fuse < 0)
    return RET(-1);
  const char *original = path;
  /* Com chroot, mapeia antes de statfs: statfs("/") no host responderia pelo
   * volume do sistema, nao pelo volume que hospeda o chroot. /proc e /sys
   * continuam no lfs (arquivos virtuais). */
  if (!(g_chroot_dir && *g_chroot_dir) || eom_lfs_namespace(path)) {
    if (lfs_statfs(path, buf) == 0)
      return 0;
  }
  path = map_guest_path(path, mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
  struct statfs st;
  long r = RET(statfs(path, &st));
  if (r == -1)
    return r;
  fill_statfs(buf, &st);
  /* Ferramentas (lsblk/udev) validam a magia do fs de /sys e /proc. */
  if (!strncmp(original, "/sys", 4))
    buf->f_type = 0x62656572UL;
  else if (!strncmp(original, "/proc", 5))
    buf->f_type = 0x9fa0UL;
  return 0;
}
long hook_fstatfs(int fd, struct linux_statfs *buf) {
  if (!buf)
    return fail(14);
  if (eom_fuse_is_file_fd(fd))
    return RET(eom_fuse_fstatfs(fd, buf));
  if (eom_fuse_is_device_fd(fd))
    return fail(95);
  if (fd >= LFS_FD_BASE)
    return RET(lfs_fstatfs(fd, buf));
  struct statfs st;
  long r = RET(fstatfs(fd, &st));
  if (r == -1)
    return r;
  fill_statfs(buf, &st);
  return 0;
}
long hook_utimensat(int dirfd, const char *path, const struct timespec *ts, int flags) {
  char mapped[EOM_PATH_CAP];
  int nofollow = !!(flags & LINUX_AT_SYMLINK_NOFOLLOW);
  if (flags & ~(LINUX_AT_SYMLINK_NOFOLLOW | LINUX_AT_EMPTY_PATH))
    return fail(22);
  /* AT_EMPTY_PATH com path vazio age sobre o proprio dirfd. */
  if (path && !*path && (flags & LINUX_AT_EMPTY_PATH))
    path = NULL;
  if (path) {
    char fuse_path[EOM_PATH_CAP];
    int on_fuse =
        eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
    if (on_fuse == 1)
      return RET(eom_fuse_utimens_path(fuse_path, ts, nofollow));
    if (on_fuse < 0)
      return RET(-1);
  } else {
    long fuse_rc = eom_fuse_futimens(dirfd, ts);
    if (fuse_rc != EOM_FUSE_NOT_HANDLED)
      return RET(fuse_rc);
  }
  const char *p = path ? map_guest_path_at(dirfd, path, !nofollow, mapped, sizeof(mapped)) : NULL;
  if (path && !p)
    return RET(-1);
  /* O Darwin nao aceita path NULL em utimensat: usa futimens. Os bits de
   * flag do Linux nao coincidem com os do Darwin (0x100 vs 0x20). */
  long r = p ? RET(utimensat(mac_dirfd(dirfd), p, ts, nofollow ? AT_SYMLINK_NOFOLLOW : 0))
             : RET(futimens(dirfd, ts));
  if (elf_debug())
    fprintf(stderr, "[DBG] utimensat(%d,'%s',%p%s%s, %d) -> %ld\n", dirfd, p, (const void *)ts,
            ts ? " [" : "", ts ? "times]" : "", flags, r);
  return r;
}
long hook_sync(void) {
  sync();
  return 0;
}
long hook_fsync(int fd) {
  if (eom_fuse_is_file_fd(fd))
    return RET(eom_fuse_fsync(fd, 0));
  return RET(fsync(fd));
}
long hook_readahead(int fd, int64_t offset, size_t count) {
  (void)offset;
  (void)count;
#ifdef F_RDAHEAD
  return RET(fcntl(fd, F_RDAHEAD, 1));
#else
  struct stat st;
  if (fstat(fd, &st) < 0)
    return RET(-1);
  return S_ISREG(st.st_mode) ? 0 : fail(22); /* EINVAL */
#endif
}
long hook_fdatasync(int fd) {
  if (eom_fuse_is_file_fd(fd))
    return RET(eom_fuse_fsync(fd, 1));
  return RET(fsync(fd));
}

/* ------------------- stat translation ------------------- */
#include "eom/bind/libc/libc_stat_abi.h"
static void fill_linux_stat(struct linux_stat *ls, const struct stat *ms) {
  memset(ls, 0, sizeof(*ls));
  ls->st_dev = (unsigned long)ms->st_dev;
  ls->st_ino = (unsigned long)ms->st_ino;
  ls->st_mode = (unsigned int)ms->st_mode;
  ls->st_nlink = (unsigned int)ms->st_nlink;
  ls->st_uid = guest_file_uid(ms);
  ls->st_gid = guest_file_gid(ms);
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

/* fill_linux_stat produz o layout canonico AArch64; a musl x86-64 usa
 * outro layout (nlink antes de mode), entao converte na saida. */
static void fill_guest_stat(void *out, const struct stat *ms) {
  struct linux_stat ls;
  fill_linux_stat(&ls, ms);
  eom_stat_copy(out, &ls,
#if defined(__x86_64__)
                1
#else
                0
#endif
  );
}

static int apply_apk_metadata_fd(int fd, struct stat *st) {
  if (!g_chroot_dir || !*g_chroot_dir)
    return 0;
  char path[EOM_PATH_CAP];
  if (fcntl(fd, F_GETPATH, path) < 0)
    return 0;
  return eom_apk_metadata_apply(g_chroot_dir, path, st);
}

long hook_fstat(int fd, struct linux_stat *buf) {
  if (!buf)
    return fail(14);
  if (eom_fuse_is_device_fd(fd)) {
    linux_stat_t st = {0};
    st.ino = (uint64_t)fd;
    st.mode = S_IFCHR | 0666;
    st.nlink = 1;
    st.rdev = 0xA000E5; /* Linux makedev(10, 229) */
    st.blksize = 4096;
    memcpy(buf, &st, sizeof(st));
    return 0;
  }
  long fuse_stat = eom_fuse_fstat(fd, (linux_stat_t *)buf);
  if (fuse_stat != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_stat);
  int gamepad_stat = eom_gamepad_fstat(fd, (linux_stat_t *)buf);
  if (gamepad_stat != 0)
    return gamepad_stat < 0 ? RET(-1) : 0;
  int serial_fd_stat = eom_serial_fstat(fd, (linux_stat_t *)buf);
  if (serial_fd_stat != 0)
    return serial_fd_stat < 0 ? RET(-1) : 0;
  int usb_stat = eom_usb_fstat(fd, buf);
  if (usb_stat != 0)
    return usb_stat < 0 ? RET(-1) : 0;
  if (fd >= LFS_FD_BASE) {
    if (lfs_fstat(fd, (linux_stat_t *)buf) == 0)
      return 0;
    return fail(9); /* EBADF */
  }
  struct stat st;
  long r = RET(fstat(fd, &st));
  if (elf_debug())
    fprintf(stderr, "[DBG] fstat(%d) size=%lld -> %p\n", fd, (long long)st.st_size, buf);
  if (r < 0)
    return r;
  if (apply_apk_metadata_fd(fd, &st) < 0)
    return RET(-1);
  fill_guest_stat(buf, &st);
  return 0;
}
/* /proc/self/fd/N (also thread-self and the current pid): on Linux this stats
 * the open file itself. Following the materialized symlink instead fails when
 * the target was unlinked or lies outside the guest view, and the sandbox
 * ProcUtil checks every entry of /proc/self/fd. */
static int proc_self_fd_number(const char *path, int *fd_out) {
  if (!path || strncmp(path, "/proc/", 6))
    return 0;
  const char *p = path + 6;
  if (!strncmp(p, "self/fd/", 8))
    p += 8;
  else if (!strncmp(p, "thread-self/fd/", 15))
    p += 15;
  else {
    char *end;
    long pid = strtol(p, &end, 10);
    if (end == p || pid != (long)getpid() || strncmp(end, "/fd/", 4))
      return 0;
    p = end + 4;
  }
  char *end;
  long fd = strtol(p, &end, 10);
  if (end == p || *end || fd < 0 || fd > 0x7fffffff)
    return 0;
  *fd_out = (int)fd;
  return 1;
}

static int stat_open_fd(struct linux_stat *buf, int fd) {
  struct stat st;
  if (fstat(fd, &st))
    return RET(-1);
  if (apply_apk_metadata_fd(fd, &st) < 0)
    return RET(-1);
  fill_guest_stat(buf, &st);
  return 0;
}

long hook_newfstatat(int dirfd, const char *path, struct linux_stat *buf, int flags) {
  if (!buf)
    return fail(14);
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (path && !strcmp(path, "/dev/fuse")) {
    linux_stat_t st = {0};
    st.ino = 229;
    st.mode = S_IFCHR | 0666;
    st.nlink = 1;
    st.rdev = 0xA000E5;
    st.blksize = 4096;
    memcpy(buf, &st, sizeof(st));
    return 0;
  }
  char fuse_path[EOM_PATH_CAP];
  int on_fuse = eom_fuse_resolve_path(dirfd, path, fuse_path, sizeof(fuse_path));
  if (on_fuse == 1) {
    long rc = (flags & LINUX_AT_SYMLINK_NOFOLLOW)
                  ? eom_fuse_lstat_path(fuse_path, (linux_stat_t *)buf)
                  : eom_fuse_stat_path(fuse_path, (linux_stat_t *)buf);
    if (rc < 0)
      return RET(-1);
    return 0;
  }
  if (on_fuse < 0)
    return RET(-1);
  int serial_stat = eom_serial_stat(path, (linux_stat_t *)buf);
  if (serial_stat != 0)
    return serial_stat < 0 ? RET(-1) : 0;
  int gamepad_stat = eom_gamepad_virtual_stat(path, (linux_stat_t *)buf);
  if (gamepad_stat != 0)
    return gamepad_stat < 0 ? RET(-1) : 0;
  int usb_stat = eom_usb_virtual_stat(path, (linux_stat_t *)buf);
  if (usb_stat != 0)
    return usb_stat < 0 ? RET(-1) : 0;
  int stat_fd;
  if (proc_self_fd_number(path, &stat_fd))
    return stat_open_fd(buf, stat_fd);
  if (path && path[0] != '/' && dirfd >= LFS_FD_BASE) {
    char base[EOM_PATH_CAP], full[EOM_PATH_CAP];
    if (!lfs_fd_path(dirfd, base, sizeof(base)) &&
        snprintf(full, sizeof(full), "%s/%s", base, path) < (int)sizeof(full)) {
      if (proc_self_fd_number(full, &stat_fd))
        return stat_open_fd(buf, stat_fd);
      if (lfs_stat(full, (linux_stat_t *)buf) == 0)
        return 0;
    }
  }
  if (path && !strcmp(path, "/dev/null")) {
    struct stat st;
    if (stat("/dev/null", &st))
      return RET(-1);
    fill_guest_stat(buf, &st);
    return 0;
  }
  if (path && (!strcmp(path, "/dev/ptmx") || !strcmp(path, "/dev/pts/ptmx"))) {
    struct stat st;
    if (stat("/dev/ptmx", &st))
      return RET(-1);
    fill_guest_stat(buf, &st);
    return 0;
  }
  if (path && !strncmp(path, "/dev/pts/", 9)) {
    const char *slave = eom_pty_slave_path(path);
    if (slave) {
      struct stat st;
      if (stat(slave, &st))
        return RET(-1);
      fill_guest_stat(buf, &st);
      return 0;
    }
  }
  if (path && dirfd == -100 && (strcmp(path, "/proc") == 0 || strncmp(path, "/proc/", 6) == 0))
    proc_refresh(path);
  if (path && !strcmp(path, "/dev/full") && !(g_chroot_dir && g_chroot_dir[0]) &&
      !(flags & 0x100)) {
    /* stat sintetico de /dev/full (major 1, minor 7) */
    struct linux_stat ls;
    memset(&ls, 0, sizeof(ls));
    ls.st_dev = 0x107;
    ls.st_ino = 7;
    ls.st_mode = (0020000 | 0666); /* S_IFCHR | 0666 */
    ls.st_nlink = 1;
    ls.st_rdev = 0x107;
    ls.st_blksize = 4096;
    eom_stat_copy(buf, &ls,
#if defined(__x86_64__)
                  1
#else
                  0
#endif
    );
    return 0;
  }
  char mapped[EOM_PATH_CAP];
  if (!path)
    return fail(14);
  /* AT_EMPTY_PATH sobre um fd virtual (/proc, /sys): o fstat do Darwin nao
   * conhece estes fds, que vivem na tabela do lfs. */
  if (!path[0] && (flags & LINUX_AT_EMPTY_PATH) && dirfd >= LFS_FD_BASE)
    return RET(lfs_fstat(dirfd, (linux_stat_t *)buf));
  /* Empty paths are fd-relative stats (AT_EMPTY_PATH): the normal path below
   * handles them with fstat; intercepting them here dropped the flag and
   * returned ENOTDIR. */
  if (path[0] && path[0] != '/' && g_proc_root[0]) {
    char hostdir[1024], root_real[1024];
    const char *hd = NULL;
    if (dirfd >= 0 && fcntl(dirfd, F_GETPATH, hostdir) == 0)
      hd = hostdir;
    else if (dirfd == -100 && getcwd(hostdir, sizeof(hostdir)))
      hd = hostdir;
    const char *root = g_proc_root;
    size_t rootlen = strlen(root);
    if (realpath(g_proc_root, root_real)) {
      root = root_real;
      rootlen = strlen(root);
    }
    if (hd && !strncmp(hd, root, rootlen) && (hd[rootlen] == '/' || hd[rootlen] == 0)) {
      char guest[1200];
      snprintf(guest, sizeof(guest), "/proc%s/%s", hd + rootlen, path);
      if (proc_self_fd_number(guest, &stat_fd))
        return stat_open_fd(buf, stat_fd);
      proc_refresh(guest);
      struct stat st;
      long r = RET(fstatat(mac_dirfd(dirfd), path, &st, 0));
      if (r < 0)
        return r;
      fill_guest_stat(buf, &st);
      return 0;
    }
  }
  if (lfs_stat(path, (linux_stat_t *)buf) == 0)
    return 0;
  path =
      map_guest_path_at(dirfd, path, !(flags & LINUX_AT_SYMLINK_NOFOLLOW), mapped, sizeof(mapped));
  if (!path)
    return RET(-1);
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
    fprintf(stderr, "[DBG] fstatat(dir=%d,flags=%x,'%s') r=%ld words:", dirfd, flags, path, r);
    uint64_t *w = (uint64_t *)buf;
    for (int k = 0; k < 4; k++)
      fprintf(stderr, " %llx", (unsigned long long)w[k]);
    fprintf(stderr, "\n");
  }
  if (r < 0)
    return r;
  if (eom_apk_metadata_apply(g_chroot_dir, path, &st) < 0)
    return RET(-1);
  fill_guest_stat(buf, &st);
  if (elf_debug()) {
    fprintf(stderr, "[DBG] filled st_size=%ld words:", ((struct linux_stat *)buf)->st_size);
    uint64_t *w = (uint64_t *)buf;
    for (int k = 0; k < 16; k++)
      fprintf(stderr, " %llx", (unsigned long long)w[k]);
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

long hook_statx(int dirfd, const char *path, int flags, unsigned int mask, void *buf) {
  (void)mask;
  if (!buf)
    return fail(14); /* EFAULT: the kernel rejects a null statx buffer */
  /* hook_newfstatat writes the native stat layout, which is larger than
   * struct linux_stat on x86-64; size the buffer for either layout. */
  union { struct linux_stat ls; eom_stat_x86_64 native; } raw;
  long r = hook_newfstatat(dirfd, path, &raw.ls, flags);
  if (r < 0)
    return r;
  struct linux_stat ls;
  eom_stat_from_native(&ls, &raw,
#if defined(__x86_64__)
                       1
#else
                       0
#endif
  );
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
  long fuse_rc = eom_fuse_getdents(fd, buf, count);
  if (fuse_rc != EOM_FUSE_NOT_HANDLED)
    return RET(fuse_rc);
  long r = impl_getdents64(fd, buf, count);
  return r;
}

/* DIR* persistente por fd: o getdents64 do Linux é iterativo e a posição
 * tem de avançar entre chamadas (fdopendir() faz rewind se aberto de novo). */
long impl_getdents64(int fd, void *buf, size_t count) {
  if (fd >= LFS_FD_BASE) {
    if (count > LONG_MAX)
      return fail(22);
    return RET(lfs_getdents(fd, buf, (long)count));
  }
  if (fd < 0 || fd >= MAX_DIRFDS)
    return fail(9); /* EBADF */
  DIR *dir = g_dirs[fd];
  if (!dir) {
    int dupfd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (dupfd == -1) return RET(dupfd);
    dir = fdopendir(dupfd);
    if (!dir) {
      int e = errno;
      close(dupfd);
      return -to_linux_errno(e);
    }
    g_dirs[fd] = dir;
    g_serial_dir_pos[fd] = 0;
  }

  size_t used = 0;
  char *out = (char *)buf;
  struct dirent *de;
  for (;;) {
    /* readdir consumes the entry even when it does not fit; remember the
     * position so a full buffer never loses entries. */
    long pos = telldir(dir);
    de = readdir(dir);
    if (!de) {
      char host_path[EOM_PATH_CAP], guest_path[EOM_PATH_CAP];
      if (fcntl(fd, F_GETPATH, host_path) == 0 &&
          !eom_path_reverse(g_chroot_dir, g_proc_root, host_path, guest_path, sizeof(guest_path)) &&
          !strcmp(guest_path, "/dev")) {
        while (g_serial_dir_pos[fd] < EOM_SERIAL_DEVICE_MAX) {
          char name[32], serial_path[EOM_PATH_CAP];
          int available = eom_serial_device_name(g_serial_dir_pos[fd], name, sizeof(name));
          if (available < 0)
            return used ? (long)used : -to_linux_errno(errno);
          if (!available)
            break;
          struct stat existing;
          if (fstatat(fd, name, &existing, AT_SYMLINK_NOFOLLOW) == 0) {
            g_serial_dir_pos[fd]++;
            continue;
          }
          if (errno != ENOENT)
            return used ? (long)used : -to_linux_errno(errno);
          size_t namelen = strlen(name);
          size_t reclen = (offsetof(struct linux_dirent64, d_name) + namelen + 1 + 7) & ~7UL;
          if (used + reclen > count) {
            if (!used)
              return fail(22); /* EINVAL: buffer cannot hold one directory entry */
            break;
          }
          struct linux_dirent64 *ld = (struct linux_dirent64 *)(out + used);
          unsigned major = 0, minor = 0;
          snprintf(serial_path, sizeof(serial_path), "/dev/%s", name);
          if (!eom_serial_guest_index(serial_path, &major, &minor))
            return used ? (long)used : fail(22);
          ld->d_ino = ((uint64_t)major << 32) | minor;
          ld->d_off = ++g_dir_off;
          ld->d_reclen = (unsigned short)reclen;
          ld->d_type = 2; /* Linux DT_CHR */
          memcpy(ld->d_name, name, namelen + 1);
          used += reclen;
          g_serial_dir_pos[fd]++;
        }
      }
      break;
    }
    size_t namelen = strlen(de->d_name);
    size_t reclen = (offsetof(struct linux_dirent64, d_name) + namelen + 1 + 7) & ~7UL;
    if (used + reclen > count) {
      if (pos >= 0)
        seekdir(dir, pos);
      if (!used)
        return fail(22); /* EINVAL: buffer cannot hold one directory entry */
      break;
    }
    struct linux_dirent64 *ld = (struct linux_dirent64 *)(out + used);
    ld->d_ino = de->d_ino;
    ld->d_off = ++g_dir_off;
    ld->d_reclen = (unsigned short)reclen;
    ld->d_type = de->d_type;
    memcpy(ld->d_name, de->d_name, namelen + 1);
    if (elf_debug())
      fprintf(stderr, "[DBG] dent '%s' type=%d off=%lld reclen=%u used=%zu/%zu\n", de->d_name,
              de->d_type, (long long)ld->d_off, ld->d_reclen, used, count);
    used += reclen;
  }
  return (long)used;
}

/* ============================================================
 *  Memory / misc
 * ============================================================ */
static int elf_debug(void) {
  static int v = -1;
  if (v < 0)
    v = getenv("ELFONMAC_DEBUG") != NULL;
  return v;
}

/* Destructive VM operations may touch only registered guest memory. */
long hook_munmap_g(void *addr, size_t len) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
#ifdef __aarch64__
  /* Diagnostic: is a live guest thread's stack being unmapped? The stack
   * table holds clone() stack tops, which sit just past the usable area. */
  if (getenv("ELFONMAC_DEBUG") && len) {
    pthread_mutex_lock(&g_stack_use_lock);
    for (size_t i = 0; i < 64; ++i) {
      uintptr_t top = g_stack_use[i].stack;
      if (!top || top <= (uintptr_t)addr || top > (uintptr_t)addr + len)
        continue;
      uintptr_t lr = (uintptr_t)guest_lr(), off = 0;
      const char *mn = lr ? eom_module_name(lr - 4, &off) : NULL;
      fprintf(stderr,
              "[MUNMAP-LIVE] pid=%d by_tid=%d victim_stack_top=%#lx uses=%d "
              "range=[%#lx,%#lx) from=%s+%#llx\n",
              (int)getpid(), g_guest_tid, (unsigned long)top, g_stack_use[i].count,
              (unsigned long)(uintptr_t)addr, (unsigned long)((uintptr_t)addr + len),
              mn ? mn : "?", (unsigned long long)off);
    }
    pthread_mutex_unlock(&g_stack_use_lock);
  }
  /* musl __unmapself unmaps the stack and immediately executes SYS_exit.
   * Move the trampoline marker to a per-thread landing stack before
   * dropping the mapping, so the next svc can stage its save frame. */
  uint64_t *frame = g_in_guest_thread ? eom_cur_frame() : NULL;
  if (frame && frame[480 / 8] - (uintptr_t)addr < len) {
    static __thread _Alignas(16) uint8_t landing[16384];
    uint8_t *marker = landing + sizeof(landing) - 16;
    memcpy(marker, (void *)(uintptr_t)frame[480 / 8], 16);
    long rc = RET(eom_vm_unmap_guest(addr, len, g_guest_page_size));
    if (!rc) {
      frame[480 / 8] = (uintptr_t)marker;
      if ((uintptr_t)g_clear_child_tid - (uintptr_t)addr < len)
        g_clear_child_tid = NULL;
    }
    return rc;
  }
#endif
  return RET(eom_vm_unmap_guest(addr, len, g_guest_page_size));
}
long hook_mprotect_g(void *addr, size_t len, int prot) {
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  long r = eom_vm_protect(addr, len, prot);
  if (getenv("EOM_DEBUG_MMAP") && (r < 0 || len > (1ULL << 20))) {
    uintptr_t lr = (uintptr_t)guest_lr(), off = 0;
    const char *mn = lr ? eom_module_name(lr - 4, &off) : NULL;
    fprintf(stderr, "[MPROT] addr=%p len=%#zx prot=%d -> %ld errno=%d from=%s+%#llx\n", addr, len,
            prot, r, r < 0 ? errno : 0, mn ? mn : "?", (unsigned long long)off);
  }
  return RET(r);
}

/* EOM_HEAP_GUARD: keep the page just past the break inaccessible, like the
 * real kernel, so the first out-of-bounds write faults instead of silently
 * corrupting the heap. */
static uintptr_t g_heap_guard_at;
static int heap_guard_on(void) {
  static int v = -1;
  if (v < 0)
    v = getenv("EOM_HEAP_GUARD") != NULL;
  return v;
}
static void heap_guard_move(uintptr_t brk) {
  if (!heap_guard_on() || !guest_heap_base || !guest_heap_size)
    return;
  size_t pg = (size_t)sysconf(_SC_PAGESIZE);
  uintptr_t end = (uintptr_t)guest_heap_base + guest_heap_size;
  uintptr_t guard = (brk + pg - 1) & ~(uintptr_t)(pg - 1);
  if (guard >= end)
    guard = end - pg;
  if (guard == g_heap_guard_at)
    return;
  if (g_heap_guard_at) {
    if (eom_vm_protect((void *)g_heap_guard_at, pg, PROT_READ | PROT_WRITE))
      return;
    g_heap_guard_at = 0;
  }
  if (eom_vm_protect((void *)guard, pg, PROT_NONE) == 0)
    g_heap_guard_at = guard;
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
    heap_guard_move(p); /* before touching the pages */
  memset(guest_brk_cur, 0, p > (uintptr_t)guest_brk_cur ? p - (uintptr_t)guest_brk_cur : 0);
  guest_brk_cur = (void *)p;
  heap_guard_move(p);
  return guest_brk_cur;
}

#define EOM_GUEST_MAP_MAX 2048
static struct {
  uintptr_t start, end;
} eom_guest_maps[EOM_GUEST_MAP_MAX];
static size_t eom_guest_map_count;
static pthread_mutex_t eom_guest_maps_lock = PTHREAD_MUTEX_INITIALIZER;

/* munmap is currently a no-op, so every successful guest mmap remains
 * guest-owned until this loader process exits. Merge overlapping intervals
 * to keep the registry bounded. */
static void eom_record_guest_map(void *addr, size_t len) {
  uintptr_t start = (uintptr_t)addr;
  if (addr == MAP_FAILED || !len || start > UINTPTR_MAX - len)
    return;
  uintptr_t end = start + len;
  /* mmap reserves whole host pages. Record what it actually owns: the guest
   * loader later MAP_FIXEDs the data segment over the tail of the image it
   * mapped first, and an unrounded range made that look like host memory. */
  uintptr_t host_page = (uintptr_t)sysconf(_SC_PAGESIZE);
  if (host_page > 1 && !(host_page & (host_page - 1)) &&
      end <= UINTPTR_MAX - (host_page - 1))
    end = (end + host_page - 1) & ~(host_page - 1);
  pthread_mutex_lock(&eom_guest_maps_lock);
  for (size_t i = 0; i < eom_guest_map_count;) {
    if (end < eom_guest_maps[i].start || start > eom_guest_maps[i].end) {
      i++;
      continue;
    }
    if (eom_guest_maps[i].start < start)
      start = eom_guest_maps[i].start;
    if (eom_guest_maps[i].end > end)
      end = eom_guest_maps[i].end;
    eom_guest_maps[i] = eom_guest_maps[--eom_guest_map_count];
  }
  if (eom_guest_map_count < EOM_GUEST_MAP_MAX) {
    eom_guest_maps[eom_guest_map_count].start = start;
    eom_guest_maps[eom_guest_map_count].end = end;
    eom_guest_map_count++;
  }
  pthread_mutex_unlock(&eom_guest_maps_lock);
}

static int eom_range_is_guest_owned(uintptr_t start, uintptr_t end) {
  uintptr_t heap = (uintptr_t)guest_heap_base;
  if (guest_heap_base && heap <= UINTPTR_MAX - guest_heap_size && start >= heap &&
      end <= heap + guest_heap_size)
    return 1;
  int owned = 0;
  pthread_mutex_lock(&eom_guest_maps_lock);
  for (size_t i = 0; i < eom_guest_map_count; i++) {
    if (start >= eom_guest_maps[i].start && end <= eom_guest_maps[i].end) {
      owned = 1;
      break;
    }
  }
  pthread_mutex_unlock(&eom_guest_maps_lock);
  if (owned)
    return 1;
  /* Being inside an ELF module is not enough: MAP_FIXED there could overwrite
   * the main executable or interpreter. Only mmap-returned reservations and
   * the guest heap are safe replacement targets. */
  return 0;
}

/* MAP_FIXED replaces mappings in the host address space. Permit replacement
 * only inside ranges owned by the guest loader; otherwise a guest address can
 * unmap host libraries, stacks, or runtime state. */
static int eom_fixed_overlaps_host(void *addr, size_t len) {
  uintptr_t start = (uintptr_t)addr;
  if (!len || start > UINTPTR_MAX - len)
    return 1;
  uintptr_t end = start + len;
  mach_vm_address_t cur = start;
  while (cur < end) {
    mach_vm_address_t region = cur;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_port_t object = MACH_PORT_NULL;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    kern_return_t kr = mach_vm_region(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&info, &count, &object);
    if (object != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), object);
    if (kr != KERN_SUCCESS || region >= end)
      return 0; /* no mapped host range remains */
    if (region > cur) {
      cur = region < end ? region : end;
      continue;
    }
    if (!size || region > UINTPTR_MAX - size)
      return 1;
    uintptr_t next = region + size;
    if (next <= cur)
      return 1;
    if (next > end)
      next = end;
    if (!eom_range_is_guest_owned((uintptr_t)cur, next))
      return 1;
    cur = next;
  }
  return 0;
}

/* ELF PT_LOAD may end mid-page while the file continues with section data.
 * Linux loaders zero the remainder of that page for the segment's BSS; a
 * plain Darwin file mmap exposes those following file bytes instead. */
static void eom_zero_elf_segment_tails(int fd, void *addr, size_t len, int prot, int flags,
                                       off_t off) {
  uint64_t ps = g_guest_page_size;
  /* A MAP_FIXED address identifies a virtual segment, but the file offset
   * alone cannot distinguish PT_LOAD segments that share the same page.
   * ELF loaders zero their own segment tails with the correct load bias. */
  if (fd < 0 || !addr || !len || !(prot & PROT_WRITE) || !(flags & 0x02) ||
      (flags & (0x10 | 0x20)) ||
      ps < 4096 || (ps & (ps - 1)) || off < 0)
    return;
  Elf64_Ehdr eh;
  if (pread(fd, &eh, sizeof(eh), 0) != sizeof(eh) || memcmp(eh.e_ident, ELFMAG, SELFMAG) ||
      eh.e_phentsize != sizeof(Elf64_Phdr) || !eh.e_phnum || eh.e_phnum > 256)
    return;
  uint64_t page_mask = ps - 1;
  for (uint16_t i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    if (pread(fd, &ph, sizeof(ph), (off_t)eh.e_phoff + (off_t)i * sizeof(ph)) != sizeof(ph))
      return;
    if (ph.p_type != PT_LOAD || !ph.p_filesz || (ph.p_offset & ~page_mask) != (uint64_t)off)
      continue;
    uint64_t va_page = ph.p_vaddr & ~page_mask;
    uint64_t file_page = ph.p_offset & ~page_mask;
    if ((ph.p_vaddr - va_page) != (ph.p_offset - file_page))
      continue;
    uint64_t tail_start = (ph.p_vaddr - va_page) + ph.p_filesz;
    if (tail_start > UINT64_MAX - page_mask)
      continue;
    uint64_t tail_end = (tail_start + page_mask) & ~page_mask;
    if (tail_end <= tail_start || tail_end > len)
      continue;
    uint64_t seg_end = ph.p_vaddr + ph.p_filesz;
    int shared_tail = 0;
    for (uint16_t j = 0; j < eh.e_phnum; j++) {
      if (j == i)
        continue;
      Elf64_Phdr other;
      if (pread(fd, &other, sizeof(other), (off_t)eh.e_phoff + (off_t)j * sizeof(other)) !=
          sizeof(other))
        return;
      if (other.p_type == PT_LOAD && other.p_filesz && other.p_vaddr < va_page + tail_end &&
          other.p_vaddr + other.p_filesz > seg_end) {
        shared_tail = 1;
        break;
      }
    }
    if (shared_tail)
      continue;
    memset((uint8_t *)addr + tail_start, 0, (size_t)(tail_end - tail_start));
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr, "[MMAP] zero ELF PT_LOAD tail @%p +%#llx..%#llx\n", addr,
              (unsigned long long)tail_start, (unsigned long long)tail_end);
  }
}

/* MAP_FIXED de uma pagina convidada de 4 KiB dentro de uma pagina de 16 KiB
 * do host: a base pedida nao pode ser alinhada a pagina do host. Mapeia a
 * pagina inteira de forma anonima, preserva os bytes e as protecoes fora do
 * intervalo pedido e copia o intervalo do ficheiro. */
static void *eom_mmap_fixed_unaligned(void *addr, size_t len, int prot, int fd, off_t off,
                                     size_t hpage) {
  uintptr_t a = (uintptr_t)addr;
  uintptr_t base = a & ~(uintptr_t)(hpage - 1);
  if (a + len < a)
    return (void *)(long)-22;
  uintptr_t end = (a + len + hpage - 1) & ~(uintptr_t)(hpage - 1);
  size_t total = end - base;
  if (getenv("EOM_DEBUG_MMAP"))
    fprintf(stderr, "[MMAP-FIXU] enter a=%#lx len=%#zx prot=%d fd=%d off=%#llx base=%#lx end=%#lx\n",
            (unsigned long)a, len, prot, fd, (unsigned long long)off, (unsigned long)base,
            (unsigned long)end);
  /* Capture neighbours at 4 KiB granularity: that is the Linux guest page
   * and the granularity of the protection requests, regardless of what
   * AT_PAGESZ advertises. */
  const size_t gp = hpage > 4096 ? 4096 : hpage;
  const size_t nslots = total / gp;
  unsigned char *save = calloc(1, total);
  unsigned char *have = calloc(1, total);
  int *nprot = malloc(nslots * sizeof(*nprot));
  if (!save || !have || !nprot) {
    free(save);
    free(have);
    free(nprot);
    return (void *)(long)-12;
  }
  for (size_t k = 0; k < nslots; k++) {
    uintptr_t q = base + k * gp;
    nprot[k] = -1;
    if (q + gp > a && q < a + len)
      continue; /* overlaps the request: prot applies, do not restore */
    uintptr_t rlo = 0, rhi = 0;
    int rprot = 0, rsh = 0, ran = 0;
    if (eom_vm_query_try((void *)q, &rlo, &rhi, &rprot, &rsh, &ran))
      nprot[k] = rprot;
  }
  for (size_t k = 0; k < nslots; k++) {
    uintptr_t q = base + k * gp;
    if (q + gp > a && q < a + len)
      continue; /* overlaps the request: prot applies, no contents to keep */
    /* Capture per 4 KiB slot: one host page can be split into several Mach
     * regions with different protections (ELF text RX beside a BRK RW
     * range), and only slots that are fully readable hold contents worth
     * preserving across the anonymous remap below. */
    mach_vm_address_t reg = q;
    mach_vm_size_t sz = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(mach_task_self(), &reg, &sz, VM_REGION_BASIC_INFO_64,
                                      (vm_region_info_t)&info, &cnt, &obj);
    if (obj != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), obj);
    if (kr != KERN_SUCCESS || reg > q || reg + sz < q + gp)
      continue;
    if (!(info.protection & VM_PROT_READ))
      continue;
    mach_vm_size_t got = 0;
    if (mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)q, gp,
                               (mach_vm_address_t)(save + k * gp), &got) != KERN_SUCCESS ||
        got != gp)
      continue;
    have[k] = 1;
    if (getenv("EOM_DEBUG_MMAP") && q < base + 0x4000)
      fprintf(stderr, "[MMAP-FIXU] cap k=%zu q=%#lx prot=%x\n", k, (unsigned long)q,
              (unsigned)info.protection);
  }
  void *r = eom_vm_map((void *)base, total, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0, 0);
  if (r == MAP_FAILED) {
    int saved = errno;
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr, "[MMAP-FIXU] base=%#lx total=%#zx a=%#lx len=%#zx map failed errno=%d\n",
              (unsigned long)base, total, (unsigned long)a, len, saved);
    free(save);
    free(have);
    free(nprot);
    return (void *)(long)-to_linux_errno(saved);
  }
  for (size_t k = 0; k < nslots; k++)
    if (have[k])
      memcpy((void *)(base + k * gp), save + k * gp, gp);
  if (getenv("EOM_DEBUG_MMAP")) {
    unsigned char *e = (unsigned char *)(base + 0x1210);
    fprintf(stderr, "[MMAP-FIXU] after-restore entry=%02x %02x %02x %02x have0=%d have1=%d\n", e[0],
            e[1], e[2], e[3], have[0], have[1]);
  }
  memset((void *)a, 0, len);
  size_t done = 0;
  while (fd >= 0 && done < len) {
    ssize_t n = pread(fd, (char *)a + done, len - done, off + (off_t)done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      break;
    done += (size_t)n;
  }
  if (getenv("EOM_DEBUG_MMAP")) {
    unsigned char *b = (unsigned char *)a;
    fprintf(stderr,
            "[MMAP-FIXU] post a=%#lx len=%#zx fd=%d off=%#llx done=%#zx errno=%d"
            " first=%02x %02x %02x %02x",
            (unsigned long)a, len, fd, (unsigned long long)off, done, errno, b[0], b[1], b[2], b[3]);
    if (len > 0x220)
      fprintf(stderr, " mid210=%02x %02x %02x %02x", b[0x210], b[0x211], b[0x212], b[0x213]);
    fprintf(stderr, "\n");
  }
  free(save);
  free(have);
  if (eom_vm_protect((void *)base, total, prot)) {
    int saved = errno;
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr, "[MMAP-FIXU] base=%#lx total=%#zx a=%#lx len=%#zx protect=%d failed errno=%d\n",
              (unsigned long)base, total, (unsigned long)a, len, prot, saved);
    free(nprot);
    return (void *)(long)-to_linux_errno(saved);
  }
  /* eom_vm_protect() applied prot to whole host pages, taking the
   * neighbouring sub-mappings with it. Put their protections back; the
   * union rule in eom_vm_protect keeps the host page accessible. */
  for (size_t k = 0; k < nslots; k++) {
    if (nprot[k] < 0)
      continue;
    uintptr_t q = base + k * gp;
    int rr = eom_vm_protect((void *)q, gp, nprot[k]);
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr, "[MMAP-FIXU] restore %#lx prot=%d -> %d errno=%d\n", (unsigned long)q,
              nprot[k], rr, rr ? errno : 0);
  }
  free(nprot);
  return addr;
}

static int io_uring_is_ring(int fd);
static void *io_uring_mmap(int fd, void *addr, size_t len, int prot, off_t off);
static void io_uring_close(int fd);
void *hook_mmap2(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  frame_check("mmap2");
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  if (getenv("EOM_DEBUG_MMAP"))
    fprintf(stderr, "[MMAP] call addr=%p len=%#zx prot=%x flags=%x fd=%d off=%#llx\n", addr, len,
            prot, flags, fd, (unsigned long long)off);
  int noreplace = !!(flags & 0x100000);
  if (fd >= 0 && fd == eom_session_fd())
    return (void *)(long)-9;
  /* Address-space reservations can be huge (Chromium reserves a 32 GiB
   * PROT_NONE pool); the per-allocation limits live in eom_vm_map. */
  if (!len || off < 0 || (uint64_t)off > INT64_MAX - len || len > (1ULL << 46))
    return (void *)(long)-22;
  if ((flags & 3) != 1 && (flags & 3) != 2)
    return (void *)(long)-22;
  int mf = 0;
  if (flags & 0x01)
    mf |= MAP_SHARED;
  if (flags & 0x02)
    mf |= MAP_PRIVATE;
  int fixed = (flags & 0x10) != 0;
  if (fixed)
    mf |= MAP_FIXED;
  /* MAP_ANONYMOUS do Linux e 0x20; no Darwin 0x20 e MAP_RENAME e o
   * anonimo e MAP_ANON (0x1000). MAP_DENYWRITE(0x800) e
   * MAP_EXECUTABLE(0x1000) do Linux colidem com MAP_JIT/MAP_ANON do
   * Darwin: so traduzimos o que tem significado equivalente. */
  int linux_anon = (flags & 0x20) != 0;
  if (linux_anon)
    mf |= MAP_ANON;
  if (!(mf & (MAP_SHARED | MAP_PRIVATE)))
    mf |= MAP_PRIVATE;

  /* O convidado pagina em 4 KiB, o host Darwin em 16 KiB (Apple Silicon).
   * Um mapeamento de ficheiro cujo offset nao e multiplo da pagina do host
   * nao pode ser passado diretamente ao mmap do Darwin (EINVAL). Mapeia a
   * partir do offset alinhado e devolve o ponteiro deslocado. */
  if (fd >= 0 && !linux_anon) {
    long hpage = sysconf(_SC_PAGESIZE);
    if (hpage > 1 && (off & (hpage - 1))) {
      off_t aoff = off & ~(off_t)(hpage - 1);
      size_t delta = (size_t)(off - aoff);
      if (len > SIZE_MAX - delta)
        return (void *)(long)-22;
      void *aaddr = addr ? (void *)((uintptr_t)addr - delta) : NULL;
      if (fixed && aaddr && ((uintptr_t)aaddr & (hpage - 1)))
        return eom_mmap_fixed_unaligned(addr, len, prot, fd, off, (size_t)hpage);
      void *r = hook_mmap2(aaddr, len + delta, prot, flags, fd, aoff);
      long rv = (long)r;
      if (rv < 0 && rv >= -4095)
        return r;
      return (char *)r + delta;
    }
    /* Fixed address inside a host page but not at its start, or a mapping
     * shorter than a host page: the host mmap/mprotect would cover whole
     * pages and clobber the neighbouring guest mappings. */
    if (hpage > 1 && fixed && addr &&
        (((uintptr_t)addr & (hpage - 1)) || len < (size_t)hpage))
      return eom_mmap_fixed_unaligned(addr, len, prot, fd, off, (size_t)hpage);
  }

  /* Linux trata o endereco sugerido como dica: usa-o quando possivel e
   * recorre a outro quando ocupado. Honorar o hint importa para convidados
   * que reservam faixas fixas de pilha/VA (FEX reserva a stack perto do topo
   * de 47 bits e depois mapeia o ELF x86 no espaco restante). */
  if (fd >= 0 && io_uring_is_ring(fd))
    return io_uring_mmap(fd, addr, len, prot, off);

  /* The brk image cannot be replaced by guest MAP_FIXED. A legitimate
   * anonymous guard request may only change permissions inside that image. */
  if (fixed && !noreplace && linux_anon && prot == PROT_NONE && addr && guest_heap_base &&
      (uintptr_t)addr >= (uintptr_t)guest_heap_base &&
      (uintptr_t)addr - (uintptr_t)guest_heap_base < guest_heap_size &&
      len <= guest_heap_size - ((uintptr_t)addr - (uintptr_t)guest_heap_base)) {
    return eom_vm_protect(addr, len, PROT_NONE) == 0 ? addr : (void *)(long)-to_linux_errno(errno);
  }
  if (fixed && !noreplace && linux_anon && addr) {
    long hpage = sysconf(_SC_PAGESIZE);
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr, "[MMAP] anon-fixed addr=%p len=%#zx hpage=%ld\n", addr, len, hpage);
    if (hpage > 1 && (((uintptr_t)addr & (hpage - 1)) || len < (size_t)hpage))
      return eom_mmap_fixed_unaligned(addr, len, prot, -1, 0, (size_t)hpage);
  }
  if (fixed && addr && eom_fixed_overlaps_host(addr, len)) {
    if (getenv("EOM_DEBUG_MMAP"))
      fprintf(stderr,
              "[MMAP] reject MAP_FIXED outside guest-owned range "
              "addr=%p len=%#zx\n",
              addr, len);
    return (void *)(long)-12; /* -ENOMEM: protect host address space */
  }

  /* macOS (arm64) recusa mapear ficheiros ELF do convidado como
   * executaveis: nao tem assinatura de codigo Mach-O. Mapeamos anonimo
   * RW, copiamos o conteudo e mudamos a protecao (permitido com a
   * entitlement allow-unsigned-executable-memory). O codigo resultante
   * e depois patcheado pelo JIT. */
  if ((prot & PROT_EXEC) && fd >= 0 && !(mf & MAP_ANON)) {
    /* Non-ELF shared mappings (JIT arenas such as liborc's) must stay
     * coherent with the writer alias of the same file: the copy below is a
     * snapshot taken before the code is written. macOS refuses a direct
     * PROT_EXEC file mapping for non-Mach-O files, but RW + mprotect works
     * and keeps the shared page cache. */
    unsigned char magic[4] = {0};
    ssize_t mn = pread(fd, magic, sizeof(magic), off);
    int file_is_elf = mn == (ssize_t)sizeof(magic) && !memcmp(magic, ELFMAG, SELFMAG);
    if (!file_is_elf && (mf & MAP_SHARED)) {
      void *r = eom_vm_map(addr, len, PROT_READ | PROT_WRITE, mf, fd, off, noreplace);
      if (r == MAP_FAILED)
        return (void *)(long)-to_linux_errno(errno);
      if (eom_vm_protect(r, len, prot)) {
        int saved = errno;
        eom_vm_unmap(r, len);
        return (void *)(long)-to_linux_errno(saved);
      }
      eom_record_guest_map(r, len);
      {
        char mpath[1024];
        if (fcntl(fd, F_GETPATH, mpath) < 0)
          snprintf(mpath, sizeof(mpath), "jit@%p", r);
        const char *nm = strrchr(mpath, '/');
        eom_add_module((uintptr_t)r, len, nm ? nm + 1 : mpath);
      }
      if (elf_debug() || getenv("EOM_DEBUG_MMAP"))
        fprintf(stderr, "[MMAP] jit-shared fd=%d addr=%p len=%#zx off=%#llx prot=%x -> %p\n", fd,
                addr, len, (unsigned long long)off, prot, r);
      return r;
    }
    int af = (mf & ~MAP_SHARED) | MAP_PRIVATE | MAP_ANON;
    void *r;
#if defined(__aarch64__) || defined(__arm64__)
    if (!fixed && !noreplace && len >= 64ULL * 1024 * 1024)
      r = eom_vm_map_code_image(len);
    else
#endif
      r = eom_vm_map(addr, len, PROT_READ | PROT_WRITE, af, -1, 0, noreplace);
    if (r != MAP_FAILED) {
      /* Diagnostics: watch this mapping for concurrent VM operations
       * (armed before the copy, so a remap during it is caught). */
      if (getenv("EOM_TRACE_LIBJXL") && !strcmp(getenv("EOM_TRACE_LIBJXL"), "1")) {
        extern uintptr_t eom_trace_lo, eom_trace_hi;
        char tp[1024];
        if (fcntl(fd, F_GETPATH, tp) == 0 && strstr(tp, "libjxl.so.")) {
          eom_trace_lo = (uintptr_t)r;
          eom_trace_hi = (uintptr_t)r + len;
        }
      }
      /* Loop: a single pread may return short (signal/EOF tail), which
       * would silently zero the tail of large segments (mode tables,
       * list sentinels in .data/.rodata). */
      int copy_trace = getenv("EOM_TRACE_COPY") && !strcmp(getenv("EOM_TRACE_COPY"), "1");
      int copy_reports = 0;
      size_t done = 0;
      while (done < len) {
        ssize_t n = pread(fd, (uint8_t *)r + done, len - done, off + done);
        if (n < 0 && errno == EINTR)
          continue;
        if (n < 0) {
          int saved = errno;
          eom_vm_unmap(r, len);
          return (void *)(long)-to_linux_errno(saved);
        }
        if (!n)
          break;
        if (copy_trace && off == 0x70000 && done <= 0x9e0 && done + (size_t)n > 0x9e0 + 16 &&
            copy_reports < 8) {
          /* libjxl RX page: the suspect word at +0x9e0 must equal an
           * independent read of the same file range right after this write. */
          uint8_t fresh[16], now[16];
          ssize_t fn = pread(fd, fresh, sizeof(fresh), 0x709e0);
          memcpy(now, (uint8_t *)r + 0x9e0, sizeof(now));
          fprintf(stderr, "[COPY] +%#zx chunk=%zd at 0x9e0: mapped=%02x%02x%02x%02x fresh=%02x%02x%02x%02x %s\n",
                  done, n, now[0], now[1], now[2], now[3], fresh[0], fresh[1], fresh[2],
                  fresh[3], fn == (ssize_t)sizeof(fresh) && !memcmp(now, fresh, sizeof(now)) ? "MATCH" : "MISMATCH");
          copy_reports++;
        }
        done += (size_t)n;
      }
      if (done < len && elf_debug()) {
        char sp[1024] = "?";
        fcntl(fd, F_GETPATH, sp, sizeof(sp));
        fprintf(stderr,
                "[MMAP] short pread %s fd=%d off=%#llx len=%#zx done=%#zx prot=%x\n",
                sp, fd, (unsigned long long)off, len, done, prot);
      }
      eom_record_guest_map(r, len);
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
            if (pread(fd, &ish, sizeof(ish), ieh.e_shoff + (off_t)i * sizeof(ish)) != sizeof(ish))
              break;
            if (ish.sh_flags & SHF_EXECINSTR)
              arch_add_exec_range(ish.sh_addr, ish.sh_size);
          }
        }
        uint64_t page_mask = g_guest_page_size - 1;
        Elf64_Phdr iph;
        for (int i = 0; i < ieh.e_phnum; i++) {
          if (pread(fd, &iph, sizeof(iph), ieh.e_phoff + (off_t)i * sizeof(iph)) != sizeof(iph))
            break;
          if (iph.p_type != PT_LOAD || !(iph.p_flags & PF_X))
            continue;
          if ((iph.p_offset & ~page_mask) == (uint64_t)off) {
            uint64_t segment_start = iph.p_vaddr & ~page_mask;
#if defined(__x86_64__)
            /* Per-image ISA lists: this library has its own %fs: sites. */
            char modpath[4096];
            if (fcntl(fd, F_GETPATH, modpath) == 0) {
              arch_reset_isa_lists();
              eom_auto_instruction_lists(modpath, segment_start, segment_start + len, 0);
            }
#endif
            int stage_dbg = 0;
#if defined(__aarch64__) || defined(__arm64__)
            if (getenv("EOM_TRACE_COPY") && !strcmp(getenv("EOM_TRACE_COPY"), "1") &&
                off == 0x70000) {
              char gp[1024];
              if (fcntl(fd, F_GETPATH, gp) == 0 && strstr(gp, "libjxl.so.")) {
                uint32_t w;
                memcpy(&w, (char *)r + 0x9e0, 4);
                fprintf(stderr, "[STAGE] before patch @0x9e0=%08x\n", w);
                stage_dbg = 1;
              }
            }
            arch_patch_module_sections(r, segment_start, len);
            if (stage_dbg) {
              uint32_t w;
              memcpy(&w, (char *)r + 0x9e0, 4);
              fprintf(stderr, "[STAGE] after patch @0x9e0=%08x\n", w);
            }
#else
            arch_patch_module(r, segment_start, len, ieh.e_type == ET_DYN);
#endif
            /* Sandbox the x18 rewrite to libraries too: Darwin restores the
             * platform x18 on exception returns and libraries mapped by the
             * guest's ld.so never pass through the main load path. */
#if defined(__aarch64__) || defined(__arm64__)
            if (getenv("EOM_X18_REWRITE_LIBS") && !strcmp(getenv("EOM_X18_REWRITE_LIBS"), "1")) {
              int patched =
                  eom_x18_rewrite_mapping(fd, &ieh, r, (uint64_t)off, len, segment_start);
              if (getenv("EOM_X18_REWRITE_DEBUG")) {
                char rp[1024] = "?";
                fcntl(fd, F_GETPATH, rp, sizeof(rp));
                fprintf(stderr, "[X18-MAP] %s off=%#llx len=%#zx vaddr=%#llx patched=%d\n",
                        rp, (unsigned long long)off, len, (unsigned long long)segment_start,
                        patched);
              }
            }
#endif
            if (stage_dbg) {
              uint32_t w;
              memcpy(&w, (char *)r + 0x9e0, 4);
              fprintf(stderr, "[STAGE] after rewrite @0x9e0=%08x\n", w);
            }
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
      /* Debug-only write guard (EOM_GUARD_LIBJXL=1): the libjxl RX page at
       * vaddr 0x80aac is later observed as zeros. Drop write permission on
       * its first page so the first writer faults and the crash handler
       * reports its PC and backtrace. */
      if (getenv("EOM_GUARD_LIBJXL") && !strcmp(getenv("EOM_GUARD_LIBJXL"), "1") &&
          off == 0x70000) {
        char gp[1024];
        if (fcntl(fd, F_GETPATH, gp) == 0 && strstr(gp, "libjxl.so.")) {
          /* Compare the mapped bytes with a fresh read of the same range:
           * distinguishes a bad copy from an fd that returned zeros. */
          unsigned char have[16], want[16];
          memcpy(have, (char *)r + 0x9e0, sizeof(have));
          ssize_t got = pread(fd, want, sizeof(want), off + 0x9e0);
          fprintf(stderr,
                  "[GUARD] %s %p @0x9e0 mapped=%02x%02x%02x%02x%02x%02x%02x%02x "
                  "pread=%02x%02x%02x%02x%02x%02x%02x%02x (n=%zd)\n",
                  gp, r, have[0], have[1], have[2], have[3], have[4], have[5], have[6], have[7],
                  want[0], want[1], want[2], want[3], want[4], want[5], want[6], want[7], got);
          if (eom_vm_protect(r, g_guest_page_size, PROT_READ) == 0 && elf_debug())
            fprintf(stderr, "[GUARD] %s %p (vaddr 0x80000) read-only\n", gp, r);
        }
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
        fprintf(stderr, "[MMAP] exec-copy FAIL %s fd=%d addr=%p len=%#zx off=%#llx errno=%d\n", mp,
                fd, addr, len, (unsigned long long)off, errno);
      }
      if (elf_debug() || getenv("EOM_DEBUG_MMAP")) {
        char mp[1024] = "?";
        fcntl(fd, F_GETPATH, mp, sizeof(mp));
        fprintf(stderr,
                "[MMAP] exec-copy %s fd=%d addr=%p len=%#zx off=%#llx prot=%x flags=%x -> %p\n", mp,
                fd, addr, len, (unsigned long long)off, prot, flags, r);
      }
    }
    return r == MAP_FAILED ? (void *)(long)-to_linux_errno(errno) : r;
  }
  /* Reserva de espaco de bibliotecas dinamicas (ld.so: PROT_NONE anon
   * grande): entrega perto da imagem para os branches do JIT alcancarem.
   * O hint do mmap nao e garantido: verificamos a distancia e tentamos
   * varios candidatos. Com hint do convidado nao relocalizamos: V8 exige o
   * CodeRange perto da sua cage e recusa endereco fora da faixa (OOM). */
  if (g_prefer_low_mmap && prot == PROT_NONE && !noreplace && !(mf & MAP_FIXED) &&
      (mf & MAP_ANON) && len >= 0x10000 && jit_region_external && !addr) {
    uintptr_t start = (uintptr_t)jit_region_external + jit_region_external_size + 0x1000000;
    for (int t = 0; t < 24; t++) {
      void *want = (void *)((start + (uintptr_t)t * 0x400000ULL) & ~0xfffffULL);
      void *r = eom_vm_map(want, len, prot, mf & ~MAP_FIXED, -1, 0, 0);
      if (r == MAP_FAILED)
        continue;
      int64_t d = (int64_t)(uintptr_t)r - (int64_t)(uintptr_t)jit_region_external;
      if (d > -0x6000000 && d < 0x6000000) {
        eom_record_guest_map(r, len);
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
  if (r != MAP_FAILED)
    eom_record_guest_map(r, len);
  if (getenv("EOM_DEBUG_MMAP") && r == MAP_FAILED)
    fprintf(stderr, "[MMAP] FAIL addr=%p len=%#zx prot=%x flags=%x fd=%d off=%#llx errno=%d\n",
            addr, len, prot, flags, fd, (unsigned long long)off, errno);
  if (getenv("EOM_DEBUG_MMAP") && fd < 0 && len >= 0x1000000)
    fprintf(stderr, "[MMAP] anon addr=%p len=%#zx prot=%x flags=%x -> %p\n", addr, len, prot,
            flags, r);
  if (getenv("EOM_DEBUG_MMAP") && fd >= 0) {
    char mp[1024] = "?";
    fcntl(fd, F_GETPATH, mp, sizeof(mp));
    fprintf(stderr, "[MMAP] file %s fd=%d addr=%p len=%#zx off=%#llx prot=%x flags=%x -> %p\n", mp,
            fd, addr, len, (unsigned long long)off, prot, flags, r);
  }
  int saved_errno = errno;
  if (r != MAP_FAILED && fd >= 0) {
    eom_zero_elf_segment_tails(fd, r, len, prot, flags, off);
    char mpath[1024];
    if (fcntl(fd, F_GETPATH, mpath) < 0)
      snprintf(mpath, sizeof(mpath), "file@%p", r);
    const char *nm = strrchr(mpath, '/');
    eom_add_module((uintptr_t)r, len, nm ? nm + 1 : mpath);  }
  void *res = r == MAP_FAILED ? (void *)(long)-to_linux_errno(saved_errno) : r;
  if (elf_debug() && len > (1ULL << 30)) {
    uintptr_t lr = (uintptr_t)guest_lr(), off = 0;
    const char *mn = lr ? eom_module_name(lr - 4, &off) : NULL;
    fprintf(stderr, "[DBG] HUGE mmap len=%#zx -> %p lr=%p %s+%#llx\n", len, res, (void *)lr,
            mn ? mn : "?", (unsigned long long)off);
  }
  if (elf_debug())
    fprintf(stderr, "[DBG] mmap(%p,%#zx,prot=%x,flags=%x,fd=%d,off=%#llx) -> %p errno=%d\n", addr,
            len, prot, flags, fd, (unsigned long long)off, res, r == MAP_FAILED ? saved_errno : 0);
  if (elf_debug() && (prot & 4) && len >= (16ULL << 20)) {
    uintptr_t lr = (uintptr_t)guest_lr(), moff = 0;
    const char *mn = lr ? eom_module_name(lr - 4, &moff) : NULL;
    fprintf(stderr, "[DBG] EXEC mmap len=%#zx -> %p lr=%p %s+%#llx\n", len, res, (void *)lr,
            mn ? mn : "?", (unsigned long long)moff);
  }
  return res;
}
long hook_mremap(void *oldaddr, size_t oldsize, size_t newsize, int flags, void *newaddr) {
  (void)newaddr;
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  if (!oldsize || !newsize || flags & ~1 || oldsize > SIZE_MAX - (page - 1) ||
      newsize > SIZE_MAX - (page - 1))
    return fail(22);
  size_t old = (oldsize + page - 1) & ~(page - 1);
  size_t new = (newsize + page - 1) & ~(page - 1);
  if (!eom_vm_can_read(oldaddr, old))
    return fail(14);
  if (new == old)
    return (long)oldaddr;
  if (new < old) {
    long rc = RET(eom_vm_unmap((char *)oldaddr + new, old - new));
    return rc < 0 ? rc : (long)oldaddr;
  }
  /* Do not copy arbitrary guest pointers to host malloc memory. Growing
   * or moving a mapping requires a complete transactional remap. */
  return fail(38);
}
long hook_madvise(void *addr, size_t len, int advice) {
  long result = RET(eom_vm_advise_guest(addr, len, advice, g_guest_page_size));
  if (result < 0 && getenv("EOM_DEBUG_ABORT"))
    fprintf(stderr, "[ABORT] madvise pid=%d addr=%p len=%#zx advice=%d -> %ld\n",
            getpid(), addr, len, advice, result);
  return result;
}
long hook_msync(void *addr, size_t len, int flags) { return RET(eom_vm_sync(addr, len, flags)); }
long hook_mincore(void *addr, size_t len, unsigned char *vec) {
  size_t gp = g_guest_page_size;
  if (gp < 4096 || gp > 65536 || (gp & (gp - 1)) ||
      ((uintptr_t)addr & (gp - 1)) || len > SIZE_MAX - (gp - 1))
    return -22;
  size_t bytes = (len + gp - 1) / gp;
  if (bytes && (!vec || !eom_proc_vm_addr_ok((uintptr_t)vec, bytes, 1)))
    return -14;
  return RET(eom_vm_mincore_guest(addr, len, vec, gp));
}

static int linux_resource(int r) {
  switch (r) {
  case 0:
    return RLIMIT_CPU;
  case 1:
    return RLIMIT_FSIZE;
  case 2:
    return RLIMIT_DATA;
  case 3:
    return RLIMIT_STACK;
  case 4:
    return RLIMIT_CORE;
  case 5:
    return RLIMIT_RSS;
  case 6:
    return RLIMIT_NPROC;
  case 7:
    return RLIMIT_NOFILE;
  case 8:
    return RLIMIT_MEMLOCK;
  case 9:
    return RLIMIT_AS;
  default:
    return -1;
  }
}
/* Linux struct rlimit: 2 x 64-bit; macOS: 2 x 64-bit -- same layout */
struct linux_rlimit {
  uint64_t rlim_cur, rlim_max;
};

/* Darwin's poll()/select() treat descriptors at or above RLIMIT_NOFILE as
 * invalid, while Linux keeps already-open descriptors usable after a process
 * lowers the limit (sshd's sandbox sets it to zero). Track the guest's value
 * and keep a host floor so existing descriptors stay valid. */
static struct {
  uint64_t cur, max;
  int set;
} g_guest_nofile;
#define EOM_NOFILE_FLOOR 1024
/* Linux caps RLIMIT_NOFILE at /proc/sys/fs/nr_open (1M by default); Darwin
 * reports RLIM_INFINITY, which makes guests size fd tables by 2^63. */
#define EOM_NOFILE_CAP 1048576ULL
static uint64_t nofile_cap(uint64_t v) { return v > EOM_NOFILE_CAP ? EOM_NOFILE_CAP : v; }
static int nofile_host_set(uint64_t cur, uint64_t max) {
  struct rlimit hard;
  if (getrlimit(RLIMIT_NOFILE, &hard))
    return -1;
  /* Never lower the host hard limit: it cannot be raised again and Darwin
   * would start rejecting every descriptor above it. The guest sees its
   * own value through hook_getrlimit instead. */
  struct rlimit rl;
  rl.rlim_max = max > hard.rlim_max ? max : hard.rlim_max;
  rl.rlim_cur = cur < EOM_NOFILE_FLOOR ? EOM_NOFILE_FLOOR : cur;
  if (rl.rlim_cur > rl.rlim_max)
    rl.rlim_cur = rl.rlim_max;
  int r = setrlimit(RLIMIT_NOFILE, &rl);
  if (r && rl.rlim_max > hard.rlim_max) {
    rl.rlim_max = hard.rlim_max;
    if (rl.rlim_cur > rl.rlim_max)
      rl.rlim_cur = rl.rlim_max;
    r = setrlimit(RLIMIT_NOFILE, &rl);
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DBG] nofile guest=%llu/%llu host=%llu/%llu r=%d\n", (unsigned long long)cur,
            (unsigned long long)max, (unsigned long long)rl.rlim_cur,
            (unsigned long long)rl.rlim_max, r);
  return r;
}

/* Check a guest pointer against the real page protections of this process,
 * the way the kernel's copy_to_user would: the guest region table is an
 * allocator view, not the page table (host thread stacks are missing there). */
static int eom_host_range_ok(uintptr_t addr, size_t len, int need_write) {
  if (!addr || len > UINTPTR_MAX - addr)
    return 0;
  uintptr_t end = addr + len, cur = addr;
  int need = VM_PROT_READ | (need_write ? VM_PROT_WRITE : 0);
  for (int regions = 0; cur < end && regions < 4096; ++regions) {
    mach_vm_address_t region = cur;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (mach_vm_region(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
                       (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS)
      return 0;
    if (object != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), object);
    if (region > cur || !size || (info.protection & need) != need)
      return 0;
    cur = (uintptr_t)region + (uintptr_t)size;
  }
  return cur >= end;
}

long hook_prlimit64(int pid, int resource, const struct linux_rlimit *newlim,
                    struct linux_rlimit *oldlim) {
  if (pid != 0 && pid != getpid())
    return fail(1);
  /* Guest pointers: like copy_to_user, validate the real mapping. The guest
   * region table does not know every host stack, but a protected page (the
   * SIGBUS seen from a renderer) must fail with EFAULT instead of crashing. */
  if (newlim && !eom_host_range_ok((uintptr_t)newlim, sizeof(*newlim), 0))
    return fail(14);
  if (oldlim && !eom_host_range_ok((uintptr_t)oldlim, sizeof(*oldlim), 1)) {
    if (getenv("ELFONMAC_DEBUG")) {
      uintptr_t lr = (uintptr_t)guest_lr(), off = 0;
      const char *mod = lr ? eom_module_name(lr - 4, &off) : NULL;
      fprintf(stderr, "[PRLIMIT] pid=%d resource=%d old=%p not writable from=%s+%#llx\n",
              (int)getpid(), resource, (void *)oldlim, mod ? mod : "?",
              (unsigned long long)off);
    }
    return fail(14);
  }

  if (resource == 3 && getenv("EOM_DEBUG_CC1SLOT")) {
    /* glibc uses prlimit64 for getrlimit. Capture the guest arguments and
     * frame chain here; hook_getrlimit is not reached on that path. */
    uint64_t *fr = cur_save_frame();
    uint64_t fp = fr ? fr[488 / 8] : 0;
    fprintf(stderr,
            "[SLOT] prlimit64 pid=%d resource=%d new=%p old=%p "
            "x0=%#llx x1=%#llx x2=%#llx x3=%#llx fp=%#llx\n",
            pid, resource, (const void *)newlim, (void *)oldlim,
            (unsigned long long)(fr ? fr[520 / 8] : 0), (unsigned long long)(fr ? fr[256 / 8] : 0),
            (unsigned long long)(fr ? fr[272 / 8] : 0), (unsigned long long)(fr ? fr[280 / 8] : 0),
            (unsigned long long)fp);
    for (int s = 0; s < 8 && fp > 0x100000000ULL && fp < 0x80000000000ULL && !(fp & 7); s++) {
      uint64_t prev = 0, ret = 0;
      memcpy(&prev, (void *)(uintptr_t)fp, 8);
      memcpy(&ret, (void *)(uintptr_t)(fp + 8), 8);
      uintptr_t off = 0;
      const char *mod = eom_module_name((uintptr_t)ret, &off);
      fprintf(stderr, "[SLOT] frame%d fp=%#llx prev=%#llx ret=%s+%#llx\n", s,
              (unsigned long long)fp, (unsigned long long)prev, mod ? mod : "?",
              (unsigned long long)off);
      if (prev <= fp || prev - fp > 0x100000)
        break;
      fp = prev;
    }
  }
  int res = linux_resource(resource);
  if (res < 0)
    return fail(22);
  struct rlimit rl;
  if (newlim) {
    struct rlimit current;
    if (getrlimit(res, &current))
      return RET(-1);
    if (newlim->rlim_max > current.rlim_max)
      return fail(1);
    if (resource == 7) {
      uint64_t c = nofile_cap(newlim->rlim_cur), m = nofile_cap(newlim->rlim_max);
      g_guest_nofile = (typeof(g_guest_nofile)){c, m, 1};
      long r = RET(nofile_host_set(c, m));
      if (r != 0)
        return r;
    } else {
      rl.rlim_cur = newlim->rlim_cur;
      rl.rlim_max = newlim->rlim_max;
      long r = RET(setrlimit(res, &rl));
      if (r != 0)
        return r;
    }
  }
  if (oldlim) {
    if (resource == 7 && g_guest_nofile.set) {
      oldlim->rlim_cur = g_guest_nofile.cur;
      oldlim->rlim_max = g_guest_nofile.max;
      return 0;
    }
    int trace_prlimit = resource == 3 && getenv("EOM_DEBUG_CC1SLOT");
    if (trace_prlimit)
      fprintf(stderr, "[SLOT] getrlimit begin host-resource=%d old=%p\n", res, (void *)oldlim);
    long r = RET(getrlimit(res, &rl));
    if (trace_prlimit)
      fprintf(stderr, "[SLOT] getrlimit end rc=%ld cur=%llu max=%llu\n", r,
              (unsigned long long)rl.rlim_cur, (unsigned long long)rl.rlim_max);
    if (r != 0)
      return r;
    oldlim->rlim_cur = resource == 7 ? nofile_cap(rl.rlim_cur) : rl.rlim_cur;
    oldlim->rlim_max = resource == 7 ? nofile_cap(rl.rlim_max) : rl.rlim_max;
    if (trace_prlimit)
      fprintf(stderr, "[SLOT] oldlim written cur=%llu max=%llu\n",
              (unsigned long long)oldlim->rlim_cur, (unsigned long long)oldlim->rlim_max);
  }
  return 0;
}
long hook_getrlimit(int resource, struct linux_rlimit *buf) {
  int res = linux_resource(resource);
  if (res < 0)
    return fail(22);
  if (resource == 7 && g_guest_nofile.set) {
    buf->rlim_cur = g_guest_nofile.cur;
    buf->rlim_max = g_guest_nofile.max;
    return 0;
  }
  struct rlimit rl;
  long r = RET(getrlimit(res, &rl));
  if (r != 0)
    return r;
  buf->rlim_cur = resource == 7 ? nofile_cap(rl.rlim_cur) : rl.rlim_cur;
  buf->rlim_max = resource == 7 ? nofile_cap(rl.rlim_max) : rl.rlim_max;
  return 0;
}
long hook_setrlimit(int resource, const struct linux_rlimit *buf) {
  int res = linux_resource(resource);
  if (res < 0)
    return fail(22);
  if (!buf)
    return fail(14);
  struct rlimit current;
  if (getrlimit(res, &current))
    return RET(-1);
  if (buf->rlim_max > current.rlim_max)
    return fail(1);
  if (resource == 7) { /* RLIMIT_NOFILE */
    uint64_t c = nofile_cap(buf->rlim_cur), m = nofile_cap(buf->rlim_max);
    g_guest_nofile = (typeof(g_guest_nofile)){c, m, 1};
    return RET(nofile_host_set(c, m));
  }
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
  int p32 =
      getenv("EOM_LINUX_PERSONALITY") && strtoul(getenv("EOM_LINUX_PERSONALITY"), NULL, 0) == 8;
#if defined(__x86_64__)
  const char *machine = p32 ? "i686" : "x86_64";
#else
  const char *machine = p32 ? "armv8l" : "aarch64";
#endif
  const char *fields[6] = {"Linux", u.nodename, "6.6.0", "#1 SMP ElfOnMac", machine, ""};
  for (int i = 0; i < 6; i++) {
    strncpy(p + i * 65, fields[i], 64);
    p[i * 65 + 64] = '\0';
  }
  EOM_READ_TP(dbg_tp);
  if (elf_debug()) {
    fprintf(stderr, "[DBG] uname end tp=%#llx sys=%s node=%s rel=%s\n", (unsigned long long)dbg_tp,
            (char *)buf, (char *)buf + 65, (char *)buf + 130);
  }
  return 0;
}

/* ---- IPC SysV: memoria compartilhada (shmget/shmat/shmdt/shmctl) -----
 * O registro (id, chave, tamanho) fica em <tmp>/sysvipc/shm/idmap e cada
 * segmento e um arquivo mmap'avel; flock serializa os processos. */
#define EOM_SHM_MAX 64
#define EOM_SHM_ATT 64
typedef struct {
  int id;
  uint32_t key;
  size_t size;
  uint32_t mode, uid, gid, cpid;
} eom_shm_t;
static struct {
  void *addr;
  size_t size;
  int fd, id;
} g_shmat[EOM_SHM_ATT];
static pthread_mutex_t g_shmat_lock = PTHREAD_MUTEX_INITIALIZER;

static int ipc_dir(const char *kind, char *out, size_t n) {
  /* Shared X11 sessions put SysV segments in one per-user directory so the
   * (possibly shared) eomxserver can attach them for MIT-SHM. */
  const char *tmp = getenv("EOM_IPC_ROOT");
  if (!tmp || !*tmp)
    tmp = eom_tmp_root();
  if (!tmp || !*tmp) {
    errno = ENOENT;
    return -1;
  }
  char base[EOM_PATH_CAP];
  if (snprintf(base, sizeof(base), "%s/sysvipc", tmp) >= (int)sizeof(base)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  mkdir(base, 0755);
  if (snprintf(out, n, "%s/%s", base, kind) >= (int)n) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if (mkdir(out, 0755) && errno != EEXIST)
    return -1;
  return 0;
}
static int shm_dir(char *out, size_t n) { return ipc_dir("shm", out, n); }
static int ipc_reg_open(const char *dir) {
  char p[EOM_PATH_CAP];
  snprintf(p, sizeof(p), "%s/idmap", dir);
  return open(p, O_RDWR | O_CREAT, 0600);
}
static int ipc_reg_load(int fd, eom_shm_t *v, int max) {
  char b[8192];
  ssize_t n = pread(fd, b, sizeof(b) - 1, 0);
  if (n < 0)
    return -1;
  b[n] = 0;
  int count = 0;
  for (char *p = b; *p && count < max;) {
    char *e = strchr(p, '\n');
    if (e)
      *e = 0;
    int id, key, mode, uid, gid, cpid;
    unsigned long long size;
    if (sscanf(p, "%d %d %llu %d %d %d %d", &id, &key, &size, &mode, &uid, &gid, &cpid) == 7 &&
        id > 0) {
      v[count].id = id;
      v[count].key = (uint32_t)key;
      v[count].size = (size_t)size;
      v[count].mode = (uint32_t)mode;
      v[count].uid = (uint32_t)uid;
      v[count].gid = (uint32_t)gid;
      v[count].cpid = (uint32_t)cpid;
      count++;
    }
    if (!e)
      break;
    p = e + 1;
  }
  return count;
}
static int ipc_reg_save(int fd, eom_shm_t *v, int count) {
  char b[8192];
  size_t k = 0;
  for (int i = 0; i < count && k < sizeof(b); i++)
    k += (size_t)snprintf(b + k, sizeof(b) - k, "%d %u %llu %u %u %u %u\n", v[i].id, v[i].key,
                          (unsigned long long)v[i].size, v[i].mode, v[i].uid, v[i].gid, v[i].cpid);
  if (ftruncate(fd, 0) < 0)
    return -1;
  return pwrite(fd, b, k, 0) == (ssize_t)k ? 0 : -1;
}
static int shm_find(eom_shm_t *v, int count, int id, uint32_t key, eom_shm_t *out) {
  for (int i = 0; i < count; i++)
    if ((id && v[i].id == id) || (!id && key && v[i].key == key)) {
      *out = v[i];
      return 1;
    }
  return 0;
}
static int ipc_next_id(const char *dir) {
  char p[EOM_PATH_CAP], b[32], o[32];
  snprintf(p, sizeof(p), "%s/next_id", dir);
  int fd = open(p, O_RDWR | O_CREAT, 0600);
  if (fd < 0)
    return -1;
  ssize_t n = pread(fd, b, sizeof(b) - 1, 0);
  int id = 1;
  if (n > 0) {
    b[n] = 0;
    id = atoi(b);
    if (id < 1)
      id = 1;
  }
  int l = snprintf(o, sizeof(o), "%d\n", id + 1);
  ftruncate(fd, 0);
  if (pwrite(fd, o, (size_t)l, 0) != (ssize_t)l) {
    close(fd);
    return -1;
  }
  close(fd);
  return id;
}
static uint32_t shm_uid(void) { return eom_guest_uid(); }
static uint32_t shm_gid(void) { return eom_guest_gid(); }
long hook_shmget(uint32_t key, size_t size, int shmflg) {
  if (!size)
    return fail(22);
  char dir[EOM_PATH_CAP];
  if (shm_dir(dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  eom_shm_t v[EOM_SHM_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_SHM_MAX);
  int found = key ? shm_find(v, count, 0, key, &e) : 0;
  if (found) {
    if ((shmflg & 0x400) || size > e.size) { /* IPC_EXCL / tamanho maior */
      flock(reg, LOCK_UN);
      close(reg);
      return fail((shmflg & 0x400) ? 17 : 22);
    }
    flock(reg, LOCK_UN);
    close(reg);
    return e.id;
  }
  if (key && !(shmflg & 0x200)) { /* sem IPC_CREAT */
    flock(reg, LOCK_UN);
    close(reg);
    return fail(2); /* ENOENT */
  }
  if (count >= EOM_SHM_MAX) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(28); /* ENOSPC */
  }
  int id = ipc_next_id(dir);
  if (id < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return RET(-1);
  }
  char seg[EOM_PATH_CAP];
  snprintf(seg, sizeof(seg), "%s/%d", dir, id);
  int fd = open(seg, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
    int er = errno;
    if (fd >= 0)
      close(fd);
    flock(reg, LOCK_UN);
    close(reg);
    errno = er;
    return RET(-1);
  }
  close(fd);
  e.id = id;
  e.key = key;
  e.size = size;
  e.mode = (uint32_t)(shmflg & 0777);
  e.uid = shm_uid();
  e.gid = shm_gid();
  e.cpid = (uint32_t)getpid();
  v[count++] = e;
  int sr = ipc_reg_save(reg, v, count);
  flock(reg, LOCK_UN);
  close(reg);
  return sr < 0 ? RET(-1) : id;
}
long hook_shmat(int shmid, void *shmaddr, int shmflg) {
  char dir[EOM_PATH_CAP];
  if (shm_dir(dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_SH);
  eom_shm_t v[EOM_SHM_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_SHM_MAX);
  int found = shm_find(v, count, shmid, 0, &e);
  flock(reg, LOCK_UN);
  close(reg);
  if (!found)
    return fail(22);
  char seg[EOM_PATH_CAP];
  snprintf(seg, sizeof(seg), "%s/%d", dir, shmid);
  int fd = open(seg, O_RDWR);
  if (fd < 0)
    return RET(-1);
  int prot = PROT_READ;
  if (!(shmflg & 0x1000))
    prot |= PROT_WRITE; /* SHM_RDONLY */
  if (shmflg & 0x8000)
    prot |= PROT_EXEC; /* SHM_EXEC */
  void *addr = mmap(shmaddr, e.size, prot, MAP_SHARED, fd, 0);
  if (addr == MAP_FAILED) {
    close(fd);
    return RET(-1);
  }
  pthread_mutex_lock(&g_shmat_lock);
  int slot = -1;
  for (int i = 0; i < EOM_SHM_ATT; i++)
    if (!g_shmat[i].addr) {
      slot = i;
      break;
    }
  if (slot < 0) {
    pthread_mutex_unlock(&g_shmat_lock);
    munmap(addr, e.size);
    close(fd);
    return fail(12);
  }
  g_shmat[slot].addr = addr;
  g_shmat[slot].size = e.size;
  g_shmat[slot].fd = fd;
  g_shmat[slot].id = shmid;
  pthread_mutex_unlock(&g_shmat_lock);
  return (long)(intptr_t)addr;
}
long hook_shmdt(void *addr) {
  pthread_mutex_lock(&g_shmat_lock);
  for (int i = 0; i < EOM_SHM_ATT; i++)
    if (g_shmat[i].addr == addr) {
      size_t size = g_shmat[i].size;
      int fd = g_shmat[i].fd;
      memset(&g_shmat[i], 0, sizeof(g_shmat[i]));
      pthread_mutex_unlock(&g_shmat_lock);
      munmap(addr, size);
      close(fd);
      return 0;
    }
  pthread_mutex_unlock(&g_shmat_lock);
  return fail(22);
}
/* struct shmid64_ds do Linux: ipc64_perm (48) + campos abaixo. */
static void shm_fill_ds(unsigned char *b, const eom_shm_t *e, int id, unsigned long nattch) {
  memset(b, 0, 112);
  int32_t key = (int32_t)e->key;
  memcpy(b + 0, &key, 4);
  memcpy(b + 4, &e->uid, 4);   /* uid */
  memcpy(b + 8, &e->gid, 4);   /* gid */
  memcpy(b + 12, &e->uid, 4);  /* cuid */
  memcpy(b + 16, &e->gid, 4);  /* cgid */
  memcpy(b + 20, &e->mode, 4); /* mode */
  unsigned short seq = (unsigned short)(id & 0xffff);
  memcpy(b + 24, &seq, 2);
  uint64_t size = e->size, now = (uint64_t)time(NULL);
  memcpy(b + 48, &size, 8);
  memcpy(b + 56, &now, 8);
  memcpy(b + 64, &now, 8);
  memcpy(b + 72, &now, 8);
  int32_t cpid = (int32_t)e->cpid, lpid = 0;
  memcpy(b + 80, &cpid, 4);
  memcpy(b + 84, &lpid, 4);
  uint64_t at = nattch;
  memcpy(b + 88, &at, 8);
}
long hook_shmctl(int shmid, int cmd, void *buf) {
  char dir[EOM_PATH_CAP];
  if (shm_dir(dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  if (cmd == 3) { /* IPC_INFO: limites do sistema */
    if (!buf) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail(14);
    }
    unsigned long *si = buf;
    memset(si, 0, 9 * sizeof(unsigned long));  /* struct shminfo */
    si[0] = (unsigned long)1 << 30;            /* shmmax */
    si[1] = 1;                                 /* shmmin */
    si[2] = EOM_SHM_MAX;                       /* shmmni */
    si[3] = EOM_SHM_MAX;                       /* shmseg */
    si[4] = (unsigned long)EOM_SHM_MAX * 4096; /* shmall */
    flock(reg, LOCK_UN);
    close(reg);
    return EOM_SHM_MAX - 1;
  }
  if (cmd == 14) { /* SHM_INFO nao depende de um segmento */
    if (!buf) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail(14);
    }
    eom_shm_t iv[EOM_SHM_MAX];
    int ic = ipc_reg_load(reg, iv, EOM_SHM_MAX);
    unsigned char *b = buf;
    memset(b, 0, 48);
    memcpy(b + 0, &ic, 4);
    unsigned long total = 0;
    for (int i = 0; i < ic; i++)
      total += iv[i].size;
    memcpy(b + 8, &total, 8);
    int maxid = 0;
    for (int i = 0; i < ic; i++)
      if (iv[i].id > maxid)
        maxid = iv[i].id;
    flock(reg, LOCK_UN);
    close(reg);
    return maxid;
  }
  eom_shm_t v[EOM_SHM_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_SHM_MAX);
  int pos = -1;
  for (int i = 0; i < count; i++)
    if (v[i].id == shmid) {
      pos = i;
      e = v[i];
      break;
    }
  if (pos < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(22);
  }
  long r = 0;
  switch (cmd) {
  case 0: { /* IPC_RMID */
    /* Keep the backing file: like Linux, a removed segment stays alive
     * while other processes (the X server for MIT-SHM, other clients)
     * still have it mapped. eomxserver garbage-collects orphans on its
     * next start. */
    memmove(&v[pos], &v[pos + 1], (size_t)(count - pos - 1) * sizeof(v[0]));
    ipc_reg_save(reg, v, count - 1);
    break;
  }
  case 1: { /* IPC_SET */
    const unsigned char *b = buf;
    if (b)
      memcpy(&v[pos].mode, b + 20, 4);
    ipc_reg_save(reg, v, count);
    break;
  }
  case 2:  /* IPC_STAT */
  case 13: /* SHM_STAT */
    if (!buf) {
      r = fail(14);
      break;
    }
    shm_fill_ds(buf, &e, shmid, 0);
    if (cmd == 13)
      r = shmid;
    break;
  case 11: /* SHM_LOCK */
  case 12: /* SHM_UNLOCK */
    break;
  default:
    r = fail(22);
    break;
  }
  flock(reg, LOCK_UN);
  close(reg);
  return r;
}

/* ---- IPC SysV: filas de mensagens (msgget/msgsnd/msgrcv/msgctl) ------
 * Registro em <tmp>/sysvipc/msg/idmap (mesmo formato do shm), fila em
 * <dir>/<id> como sequencia de { int64 mtype; uint32 len; uint32 pad;
 * char data[] }. flock serializa e o limite MSGMNB e conferido por byte
 * de mtext, como no Linux. */
#define EOM_MSG_MAX 64
#define EOM_MSGMAX 8192
#define EOM_MSGMNB 16384
typedef struct {
  int64_t mtype;
  uint32_t len, pad;
} eom_msgh_t;

long hook_msgget(uint32_t key, int msgflg) {
  char dir[EOM_PATH_CAP];
  if (ipc_dir("msg", dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  eom_shm_t v[EOM_MSG_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_MSG_MAX);
  int found = key ? shm_find(v, count, 0, key, &e) : 0;
  if (found) {
    if (msgflg & 0x400) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail(17);
    }
    flock(reg, LOCK_UN);
    close(reg);
    return e.id;
  }
  if (key && !(msgflg & 0x200)) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(2);
  }
  if (count >= EOM_MSG_MAX) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(28);
  }
  int id = ipc_next_id(dir);
  if (id < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return RET(-1);
  }
  char q[EOM_PATH_CAP];
  snprintf(q, sizeof(q), "%s/%d", dir, id);
  int fd = open(q, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return RET(-1);
  }
  close(fd);
  e.id = id;
  e.key = key;
  e.size = 0;
  e.mode = (uint32_t)(msgflg & 0777);
  e.uid = shm_uid();
  e.gid = shm_gid();
  e.cpid = (uint32_t)getpid();
  v[count++] = e;
  int sr = ipc_reg_save(reg, v, count);
  flock(reg, LOCK_UN);
  close(reg);
  return sr < 0 ? RET(-1) : id;
}
static int msg_totals(int fd, size_t size, uint64_t *bytes, unsigned *count) {
  size_t pos = 0;
  *bytes = 0;
  *count = 0;
  while (pos + sizeof(eom_msgh_t) <= size) {
    eom_msgh_t h;
    if (pread(fd, &h, sizeof(h), (off_t)pos) != (ssize_t)sizeof(h) || h.len > EOM_MSGMAX ||
        pos + sizeof(h) + h.len > size)
      break;
    *bytes += h.len;
    (*count)++;
    pos += sizeof(h) + h.len;
  }
  return 0;
}
long hook_msgsnd(int msqid, const void *msgp, size_t msgsz, int msgflg) {
  if (!msgp)
    return fail(14);
  if (msgsz > EOM_MSGMAX)
    return fail(90); /* EMSGSIZE */
  int64_t mtype;
  memcpy(&mtype, msgp, 8);
  if (mtype <= 0)
    return fail(22);
  const char *mtext = (const char *)msgp + 8;
  char dir[EOM_PATH_CAP], q[EOM_PATH_CAP];
  if (ipc_dir("msg", dir, sizeof(dir)) < 0)
    return RET(-1);
  snprintf(q, sizeof(q), "%s/%d", dir, msqid);
  int fd = open(q, O_RDWR);
  if (fd < 0)
    return RET(-1);
  for (;;) {
    flock(fd, LOCK_EX);
    struct stat st;
    if (fstat(fd, &st) < 0) {
      flock(fd, LOCK_UN);
      close(fd);
      return RET(-1);
    }
    uint64_t bytes;
    unsigned count;
    msg_totals(fd, (size_t)st.st_size, &bytes, &count);
    if (bytes + msgsz <= EOM_MSGMNB) {
      eom_msgh_t h = {mtype, (uint32_t)msgsz, 0};
      int ok = pwrite(fd, &h, sizeof(h), st.st_size) == (ssize_t)sizeof(h) &&
               (!msgsz || pwrite(fd, mtext, msgsz, st.st_size + sizeof(h)) == (ssize_t)msgsz);
      flock(fd, LOCK_UN);
      close(fd);
      return ok ? 0 : RET(-1);
    }
    flock(fd, LOCK_UN);
    if (msgflg & 0x800) { /* IPC_NOWAIT */
      close(fd);
      return fail(11); /* EAGAIN */
    }
    usleep(1000);
  }
}
long hook_msgrcv(int msqid, void *msgp, size_t msgsz, long msgtyp, int msgflg) {
  if (!msgp)
    return fail(14);
  char dir[EOM_PATH_CAP], q[EOM_PATH_CAP];
  if (ipc_dir("msg", dir, sizeof(dir)) < 0)
    return RET(-1);
  snprintf(q, sizeof(q), "%s/%d", dir, msqid);
  int fd = open(q, O_RDWR);
  if (fd < 0)
    return RET(-1);
  for (;;) {
    flock(fd, LOCK_EX);
    struct stat st;
    if (fstat(fd, &st) < 0) {
      flock(fd, LOCK_UN);
      close(fd);
      return RET(-1);
    }
    size_t size = (size_t)st.st_size;
    char *b = size ? malloc(size) : NULL;
    if (size && (!b || pread(fd, b, size, 0) != (ssize_t)size)) {
      free(b);
      flock(fd, LOCK_UN);
      close(fd);
      return RET(-1);
    }
    size_t pos = 0, found = 0;
    int64_t ftype = 0;
    uint32_t flen = 0;
    unsigned index = 0;
    int any = 0;
    while (pos + sizeof(eom_msgh_t) <= size) {
      eom_msgh_t h;
      memcpy(&h, b + pos, sizeof(h));
      if (h.len > EOM_MSGMAX || pos + sizeof(h) + h.len > size)
        break;
      int match;
      if (msgflg & 0x4000) /* MSG_COPY: msgtyp e o indice */
        match = index == (unsigned)msgtyp;
      else if (msgtyp == 0)
        match = 1;
      else if (msgtyp > 0)
        match = (msgflg & 0x2000) ? (h.mtype != msgtyp) : (h.mtype == msgtyp); /* MSG_EXCEPT */
      else
        match = h.mtype <= -msgtyp;
      if (match && !any) {
        found = pos;
        ftype = h.mtype;
        flen = h.len;
        any = 1;
        break;
      }
      index++;
      pos += sizeof(h) + h.len;
    }
    if (!any) {
      free(b);
      flock(fd, LOCK_UN);
      if (msgflg & 0x800) { /* IPC_NOWAIT */
        close(fd);
        return fail(42); /* ENOMSG */
      }
      usleep(1000);
      continue;
    }
    if (flen > msgsz && !(msgflg & 0x1000)) { /* MSG_NOERROR */
      free(b);
      flock(fd, LOCK_UN);
      close(fd);
      return fail(7); /* E2BIG */
    }
    size_t copy = flen < msgsz ? flen : msgsz;
    memcpy(msgp, &ftype, 8);
    memcpy((char *)msgp + 8, b + found + sizeof(eom_msgh_t), copy);
    if (!(msgflg & 0x4000)) { /* MSG_COPY nao remove */
      memmove(b + found, b + found + sizeof(eom_msgh_t) + flen,
              size - (found + sizeof(eom_msgh_t) + flen));
      size -= sizeof(eom_msgh_t) + flen;
      ftruncate(fd, (off_t)size);
      pwrite(fd, b, size, 0);
    }
    free(b);
    flock(fd, LOCK_UN);
    close(fd);
    return (long)copy;
  }
}
long hook_msgctl(int msqid, int cmd, void *buf) {
  char dir[EOM_PATH_CAP];
  if (ipc_dir("msg", dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  eom_shm_t v[EOM_MSG_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_MSG_MAX);
  int pos = -1;
  for (int i = 0; i < count; i++)
    if (v[i].id == msqid) {
      pos = i;
      e = v[i];
      break;
    }
  if (cmd == 3 || cmd == 12) { /* IPC_INFO / MSG_INFO */
    if (!buf) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail(14);
    }
    int *mi = buf;
    memset(mi, 0, 32);
    mi[0] = EOM_MSG_MAX; /* msgpool */
    mi[2] = EOM_MSGMAX;
    mi[3] = EOM_MSGMNB;
    mi[4] = EOM_MSG_MAX;
    mi[5] = 8;
    mi[6] = EOM_MSGMNB / 8;
    int maxid = 0;
    for (int i = 0; i < count; i++)
      if (v[i].id > maxid)
        maxid = v[i].id;
    flock(reg, LOCK_UN);
    close(reg);
    return cmd == 3 ? EOM_MSG_MAX - 1 : maxid;
  }
  if (pos < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(22);
  }
  long r = 0;
  char q[EOM_PATH_CAP];
  snprintf(q, sizeof(q), "%s/%d", dir, msqid);
  if (cmd == 0) { /* IPC_RMID */
    unlink(q);
    memmove(&v[pos], &v[pos + 1], (size_t)(count - pos - 1) * sizeof(v[0]));
    ipc_reg_save(reg, v, count - 1);
  } else if (cmd == 1) { /* IPC_SET */
    const unsigned char *b = buf;
    if (b)
      memcpy(&v[pos].mode, b + 20, 4);
    ipc_reg_save(reg, v, count);
  } else if (cmd == 2 || cmd == 11) { /* IPC_STAT / MSG_STAT */
    if (!buf) {
      r = fail(14);
    } else {
      unsigned char *b = buf;
      memset(b, 0, 120);
      int32_t key = (int32_t)e.key;
      memcpy(b + 0, &key, 4);
      memcpy(b + 4, &e.uid, 4);
      memcpy(b + 8, &e.gid, 4);
      memcpy(b + 12, &e.uid, 4);
      memcpy(b + 16, &e.gid, 4);
      memcpy(b + 20, &e.mode, 4);
      unsigned short seq = (unsigned short)(msqid & 0xffff);
      memcpy(b + 24, &seq, 2);
      uint64_t now = (uint64_t)time(NULL);
      memcpy(b + 48, &now, 8);
      memcpy(b + 56, &now, 8);
      memcpy(b + 64, &now, 8);
      int qfd = open(q, O_RDONLY);
      uint64_t bytes = 0;
      unsigned qnum = 0;
      if (qfd >= 0) {
        struct stat st;
        if (fstat(qfd, &st) == 0)
          msg_totals(qfd, (size_t)st.st_size, &bytes, &qnum);
        close(qfd);
      }
      uint64_t qb = EOM_MSGMNB, qn = qnum;
      memcpy(b + 72, &bytes, 8);
      memcpy(b + 80, &qn, 8);
      memcpy(b + 88, &qb, 8);
      if (cmd == 11)
        r = msqid;
    }
  } else {
    r = fail(22);
  }
  flock(reg, LOCK_UN);
  close(reg);
  return r;
}

/* ---- IPC SysV: semaforos (semget/semop/semtimedop/semctl) ------------
 * Registro em <tmp>/sysvipc/sem/idmap (size = nsems) e valores em
 * <dir>/<id> como uint16 por semaforo. flock torna a operacao atomica. */
#define EOM_SEM_MAX 64
#define EOM_SEM_NSEMS 128
#define EOM_SEMVMX 32767
typedef struct {
  uint16_t num;
  int16_t op, flg;
} eom_sembuf_t;

static int sem_state_path(const char *dir, int id, char *out, size_t n) {
  if (snprintf(out, n, "%s/%d", dir, id) >= (int)n) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}
static int sem_read_vals(int fd, uint16_t *v, unsigned nsems) {
  return pread(fd, v, nsems * sizeof(uint16_t), 0) == (ssize_t)(nsems * sizeof(uint16_t)) ? 0 : -1;
}
static int sem_write_vals(int fd, const uint16_t *v, unsigned nsems) {
  return pwrite(fd, v, nsems * sizeof(uint16_t), 0) == (ssize_t)(nsems * sizeof(uint16_t)) ? 0 : -1;
}
long hook_semget(uint32_t key, int nsems, int semflg) {
  if (nsems < 0 || nsems > EOM_SEM_NSEMS)
    return fail(22);
  char dir[EOM_PATH_CAP];
  if (ipc_dir("sem", dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  eom_shm_t v[EOM_SEM_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_SEM_MAX);
  int found = key ? shm_find(v, count, 0, key, &e) : 0;
  if (found) {
    if ((semflg & 0x400) || (unsigned)nsems > e.size) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail((semflg & 0x400) ? 17 : 22);
    }
    flock(reg, LOCK_UN);
    close(reg);
    return e.id;
  }
  if (key && !(semflg & 0x200)) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(2);
  }
  if (nsems <= 0 || count >= EOM_SEM_MAX) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(nsems <= 0 ? 22 : 28);
  }
  int id = ipc_next_id(dir);
  if (id < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return RET(-1);
  }
  char q[EOM_PATH_CAP];
  if (sem_state_path(dir, id, q, sizeof(q)) < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return RET(-1);
  }
  int fd = open(q, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, (off_t)nsems * 2) < 0) {
    int er = errno;
    if (fd >= 0)
      close(fd);
    flock(reg, LOCK_UN);
    close(reg);
    errno = er;
    return RET(-1);
  }
  close(fd);
  e.id = id;
  e.key = key;
  e.size = (size_t)nsems;
  e.mode = (uint32_t)(semflg & 0777);
  e.uid = shm_uid();
  e.gid = shm_gid();
  e.cpid = (uint32_t)getpid();
  v[count++] = e;
  int sr = ipc_reg_save(reg, v, count);
  flock(reg, LOCK_UN);
  close(reg);
  return sr < 0 ? RET(-1) : id;
}
static long sem_op_common(int semid, const eom_sembuf_t *sops, size_t nsops,
                          const struct timespec *timeout) {
  if (!sops || !nsops || nsops > 64)
    return fail(22);
  char dir[EOM_PATH_CAP], q[EOM_PATH_CAP];
  if (ipc_dir("sem", dir, sizeof(dir)) < 0)
    return RET(-1);
  if (sem_state_path(dir, semid, q, sizeof(q)) < 0)
    return RET(-1);
  int fd = open(q, O_RDWR);
  if (fd < 0)
    return fail(22);
  uint64_t deadline = 0;
  int has = timeout != NULL;
  if (has) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    deadline = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec +
               (uint64_t)timeout->tv_sec * 1000000000ull + (uint64_t)timeout->tv_nsec;
  }
  struct stat st;
  if (fstat(fd, &st) < 0 || st.st_size > (off_t)EOM_SEM_NSEMS * 2) {
    close(fd);
    return fail(22);
  }
  unsigned nsems = (unsigned)(st.st_size / 2);
  uint16_t vals[EOM_SEM_NSEMS];
  for (;;) {
    flock(fd, LOCK_EX);
    if (sem_read_vals(fd, vals, nsems) < 0) {
      flock(fd, LOCK_UN);
      close(fd);
      return RET(-1);
    }
    int block = 0, bad = 0;
    for (size_t i = 0; i < nsops; i++) {
      if (sops[i].num >= nsems) {
        bad = 22;
        break;
      }
      int v = vals[sops[i].num];
      int op = sops[i].op;
      if (op > 0) {
        if (v + op > EOM_SEMVMX)
          bad = 34; /* ERANGE */
      } else if (op == 0) {
        if (v != 0)
          block = 1;
      } else if (v < -op) {
        block = 1;
      }
    }
    if (bad) {
      flock(fd, LOCK_UN);
      close(fd);
      return fail(bad);
    }
    if (!block) {
      for (size_t i = 0; i < nsops; i++)
        vals[sops[i].num] = (uint16_t)(vals[sops[i].num] + sops[i].op);
      int wr = sem_write_vals(fd, vals, nsems);
      if (wr == 0) {
        for (size_t i = 0; i < nsops; i++)
          if (sops[i].flg & 0x1000) /* SEM_UNDO */
            sem_undo_record(semid, sops[i].num, -(int)sops[i].op);
      }
      flock(fd, LOCK_UN);
      close(fd);
      return wr < 0 ? RET(-1) : 0;
    }
    flock(fd, LOCK_UN);
    for (size_t i = 0; i < nsops; i++)
      if (sops[i].flg & 0x800) { /* IPC_NOWAIT */
        close(fd);
        return fail(11); /* EAGAIN */
      }
    if (has) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      uint64_t n = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      if (n >= deadline) {
        close(fd);
        return fail(11);
      }
    }
    usleep(1000);
  }
}
long hook_semop(int semid, const void *sops, size_t nsops) {
  return sem_op_common(semid, sops, nsops, NULL);
}
long hook_semtimedop(int semid, const void *sops, size_t nsops, const struct timespec *timeout) {
  return sem_op_common(semid, sops, nsops, timeout);
}
/* ---- SEM_UNDO: ajustes invertidos na saida do processo ---------------- */
#define EOM_SEM_UNDO_MAX 64
static struct {
  int semid, semnum, adj;
} g_sem_undo[EOM_SEM_UNDO_MAX];
static int g_sem_undo_count;
static void sem_undo_record(int semid, int semnum, int adj) {
  if (!adj)
    return;
  for (int i = 0; i < g_sem_undo_count; i++)
    if (g_sem_undo[i].semid == semid && g_sem_undo[i].semnum == semnum) {
      int nv = g_sem_undo[i].adj + adj;
      if (!nv)
        g_sem_undo[i] = g_sem_undo[--g_sem_undo_count];
      else
        g_sem_undo[i].adj = nv;
      return;
    }
  if (g_sem_undo_count < EOM_SEM_UNDO_MAX) {
    g_sem_undo[g_sem_undo_count].semid = semid;
    g_sem_undo[g_sem_undo_count].semnum = semnum;
    g_sem_undo[g_sem_undo_count].adj = adj;
    g_sem_undo_count++;
  }
}
static void sem_undo_apply(void) {
  char dir[EOM_PATH_CAP];
  if (g_sem_undo_count && ipc_dir("sem", dir, sizeof(dir)) == 0) {
    for (int i = 0; i < g_sem_undo_count; i++) {
      char q[EOM_PATH_CAP];
      if (sem_state_path(dir, g_sem_undo[i].semid, q, sizeof(q)) < 0)
        continue;
      int fd = open(q, O_RDWR);
      if (fd < 0)
        continue;
      struct stat st;
      uint16_t vals[EOM_SEM_NSEMS];
      if (fstat(fd, &st) == 0 && st.st_size <= (off_t)EOM_SEM_NSEMS * 2) {
        unsigned nsems = (unsigned)(st.st_size / 2);
        if ((unsigned)g_sem_undo[i].semnum < nsems && sem_read_vals(fd, vals, nsems) == 0) {
          int v = (int)vals[g_sem_undo[i].semnum] + g_sem_undo[i].adj;
          if (v < 0)
            v = 0;
          if (v > EOM_SEMVMX)
            v = EOM_SEMVMX;
          vals[g_sem_undo[i].semnum] = (uint16_t)v;
          sem_write_vals(fd, vals, nsems);
        }
      }
      close(fd);
    }
  }
  g_sem_undo_count = 0;
}
long hook_semctl(int semid, int semnum, int cmd, long arg) {
  char dir[EOM_PATH_CAP];
  if (ipc_dir("sem", dir, sizeof(dir)) < 0)
    return RET(-1);
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return RET(-1);
  flock(reg, LOCK_EX);
  eom_shm_t v[EOM_SEM_MAX], e;
  int count = ipc_reg_load(reg, v, EOM_SEM_MAX);
  int pos = -1;
  for (int i = 0; i < count; i++)
    if (v[i].id == semid) {
      pos = i;
      e = v[i];
      break;
    }
  if (cmd == 3 || cmd == 19) { /* IPC_INFO / SEM_INFO */
    if (!arg) {
      flock(reg, LOCK_UN);
      close(reg);
      return fail(14);
    }
    int *si = (int *)arg;
    memset(si, 0, 40);
    si[0] = EOM_SEM_MAX;                 /* semmap */
    si[1] = EOM_SEM_MAX;                 /* semmni */
    si[2] = EOM_SEM_MAX * EOM_SEM_NSEMS; /* semmns */
    si[3] = EOM_SEM_MAX;                 /* semmnu */
    si[4] = EOM_SEM_NSEMS;               /* semmsl */
    si[5] = 64;                          /* semopm */
    si[6] = EOM_SEM_MAX;                 /* semume */
    si[7] = 16;                          /* semusz */
    si[8] = EOM_SEMVMX;                  /* semvmx */
    si[9] = EOM_SEMVMX;                  /* semaem */
    int maxid = 0;
    for (int i = 0; i < count; i++)
      if (v[i].id > maxid)
        maxid = v[i].id;
    flock(reg, LOCK_UN);
    close(reg);
    return cmd == 3 ? EOM_SEM_MAX - 1 : maxid;
  }
  if (pos < 0) {
    flock(reg, LOCK_UN);
    close(reg);
    return fail(22);
  }
  long r = 0;
  char q[EOM_PATH_CAP];
  sem_state_path(dir, semid, q, sizeof(q));
  if (cmd == 0) { /* IPC_RMID */
    unlink(q);
    memmove(&v[pos], &v[pos + 1], (size_t)(count - pos - 1) * sizeof(v[0]));
    ipc_reg_save(reg, v, count - 1);
  } else if (cmd == 1) { /* IPC_SET */
    const unsigned char *b = (const unsigned char *)arg;
    if (b)
      memcpy(&v[pos].mode, b + 20, 4);
    ipc_reg_save(reg, v, count);
  } else if (cmd == 2 || cmd == 18) { /* IPC_STAT / SEM_STAT */
    if (!arg) {
      r = fail(14);
    } else {
      unsigned char *b = (unsigned char *)arg;
      memset(b, 0, 88);
      int32_t key = (int32_t)e.key;
      memcpy(b + 0, &key, 4);
      memcpy(b + 4, &e.uid, 4);
      memcpy(b + 8, &e.gid, 4);
      memcpy(b + 12, &e.uid, 4);
      memcpy(b + 16, &e.gid, 4);
      memcpy(b + 20, &e.mode, 4);
      uint64_t now = (uint64_t)time(NULL);
      memcpy(b + 48, &now, 8);
      memcpy(b + 56, &now, 8);
      memcpy(b + 64, &e.size, 8);
      if (cmd == 18)
        r = semid;
    }
  } else {
    int fd = open(q, O_RDWR);
    if (fd < 0) {
      r = fail(22);
    } else {
      struct stat st;
      fstat(fd, &st);
      unsigned nsems = (unsigned)(st.st_size / 2);
      uint16_t vals[EOM_SEM_NSEMS];
      if ((unsigned)semnum >= nsems || sem_read_vals(fd, vals, nsems) < 0) {
        close(fd);
        flock(reg, LOCK_UN);
        close(reg);
        return fail(22);
      }
      if (cmd == 12) { /* GETVAL */
        r = vals[semnum];
      } else if (cmd == 14 || cmd == 15 || cmd == 11) { /* NCNT/ZCNT/PID */
        r = 0;
      } else if (cmd == 16) { /* SETVAL */
        int nv = (int)arg;
        if (nv < 0 || nv > EOM_SEMVMX) {
          r = fail(34);
        } else {
          vals[semnum] = (uint16_t)nv;
          r = sem_write_vals(fd, vals, nsems) < 0 ? RET(-1) : 0;
        }
      } else if (cmd == 13) { /* GETALL */
        unsigned short *ua = (unsigned short *)arg;
        if (!ua)
          r = fail(14);
        else {
          memcpy(ua, vals, nsems * 2);
          r = 0;
        }
      } else if (cmd == 17) { /* SETALL */
        unsigned short *ua = (unsigned short *)arg;
        if (!ua)
          r = fail(14);
        else {
          memcpy(vals, ua, nsems * 2);
          for (unsigned i = 0; i < nsems; i++)
            if (vals[i] > EOM_SEMVMX)
              vals[i] = EOM_SEMVMX;
          r = sem_write_vals(fd, vals, nsems) < 0 ? RET(-1) : 0;
        }
      } else {
        r = fail(22);
      }
      close(fd);
    }
  }
  flock(reg, LOCK_UN);
  close(reg);
  return r;
}

/* ---- clone3: traduz struct clone_args para o clone(2) existente ---- */
long hook_clone3(void *uargs, size_t size, unsigned long unused_x2, unsigned long unused_x3,
                 unsigned long unused_x4, unsigned long unused_x5, unsigned long resume_pc,
                 void *frame) {
  (void)unused_x2;
  (void)unused_x3;
  (void)unused_x4;
  (void)unused_x5;
  if (!uargs)
    return fail(14);
  if (size < 64)
    return fail(22);
  if (size > 4096)
    return fail(7); /* E2BIG: larger than the kernel argument page */
  if (!eom_proc_vm_addr_ok((uintptr_t)uargs, size, 0))
    return fail(14);
  struct {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal;
    uint64_t stack, stack_size, tls, set_tid, set_tid_size, cgroup;
  } ca;
  memset(&ca, 0, sizeof(ca));
  memcpy(&ca, uargs, size < sizeof(ca) ? size : sizeof(ca));
  /* The kernel requires the extension tail to be zeroed. */
  for (size_t i = sizeof(ca); i < size; i++)
    if (((const unsigned char *)uargs)[i])
      return fail(7); /* E2BIG: nonzero unknown extension */
  if (ca.flags & EOM_CLONE_NEWTIME)
    return fail(38);
  /* Selecting the child's pid (set_tid) needs CAP_CHECKPOINT_RESTORE and a
   * pid namespace we control. Refuse instead of silently returning a child
   * with a different tid than the caller asked for. */
  if (ca.set_tid_size > 1 || (!!ca.set_tid != !!ca.set_tid_size))
    return fail(22); /* one PID namespace; reject inconsistent arguments */
  if (ca.set_tid_size) {
    if (!eom_proc_vm_addr_ok((uintptr_t)ca.set_tid, sizeof(int32_t), 0))
      return fail(14);
    int32_t wanted;
    memcpy(&wanted, (const void *)(uintptr_t)ca.set_tid, sizeof(wanted));
    if (wanted <= 0 || wanted >= 4194304)
      return fail(22);
    return fail(1); /* EPERM: no namespace with selectable process IDs */
  }
  unsigned long flags = (unsigned long)ca.flags | (unsigned long)(ca.exit_signal & 0xff);
  void *stack = ca.stack ? (void *)(uintptr_t)(ca.stack + ca.stack_size) : NULL;
  long r = hook_clone(flags, stack, (int *)(uintptr_t)ca.parent_tid, (unsigned long)ca.tls,
                      (int *)(uintptr_t)ca.child_tid, 0, resume_pc, frame);
  if (r > 0 && (ca.flags & 0x1000) && ca.pidfd) { /* CLONE_PIDFD */
    int pfd = eom_pidfd_make((int)r);
    if (pfd >= 0)
      *(int *)(uintptr_t)ca.pidfd = pfd;
  }
  return r;
}

/* ---- keyrings: gerenciamento de chaves em memoria -------------------
 * Tabela por processo (keyrings de sessao/processo/thread). Sem persistencia
 * entre execs, como um keyring de sessao volatil. */
#define EOM_KEY_MAX 64
#define EOM_KEY_PAYLOAD 256
#define EOM_KEY_SPEC_THREAD (-1)
#define EOM_KEY_SPEC_PROCESS (-2)
#define EOM_KEY_SPEC_SESSION (-3)
typedef struct {
  int32_t serial;
  int32_t parent;
  char type[16];
  char descr[64];
  unsigned char payload[EOM_KEY_PAYLOAD];
  size_t plen;
  uint32_t perm;
  int revoked, is_keyring;
} eom_key_t;
static eom_key_t g_keys[EOM_KEY_MAX];
static int g_key_count;
static int32_t g_key_next = 1;
static int32_t g_session_keyring, g_process_keyring, g_thread_keyring;

static eom_key_t *key_by_serial(int32_t serial) {
  for (int i = 0; i < g_key_count; i++)
    if (g_keys[i].serial == serial)
      return &g_keys[i];
  return NULL;
}
static int32_t key_new_keyring(const char *descr) {
  if (g_key_count >= EOM_KEY_MAX)
    return -28; /* ENOSPC */
  eom_key_t *k = &g_keys[g_key_count++];
  memset(k, 0, sizeof(*k));
  k->serial = g_key_next++;
  k->is_keyring = 1;
  k->perm = 0x3f3f0000;
  snprintf(k->type, sizeof(k->type), "keyring");
  snprintf(k->descr, sizeof(k->descr), "%s", descr ? descr : "_volatile");
  return k->serial;
}
static int32_t keyring_get(int32_t spec, int create) {
  int32_t *slot = NULL;
  if (spec == EOM_KEY_SPEC_THREAD)
    slot = &g_thread_keyring;
  else if (spec == EOM_KEY_SPEC_PROCESS)
    slot = &g_process_keyring;
  else if (spec == EOM_KEY_SPEC_SESSION)
    slot = &g_session_keyring;
  else if (spec <= -4 && spec >= -7)
    slot = &g_session_keyring;
  else if (spec > 0)
    return key_by_serial(spec) ? spec : -126; /* ENOKEY */
  else
    return -22;
  if (!*slot && create) {
    int32_t s = key_new_keyring(spec == EOM_KEY_SPEC_THREAD    ? "_thr"
                                : spec == EOM_KEY_SPEC_PROCESS ? "_prs"
                                                               : "_ses");
    if (s < 0)
      return s;
    *slot = s;
  }
  return *slot ? *slot : -126;
}
static int32_t key_search(int32_t keyring, const char *type, const char *descr, int depth) {
  if (depth > 8)
    return -126;
  for (int i = 0; i < g_key_count; i++) {
    eom_key_t *k = &g_keys[i];
    if (k->parent != keyring || k->revoked)
      continue;
    if (!k->is_keyring && type && descr && !strcmp(k->type, type) && !strcmp(k->descr, descr))
      return k->serial;
  }
  for (int i = 0; i < g_key_count; i++) {
    eom_key_t *k = &g_keys[i];
    if (k->parent != keyring || k->revoked || !k->is_keyring)
      continue;
    int32_t r = key_search(k->serial, type, descr, depth + 1);
    if (r > 0)
      return r;
  }
  return -126;
}
long hook_add_key(const char *type, const char *descr, const void *payload, size_t plen,
                  int32_t keyring) {
  if (!type || !descr)
    return fail(14);
  if (!*type || !*descr || strlen(type) >= 16 || strlen(descr) >= 64)
    return fail(22);
  int32_t kr = keyring_get(keyring, 1);
  if (kr < 0)
    return fail(-kr);
  if (!strcmp(type, "keyring")) {
    int32_t sk = key_new_keyring(descr);
    if (sk < 0)
      return fail(-sk);
    eom_key_t *k = key_by_serial(sk);
    if (k)
      k->parent = kr;
    return sk;
  }
  if (plen > EOM_KEY_PAYLOAD)
    return fail(7); /* E2BIG */
  for (int i = 0; i < g_key_count; i++) {
    eom_key_t *k = &g_keys[i];
    if (k->parent == kr && !k->revoked && !k->is_keyring && !strcmp(k->type, type) &&
        !strcmp(k->descr, descr)) {
      memcpy(k->payload, payload, plen);
      k->plen = plen;
      return k->serial;
    }
  }
  if (g_key_count >= EOM_KEY_MAX)
    return fail(28);
  eom_key_t *k = &g_keys[g_key_count++];
  memset(k, 0, sizeof(*k));
  k->serial = g_key_next++;
  k->parent = kr;
  k->perm = 0x3f3f0000;
  snprintf(k->type, sizeof(k->type), "%s", type);
  snprintf(k->descr, sizeof(k->descr), "%s", descr);
  if (plen)
    memcpy(k->payload, payload, plen);
  k->plen = plen;
  return k->serial;
}
long hook_request_key(const char *type, const char *descr, const char *callout_info,
                      int32_t dest_keyring) {
  (void)callout_info;
  if (!type || !descr)
    return fail(14);
  int32_t kr = keyring_get(EOM_KEY_SPEC_SESSION, 1);
  if (kr < 0)
    return fail(-kr);
  int32_t serial = key_search(kr, type, descr, 0);
  if (serial < 0)
    return fail(126); /* ENOKEY */
  if (dest_keyring) {
    int32_t d = keyring_get(dest_keyring, 1);
    eom_key_t *k = key_by_serial(serial);
    if (d > 0 && k)
      k->parent = d;
  }
  return serial;
}
long hook_keyctl(int op, unsigned long a2, unsigned long a3, unsigned long a4, unsigned long a5) {
  (void)a5;
  switch (op) {
  case 0: { /* GET_KEYRING_ID */
    int32_t kr = keyring_get((int32_t)a2, a3 != 0);
    return kr < 0 ? fail(-kr) : kr;
  }
  case 1: /* JOIN_SESSION_KEYRING */
    return keyring_get(EOM_KEY_SPEC_SESSION, 1);
  case 2: { /* UPDATE */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    if (k->revoked)
      return fail(128);
    if (a4 > EOM_KEY_PAYLOAD)
      return fail(7);
    memcpy(k->payload, (const void *)a3, a4);
    k->plen = a4;
    return 0;
  }
  case 3:    /* REVOKE */
  case 13:   /* NEGATE */
  case 21: { /* INVALIDATE */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    k->revoked = 1;
    return 0;
  }
  case 4: /* CHOWN */
    return key_by_serial((int32_t)a2) ? 0 : fail(126);
  case 5: { /* SETPERM */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    k->perm = (uint32_t)a3;
    return 0;
  }
  case 6: { /* DESCRIBE */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "%s;%u;%u;%08x;%s", k->type, (unsigned)shm_uid(),
                     (unsigned)shm_gid(), k->perm, k->descr);
    if (a3 && a4) {
      size_t c = (size_t)n < a4 ? (size_t)n : a4;
      memcpy((void *)a3, tmp, c);
    }
    return n;
  }
  case 7: { /* CLEAR */
    int32_t kr = keyring_get((int32_t)a2, 0);
    if (kr < 0)
      return fail(-kr);
    for (int i = 0; i < g_key_count; i++)
      if (g_keys[i].parent == kr)
        g_keys[i].parent = 0;
    return 0;
  }
  case 8: { /* LINK */
    eom_key_t *k = key_by_serial((int32_t)a2);
    int32_t kr = keyring_get((int32_t)a3, 1);
    if (!k)
      return fail(126);
    if (kr < 0)
      return fail(-kr);
    k->parent = kr;
    return 0;
  }
  case 9: { /* UNLINK */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    k->parent = 0;
    return 0;
  }
  case 10: { /* SEARCH */
    int32_t kr = keyring_get((int32_t)a2, 0);
    if (kr < 0)
      return fail(-kr);
    int32_t s = key_search(kr, (const char *)a3, (const char *)a4, 0);
    return s < 0 ? fail(-s) : s;
  }
  case 11: { /* READ */
    eom_key_t *k = key_by_serial((int32_t)a2);
    if (!k)
      return fail(126);
    if (k->revoked)
      return fail(128);
    if (k->is_keyring) {
      int32_t list[EOM_KEY_MAX];
      int n = 0;
      for (int i = 0; i < g_key_count; i++)
        if (g_keys[i].parent == k->serial)
          list[n++] = g_keys[i].serial;
      if (a3 && a4) {
        size_t c = (size_t)n * 4 < a4 ? (size_t)n * 4 : a4;
        memcpy((void *)a3, list, c);
      }
      return n * 4;
    }
    if (a3 && a4) {
      size_t c = k->plen < a4 ? k->plen : a4;
      memcpy((void *)a3, k->payload, c);
    }
    return (long)k->plen;
  }
  case 14:    /* SET_REQKEY_KEYRING */
    return 5; /* KEY_REQKEY_DEFL_DEFAULT anterior */
  case 15:    /* SET_TIMEOUT */
    return key_by_serial((int32_t)a2) ? 0 : fail(126);
  case 17: /* GET_SECURITY */
    return 0;
  case 18: /* SESSION_TO_PARENT */
    return 0;
  default:
    return fail(95); /* EOPNOTSUPP */
  }
}

/* ---- futex_waitv: espera no primeiro futex pronto -------------------
 * struct futex_waitv { u64 val; u64 uaddr; u32 flags; u32 reserved; }.
 * O Darwin nao espera em varios enderecos: rodamos em fatias de 10 ms por
 * waiter, rechecando os valores entre elas. O timeout e absoluto. */
struct eom_futex_waitv {
  uint64_t val;
  uint64_t uaddr;
  uint32_t flags;
  uint32_t reserved;
};
/* Only the Linux 32-bit futex size is implemented by the backends. */
static int futex2_flags_ok(unsigned flags) {
  return (flags & ~128u) == 2u;
}
static int futex2_clock(int clkid, clockid_t *host) {
  if (clkid == 0) { *host = CLOCK_REALTIME; return 1; }
  if (clkid == 1) { *host = CLOCK_MONOTONIC; return 1; }
  return 0;
}
static int futex2_word_ok(uint64_t addr) {
  return addr && !(addr & 3) && eom_proc_vm_addr_ok((uintptr_t)addr, 4, 0);
}
static int futex2_copy_vector(void *waiters, unsigned nr, struct eom_futex_waitv *out) {
  if (!waiters || !nr || nr > 128) return -22;
  if (!eom_proc_vm_addr_ok((uintptr_t)waiters, nr * sizeof(*out), 0)) return -14;
  memcpy(out, waiters, nr * sizeof(*out));
  for (unsigned i = 0; i < nr; i++) {
    if (out[i].reserved || !futex2_flags_ok(out[i].flags) ||
        out[i].val > UINT32_MAX || (out[i].uaddr & 3)) return -22;
    if (!futex2_word_ok(out[i].uaddr)) return -14;
  }
  return 0;
}
long hook_futex_waitv(void *waiters, unsigned nr, unsigned flags,
                      const struct timespec *timeout, int clkid) {
  if (flags) return -22;
  struct eom_futex_waitv w[128];
  int rc = futex2_copy_vector(waiters, nr, w);
  if (rc) return rc;
  clockid_t hc = CLOCK_MONOTONIC;
  struct timespec deadline;
  if (timeout) {
    if (!futex2_clock(clkid, &hc)) return -22;
    if (!eom_proc_vm_addr_ok((uintptr_t)timeout, sizeof(deadline), 0)) return -14;
    memcpy(&deadline, timeout, sizeof(deadline));
    if (deadline.tv_sec < 0 || deadline.tv_nsec < 0 ||
        deadline.tv_nsec >= 1000000000L) return -22;
  }
  if (nr == 1) {
    int op = FUTEX_WAIT_BITSET | (w[0].flags & FUTEX_PRIVATE_FLAG);
    if (timeout && clkid == 0) op |= FUTEX_CLOCK_REALTIME;
    return hook_futex((void *)(uintptr_t)w[0].uaddr, op, (int)w[0].val,
                      timeout ? &deadline : NULL, NULL, -1);
  }
  struct eom_futex_vector vec[128];
  struct eom_sf_vector shared_vec[128];
  unsigned shared_count=0;
  for (unsigned i = 0; i < nr; i++) {
    if (!(w[i].flags & FUTEX_PRIVATE_FLAG)) {
      int shared = eom_vm_futex_shared((void *)(uintptr_t)w[i].uaddr);
      if (shared < 0) return -14;
      shared_count += shared != 0;
    }
    vec[i] = (struct eom_futex_vector){(uint32_t *)(uintptr_t)w[i].uaddr,
                                      (uint32_t)w[i].val};
    shared_vec[i]=(struct eom_sf_vector){vec[i].addr,vec[i].val};
  }
  if (shared_count && shared_count != nr) {
    /* Mixed vector: no single mechanism covers both the local queue and the
     * shared broker, and a thread cannot park on two words at once. Wait in
     * short slices on the first address and recheck every value: a futex
     * wake is only meaningful together with a value change, so no wake is
     * lost, at most one slice of latency is added. */
    struct timespec slice = {0, 10 * 1000 * 1000};
    for (;;) {
      for (unsigned i = 0; i < nr; i++)
        if (__atomic_load_n((uint32_t *)(uintptr_t)w[i].uaddr, __ATOMIC_ACQUIRE) !=
            (uint32_t)w[i].val)
          return (long)i;
      struct timespec step = slice;
      if (timeout) {
        struct timespec now, left;
        clock_gettime(hc, &now);
        left.tv_sec = deadline.tv_sec - now.tv_sec;
        left.tv_nsec = deadline.tv_nsec - now.tv_nsec;
        if (left.tv_nsec < 0) { left.tv_nsec += 1000000000L; left.tv_sec--; }
        if (left.tv_sec < 0 || (left.tv_sec == 0 && left.tv_nsec <= 0))
          return -110; /* ETIMEDOUT */
        if (left.tv_sec < step.tv_sec ||
            (left.tv_sec == step.tv_sec && left.tv_nsec < step.tv_nsec))
          step = left;
      }
      long r = hook_futex((void *)(uintptr_t)w[0].uaddr, FUTEX_WAIT,
                          (int)w[0].val, &step, NULL, 0);
      if (r == -4 /* EINTR */)
        return -4;
      if (r != 0 && r != -11 /* EAGAIN */ && r != -110 /* slice timeout */)
        return r;
    }
  }
  tls_guard_t tp __attribute__((cleanup(tls_guard_restore))) = tls_guard_enter();
  elf_futex_set_tid(g_guest_tid ? g_guest_tid : (int)getpid());
  if (shared_count) {
    const char *session=eom_tmp_root();
    if ((!session || !*session) && eom_tmp_init(NULL)==0) session=eom_tmp_root();
    eom_shared_futex_set_dir(session && *session ? session : "/tmp");
    return RET(eom_shared_futex_waitv(shared_vec,nr,timeout?&deadline:NULL,clkid==0));
  }
  return elf_futex_waitv(vec, nr, timeout ? &deadline : NULL, hc);
}

/* ---- rseq: registro por thread --------------------------------------
 * O Darwin nao aborta sequencias reiniciaveis; a area ABI e preenchida com
 * valores seguros (cpu 0, sem rseq_cs) para o fast path de sched_getcpu. */
struct eom_rseq {
  uint32_t cpu_id_start;
  uint32_t cpu_id;
  uint64_t rseq_cs;
  uint32_t flags;
  uint32_t node_id;
  uint32_t mm_cid;
  uint32_t __pad;
};
static __thread void *g_rseq_area;
/* Acesso valido a memoria do convidado: usa o registro do guest_vm e, se o
 * endereco nao estiver la (pilha do convidado, .bss estatico...), consulta o
 * mapeamento real do host. want usa os bits 1=leitura 2=escrita 4=exec. */
static int guest_addr_access(const void *addr, size_t len, int want) {
  if (!addr || !len)
    return 0;
  uintptr_t lo = 0, hi = 0;
  int prot = 0, sh = 0, an = 0;
  if (eom_vm_query(addr, &lo, &hi, &prot, &sh, &an) && (prot & want) && (uintptr_t)addr + len <= hi)
    return 1;
  mach_vm_address_t a = (mach_vm_address_t)(uintptr_t)addr;
  mach_vm_size_t sz = 0;
  vm_region_basic_info_data_64_t bi;
  mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t obj = MACH_PORT_NULL;
  kern_return_t kr = mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&bi, &cnt, &obj);
  if (obj != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), obj);
  if (kr != KERN_SUCCESS || (uintptr_t)addr < a || (uintptr_t)addr + len > a + sz)
    return 0;
  int hp = 0;
  if (bi.protection & VM_PROT_READ)
    hp |= 1;
  if (bi.protection & VM_PROT_WRITE)
    hp |= 2;
  if (bi.protection & VM_PROT_EXECUTE)
    hp |= 4;
  return (hp & want) != 0;
}
long hook_rseq(void *area, uint32_t len, int flags, uint32_t sig) {
  (void)sig;
  if (getenv("EOM_NO_RSEQ"))
    return fail(38); /* diagnostic: pretend the kernel has no rseq */
  if (elf_debug())
    fprintf(stderr, "[RSEQ] call area=%p len=%u flags=%d slot=%p val=%p\n", area, len, flags,
            (void *)&g_rseq_area, g_rseq_area);
  if (flags & ~1)
    return fail(22);
  if (flags & 1) { /* RSEQ_FLAG_UNREGISTER */
    if (area || !g_rseq_area)
      return fail(22);
    g_rseq_area = NULL;
    return 0;
  }
  if (!area)
    return fail(14);
  if (len < 32 || (len & 31))
    return fail(22);
  if ((uintptr_t)area & 31)
    return fail(22);
  if (!guest_addr_access(area, len, 2))
    return fail(14); /* EFAULT: area do convidado invalida */
  struct eom_rseq *r = area;
  size_t cpu = 0;
  int have_cpu = pthread_cpu_number_np(&cpu) == 0;
  r->cpu_id_start = have_cpu ? (uint32_t)cpu : 0;
  r->cpu_id = have_cpu ? (uint32_t)cpu : 0;
  r->rseq_cs = 0;
  r->flags = 0;
  r->node_id = 0;
  r->mm_cid = 0;
  g_rseq_area = area;
  return 0;
}
long hook_eopnotsupp(void) { return fail(95); }

/* struct rseq_cs do Linux (ABI): o convidado a publica em area->rseq_cs
 * antes de entrar na secao critica. No sinal, o kernel desvia para abort_ip
 * se o PC interrompido estiver entre start_ip e start_ip+post_commit. */
struct eom_rseq_cs {
  uint32_t version;
  uint32_t flags;
  uint64_t start_ip;
  uint64_t post_commit_offset;
  uint64_t abort_ip;
};
static void rseq_abort_pc(void *uctx) {
  if (!g_rseq_area || !uctx)
    return;
  struct eom_rseq *r = g_rseq_area;
  uint64_t cs = r->rseq_cs;
  if (!cs)
    return;
  ucontext_t *uc = uctx;
#if defined(__aarch64__) || defined(__arm64__)
  /* No arm64 os enderecos do convidado sao os do host. */
  struct eom_rseq_cs *c = (struct eom_rseq_cs *)(uintptr_t)cs;
  uint64_t pc = (uint64_t)uc->uc_mcontext->__ss.__pc;
  if (c->version != 0 || c->flags != 0 || c->start_ip + c->post_commit_offset < c->start_ip)
    return;
  if (pc < c->start_ip || pc - c->start_ip >= c->post_commit_offset)
    return;
  r->rseq_cs = 0;
  uc->uc_mcontext->__ss.__pc = (uintptr_t)c->abort_ip;
#else
  /* No x86-64 a imagem e rebaseada: traduz os enderecos do convidado. */
  int64_t bias = guest_bias();
  struct eom_rseq_cs *c = (struct eom_rseq_cs *)(uintptr_t)(cs + (uint64_t)bias);
  uint64_t start = c->start_ip + (uint64_t)bias;
  uint64_t abort_ip = c->abort_ip + (uint64_t)bias;
  uint64_t pc = (uint64_t)uc->uc_mcontext->__ss.__rip;
  if (c->version != 0 || c->flags != 0 || c->start_ip + c->post_commit_offset < c->start_ip)
    return;
  if (pc < start || pc - start >= c->post_commit_offset)
    return;
  r->rseq_cs = 0;
  uc->uc_mcontext->__ss.__rip = (uintptr_t)abort_ip;
#endif
}

/* ---- io_uring: aneis SQ/CQ reais com worker assincrono --------------
 * O ring fd e um arquivo esparso em <tmp>; o convidado mapeia as regioes
 * pelos offsets magicos (SQ_RING/CQ_RING/SQES), traduzidos aqui para o
 * layout compacto do arquivo. io_uring_enter copia os SQEs para a fila do
 * worker e retorna; o worker executa as operacoes (inclusive as que
 * bloqueiam) e publica os CQEs. GETEVENTS espera as completions. */
#define EOM_URING_MAX 64
#define EOM_URING_JOBS 256
#define EOM_URING_SQ_OFF 0
#define EOM_URING_CQ_OFF 0x10000
#define EOM_URING_SQE_OFF 0x30000
#define EOM_URING_NO_CQE INT64_MIN
typedef struct {
  uint8_t opcode, flags;
  uint16_t ioprio;
  int32_t fd;
  uint64_t off, addr;
  uint32_t len, rw_flags;
  uint64_t user_data;
  uint16_t buf_index, personality;
  int32_t splice_fd_in;
  uint64_t addr3, pad2;
} eom_uring_sqe_t;
typedef struct {
  uint64_t user_data;
  int32_t res;
  uint32_t flags;
} eom_uring_cqe_t;
typedef struct eom_uring {
  unsigned entries, sq_entries, cq_entries;
  uint32_t sq_mask, cq_mask;
  void *sq, *cq, *sqes;
  int refs, stop;
  pthread_t worker;
  pthread_mutex_t lock;
  pthread_cond_t cond;
  eom_uring_sqe_t jobs[EOM_URING_JOBS];
  unsigned jhead, jcount;
  struct iovec reg_bufs[16];
  unsigned n_bufs;
  int reg_files[64];
  unsigned n_files;
  int eventfd;
  int notif_after; /* SEND_ZC: CQE de notificacao apos o principal */
  struct {
    uint64_t addr;
    uint32_t len, bid;
  } pbuf[16][32];
  unsigned pbuf_count[16];
  uint32_t last_cqe_flags;
  int poll_running, poll_cancel;
  uint64_t poll_udata;
  uint32_t poll_events;
  int timeout_running, timeout_cancel;
  uint64_t timeout_udata, timeout_deadline;
} eom_uring_t;
static eom_uring_t *g_uring[EOM_URING_MAX];
static unsigned g_uring_seq;

static int io_uring_is_ring(int fd) { return fd >= 0 && fd < EOM_URING_MAX && g_uring[fd] != NULL; }
static void *io_uring_mmap(int fd, void *addr, size_t len, int prot, off_t off) {
  off_t base;
  if (off == 0)
    base = EOM_URING_SQ_OFF;
  else if (off == (off_t)0x8000000)
    base = EOM_URING_CQ_OFF;
  else if (off == (off_t)0x10000000)
    base = EOM_URING_SQE_OFF;
  else {
    errno = EINVAL;
    return (void *)(long)-to_linux_errno(errno);
  }
  void *r = mmap(addr, len, prot, MAP_SHARED, fd, base);
  return r == MAP_FAILED ? (void *)(long)-to_linux_errno(errno) : r;
}
/* Solta uma referencia (fd ou worker); o ultimo desfaz mapeamentos. */
static void uring_release(eom_uring_t *u) {
  pthread_mutex_lock(&u->lock);
  int last = --u->refs <= 0;
  pthread_mutex_unlock(&u->lock);
  if (!last)
    return;
  munmap(u->sq, 0x10000);
  munmap(u->cq, 0x20000);
  munmap(u->sqes, (size_t)u->entries * 64);
  pthread_mutex_destroy(&u->lock);
  pthread_cond_destroy(&u->cond);
  free(u);
}
static void io_uring_close(int fd) {
  if (!io_uring_is_ring(fd))
    return;
  eom_uring_t *u = g_uring[fd];
  g_uring[fd] = NULL;
  pthread_mutex_lock(&u->lock);
  u->stop = 1;
  pthread_cond_broadcast(&u->cond);
  pthread_mutex_unlock(&u->lock);
  uring_release(u);
}

struct eom_uring_params {
  uint32_t sq_entries, cq_entries, flags, sq_thread_cpu, sq_thread_idle;
  uint32_t features, wq_fd, resv[3];
  struct {
    uint32_t head, tail, ring_mask, ring_entries, flags, dropped, array, resv1;
    uint64_t resv2;
  } sq_off;
  struct {
    uint32_t head, tail, ring_mask, ring_entries, overflow, cqes, flags, resv1;
    uint64_t resv2;
  } cq_off;
};

static void uring_post_cqe(eom_uring_t *u, const eom_uring_sqe_t *s, int64_t res);
static void uring_post_cqe_flags(eom_uring_t *u, uint64_t user_data, int64_t res, uint32_t cflags);
static int uring_op_supported(unsigned op) {
  switch (op) {
  case 0:
  case 1:
  case 2:
  case 3:
  case 4:
  case 5:
  case 6:
  case 8:
  case 9:
  case 10:
  case 11:
  case 13:
  case 14:
  case 16:
  case 17:
  case 18:
  case 19:
  case 20:
  case 21:
  case 22:
  case 23:
  case 24:
  case 25:
  case 26:
  case 27:
  case 28:
  case 29:
  case 30:
  case 31:
  case 32:
  case 33:
  case 34:
  case 35:
  case 36:
  case 37:
  case 38:
  case 39:
  case 40:
  case 41:
  case 42:
  case 43:
  case 44:
  case 45:
    return 1;
  default:
    return 0;
  }
}
static int uring_pop_buf(eom_uring_t *u, unsigned group, uint64_t *addr, uint32_t *len,
                         uint32_t *bid) {
  if (group >= 16 || !u->pbuf_count[group])
    return -1;
  *addr = u->pbuf[group][0].addr;
  *len = u->pbuf[group][0].len;
  *bid = u->pbuf[group][0].bid;
  memmove(&u->pbuf[group][0], &u->pbuf[group][1],
          (u->pbuf_count[group] - 1) * sizeof(u->pbuf[group][0]));
  u->pbuf_count[group]--;
  return 0;
}
static int64_t uring_exec(eom_uring_t *u, eom_uring_sqe_t *s) {
  ssize_t r;
  int fd = s->fd;
  if (s->flags & 1) { /* IOSQE_FIXED_FILE */
    if ((unsigned)fd >= u->n_files)
      return -9; /* EBADF */
    fd = u->reg_files[fd];
  }
  switch (s->opcode) {
  case 0: /* NOP */
    return 0;
  case 1: /* READV */
    r = s->off == (uint64_t)-1
            ? readv(fd, (const struct iovec *)(uintptr_t)s->addr, (int)s->len)
            : preadv(fd, (const struct iovec *)(uintptr_t)s->addr, (int)s->len, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  case 2: /* WRITEV */
    r = s->off == (uint64_t)-1
            ? writev(fd, (const struct iovec *)(uintptr_t)s->addr, (int)s->len)
            : pwritev(fd, (const struct iovec *)(uintptr_t)s->addr, (int)s->len, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  case 3: { /* FSYNC */
    int rc = (s->rw_flags & 1) ? fdatasync(fd) : fsync(fd);
    return rc < 0 ? -to_linux_errno(errno) : 0;
  }
  case 8: /* SYNC_FILE_RANGE */
    return hook_sync_file_range(fd, (long long)s->off, (long long)s->len, s->rw_flags);
  case 9: /* SENDMSG */
    return hook_sendmsg(fd, (const void *)(uintptr_t)s->addr, (int)s->rw_flags);
  case 10: /* RECVMSG */
    return hook_recvmsg(fd, (void *)(uintptr_t)s->addr, (int)s->rw_flags);
  case 13: /* ACCEPT */
    return s->rw_flags ? hook_accept4(fd, (void *)(uintptr_t)s->addr, (void *)(uintptr_t)s->off,
                                      (int)s->rw_flags)
                       : hook_accept(fd, (void *)(uintptr_t)s->addr, (void *)(uintptr_t)s->off);
  case 16: /* CONNECT */
    return hook_connect(fd, (const void *)(uintptr_t)s->addr, (long)s->len);
  case 17: { /* FALLOCATE */
    struct stat st;
    if (fstat(fd, &st) < 0)
      return -to_linux_errno(errno);
    off_t end = (off_t)s->off + (off_t)s->addr;
    if (end > st.st_size && ftruncate(fd, end) < 0)
      return -to_linux_errno(errno);
    return 0;
  }
  case 18: /* OPENAT */
    return hook_openat(fd, (const char *)(uintptr_t)s->addr, (int)s->rw_flags, (int)s->len);
  case 19: /* CLOSE */
    return hook_close_fd(fd);
  case 21: /* STATX */
    return hook_statx(fd, (const char *)(uintptr_t)s->addr, (int)s->rw_flags, (unsigned)s->len,
                      (void *)(uintptr_t)s->off);
  case 22: { /* READ (com IOSQE_BUFFER_SELECT opcional) */
    void *ba = (void *)(uintptr_t)s->addr;
    size_t bl = s->len;
    if (s->flags & 0x20) {
      uint64_t pa;
      uint32_t pl, bid;
      if (uring_pop_buf(u, s->buf_index, &pa, &pl, &bid) < 0)
        return -105;
      ba = (void *)(uintptr_t)pa;
      bl = pl;
      u->last_cqe_flags = (bid << 16) | 1; /* IORING_CQE_F_BUFFER */
    }
    r = s->off == (uint64_t)-1 ? read(fd, ba, bl) : pread(fd, ba, bl, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  }
  case 23: /* WRITE */
    r = s->off == (uint64_t)-1 ? write(fd, (void *)(uintptr_t)s->addr, s->len)
                               : pwrite(fd, (void *)(uintptr_t)s->addr, s->len, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  case 24: /* FADVISE */
    return hook_fadvise64(fd, (long)s->off, (long)s->len, (int)s->rw_flags);
  case 25: /* MADVISE */
    return madvise((void *)(uintptr_t)s->addr, (size_t)s->len, (int)s->rw_flags) < 0
               ? -to_linux_errno(errno)
               : 0;
  case 26: /* SEND */
    r = send(fd, (const void *)(uintptr_t)s->addr, (size_t)s->len, (int)s->rw_flags);
    return r < 0 ? -to_linux_errno(errno) : r;
  case 27: /* RECV */
    r = recv(fd, (void *)(uintptr_t)s->addr, (size_t)s->len, (int)s->rw_flags);
    return r < 0 ? -to_linux_errno(errno) : r;
  case 11: { /* TIMEOUT: dorme (worker serial) e respeita count ja pronto */
    if (!s->addr)
      return -14;
    struct timespec *ts = (struct timespec *)(uintptr_t)s->addr;
    uint32_t *tail = (uint32_t *)((char *)u->cq + 4);
    uint32_t *chead = (uint32_t *)((char *)u->cq + 0);
    uint32_t ct = __atomic_load_n(tail, __ATOMIC_ACQUIRE);
    uint32_t ch = __atomic_load_n(chead, __ATOMIC_ACQUIRE);
    if (s->off && ct - ch >= (uint32_t)s->off)
      return 0;
    struct timespec req = *ts;
    if (req.tv_sec < 0 || req.tv_nsec < 0 || req.tv_nsec >= 1000000000L)
      return -22;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t nowv = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
    /* IORING_TIMEOUT_ABS: timespec absoluto em vez de relativo. */
    uint64_t deadline = (s->rw_flags & 2)
                            ? (uint64_t)req.tv_sec * 1000000000ull + (uint64_t)req.tv_nsec
                            : nowv + (uint64_t)req.tv_sec * 1000000000ull + (uint64_t)req.tv_nsec;
    pthread_mutex_lock(&u->lock);
    u->timeout_running = 1;
    u->timeout_udata = s->user_data;
    u->timeout_cancel = 0;
    u->timeout_deadline = deadline;
    pthread_mutex_unlock(&u->lock);
    int canceled = 0;
    for (;;) {
      pthread_mutex_lock(&u->lock);
      deadline = u->timeout_deadline;
      canceled = u->timeout_cancel;
      pthread_mutex_unlock(&u->lock);
      if (canceled)
        break;
      clock_gettime(CLOCK_MONOTONIC, &now);
      uint64_t n = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      if (n >= deadline)
        break;
      uint64_t rem = deadline - n;
      struct timespec sl = {(time_t)(rem / 1000000000ull), (long)(rem % 1000000000ull)};
      if (sl.tv_sec > 0 || sl.tv_nsec > 10000000L) {
        sl.tv_sec = 0;
        sl.tv_nsec = 10000000L;
      }
      nanosleep(&sl, NULL);
    }
    pthread_mutex_lock(&u->lock);
    u->timeout_running = 0;
    pthread_mutex_unlock(&u->lock);
    return canceled ? -125 : -62; /* ECANCELED / ETIME */
  }
  case 12: { /* TIMEOUT_REMOVE: marca timeout ainda nao executado */
    int found = 0;
    pthread_mutex_lock(&u->lock);
    for (unsigned i = 0; i < u->jcount; i++) {
      unsigned pos = (u->jhead + i) % EOM_URING_JOBS;
      if (u->jobs[pos].opcode == 11 && u->jobs[pos].user_data == s->addr) {
        u->jobs[pos].opcode = 0xfe;
        found = 1;
        break;
      }
    }
    pthread_mutex_unlock(&u->lock);
    return found ? 0 : -2; /* ENOENT */
  }
  case 14: {                            /* ASYNC_CANCEL: por user_data ou fd pendente */
    int by_fd = (s->rw_flags & 2) != 0; /* IORING_ASYNC_CANCEL_FD */
    int found = 0;
    pthread_mutex_lock(&u->lock);
    for (unsigned i = 0; i < u->jcount; i++) {
      unsigned pos = (u->jhead + i) % EOM_URING_JOBS;
      eom_uring_sqe_t *j = &u->jobs[pos];
      if ((by_fd && (uint64_t)j->fd == s->addr) || (!by_fd && j->user_data == s->addr)) {
        j->opcode = 0xfe;
        found = 1;
        break;
      }
    }
    pthread_mutex_unlock(&u->lock);
    return found ? 0 : -2; /* ENOENT */
  }
  case 6: { /* POLL_ADD: fatias cancelaveis; len==1 = multishot */
    struct pollfd pf = {fd, 0, 0};
    int multishot = s->len == 1; /* IORING_POLL_ADD_MULTI */
    pthread_mutex_lock(&u->lock);
    u->poll_running = 1;
    u->poll_udata = s->user_data;
    u->poll_events = s->rw_flags;
    u->poll_cancel = 0;
    pthread_mutex_unlock(&u->lock);
    int rc = 0, canceled = 0, last = 0;
    int64_t final_res = 0;
    for (;;) {
      pthread_mutex_lock(&u->lock);
      pf.events = (short)u->poll_events;
      pthread_mutex_unlock(&u->lock);
      rc = poll(&pf, 1, 10);
      pthread_mutex_lock(&u->lock);
      canceled = u->poll_cancel;
      uint64_t cur_udata = u->poll_udata;
      pthread_mutex_unlock(&u->lock);
      if (canceled) {
        final_res = -125;
        break;
      }
      if (rc < 0) {
        final_res = -to_linux_errno(errno);
        break;
      }
      if (rc == 0) {
        last = 0;
        continue;
      } /* condicao sumiu: rearma */
      int rv = (int)(uint16_t)pf.revents;
      if (!multishot || (rv & (POLLERR | POLLHUP | POLLNVAL))) {
        final_res = rv;
        break;
      }
      if (rv != last) {
        uring_post_cqe_flags(u, cur_udata, rv, 2 /* IORING_CQE_F_MORE */);
        last = rv;
      }
      usleep(10000);
    }
    pthread_mutex_lock(&u->lock);
    u->poll_running = 0;
    pthread_mutex_unlock(&u->lock);
    pthread_mutex_lock(&u->lock);
    uint64_t end_udata = u->poll_udata;
    pthread_mutex_unlock(&u->lock);
    if (!multishot) { /* pode ter sido trocado por POLL_UPDATE_USER_DATA */
      uring_post_cqe_flags(u, end_udata, final_res, 0);
      return EOM_URING_NO_CQE;
    }
    uring_post_cqe_flags(u, end_udata, final_res, 0); /* CQE final */
    return EOM_URING_NO_CQE;
  }
  case 20: { /* FILES_UPDATE: atualiza a tabela de arquivos fixos */
    const int *src = (const int *)(uintptr_t)s->addr;
    if (!src)
      return -14;
    for (uint32_t i = 0; i < s->len; i++) {
      uint64_t idx = s->off + i;
      if (idx < u->n_files)
        u->reg_files[idx] = src[i];
    }
    return 0;
  }
  case 31: { /* PROVIDE_BUFFERS: fd = nr, addr = base, len = tamanho */
    unsigned group = s->buf_index;
    if (group >= 16)
      return -22;
    unsigned nr = (unsigned)s->fd;
    for (unsigned i = 0; i < nr && u->pbuf_count[group] < 32; i++) {
      unsigned pos = u->pbuf_count[group]++;
      u->pbuf[group][pos].addr = s->addr + (uint64_t)i * s->len;
      u->pbuf[group][pos].len = s->len;
      u->pbuf[group][pos].bid = (uint32_t)(s->off + i);
    }
    return (int64_t)nr;
  }
  case 32: { /* REMOVE_BUFFERS */
    unsigned group = s->buf_index;
    if (group >= 16)
      return -22;
    unsigned nr = (unsigned)s->fd;
    u->pbuf_count[group] = nr >= u->pbuf_count[group] ? 0 : u->pbuf_count[group] - nr;
    return (int64_t)nr;
  }
  case 34: /* SHUTDOWN */
    return hook_shutdown(fd, (int)s->len);
  case 47: /* SEND_ZC: sem zerocopy, entrega normal + CQE de notificacao */
    r = send(fd, (const void *)(uintptr_t)s->addr, (size_t)s->len, (int)s->rw_flags);
    if (r >= 0) {
      u->last_cqe_flags = 2; /* IORING_CQE_F_MORE */
      u->notif_after = 1;
    }
    return r < 0 ? -to_linux_errno(errno) : r;
  case 48: { /* SENDMSG_ZC */
    long rc = hook_sendmsg(fd, (const void *)(uintptr_t)s->addr, (int)s->rw_flags);
    if (rc >= 0) {
      u->last_cqe_flags = 2;
      u->notif_after = 1;
    }
    return rc;
  }
  case 46:      /* URING_CMD: sem driver */
    return -95; /* EOPNOTSUPP */
  case 40: {    /* MSG_RING: entrega um CQE direto no anel alvo */
    eom_uring_t *t = (s->fd >= 0 && s->fd < EOM_URING_MAX) ? g_uring[s->fd] : NULL;
    if (!t)
      return -9; /* EBADF */
    eom_uring_sqe_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.user_data = s->off; /* dado transportado */
    uring_post_cqe(t, &tmp, (int64_t)s->len);
    return 0;
  }
  case 4: /* READ_FIXED */ {
    if (s->buf_index >= u->n_bufs)
      return -22;
    struct iovec *b = &u->reg_bufs[s->buf_index];
    if ((uint64_t)s->len > b->iov_len || s->addr > b->iov_len - s->len)
      return -22;
    void *dst = (char *)b->iov_base + s->addr;
    r = s->off == (uint64_t)-1 ? read(fd, dst, s->len) : pread(fd, dst, s->len, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  }
  case 5: /* WRITE_FIXED */ {
    if (s->buf_index >= u->n_bufs)
      return -22;
    struct iovec *b = &u->reg_bufs[s->buf_index];
    if ((uint64_t)s->len > b->iov_len || s->addr > b->iov_len - s->len)
      return -22;
    void *src = (char *)b->iov_base + s->addr;
    r = s->off == (uint64_t)-1 ? write(fd, src, s->len) : pwrite(fd, src, s->len, (off_t)s->off);
    return r < 0 ? -to_linux_errno(errno) : r;
  }
  case 28: /* OPENAT2 */
    return hook_openat2(fd, (const char *)(uintptr_t)s->addr, (const void *)(uintptr_t)s->off,
                        s->len);
  case 29: /* EPOLL_CTL */
    return hook_epoll_ctl(fd, (int)s->len, (int)s->off, (void *)(uintptr_t)s->addr);
  case 30: { /* SPLICE */
    long long oi = (long long)s->addr3, oo = (long long)s->off;
    return hook_splice(s->splice_fd_in, oi == -1 ? NULL : &oi, fd, oo == -1 ? NULL : &oo, s->len,
                       s->rw_flags);
  }
  case 33: /* TEE */
    return hook_tee(s->splice_fd_in, fd, s->len, s->rw_flags);
  case 35: /* RENAMEAT */
    return hook_renameat2(fd, (const char *)(uintptr_t)s->addr, (int)s->len,
                          (const char *)(uintptr_t)s->off, s->rw_flags);
  case 36: /* UNLINKAT */
    return hook_unlinkat(fd, (const char *)(uintptr_t)s->addr, (int)s->rw_flags);
  case 37: /* MKDIRAT */
    return hook_mkdirat(fd, (const char *)(uintptr_t)s->addr, (int)s->len);
  case 38: /* SYMLINKAT */
    return hook_symlinkat((const char *)(uintptr_t)s->addr, fd, (const char *)(uintptr_t)s->off);
  case 39: /* LINKAT */
    return hook_linkat(fd, (const char *)(uintptr_t)s->addr, (int)s->len,
                       (const char *)(uintptr_t)s->off, (int)s->rw_flags);
  case 41: /* FSETXATTR */
    return hook_fsetxattr(fd, (const char *)(uintptr_t)s->addr, (const void *)(uintptr_t)s->off,
                          s->len, (int)s->rw_flags);
  case 42: /* SETXATTR */
    return hook_setxattr((const char *)(uintptr_t)s->addr3, (const char *)(uintptr_t)s->addr,
                         (const void *)(uintptr_t)s->off, s->len, (int)s->rw_flags);
  case 43: /* FGETXATTR */
    return hook_fgetxattr(fd, (const char *)(uintptr_t)s->addr, (void *)(uintptr_t)s->off, s->len);
  case 44: /* GETXATTR */
    return hook_getxattr((const char *)(uintptr_t)s->addr3, (const char *)(uintptr_t)s->addr,
                         (void *)(uintptr_t)s->off, s->len);
  case 45: /* SOCKET */
    return hook_socket((int)s->fd, (int)s->off, (int)s->len);
  default:
    return -22; /* EINVAL */
  }
}
static void uring_post_cqe_flags(eom_uring_t *u, uint64_t user_data, int64_t res, uint32_t cflags) {
  pthread_mutex_lock(&u->lock);
  uint32_t *tail = (uint32_t *)((char *)u->cq + 4);
  uint32_t ct = __atomic_load_n(tail, __ATOMIC_RELAXED);
  eom_uring_cqe_t *cqe = (eom_uring_cqe_t *)((char *)u->cq + 24) + (ct & u->cq_mask);
  cqe->user_data = user_data;
  cqe->res = (int32_t)res;
  cqe->flags = cflags;
  __atomic_store_n(tail, ct + 1, __ATOMIC_RELEASE);
  pthread_cond_broadcast(&u->cond);
  int efd = u->eventfd;
  pthread_mutex_unlock(&u->lock);
  if (efd >= 0) { /* IORING_REGISTER_EVENTFD: avisa o eventfd do convidado */
    int wr = eom_eventfd_write_end(efd);
    if (wr >= 0) {
      uint64_t one = 1;
      ssize_t w = write(wr, &one, sizeof(one));
      (void)w;
    }
  }
}
static void uring_post_cqe(eom_uring_t *u, const eom_uring_sqe_t *s, int64_t res) {
  if ((s->flags & 0x40) && res >= 0) /* IOSQE_CQE_SKIP_SUCCESS */
    return;
  uring_post_cqe_flags(u, s->user_data, res, 0);
}
static void uring_post_cqe2(eom_uring_t *u, const eom_uring_sqe_t *s, int64_t res,
                            uint32_t cflags) {
  if ((s->flags & 0x40) && res >= 0) /* IOSQE_CQE_SKIP_SUCCESS */
    return;
  uring_post_cqe_flags(u, s->user_data, res, cflags);
}
static void *uring_worker(void *arg) {
  eom_uring_t *u = arg;
  int chain_cancel = 0;
  pthread_setname_np("eom-uring");
  for (;;) {
    pthread_mutex_lock(&u->lock);
    while (!u->jcount && !u->stop)
      pthread_cond_wait(&u->cond, &u->lock);
    if (!u->jcount && u->stop) {
      pthread_mutex_unlock(&u->lock);
      break;
    }
    eom_uring_sqe_t s = u->jobs[u->jhead];
    u->jhead = (u->jhead + 1) % EOM_URING_JOBS;
    u->jcount--;
    pthread_cond_broadcast(&u->cond);
    pthread_mutex_unlock(&u->lock);
    if (s.opcode == 0xfe) {        /* marcado por ASYNC_CANCEL/TIMEOUT_REMOVE */
      uring_post_cqe(u, &s, -125); /* ECANCELED */
      continue;
    }
    if (chain_cancel) {   /* IOSQE_IO_LINK: elo seguinte cancelado */
      int64_t res = -125; /* ECANCELED */
      if (!(s.flags & 4))
        chain_cancel = 0;
      uring_post_cqe(u, &s, res);
      continue;
    }
    u->last_cqe_flags = 0;
    u->notif_after = 0;
    int64_t res = uring_exec(u, &s);
    if (res == EOM_URING_NO_CQE)
      continue; /* CQE ja publicado pelo hook */
    if (res < 0 && (s.flags & 4))
      chain_cancel = 1;
    uring_post_cqe2(u, &s, res, u->last_cqe_flags);
    if (u->notif_after) { /* par MORE/NOTIF do SEND_ZC */
      uring_post_cqe_flags(u, s.user_data, 0, 8 /* IORING_CQE_F_NOTIF */);
      u->notif_after = 0;
    }
  }
  uring_release(u);
  return NULL;
}
long hook_io_uring_setup(unsigned entries, void *params) {
  if (!params)
    return fail(14);
  if (!entries)
    return fail(22);
  if (entries > 1024)
    entries = 1024;
  unsigned e = 1;
  while (e < entries)
    e <<= 1;
  entries = e;
  unsigned cqe = entries * 2;
  {
    uint32_t req_flags = 0, req_cqe = 0;
    memcpy(&req_cqe, (char *)params + 4, 4);   /* cq_entries */
    memcpy(&req_flags, (char *)params + 8, 4); /* flags */
    if ((req_flags & 8) && req_cqe > cqe) {    /* IORING_SETUP_CQSIZE */
      unsigned c = 1;
      while (c < req_cqe)
        c <<= 1;
      if (c > 4096)
        c = 4096;
      cqe = c;
    }
  }
  const char *tmp = eom_tmp_root();
  if (!tmp || !*tmp)
    return fail(2);
  char path[EOM_PATH_CAP];
  snprintf(path, sizeof(path), "%s/uring.%d.%u", tmp, getpid(), g_uring_seq++);
  int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    return RET(-1);
  unlink(path);
  if (fd >= EOM_URING_MAX) {
    close(fd);
    return fail(24);
  }
  if (ftruncate(fd, EOM_URING_SQE_OFF + (off_t)entries * 64) < 0) {
    int er = errno;
    close(fd);
    errno = er;
    return RET(-1);
  }
  eom_uring_t *u = calloc(1, sizeof(*u));
  if (!u) {
    close(fd);
    return fail(12);
  }
  pthread_mutex_init(&u->lock, NULL);
  pthread_cond_init(&u->cond, NULL);
  u->entries = entries;
  u->sq_entries = entries;
  u->cq_entries = cqe;
  u->sq_mask = entries - 1;
  u->cq_mask = cqe - 1;
  u->sq = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, EOM_URING_SQ_OFF);
  u->cq = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, EOM_URING_CQ_OFF);
  u->sqes =
      mmap(NULL, (size_t)entries * 64, PROT_READ | PROT_WRITE, MAP_SHARED, fd, EOM_URING_SQE_OFF);
  if (u->sq == MAP_FAILED || u->cq == MAP_FAILED || u->sqes == MAP_FAILED) {
    int er = errno;
    if (u->sq != MAP_FAILED)
      munmap(u->sq, 0x10000);
    if (u->cq != MAP_FAILED)
      munmap(u->cq, 0x20000);
    if (u->sqes != MAP_FAILED)
      munmap(u->sqes, (size_t)entries * 64);
    pthread_mutex_destroy(&u->lock);
    pthread_cond_destroy(&u->cond);
    free(u);
    close(fd);
    errno = er;
    return RET(-1);
  }
  uint32_t *s32 = u->sq, *c32 = u->cq;
  s32[0] = s32[1] = 0;
  s32[2] = u->sq_mask;
  s32[3] = entries;
  s32[4] = s32[5] = 0;
  for (unsigned i = 0; i < entries; i++)
    s32[6 + i] = i; /* sq_array */
  c32[0] = c32[1] = 0;
  c32[2] = u->cq_mask;
  c32[3] = cqe;
  c32[4] = c32[5] = 0;
  u->refs = 2; /* fd + worker */
  g_uring[fd] = u;
  if (pthread_create(&u->worker, NULL, uring_worker, u) != 0) {
    g_uring[fd] = NULL;
    u->refs = 1;
    uring_release(u);
    close(fd);
    return fail(11);
  }
  pthread_detach(u->worker);
  struct eom_uring_params *p = params;
  memset(p, 0, sizeof(*p));
  p->sq_entries = entries;
  p->cq_entries = cqe;
  p->sq_off.head = 0;
  p->sq_off.tail = 4;
  p->sq_off.ring_mask = 8;
  p->sq_off.ring_entries = 12;
  p->sq_off.flags = 16;
  p->sq_off.dropped = 20;
  p->sq_off.array = 24;
  p->cq_off.head = 0;
  p->cq_off.tail = 4;
  p->cq_off.ring_mask = 8;
  p->cq_off.ring_entries = 12;
  p->cq_off.overflow = 16;
  p->cq_off.flags = 20;
  p->cq_off.cqes = 24;
  return fd;
}
long hook_io_uring_enter(unsigned fd, unsigned to_submit, unsigned min_complete, unsigned flags,
                         const void *sig, size_t sigsz) {
  (void)sig;
  (void)sigsz;
  if (!io_uring_is_ring((int)fd))
    return fail(9);
  eom_uring_t *u = g_uring[fd];
  uint32_t *sq = u->sq;
  uint32_t *sq_array = (uint32_t *)((char *)u->sq + 24);
  unsigned done = 0;
  for (unsigned n = 0; n < to_submit; n++) {
    uint32_t head = __atomic_load_n(&sq[0], __ATOMIC_ACQUIRE);
    uint32_t tail = __atomic_load_n(&sq[1], __ATOMIC_ACQUIRE);
    if (head == tail)
      break;
    uint32_t idx = __atomic_load_n(&sq_array[head & u->sq_mask], __ATOMIC_RELAXED);
    eom_uring_sqe_t s;
    memcpy(&s, (char *)u->sqes + (size_t)idx * 64, sizeof(s));
    if (s.opcode == 12 || s.opcode == 7) { /* TIMEOUT_REMOVE / POLL_REMOVE */
      int found = 0;
      pthread_mutex_lock(&u->lock);
      if (s.opcode == 12) {
        if (u->timeout_running && u->timeout_udata == s.addr) {
          if (s.rw_flags & 1) { /* IORING_TIMEOUT_UPDATE */
            struct timespec *nts = (struct timespec *)(uintptr_t)s.off;
            if (nts) {
              struct timespec now;
              clock_gettime(CLOCK_MONOTONIC, &now);
              uint64_t nowv = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
              u->timeout_deadline =
                  (s.rw_flags & 2)
                      ? (uint64_t)nts->tv_sec * 1000000000ull + (uint64_t)nts->tv_nsec
                      : nowv + (uint64_t)nts->tv_sec * 1000000000ull + (uint64_t)nts->tv_nsec;
              found = 1;
            }
          } else {
            u->timeout_cancel = 1;
            found = 1;
          }
        }
      } else {
        if (u->poll_running && u->poll_udata == s.addr) {
          if (s.len & (2 | 4)) { /* IORING_POLL_UPDATE_* em sqe->len */
            if (s.len & 4)
              u->poll_udata = s.off; /* novo user_data */
            if (s.len & 2)
              u->poll_events = (uint32_t)s.rw_flags; /* mascara */
            found = 1;
          } else {
            u->poll_cancel = 1;
            found = 1;
          }
        }
      }
      if (!found) {
        for (unsigned i = 0; i < u->jcount; i++) {
          unsigned pos = (u->jhead + i) % EOM_URING_JOBS;
          eom_uring_sqe_t *j = &u->jobs[pos];
          if (j->user_data == s.addr && j->opcode == (s.opcode == 12 ? 11u : 6u)) {
            j->opcode = 0xfe;
            found = 1;
            break;
          }
        }
      }
      pthread_mutex_unlock(&u->lock);
      uring_post_cqe(u, &s, found ? 0 : -2); /* ENOENT se nao achou */
      __atomic_store_n(&sq[0], head + 1, __ATOMIC_RELEASE);
      done++;
      continue;
    }
    for (;;) {
      pthread_mutex_lock(&u->lock);
      if (u->jcount < EOM_URING_JOBS) {
        unsigned pos = (u->jhead + u->jcount) % EOM_URING_JOBS;
        u->jobs[pos] = s;
        u->jcount++;
        pthread_cond_broadcast(&u->cond);
        pthread_mutex_unlock(&u->lock);
        break;
      }
      pthread_mutex_unlock(&u->lock);
      usleep(1000); /* fila cheia: o worker esta ocupado */
    }
    __atomic_store_n(&sq[0], head + 1, __ATOMIC_RELEASE);
    done++;
  }
  if ((flags & 1) && min_complete) { /* IORING_ENTER_GETEVENTS */
    uint32_t *cq = u->cq;
    pthread_mutex_lock(&u->lock);
    for (;;) {
      uint32_t ct = __atomic_load_n(&cq[1], __ATOMIC_ACQUIRE);
      uint32_t ch = __atomic_load_n(&cq[0], __ATOMIC_ACQUIRE);
      if (ct - ch >= min_complete)
        break;
      pthread_cond_wait(&u->cond, &u->lock);
    }
    pthread_mutex_unlock(&u->lock);
  }
  return done;
}
long hook_io_uring_register(unsigned fd, unsigned opcode, void *arg, unsigned nr_args) {
  if (!io_uring_is_ring((int)fd))
    return fail(9);
  (void)arg;
  (void)nr_args;
  eom_uring_t *u = g_uring[fd];
  switch (opcode) {
  case 0: { /* IORING_REGISTER_BUFFERS */
    const struct iovec *iov = arg;
    if (!iov || nr_args > 16)
      return fail(12);
    memcpy(u->reg_bufs, iov, nr_args * sizeof(u->reg_bufs[0]));
    u->n_bufs = nr_args;
    return 0;
  }
  case 1: /* IORING_UNREGISTER_BUFFERS */
    u->n_bufs = 0;
    return 0;
  case 2: { /* IORING_REGISTER_FILES */
    const int *fds = arg;
    if (!fds || nr_args > 64)
      return fail(12);
    memcpy(u->reg_files, fds, nr_args * sizeof(u->reg_files[0]));
    u->n_files = nr_args;
    return 0;
  }
  case 3: /* IORING_UNREGISTER_FILES */
    u->n_files = 0;
    return 0;
  case 4: /* IORING_REGISTER_EVENTFD */
  case 7: /* IORING_REGISTER_EVENTFD_ASYNC */
    u->eventfd = arg ? *(const int *)arg : -1;
    return 0;
  case 5: /* IORING_UNREGISTER_EVENTFD */
    u->eventfd = -1;
    return 0;
  case 6: { /* IORING_REGISTER_FILES_UPDATE */
    struct {
      uint32_t offset;
      int32_t resv;
      uint64_t fds;
    } *up = arg;
    if (!up || !up->fds)
      return fail(14);
    const int *fds = (const int *)(uintptr_t)up->fds;
    for (unsigned i = 0; i < nr_args; i++) {
      uint64_t idx = up->offset + i;
      if (idx < u->n_files)
        u->reg_files[idx] = fds[i];
    }
    return 0;
  }
  case 8: { /* IORING_REGISTER_PROBE */
    struct eom_uring_probe {
      uint8_t last_op, ops_len;
      uint16_t resv;
      uint32_t resv2[3];
      struct {
        uint8_t op, resv;
        uint16_t flags;
        uint32_t resv2;
      } ops[];
    } *pb = arg;
    if (!pb)
      return fail(14);
    unsigned n = nr_args > 64 ? 64 : nr_args;
    pb->last_op = 45;
    pb->ops_len = (uint8_t)n;
    pb->resv = 0;
    memset(pb->resv2, 0, sizeof(pb->resv2));
    for (unsigned i = 0; i < n; i++) {
      pb->ops[i].op = (uint8_t)i;
      pb->ops[i].resv = 0;
      pb->ops[i].flags = (uint16_t)(uring_op_supported(i) ? 1 : 0);
      pb->ops[i].resv2 = 0;
    }
    return 0;
  }
  case 9: /* IORING_REGISTER_PERSONALITY */
    return 1;
  case 10: /* IORING_UNREGISTER_PERSONALITY */
    return 0;
  case 11: /* IORING_REGISTER_RESTRICTIONS: nao aplicadas */
    return fail(95);
  case 12: /* IORING_REGISTER_ENABLE_RINGS */
  case 13:
  case 14:
  case 15:
  case 16: /* FILES2/UPDATE2/BUFFERS2/UPDATE */
  case 17:
  case 18:
  case 19: /* IOWQ affinity / max workers */
  case 20:
  case 21: /* RING_FDS */
  case 25: /* FILE_ALLOC_RANGE */
    return 0;
  case 22:
  case 23: /* PBUF_RING */
  case 24: /* SYNC_CANCEL */
    return fail(95);
  default:
    return fail(22);
  }
}

/* ---- ptrace: subconjunto para o proprio processo --------------------
 * TRACEME, PEEK/POKE e GETREGS/SETREGS (arm64) a partir da save frame da
 * trampoline. Attach/detach/cont em outros processos exigem task port. */
long hook_ptrace(int request, int pid, void *addr, void *data, unsigned long unused_x4,
                 unsigned long unused_x5, unsigned long resume_pc, void *frame) {
  (void)unused_x4;
  (void)unused_x5;
  if (pid != 0 && pid != getpid())
    return fail(1); /* EPERM */
  switch (request) {
  case 0: /* PTRACE_TRACEME */
    return 0;
  case 3:
  case 6: { /* PEEKUSER/POKEUSER: offset no struct user */
    uint64_t regs[34];
    long r = hook_ptrace(request == 3 ? 12 : 13, pid, NULL, regs, 0, 0, resume_pc, frame);
    if (r < 0)
      return r;
    if ((unsigned long)addr % 8 || addr >= (void *)(34 * 8))
      return fail(5);
    unsigned idx = (unsigned long)addr / 8;
    if (request == 3)
      return (long)regs[idx];
    regs[idx] = (long)data;
    return hook_ptrace(13, pid, NULL, regs, 0, 0, resume_pc, frame);
  }
  case 1:
  case 2: { /* PEEKTEXT/PEEKDATA */
    if (!guest_addr_access(addr, sizeof(long), 1))
      return fail(5); /* EIO */
    long v;
    memcpy(&v, addr, sizeof(v));
    return v;
  }
  case 4:
  case 5: { /* POKETEXT/POKEDATA */
    if (!guest_addr_access(addr, sizeof(long), 2))
      return fail(5); /* EIO */
    long v = (long)data;
    memcpy(addr, &v, sizeof(v));
    return 0;
  }
  case 12:
  case 13: { /* GETREGS/SETREGS */
    if (!data)
      return fail(14);
#if defined(__aarch64__) || defined(__arm64__)
    uint64_t *sa = frame ? (uint64_t *)frame : (uint64_t *)cur_save_frame();
    if (!sa)
      return fail(3);
    uint64_t *r = data; /* struct user_regs_struct: x0..x30, sp, pc, pstate */
    if (request == 12) {
      r[0] = 0; /* x0 nao e preservado pela trampoline */
      r[1] = sa[256 / 8];
      for (int i = 2; i <= 27; i++)
        r[i] = sa[(272 + (i - 2) * 8) / 8];
      r[28] = sa[480 / 8] ? *(uint64_t *)(uintptr_t)sa[480 / 8] : 0;
      r[29] = sa[488 / 8];
      r[30] = sa[496 / 8];
      r[31] = sa[536 / 8];
      r[32] = resume_pc;
      r[33] = 0; /* pstate */
    } else {
      sa[256 / 8] = r[1];
      for (int i = 2; i <= 27; i++)
        sa[(272 + (i - 2) * 8) / 8] = r[i];
      if (sa[480 / 8])
        *(uint64_t *)(uintptr_t)sa[480 / 8] = r[28];
      sa[488 / 8] = r[29];
      sa[496 / 8] = r[30];
      sa[536 / 8] = r[31];
      /* x0, pc e pstate nao sao aplicaveis pela trampoline. */
    }
    return 0;
#else
    (void)resume_pc;
    (void)frame;
    return fail(3); /* ESRCH: sem frame de registradores nesta metade */
#endif
  }
  case 0x4204:
  case 0x4205: { /* GETREGSET/SETREGSET */
    if (!data)
      return fail(14);
    struct iovec *iov = data;
    if (!iov->iov_base)
      return fail(14);
    if ((int)addr == 2) { /* NT_PRFPREG: fpsimd do aarch64 */
#if defined(__aarch64__) || defined(__arm64__)
      if (iov->iov_len < 520)
        return fail(22);
      uint64_t *sa = frame ? (uint64_t *)frame : (uint64_t *)cur_save_frame();
      if (!sa)
        return fail(3);
      unsigned char *fp = iov->iov_base;
      if (request == 0x4204) {
        memcpy(fp, sa, 128);                     /* q0-q7  @0 */
        memcpy(fp + 128, (char *)sa + 768, 384); /* q8-q31 @768 */
        uint64_t fpsr = 0, fpcr = 0;
        __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr));
        __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
        memcpy(fp + 512, &fpsr, 4);
        memcpy(fp + 516, &fpcr, 4);
      } else {
        memcpy(sa, fp, 128);
        memcpy((char *)sa + 768, fp + 128, 384);
        uint32_t fpsr = 0, fpcr = 0;
        memcpy(&fpsr, fp + 512, 4);
        memcpy(&fpcr, fp + 516, 4);
        __asm__ volatile("msr fpsr, %0" ::"r"((uint64_t)fpsr));
        __asm__ volatile("msr fpcr, %0" ::"r"((uint64_t)fpcr));
      }
      iov->iov_len = 520;
      return 0;
#else
      (void)resume_pc;
      (void)frame;
      return fail(3);
#endif
    }
    if ((int)addr == 6) { /* NT_ARM_SYSTEM_CALL: x8 (numero da syscall) */
#if defined(__aarch64__) || defined(__arm64__)
      uint64_t *sa = frame ? (uint64_t *)frame : (uint64_t *)cur_save_frame();
      if (!sa)
        return fail(3);
      if (iov->iov_len < 4)
        return fail(22);
      int *sc = iov->iov_base;
      if (request == 0x4204)
        *sc = (int)sa[320 / 8];
      else
        sa[320 / 8] = (uint32_t)*sc;
      iov->iov_len = 4;
      return 0;
#else
      return fail(3);
#endif
    }
    if ((int)addr == 5) { /* NT_ARM_TLS */
#if defined(__aarch64__) || defined(__arm64__)
      uint64_t *sa = frame ? (uint64_t *)frame : (uint64_t *)cur_save_frame();
      if (!sa)
        return fail(3);
      if (iov->iov_len < 8)
        return fail(22);
      uint64_t *tls = iov->iov_base;
      if (request == 0x4204)
        *tls = sa[512 / 8]; /* TP do convidado na entrada */
      else
        sa[512 / 8] = *tls;
      iov->iov_len = 8;
      return 0;
#else
      return fail(3);
#endif
    }
    if ((int)addr != 1)
      return fail(22); /* so NT_PRSTATUS/NT_PRFPREG */
    if (iov->iov_len < 27 * 8)
      return fail(22);
    return hook_ptrace(request == 0x4204 ? 12 : 13, pid, NULL, iov->iov_base, 0, 0, resume_pc,
                       frame);
  }
  case 7:        /* PTRACE_CONT */
  case 9:        /* PTRACE_KILL */
  case 17:       /* PTRACE_DETACH */
  case 22:       /* PTRACE_SYSCALL */
  case 24:       /* PTRACE_SINGLESTEP */
  case 0x4200:   /* PTRACE_SETOPTIONS */
  case 0x4202:   /* PTRACE_GETEVENTMSG */
    return 0;    /* nao ha parada real: controle vira no-op */
  case 0x420e: { /* PTRACE_GET_SYSCALL_INFO */
    if (!data)
      return fail(14);
    size_t cap = (size_t)addr;
    unsigned char *b = data;
    size_t n = cap < 88 ? cap : 88;
    memset(b, 0, n);
    b[0] = 0;                   /* PTRACE_SYSCALL_INFO_NONE */
    uint32_t arch = 0xC00000B7; /* AUDIT_ARCH_AARCH64 */
#if !defined(__aarch64__) && !defined(__arm64__)
    arch = 0xC000003E; /* AUDIT_ARCH_X86_64 */
#endif
    memcpy(b + 4, &arch, 4);
    uint64_t ip = resume_pc, sp = 0;
#if defined(__aarch64__) || defined(__arm64__)
    if (frame)
      sp = ((uint64_t *)frame)[536 / 8];
#endif
    memcpy(b + 8, &ip, 8);
    memcpy(b + 16, &sp, 8);
    return (long)n;
  }
  case 0x4209: { /* PTRACE_PEEKSIGINFO: nao remove da fila */
    if (!addr || !data)
      return fail(14);
    const unsigned char *args = addr;
    uint64_t off;
    uint32_t flags;
    int32_t nr;
    memcpy(&off, args, 8);
    memcpy(&flags, args + 8, 4);
    memcpy(&nr, args + 12, 4);
    if (flags || off || nr <= 0 || !g_last_sig_valid)
      return 0;
    memcpy(data, g_last_siginfo, sizeof(g_last_siginfo));
    return 1;
  }
  case 0x4208: /* PTRACE_LISTEN */
  case 0x420c: /* PTRACE_SYSEMU */
  case 0x420d: /* PTRACE_SYSEMU_SINGLESTEP */
  case 21:     /* PTRACE_OLDSETOPTIONS */
    return 0;  /* sem parada real: no-op */
  case 0x420a: /* PTRACE_GETSIGMASK */
    if ((size_t)addr != 8 || !data)
      return fail(22);
    return hook_rt_sigprocmask(0, NULL, data, 8);
  case 0x420b: /* PTRACE_SETSIGMASK */
    if ((size_t)addr != 8 || !data)
      return fail(22);
    return hook_rt_sigprocmask(2, data, NULL, 8);
  case 0x4201: /* PTRACE_GETSIGINFO */
    if (!data)
      return fail(14);
    if (!g_last_sig_valid)
      return fail(22);
    memcpy(data, g_last_siginfo, sizeof(g_last_siginfo));
    return 0;
  case 0x4203:       /* PTRACE_SETSIGINFO */
    return fail(22); /* EINVAL: sem sinal de parada para substituir */
  default:
    return fail(1); /* EPERM */
  }
}

/* perf_event_open: so contadores de software tem equivalente no host. */
long hook_perf_event_open(void *attr_ptr, int pid, int cpu, int group_fd, unsigned long flags) {
  (void)group_fd;
  (void)flags;
  if (!attr_ptr)
    return fail(14);
  const unsigned char *a = attr_ptr;
  uint32_t type = 0, size = 0;
  uint64_t config = 0, read_format = 0;
  memcpy(&type, a + 0, 4);
  memcpy(&size, a + 4, 4);
  if (size < 64)
    return fail(22);
  memcpy(&config, a + 8, 8);
  memcpy(&read_format, a + 32, 8);
  if (type != 1 /* PERF_TYPE_SOFTWARE */)
    return fail(1); /* EPERM */
  int p[2];
  if (eom_host_pipe2(p, O_CLOEXEC) < 0)
    return RET(-1);
  if (p[0] >= EOM_PERF_MAX) {
    close(p[0]);
    close(p[1]);
    return fail(24);
  }
  memset(&g_perf[p[0]], 0, sizeof(g_perf[p[0]]));
  g_perf[p[0]].valid = 1;
  g_perf[p[0]].enabled = 1;
  g_perf[p[0]].type = type;
  g_perf[p[0]].config = (uint32_t)config;
  g_perf[p[0]].read_format = read_format;
  g_perf[p[0]].id = g_perf_next_id++;
  g_perf[p[0]].pid = pid;
  g_perf[p[0]].cpu = cpu;
  fcntl(p[1], F_SETFL, fcntl(p[1], F_GETFL) | O_NONBLOCK);
  return p[0];
}
/* ---- bpf: mapas hash/array + interpretador eBPF de um subconjunto ----
 * Mapas e programas sao indexados por um fd (read end de um pipe interno).
 * O interpretador cobre ALU32/64, LDX/STX/ST, LD IMM64 (inclusive
 * BPF_PSEUDO_MAP_FD), saltos condicionais, CALL de helpers de mapa/tempo e
 * EXIT. BPF_PROG_TEST_RUN executa com r1 apontando para data_in. */
#define EOM_BPF_MAX 64
#define EOM_BPF_INSNS 4096
#define EOM_BPF_MAP_HASH 1
#define EOM_BPF_MAP_ARRAY 2

struct eom_bpf_insn {
  uint8_t code;
  uint8_t dst_src;
  int16_t off;
  int32_t imm;
};
typedef struct {
  int refs;
  uint32_t id;
  uint32_t type, key_size, value_size, max_entries;
  uint32_t stride; /* bytes por elemento guardado (percpu: vs*ncpu) */
  unsigned qcount; /* filas/pilhas: elementos em vals[0..qcount) */
  unsigned evict;  /* LRU: proximo slot a descartar */
  unsigned char *keys, *vals, *used;
} eom_bpf_map_t;
typedef struct {
  int refs;
  uint32_t id;
  uint32_t type, insn_cnt;
  struct eom_bpf_insn *insns;
} eom_bpf_prog_t;
static eom_bpf_map_t *g_bpf_maps[EOM_BPF_MAX];
static eom_bpf_prog_t *g_bpf_progs[EOM_BPF_MAX];
/* -1 = sem pipe de escrita: zero-fill faria bpf_close() fechar fd 0. */
static int g_bpf_wr[EOM_BPF_MAX] = {[0 ... EOM_BPF_MAX - 1] = -1};
static uint32_t g_bpf_next_id = 1;

static void bpf_close(int fd) {
  if (fd < 0 || fd >= EOM_BPF_MAX)
    return;
  if (g_bpf_wr[fd] >= 0) {
    close(g_bpf_wr[fd]);
    g_bpf_wr[fd] = -1;
  }
  if (g_bpf_maps[fd]) {
    eom_bpf_map_t *m = g_bpf_maps[fd];
    g_bpf_maps[fd] = NULL;
    if (--m->refs <= 0) {
      free(m->keys);
      free(m->vals);
      free(m->used);
      free(m);
    }
  }
  if (g_bpf_progs[fd]) {
    eom_bpf_prog_t *p = g_bpf_progs[fd];
    g_bpf_progs[fd] = NULL;
    if (--p->refs <= 0) {
      free(p->insns);
      free(p);
    }
  }
}
static int bpf_fd_new(void) {
  int p[2];
  if (eom_host_pipe2(p, O_CLOEXEC) < 0)
    return -1;
  if (p[0] >= EOM_BPF_MAX) {
    close(p[0]);
    close(p[1]);
    errno = EMFILE;
    return -1;
  }
  int fl = fcntl(p[1], F_GETFL);
  fcntl(p[1], F_SETFL, fl | O_NONBLOCK);
  g_bpf_wr[p[0]] = p[1];
  return p[0];
}
static uint32_t bpf_attr_u32(const void *a, size_t off) {
  uint32_t v;
  memcpy(&v, (const char *)a + off, 4);
  return v;
}
static uint64_t bpf_attr_u64(const void *a, size_t off) {
  uint64_t v;
  memcpy(&v, (const char *)a + off, 8);
  return v;
}
static void bpf_attr_set_u32(void *a, size_t off, uint32_t v) { memcpy((char *)a + off, &v, 4); }
/* LPM_TRIE: compara os primeiros plen bits de dois blocos de dados. */
static int lpm_match(const unsigned char *a, const unsigned char *b, uint32_t plen,
                     uint32_t bytes) {
  uint32_t full = plen / 8, rem = plen % 8;
  if (full > bytes)
    return 0;
  if (full && memcmp(a, b, full))
    return 0;
  if (rem && full < bytes) {
    unsigned char mask = (unsigned char)(0xff << (8 - rem));
    if ((a[full] ^ b[full]) & mask)
      return 0;
  }
  return 1;
}
static int bpf_map_find_exact(eom_bpf_map_t *m, const void *key) {
  for (unsigned i = 0; i < m->max_entries; i++)
    if (m->used[i] && !memcmp(m->keys + (size_t)i * m->key_size, key, m->key_size))
      return (int)i;
  return -1;
}
static int bpf_map_find(eom_bpf_map_t *m, const void *key) {
  if (m->type == 11 /* LPM_TRIE */) {
    uint32_t lpl;
    memcpy(&lpl, key, 4);
    int best = -1;
    uint32_t bestlen = 0, bytes = m->key_size - 4;
    for (unsigned i = 0; i < m->max_entries; i++) {
      if (!m->used[i])
        continue;
      const unsigned char *ek = m->keys + (size_t)i * m->key_size;
      uint32_t epl;
      memcpy(&epl, ek, 4);
      if (epl > lpl)
        continue;
      if (best >= 0 && epl <= bestlen)
        continue;
      if (!lpm_match(ek + 4, (const unsigned char *)key + 4, epl, bytes))
        continue;
      best = (int)i;
      bestlen = epl;
    }
    return best;
  }
  if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 /* PROG_ARRAY */ ||
      m->type == 4 /* PERF_EVENT_ARRAY */ || m->type == 8 /* CGROUP_ARRAY */ ||
      m->type == 6 /* PERCPU_ARRAY */) {
    uint32_t idx;
    memcpy(&idx, key, 4);
    /* Arrays sao pre-alocados: qualquer indice valido existe (valor 0). */
    return idx < m->max_entries ? (int)idx : -1;
  }
  for (unsigned i = 0; i < m->max_entries; i++)
    if (m->used[i] && !memcmp(m->keys + (size_t)i * m->key_size, key, m->key_size))
      return (int)i;
  return -1;
}
static int bpf_map_free(eom_bpf_map_t *m) {
  for (unsigned i = 0; i < m->max_entries; i++)
    if (!m->used[i])
      return (int)i;
  return -1;
}
static int bpf_map_update(eom_bpf_map_t *m, const void *key, const void *val, uint64_t flags) {
  int pos = m->type == 11 ? bpf_map_find_exact(m, key) : bpf_map_find(m, key);
  if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 /* PROG_ARRAY */ ||
      m->type == 6 /* PERCPU_ARRAY */) {
    uint32_t idx;
    memcpy(&idx, key, 4);
    if (idx >= m->max_entries)
      return -2; /* ENOENT */
    pos = (int)idx;
  }
  if (pos >= 0) {
    if (flags == 1)
      return -17; /* BPF_NOEXIST -> EEXIST */
  } else {
    if (flags == 2)
      return -2; /* BPF_EXIST -> ENOENT */
    pos = bpf_map_free(m);
    if (pos < 0) {
      if (m->type != 9 /* LRU_HASH */)
        return -7;                              /* E2BIG */
      pos = (int)(m->evict++ % m->max_entries); /* descarta o mais antigo */
      memcpy(m->keys + (size_t)pos * m->key_size, key, m->key_size);
      m->used[pos] = 1;
    } else {
      memcpy(m->keys + (size_t)pos * m->key_size, key, m->key_size);
      m->used[pos] = 1;
    }
  }
  memcpy(m->vals + (size_t)pos * m->stride, val, m->stride);
  return 0;
}

static eom_bpf_map_t *bpf_map_from_reg(uint64_t v) {
  int fd = (int)(uint32_t)v;
  if (fd >= 0 && fd < EOM_BPF_MAX && g_bpf_maps[fd])
    return g_bpf_maps[fd];
  /* map-of-maps: r0 do lookup e um ponteiro para o id do mapa interno. */
  for (int i = 0; i < EOM_BPF_MAX; i++) {
    eom_bpf_map_t *m = g_bpf_maps[i];
    if (!m || !m->vals)
      continue;
    uintptr_t lo = (uintptr_t)m->vals;
    uintptr_t hi = lo + (uintptr_t)m->max_entries * m->stride;
    if (v < lo || v + 4 > hi)
      continue;
    uint32_t id = 0;
    memcpy(&id, (void *)(uintptr_t)v, 4);
    for (int j = 0; j < EOM_BPF_MAX; j++)
      if (g_bpf_maps[j] && g_bpf_maps[j]->id == id)
        return g_bpf_maps[j];
    return NULL;
  }
  return NULL;
}

/* Executa um programa; devolve o valor de r0 no EXIT (ou -1/EINVAL). */
/* Soma estilo internet checksum (16 bits, sem dobrar no final). */
static uint32_t eom_csum_partial(const void *d, unsigned n, uint32_t sum) {
  const uint16_t *p = d;
  while (n > 1) {
    sum += *p++;
    n -= 2;
  }
  if (n)
    sum += *(const uint8_t *)p;
  return sum;
}
static uint32_t eom_csum_add(uint32_t a, uint32_t b) {
  uint32_t r = a + b;
  return r + (r < b);
}
static uint32_t eom_csum_sub(uint32_t a, uint32_t b) { return eom_csum_add(a, ~b); }
static int64_t bpf_run(eom_bpf_prog_t *p, unsigned char *data, unsigned data_len, int *status) {
  (void)data_len;
  uint64_t reg[11];
  unsigned char stack[512];
  memset(reg, 0, sizeof(reg));
  memset(stack, 0, sizeof(stack));
  reg[1] = (uint64_t)(uintptr_t)data;
  reg[10] = (uint64_t)(uintptr_t)(stack + sizeof(stack));
  unsigned pc = 0;
  int tail_calls = 0;
  eom_bpf_prog_t *cur = p;
  *status = 0;
  for (int steps = 0; steps < 1000000 && pc < cur->insn_cnt; steps++) {
    struct eom_bpf_insn in = cur->insns[pc];
    uint8_t op = in.code;
    int dst = in.dst_src & 0xf, src = in.dst_src >> 4;
    uint8_t cls = op & 0x07;
    if (cls == 0x07 || cls == 0x04) { /* ALU64 / ALU32 */
      int is64 = cls == 0x07;
      uint64_t sv = (op & 0x08) ? reg[src] : (uint64_t)(int64_t)in.imm;
      uint64_t dv = reg[dst];
      if (!is64) {
        sv = (uint32_t)sv;
        dv = (uint32_t)dv;
      }
      uint64_t res = dv;
      switch (op & 0xf0) {
      case 0x00:
        res = dv + sv;
        break;
      case 0x10:
        res = dv - sv;
        break;
      case 0x20:
        res = dv * sv;
        break;
      case 0x30:
        res = sv ? dv / sv : 0;
        break;
      case 0x40:
        res = dv | sv;
        break;
      case 0x50:
        res = dv & sv;
        break;
      case 0x60:
        res = dv << (sv & (is64 ? 63 : 31));
        break;
      case 0x70:
        res = dv >> (sv & (is64 ? 63 : 31));
        break;
      case 0x80:
        res = (uint64_t)(-(int64_t)dv);
        break;
      case 0x90:
        res = sv ? dv % sv : dv;
        break;
      case 0xa0:
        res = dv ^ sv;
        break;
      case 0xb0:
        res = sv;
        break;
      case 0xc0:
        res = (uint64_t)((int64_t)dv >> (sv & (is64 ? 63 : 31)));
        break;
      case 0xd0: { /* END: converte endianness para 16/32/64 bits */
        int bits = in.imm;
        uint64_t x = dv;
        if (bits == 16)
          x = (uint16_t)x;
        else if (bits == 32)
          x = (uint32_t)x;
        if (op & 0x08) { /* BPF_TO_BE */
          if (bits == 16)
            x = __builtin_bswap16((uint16_t)x);
          else if (bits == 32)
            x = __builtin_bswap32((uint32_t)x);
          else
            x = __builtin_bswap64(x);
        }
        res = x;
        break;
      }
      default:
        *status = -22;
        return -1;
      }
      reg[dst] = is64 ? res : (uint32_t)res;
    } else if (cls == 0x00) { /* LD */
      if (op == 0x18) {       /* LD IMM64 */
        uint64_t imm = (uint32_t)in.imm | ((uint64_t)(uint32_t)cur->insns[pc + 1].imm << 32);
        if (src == 1)
          reg[dst] = (uint32_t)in.imm; /* BPF_PSEUDO_MAP_FD */
        else
          reg[dst] = imm;
        pc++;
      } else if ((op & 0xe0) == 0x20 || (op & 0xe0) == 0x40) {
        /* BPF_LD ABS/IND: leitura do "pacote" (data_in); X = r7. */
        int is_ind = (op & 0x40) != 0;
        uint32_t off = (uint32_t)in.imm + (is_ind ? (uint32_t)reg[7] : 0);
        uint64_t v = 0;
        int ok = 0;
        switch (op & 0x18) {
        case 0x00:
          if (off + 4 <= data_len) {
            uint32_t x;
            memcpy(&x, data + off, 4);
            v = ntohl(x);
            ok = 1;
          }
          break;
        case 0x08:
          if (off + 2 <= data_len) {
            uint16_t x;
            memcpy(&x, data + off, 2);
            v = ntohs(x);
            ok = 1;
          }
          break;
        case 0x10:
          if (off < data_len) {
            v = data[off];
            ok = 1;
          }
          break;
        default:
          if (off + 8 <= data_len) {
            memcpy(&v, data + off, 8);
            ok = 1;
          }
          break;
        }
        if (!ok)
          return 0; /* falha de load: filtro retorna 0 (drop) */
        reg[0] = v;
      } else {
        *status = -22;
        return -1;
      }
    } else if (cls == 0x01 || cls == 0x02 || cls == 0x03) { /* LDX/ST/STX */
      /* LDX usa src como base; ST/STX usam dst. */
      uint64_t addr = (cls == 0x01 ? reg[src] : reg[dst]) + (int64_t)in.off;
      if (cls == 0x01) {                 /* LDX MEM */
        int memsx = (op & 0xe0) == 0x80; /* BPF_MEMSX: estende o sinal */
        switch (op & 0x18) {
        case 0x00: {
          uint32_t v;
          memcpy(&v, (void *)(uintptr_t)addr, 4);
          reg[dst] = memsx ? (uint64_t)(int64_t)(int32_t)v : v;
          break;
        }
        case 0x08: {
          uint16_t v;
          memcpy(&v, (void *)(uintptr_t)addr, 2);
          reg[dst] = memsx ? (uint64_t)(int64_t)(int16_t)v : v;
          break;
        }
        case 0x10: {
          uint8_t v;
          memcpy(&v, (void *)(uintptr_t)addr, 1);
          reg[dst] = memsx ? (uint64_t)(int64_t)(int8_t)v : v;
          break;
        }
        default: {
          uint64_t v;
          memcpy(&v, (void *)(uintptr_t)addr, 8);
          reg[dst] = v;
          break;
        }
        }
      } else if (cls == 0x02) { /* ST IMM */
        uint64_t v = (uint64_t)(int64_t)in.imm;
        switch (op & 0x18) {
        case 0x00: {
          uint32_t x = (uint32_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 4);
          break;
        }
        case 0x08: {
          uint16_t x = (uint16_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 2);
          break;
        }
        case 0x10: {
          uint8_t x = (uint8_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 1);
          break;
        }
        default:
          memcpy((void *)(uintptr_t)addr, &v, 8);
          break;
        }
      } else if (op == 0xc3 || op == 0xdb) { /* STX atomico (BPF_ATOMIC) */
        int is64 = op == 0xdb;
        uint8_t aop = in.imm & 0xf0;
        int fetch = in.imm & 1;
        uintptr_t ap = (uintptr_t)addr;
        uint64_t sv = reg[src];
        if (!is64)
          sv = (uint32_t)sv;
        uint64_t old = 0;
        switch (aop) {
        case 0x00: /* BPF_ADD */
          old = is64 ? __atomic_fetch_add((uint64_t *)ap, sv, __ATOMIC_SEQ_CST)
                     : __atomic_fetch_add((uint32_t *)ap, (uint32_t)sv, __ATOMIC_SEQ_CST);
          break;
        case 0x40: /* BPF_OR */
          old = is64 ? __atomic_fetch_or((uint64_t *)ap, sv, __ATOMIC_SEQ_CST)
                     : __atomic_fetch_or((uint32_t *)ap, (uint32_t)sv, __ATOMIC_SEQ_CST);
          break;
        case 0x50: /* BPF_AND */
          old = is64 ? __atomic_fetch_and((uint64_t *)ap, sv, __ATOMIC_SEQ_CST)
                     : __atomic_fetch_and((uint32_t *)ap, (uint32_t)sv, __ATOMIC_SEQ_CST);
          break;
        case 0xa0: /* BPF_XOR */
          old = is64 ? __atomic_fetch_xor((uint64_t *)ap, sv, __ATOMIC_SEQ_CST)
                     : __atomic_fetch_xor((uint32_t *)ap, (uint32_t)sv, __ATOMIC_SEQ_CST);
          break;
        case 0xe0: /* BPF_XCHG: sempre devolve o antigo em src */
          old = is64 ? __atomic_exchange_n((uint64_t *)ap, sv, __ATOMIC_SEQ_CST)
                     : __atomic_exchange_n((uint32_t *)ap, (uint32_t)sv, __ATOMIC_SEQ_CST);
          reg[src] = is64 ? old : (uint32_t)old;
          break;
        case 0xf0: /* BPF_CMPXCHG: compara com r0 e devolve o antigo em r0 */
          if (is64) {
            old = reg[0];
            __atomic_compare_exchange_n((uint64_t *)ap, &old, sv, 0, __ATOMIC_SEQ_CST,
                                        __ATOMIC_SEQ_CST);
          } else {
            uint32_t o32 = (uint32_t)reg[0];
            __atomic_compare_exchange_n((uint32_t *)ap, &o32, (uint32_t)sv, 0, __ATOMIC_SEQ_CST,
                                        __ATOMIC_SEQ_CST);
            old = o32;
          }
          reg[0] = old;
          break;
        default:
          *status = -22;
          return -1;
        }
        if (fetch && aop != 0xe0 && aop != 0xf0)
          reg[src] = is64 ? old : (uint32_t)old;
      } else { /* STX: valor em src */
        uint64_t v = reg[src];
        switch (op & 0x18) {
        case 0x00: {
          uint32_t x = (uint32_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 4);
          break;
        }
        case 0x08: {
          uint16_t x = (uint16_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 2);
          break;
        }
        case 0x10: {
          uint8_t x = (uint8_t)v;
          memcpy((void *)(uintptr_t)addr, &x, 1);
          break;
        }
        default:
          memcpy((void *)(uintptr_t)addr, &v, 8);
          break;
        }
      }
    } else if (cls == 0x06) { /* JMP32 */
      uint8_t jop = op & 0xf0;
      if (jop == 0x00) { /* JA */
        pc = (unsigned)((int)pc + 1 + in.off);
        continue;
      }
      uint32_t dv = (uint32_t)reg[dst];
      uint32_t sv = (op & 0x08) ? (uint32_t)reg[src] : (uint32_t)in.imm;
      int cond = 0;
      switch (jop) {
      case 0x10:
        cond = dv == sv;
        break;
      case 0x20:
        cond = dv > sv;
        break;
      case 0x30:
        cond = dv >= sv;
        break;
      case 0x40:
        cond = (dv & sv) != 0;
        break;
      case 0x50:
        cond = dv != sv;
        break;
      case 0x60:
        cond = (int32_t)dv > (int32_t)sv;
        break;
      case 0x70:
        cond = (int32_t)dv >= (int32_t)sv;
        break;
      case 0xa0:
        cond = dv < sv;
        break;
      case 0xb0:
        cond = dv <= sv;
        break;
      case 0xc0:
        cond = (int32_t)dv < (int32_t)sv;
        break;
      case 0xd0:
        cond = (int32_t)dv <= (int32_t)sv;
        break;
      default:
        *status = -22;
        return -1;
      }
      if (cond)
        pc = (unsigned)((int)pc + 1 + in.off);
      else
        pc++;
      continue;
    } else if (cls == 0x05) { /* JMP64 */
      uint8_t jop = op & 0xf0;
      if (jop == 0x00) { /* JA */
        pc = (unsigned)((int)pc + 1 + in.off);
        continue;
      }
      if (jop == 0x80) { /* CALL */
        switch (in.imm) {
        case 26: { /* skb_load_bytes: le do "pacote" (data_in) */
          uint32_t boff = (uint32_t)reg[1];
          void *bdst = (void *)(uintptr_t)reg[2];
          uint32_t blen = (uint32_t)reg[3];
          if (!bdst || (uint64_t)boff + blen > data_len) {
            reg[0] = (uint64_t)(int64_t)-14; /* EFAULT */
            break;
          }
          memcpy(bdst, data + boff, blen);
          reg[0] = 0;
          break;
        }
        case 28: { /* csum_diff(from, from_size, to, to_size, seed) */
          const void *fp = (const void *)(uintptr_t)reg[1];
          unsigned fl = (unsigned)reg[2];
          const void *tp = (const void *)(uintptr_t)reg[3];
          unsigned tl = (unsigned)reg[4];
          uint32_t seed = (uint32_t)reg[5];
          uint32_t fsum = eom_csum_partial(fp, fl, 0);
          uint32_t tsum = eom_csum_partial(tp, tl, 0);
          uint32_t diff = eom_csum_sub(seed, fsum);
          reg[0] = eom_csum_add(diff, tsum);
          break;
        }
        case 34: /* get_hash_recalc */
          reg[0] = 0;
          break;
        case 1: { /* map_lookup_elem(map, key) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          uint64_t ret = 0;
          if (m) {
            int pos = bpf_map_find(m, (void *)(uintptr_t)reg[2]);
            if (pos >= 0)
              ret = (uint64_t)(uintptr_t)(m->vals + (size_t)pos * m->stride);
          }
          reg[0] = ret;
          break;
        }
        case 2: { /* map_update_elem(map, key, val, flags) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          reg[0] = m ? (uint64_t)(int64_t)bpf_map_update(m, (void *)(uintptr_t)reg[2],
                                                         (void *)(uintptr_t)reg[3], reg[4])
                     : (uint64_t)(int64_t)-9;
          break;
        }
        case 3: { /* map_delete_elem(map, key) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          int rc = -9;
          if (m) {
            int pos = bpf_map_find(m, (void *)(uintptr_t)reg[2]);
            if (pos >= 0) {
              m->used[pos] = 0;
              rc = 0;
            } else
              rc = -2;
          }
          reg[0] = (uint64_t)(int64_t)rc;
          break;
        }
        case 9: { /* skb_store_bytes(skb, offset, from, len, flags) */
          uint32_t boff = (uint32_t)reg[2];
          const void *bf = (const void *)(uintptr_t)reg[3];
          uint32_t bn = (uint32_t)reg[4];
          if (!bf || (uint64_t)boff + bn > data_len) {
            reg[0] = (uint64_t)(int64_t)-14;
            break;
          }
          memcpy(data + boff, bf, bn);
          reg[0] = 0;
          break;
        }
        case 10:   /* l3_csum_replace */
        case 11: { /* l4_csum_replace(skb, offset, from, to, flags) */
          uint32_t boff = (uint32_t)reg[2];
          uint32_t bfrom = (uint32_t)reg[3], bto = (uint32_t)reg[4];
          if ((uint64_t)boff + 2 > data_len) {
            reg[0] = (uint64_t)(int64_t)-14;
            break;
          }
          uint16_t *cs = (uint16_t *)(data + boff);
          uint32_t sum = (uint32_t)(uint16_t)*cs;
          uint32_t tmp = eom_csum_add(~sum, ~bfrom);
          tmp = eom_csum_add(tmp, bto);
          uint32_t folded = (tmp & 0xffff) + (tmp >> 16);
          folded = (folded & 0xffff) + (folded >> 16);
          *cs = (uint16_t)~folded;
          reg[0] = 0;
          break;
        }
        case 4:     /* probe_read */
        case 112:   /* probe_read_user */
        case 113: { /* probe_read_kernel */
          void *dp = (void *)(uintptr_t)reg[1];
          size_t n = (size_t)reg[2];
          const void *sp = (const void *)(uintptr_t)reg[3];
          if (dp && sp && n)
            memcpy(dp, sp, n);
          reg[0] = 0;
          break;
        }
        case 114:   /* probe_read_user_str */
        case 115: { /* probe_read_kernel_str */
          char *dp = (char *)(uintptr_t)reg[1];
          size_t n = (size_t)reg[2];
          const char *sp = (const char *)(uintptr_t)reg[3];
          if (!dp || !sp || !n) {
            reg[0] = (uint64_t)(int64_t)-14;
            break;
          }
          size_t l = strnlen(sp, n - 1);
          memcpy(dp, sp, l);
          dp[l] = 0;
          reg[0] = l + 1;
          break;
        }
        case 5: { /* ktime_get_ns */
          struct timespec ts;
          clock_gettime(CLOCK_MONOTONIC, &ts);
          reg[0] = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
          break;
        }
        case 7: /* get_prandom_u32 */
          reg[0] = (uint32_t)arc4random();
          break;
        case 8: /* get_smp_processor_id */
          reg[0] = 0;
          break;
        case 12: { /* tail_call(ctx, prog_array, index) */
          if (tail_calls++ >= 32) {
            reg[0] = (uint64_t)(int64_t)-22;
            break;
          }
          eom_bpf_map_t *m = bpf_map_from_reg(reg[2]);
          uint32_t key = (uint32_t)reg[3];
          int pos = m ? bpf_map_find(m, &key) : -1;
          int pfd = -1;
          if (pos >= 0)
            memcpy(&pfd, m->vals + (size_t)pos * m->stride, sizeof(pfd));
          eom_bpf_prog_t *np = (pfd >= 0 && pfd < EOM_BPF_MAX) ? g_bpf_progs[pfd] : NULL;
          if (!np) { /* sem destino: o chamador continua */
            reg[0] = (uint64_t)(int64_t)-2;
            break;
          }
          uint64_t ctx = reg[1], spv = reg[10];
          uint64_t keep[4] = {reg[6], reg[7], reg[8], reg[9]};
          memset(reg, 0, sizeof(reg));
          reg[1] = ctx;
          reg[6] = keep[0];
          reg[7] = keep[1];
          reg[8] = keep[2];
          reg[9] = keep[3];
          reg[10] = spv;
          cur = np;
          pc = 0;
          continue; /* sem pc++ */
        }
        case 14: /* get_current_pid_tgid */
          reg[0] = (uint64_t)(uint32_t)getpid();
          break;
        case 15: { /* get_current_uid_gid: uid baixo, gid alto */
          uint64_t uid = eom_guest_uid();
          uint64_t gid = eom_guest_gid();
          reg[0] = (gid << 32) | uid;
          break;
        }
        case 16: { /* get_current_comm(buf, size) */
          char *b = (char *)(uintptr_t)reg[1];
          size_t n = (size_t)reg[2];
          const char *nm = getprogname();
          if (!nm || !*nm)
            nm = "guest";
          if (b && n) {
            size_t l = strlen(nm);
            if (l >= n)
              l = n - 1;
            memcpy(b, nm, l);
            b[l] = 0;
          }
          reg[0] = 0;
          break;
        }
        case 17:  /* get_cgroup_classid */
        case 35:  /* get_current_task */
        case 42:  /* get_numa_node_id */
        case 46:  /* get_socket_cookie */
        case 80:  /* get_current_cgroup_id */
        case 158: /* get_current_task_btf */
          reg[0] = 0;
          break;
        case 47: { /* get_socket_uid */
          reg[0] = eom_guest_uid();
          break;
        }
        case 45: { /* probe_read_str(dst, size, src) */
          char *dp = (char *)(uintptr_t)reg[1];
          size_t n = (size_t)reg[2];
          const char *sp = (const char *)(uintptr_t)reg[3];
          if (!dp || !sp || !n) {
            reg[0] = (uint64_t)(int64_t)-14;
            break;
          }
          size_t l = strnlen(sp, n - 1);
          memcpy(dp, sp, l);
          dp[l] = 0;
          reg[0] = l + 1;
          break;
        }
        case 87: { /* map_push_elem(map, value, flags) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          const void *val = (const void *)(uintptr_t)reg[2];
          if (!m || !val) {
            reg[0] = (uint64_t)(int64_t)-9;
            break;
          }
          if (m->type != 22 && m->type != 23) {
            reg[0] = (uint64_t)(int64_t)-22;
            break;
          }
          if (m->qcount >= m->max_entries) {
            reg[0] = (uint64_t)(int64_t)-7;
            break;
          }
          memcpy(m->vals + (size_t)m->qcount * m->stride, val, m->stride);
          m->qcount++;
          reg[0] = 0;
          break;
        }
        case 88:   /* map_pop_elem(map, value) */
        case 89: { /* map_peek_elem(map, value) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          void *val = (void *)(uintptr_t)reg[2];
          if (!m || !val) {
            reg[0] = (uint64_t)(int64_t)-9;
            break;
          }
          if (m->type != 22 && m->type != 23) {
            reg[0] = (uint64_t)(int64_t)-22;
            break;
          }
          if (!m->qcount) {
            reg[0] = (uint64_t)(int64_t)-2;
            break;
          }
          unsigned qi = m->type == 22 ? 0 : m->qcount - 1;
          memcpy(val, m->vals + (size_t)qi * m->stride, m->stride);
          if (in.imm == 88) { /* pop remove */
            if (m->type == 22)
              memmove(m->vals, m->vals + m->stride, (size_t)(m->qcount - 1) * m->stride);
            m->qcount--;
          }
          reg[0] = 0;
          break;
        }
        case 195: { /* map_lookup_percpu_elem(map, key, cpu) */
          eom_bpf_map_t *m = bpf_map_from_reg(reg[1]);
          uint32_t cpu = (uint32_t)reg[3];
          uint64_t ret = 0;
          if (m) {
            int pos = bpf_map_find(m, (void *)(uintptr_t)reg[2]);
            uint32_t per = (m->value_size + 7u) & ~7u;
            if (pos >= 0 && per && cpu < m->stride / per)
              ret = (uint64_t)(uintptr_t)(m->vals + (size_t)pos * m->stride + (size_t)cpu * per);
          }
          reg[0] = ret;
          break;
        }
        case 109:   /* send_signal */
        case 117: { /* send_signal_thread */
          int hs = lin_to_mac_sig((int)reg[1]);
          if (hs > 0)
            kill(getpid(), hs);
          reg[0] = 0;
          break;
        }
        case 125:   /* ktime_get_boot_ns */
        case 160: { /* ktime_get_coarse_ns */
          struct timespec ts;
          clock_gettime(CLOCK_MONOTONIC, &ts);
          reg[0] = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
          break;
        }
        default:
          reg[0] = (uint64_t)(int64_t)-95; /* EOPNOTSUPP */
          break;
        }
      } else if (jop == 0x90) { /* EXIT */
        return (int64_t)reg[0];
      } else { /* saltos condicionais */
        uint64_t sv = (op & 0x08) ? reg[src] : (uint64_t)(int64_t)in.imm;
        int cond = 0;
        switch (jop) {
        case 0x10:
          cond = reg[dst] == sv;
          break;
        case 0x20:
          cond = reg[dst] > sv;
          break;
        case 0x30:
          cond = reg[dst] >= sv;
          break;
        case 0x40:
          cond = (reg[dst] & sv) != 0;
          break;
        case 0x50:
          cond = reg[dst] != sv;
          break;
        case 0x60:
          cond = (int64_t)reg[dst] > (int64_t)sv;
          break;
        case 0x70:
          cond = (int64_t)reg[dst] >= (int64_t)sv;
          break;
        case 0xa0:
          cond = reg[dst] < sv;
          break;
        case 0xb0:
          cond = reg[dst] <= sv;
          break;
        case 0xc0:
          cond = (int64_t)reg[dst] < (int64_t)sv;
          break;
        case 0xd0:
          cond = (int64_t)reg[dst] <= (int64_t)sv;
          break;
        default:
          *status = -22;
          return -1;
        }
        if (cond)
          pc = (unsigned)((int)pc + 1 + in.off);
        else
          pc++;
        continue;
      }
    } else {
      *status = -22;
      return -1;
    }
    pc++;
  }
  *status = -22;
  return -1;
}

/* Verificador minimo de PROG_LOAD: registradores validos, saltos dentro do
 * programa, LD_IMM64 com segunda metade, r10 somente leitura, divisao por
 * zero imediata e EXIT final. Tipos/pilha ficam para o interpretador. */
static int bpf_verify(const struct eom_bpf_insn *ins, uint32_t cnt) {
  if (!cnt)
    return -22;
  for (uint32_t pc = 0; pc < cnt; pc++) {
    const struct eom_bpf_insn *in = &ins[pc];
    int dst = in->dst_src & 0xf, src = in->dst_src >> 4;
    uint8_t cls = in->code & 0x07;
    if (dst > 10 || src > 10)
      return -22;
    if (cls == 0x00) { /* LD */
      if (in->code == 0x18) {
        if (pc + 1 >= cnt || ins[pc + 1].code != 0)
          return -22;
        pc++;
      } else if ((in->code & 0xe0) != 0x20 && (in->code & 0xe0) != 0x40) {
        return -22;
      }
      continue;
    }
    if (cls == 0x05 || cls == 0x06) { /* JMP/JMP32 */
      uint8_t jop = in->code & 0xf0;
      if (jop == 0x90)
        continue; /* EXIT (pode haver mais de um) */
      if (jop == 0x80)
        continue; /* CALL */
      long tgt = (long)pc + 1 + in->off;
      if (tgt < 0 || tgt >= (long)cnt)
        return -22;
      continue;
    }
    /* r10 e somente leitura, exceto como base de ST/STX. */
    if (dst == 10 && cls != 0x02 && cls != 0x03)
      return -22;
    if ((cls == 0x07 || cls == 0x04) && (in->code & 0x08) == 0 &&
        ((in->code & 0xf0) == 0x30 || (in->code & 0xf0) == 0x90) && in->imm == 0)
      return -22; /* divisao/modulo por zero imediato */
  }
  return ins[cnt - 1].code == 0x95 ? 0 : -22; /* ultima instrucao EXIT */
}

long hook_bpf(int cmd, void *attr, unsigned int size) {
  (void)size;
  if (!attr)
    return fail(14);
  switch (cmd) {
  case 0: { /* BPF_MAP_CREATE */
    uint32_t type = bpf_attr_u32(attr, 0), ks = bpf_attr_u32(attr, 4);
    uint32_t vs = bpf_attr_u32(attr, 8), me = bpf_attr_u32(attr, 12);
    if (type != EOM_BPF_MAP_HASH && type != EOM_BPF_MAP_ARRAY && type != 3 /* PROG_ARRAY */ &&
        type != 9 /* LRU_HASH */ && type != 12 /* ARRAY_OF_MAPS */ &&
        type != 13 /* HASH_OF_MAPS */ && type != 5 /* PERCPU_HASH */ &&
        type != 6 /* PERCPU_ARRAY */ && type != 11 /* LPM_TRIE */ &&
        type != 4 /* PERF_EVENT_ARRAY */ && type != 8 /* CGROUP_ARRAY */ &&
        type != 22 /* QUEUE */ && type != 23 /* STACK */)
      return fail(22);
    if (type == 22 || type == 23) {
      if (ks || !vs || vs > 1024 || !me || me > 1024)
        return fail(22);
    } else if (!ks || ks > 64 || !vs || vs > 1024 || !me || me > 1024) {
      return fail(22);
    }
    eom_bpf_map_t *m = calloc(1, sizeof(*m));
    if (!m)
      return fail(12);
    m->refs = 1;
    m->id = g_bpf_next_id++;
    m->type = type;
    m->key_size = ks;
    m->value_size = vs;
    if (type == 5 || type == 6) { /* percpu: valor arredondado por CPU */
      int ncpu = 1;
      size_t ncl = sizeof(ncpu);
      if (sysctlbyname("hw.ncpu", &ncpu, &ncl, NULL, 0) || ncpu < 1)
        ncpu = 1;
      if (ncpu > 128)
        ncpu = 128;
      m->stride = ((vs + 7u) & ~7u) * (uint32_t)ncpu;
    } else {
      m->stride = vs;
    }
    m->max_entries = me;
    m->keys = calloc(me, ks);
    m->vals = calloc(me, vs);
    m->used = calloc(me, 1);
    if (!m->keys || !m->vals || !m->used) {
      free(m->keys);
      free(m->vals);
      free(m->used);
      free(m);
      return fail(12);
    }
    int fd = bpf_fd_new();
    if (fd < 0) {
      free(m->keys);
      free(m->vals);
      free(m->used);
      free(m);
      return RET(-1);
    }
    g_bpf_maps[fd] = m;
    return fd;
  }
  case 1: { /* BPF_MAP_LOOKUP_ELEM */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    void *key = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    void *val = (void *)(uintptr_t)bpf_attr_u64(attr, 16);
    if (!val)
      return fail(14);
    if (m->type == 22 || m->type == 23) { /* peek sem remover */
      if (!m->qcount)
        return fail(2);
      unsigned idx = m->type == 22 ? 0 : m->qcount - 1;
      memcpy(val, m->vals + (size_t)idx * m->stride, m->stride);
      return 0;
    }
    if (!key)
      return fail(14);
    int pos = bpf_map_find(m, key);
    if (pos < 0)
      return fail(2); /* ENOENT */
    if ((m->type == 12 || m->type == 13) && *(uint32_t *)(m->vals + (size_t)pos * m->stride) == 0)
      return fail(2); /* mapa interno ainda nao definido */
    memcpy(val, m->vals + (size_t)pos * m->stride, m->stride);
    return 0;
  }
  case 2: { /* BPF_MAP_UPDATE_ELEM */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    void *key = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    void *val = (void *)(uintptr_t)bpf_attr_u64(attr, 16);
    uint64_t flags = bpf_attr_u64(attr, 24);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    if (!val)
      return fail(14);
    if (m->type == 22 || m->type == 23) { /* push */
      if (m->qcount >= m->max_entries)
        return fail(7); /* E2BIG */
      memcpy(m->vals + (size_t)m->qcount * m->stride, val, m->stride);
      m->qcount++;
      return 0;
    }
    if (m->type == 12 || m->type == 13) { /* map-of-maps: valor = fd interno */
      uint32_t inner = 0;
      memcpy(&inner, val, 4);
      if (inner >= EOM_BPF_MAX || !g_bpf_maps[inner])
        return fail(9);
      uint32_t iid = g_bpf_maps[inner]->id;
      memcpy(val, &iid, 4);
    }
    if (!key)
      return fail(14);
    int rc = bpf_map_update(m, key, val, flags);
    return rc < 0 ? fail(-rc) : 0;
  }
  case 3: { /* BPF_MAP_DELETE_ELEM */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    void *key = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    if (m->type == 22 || m->type == 23) { /* pop */
      if (!m->qcount)
        return fail(2);
      if (m->type == 22)
        memmove(m->vals, m->vals + m->stride, (size_t)(m->qcount - 1) * m->stride);
      m->qcount--;
      return 0;
    }
    if (!key)
      return fail(14);
    int pos = m->type == 11 ? bpf_map_find_exact(m, key) : bpf_map_find(m, key);
    if (pos < 0)
      return fail(2);
    m->used[pos] = 0;
    return 0;
  }
  case 4: { /* BPF_MAP_GET_NEXT_KEY */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    void *key = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    void *next = (void *)(uintptr_t)bpf_attr_u64(attr, 16);
    if (m->type == 22 || m->type == 23)
      return fail(22);
    unsigned start = 0;
    if (key) {
      int pos = m->type == 11 ? bpf_map_find_exact(m, key) : bpf_map_find(m, key);
      if (pos < 0)
        return fail(2);
      start = (unsigned)pos + 1;
    }
    for (unsigned i = start; i < m->max_entries; i++)
      if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 || m->type == 4 ||
          m->type == 8 || m->used[i]) {
        if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 || m->type == 4 ||
            m->type == 8) {
          uint32_t idx = i; /* em arrays a chave e o proprio indice */
          memcpy(next, &idx, sizeof(idx));
        } else {
          memcpy(next, m->keys + (size_t)i * m->key_size, m->key_size);
        }
        return 0;
      }
    return fail(2); /* ENOENT */
  }
  case 5: { /* BPF_PROG_LOAD */
    uint32_t type = bpf_attr_u32(attr, 0), cnt = bpf_attr_u32(attr, 4);
    uint64_t insns = bpf_attr_u64(attr, 8), lic = bpf_attr_u64(attr, 16);
    if (!insns || !lic)
      return fail(14);
    if (!cnt || cnt > EOM_BPF_INSNS)
      return fail(22);
    if (bpf_verify((const struct eom_bpf_insn *)(uintptr_t)insns, cnt) < 0)
      return fail(22);
    eom_bpf_prog_t *p = calloc(1, sizeof(*p));
    if (!p)
      return fail(12);
    p->refs = 1;
    p->id = g_bpf_next_id++;
    p->type = type;
    p->insn_cnt = cnt;
    p->insns = malloc((size_t)cnt * sizeof(*p->insns));
    if (!p->insns) {
      free(p);
      return fail(12);
    }
    memcpy(p->insns, (void *)(uintptr_t)insns, (size_t)cnt * sizeof(*p->insns));
    int fd = bpf_fd_new();
    if (fd < 0) {
      free(p->insns);
      free(p);
      return RET(-1);
    }
    g_bpf_progs[fd] = p;
    return fd;
  }
  case 22: { /* BPF_MAP_LOOKUP_AND_DELETE_ELEM */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    void *val = (void *)(uintptr_t)bpf_attr_u64(attr, 16);
    if (!val)
      return fail(14);
    if (m->type == 22 || m->type == 23) { /* fila/pilha */
      if (!m->qcount)
        return fail(2);
      unsigned idx = m->type == 22 ? 0 : m->qcount - 1;
      memcpy(val, m->vals + (size_t)idx * m->stride, m->stride);
      if (m->type == 22)
        memmove(m->vals, m->vals + m->stride, (size_t)(m->qcount - 1) * m->stride);
      m->qcount--;
      return 0;
    }
    if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 || m->type == 4 ||
        m->type == 8)
      return fail(22);
    void *key = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    if (!key)
      return fail(14);
    int pos = bpf_map_find(m, key);
    if (pos < 0)
      return fail(2);
    memcpy(val, m->vals + (size_t)pos * m->stride, m->stride);
    m->used[pos] = 0;
    return 0;
  }
  case 23: /* BPF_MAP_FREEZE */
    return 0;
  case 24:
  case 25:
  case 26:
  case 27: { /* batches de mapa */
    int fd = (int)bpf_attr_u32(attr, 36);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_maps[fd])
      return fail(9);
    eom_bpf_map_t *m = g_bpf_maps[fd];
    if (m->type == 22 || m->type == 23)
      return fail(22);
    uint64_t in_batch = bpf_attr_u64(attr, 0);
    void *out_batch = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    void *keys = (void *)(uintptr_t)bpf_attr_u64(attr, 16);
    void *values = (void *)(uintptr_t)bpf_attr_u64(attr, 24);
    uint32_t count = bpf_attr_u32(attr, 32);
    uint64_t elem_flags = bpf_attr_u64(attr, 40);
    if (!keys || !count || ((cmd == 24 || cmd == 26) && !values))
      return fail(22);
    if (cmd == 24 || cmd == 25) { /* LOOKUP[_AND_DELETE]_BATCH */
      uint32_t start = 0, idx, done = 0;
      if (in_batch) {
        uint64_t v = 0;
        memcpy(&v, (void *)(uintptr_t)in_batch, 8);
        start = (uint32_t)v;
      }
      idx = start;
      while (idx < m->max_entries && done < count) {
        int exists = (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 ||
                      m->type == 4 || m->type == 8)
                         ? 1
                         : m->used[idx];
        if (exists) {
          if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 || m->type == 4 ||
              m->type == 8) {
            uint32_t kk = idx;
            memcpy((char *)keys + (size_t)done * m->key_size, &kk, 4);
          } else {
            memcpy((char *)keys + (size_t)done * m->key_size, m->keys + (size_t)idx * m->key_size,
                   m->key_size);
          }
          memcpy((char *)values + (size_t)done * m->stride, m->vals + (size_t)idx * m->stride,
                 m->stride);
          if (cmd == 25)
            m->used[idx] = 0;
          done++;
        }
        idx++;
      }
      if (out_batch) {
        uint64_t ob = idx;
        memcpy(out_batch, &ob, 8);
      }
      return (long)done;
    }
    if (cmd == 26) { /* UPDATE_BATCH */
      for (uint32_t i = 0; i < count; i++) {
        int rc = bpf_map_update(m, (char *)keys + (size_t)i * m->key_size,
                                (char *)values + (size_t)i * m->stride, elem_flags);
        if (rc < 0)
          return (long)i;
      }
      return (long)count;
    }
    /* DELETE_BATCH */
    if (m->type == EOM_BPF_MAP_ARRAY || m->type == 3 || m->type == 6 || m->type == 4 ||
        m->type == 8)
      return fail(22);
    for (uint32_t i = 0; i < count; i++) {
      int pos = bpf_map_find(m, (char *)keys + (size_t)i * m->key_size);
      if (pos >= 0)
        m->used[pos] = 0;
    }
    return (long)count;
  }
  case 12:
  case 13: { /* PROG/MAP_GET_NEXT_ID */
    uint32_t start = bpf_attr_u32(attr, 0), best = 0;
    for (int i = 0; i < EOM_BPF_MAX; i++) {
      uint32_t id = 0;
      if (cmd == 12 && g_bpf_progs[i])
        id = g_bpf_progs[i]->id;
      else if (cmd == 13 && g_bpf_maps[i])
        id = g_bpf_maps[i]->id;
      if (id > start && (!best || id < best))
        best = id;
    }
    if (!best)
      return fail(2); /* ENOENT */
    bpf_attr_set_u32(attr, 4, best);
    return 0;
  }
  case 14:
  case 15: { /* PROG/MAP_GET_FD_BY_ID */
    uint32_t id = bpf_attr_u32(attr, 0);
    for (int i = 0; i < EOM_BPF_MAX; i++) {
      int match = cmd == 14 ? (g_bpf_progs[i] && g_bpf_progs[i]->id == id)
                            : (g_bpf_maps[i] && g_bpf_maps[i]->id == id);
      if (!match)
        continue;
      int nfd = fcntl(i, F_DUPFD_CLOEXEC, 0);
      if (nfd < 0)
        return RET(-1);
      if (nfd >= EOM_BPF_MAX) {
        close(nfd);
        return fail(24);
      }
      if (cmd == 14) {
        g_bpf_progs[nfd] = g_bpf_progs[i];
        g_bpf_progs[i]->refs++;
      } else {
        g_bpf_maps[nfd] = g_bpf_maps[i];
        g_bpf_maps[i]->refs++;
      }
      return nfd;
    }
    return fail(2);
  }
  case 16: { /* BPF_OBJ_GET_INFO_BY_FD */
    int fd = (int)bpf_attr_u32(attr, 0);
    uint32_t ilen = bpf_attr_u32(attr, 4);
    void *info = (void *)(uintptr_t)bpf_attr_u64(attr, 8);
    if (!info)
      return fail(14);
    unsigned char tmp[128];
    memset(tmp, 0, sizeof(tmp));
    uint32_t avail;
    if (fd >= 0 && fd < EOM_BPF_MAX && g_bpf_maps[fd]) {
      eom_bpf_map_t *m = g_bpf_maps[fd];
      memcpy(tmp + 0, &m->type, 4);
      memcpy(tmp + 4, &m->id, 4);
      memcpy(tmp + 8, &m->key_size, 4);
      memcpy(tmp + 12, &m->value_size, 4);
      memcpy(tmp + 16, &m->max_entries, 4);
      memcpy(tmp + 48, "eom", 4);
      avail = 96;
    } else if (fd >= 0 && fd < EOM_BPF_MAX && g_bpf_progs[fd]) {
      eom_bpf_prog_t *pg = g_bpf_progs[fd];
      memcpy(tmp + 0, &pg->type, 4);
      memcpy(tmp + 4, &pg->id, 4);
      memcpy(tmp + 64, "eomprog", 8);
      avail = 80;
    } else {
      return fail(9);
    }
    uint32_t n = ilen < avail ? ilen : avail;
    memcpy(info, tmp, n);
    bpf_attr_set_u32(attr, 4, n);
    return 0;
  }
  case 19: { /* BPF_BTF_LOAD: aceita o blob e devolve um fd */
    uint64_t btf = bpf_attr_u64(attr, 0);
    uint32_t bsz = bpf_attr_u32(attr, 16);
    if (!btf)
      return fail(14);
    if (bsz < 24)
      return fail(22);
    int fd = bpf_fd_new();
    return fd < 0 ? RET(-1) : fd;
  }
  case 10: { /* BPF_PROG_TEST_RUN */
    int fd = (int)bpf_attr_u32(attr, 0);
    if (fd < 0 || fd >= EOM_BPF_MAX || !g_bpf_progs[fd])
      return fail(9);
    eom_bpf_prog_t *p = g_bpf_progs[fd];
    uint32_t dsz_in = bpf_attr_u32(attr, 8), dsz_out = bpf_attr_u32(attr, 12);
    uint64_t din = bpf_attr_u64(attr, 16), dout = bpf_attr_u64(attr, 24);
    if (dsz_in > 4096)
      dsz_in = 4096;
    unsigned char data[4096];
    memset(data, 0, sizeof(data));
    if (din && dsz_in)
      memcpy(data, (void *)(uintptr_t)din, dsz_in);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int status = 0;
    int64_t ret = bpf_run(p, data, dsz_in, &status);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (status)
      return fail(-status);
    bpf_attr_set_u32(attr, 4, (uint32_t)ret); /* retval */
    bpf_attr_set_u32(
        attr, 36, (uint32_t)(((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec))));
    if (dout && dsz_out) {
      uint32_t n = dsz_in < dsz_out ? dsz_in : dsz_out;
      memcpy((void *)(uintptr_t)dout, data, n);
    }
    return 0;
  }
  default:
    return fail(95); /* EOPNOTSUPP */
  }
}

/* Linux futex2 syscalls 454-456. Mask is a 32-bit bitset; timeouts
 * use the Linux clock number and are absolute, like FUTEX_WAIT_BITSET. */
long hook_futex_wake(void *uaddr, unsigned long mask, int nr_wake,
                     unsigned int flags) {
  if (!futex2_flags_ok(flags) || !mask || mask > UINT32_MAX ||
      nr_wake < 0 || ((uintptr_t)uaddr & 3)) return -22;
  if (!futex2_word_ok((uintptr_t)uaddr)) return -14;
  return hook_futex(uaddr, FUTEX_WAKE_BITSET | (flags & FUTEX_PRIVATE_FLAG),
                    nr_wake, NULL, NULL, (int)mask);
}
long hook_futex_wait(void *uaddr, unsigned long val, unsigned long mask,
                     unsigned int flags, const struct timespec *timeout, int clockid) {
  if (!futex2_flags_ok(flags) || val > UINT32_MAX || !mask ||
      mask > UINT32_MAX || ((uintptr_t)uaddr & 3)) return -22;
  if (!futex2_word_ok((uintptr_t)uaddr)) return -14;
  struct timespec deadline;
  clockid_t hc;
  if (timeout) {
    if (!futex2_clock(clockid, &hc)) return -22;
    if (!eom_proc_vm_addr_ok((uintptr_t)timeout, sizeof(deadline), 0)) return -14;
    memcpy(&deadline, timeout, sizeof(deadline));
    if (deadline.tv_sec < 0 || deadline.tv_nsec < 0 ||
        deadline.tv_nsec >= 1000000000L) return -22;
  }
  int op = FUTEX_WAIT_BITSET | (flags & FUTEX_PRIVATE_FLAG);
  if (timeout && clockid == 0) op |= FUTEX_CLOCK_REALTIME;
  return hook_futex(uaddr, op, (int)val, timeout ? &deadline : NULL, NULL, (int)mask);
}
long hook_futex_requeue(void *waiters, unsigned int flags, int nr_wake, int nr_requeue) {
  if (flags || nr_wake < 0 || nr_requeue < 0) return -22;
  struct eom_futex_waitv w[2];
  int rc = futex2_copy_vector(waiters, 2, w);
  if (rc) return rc;
  if (w[0].flags != w[1].flags || w[0].uaddr == w[1].uaddr) return -22;
  return hook_futex((void *)(uintptr_t)w[0].uaddr,
                    FUTEX_CMP_REQUEUE | (w[0].flags & FUTEX_PRIVATE_FLAG),
                    nr_wake, (void *)(uintptr_t)nr_requeue,
                    (void *)(uintptr_t)w[1].uaddr, (int)w[0].val);
}

/* ---- vhangup/restart_syscall/rt_sigqueueinfo ------------------------ */
long hook_vhangup(void) { return 0; /* sem terminal real para revogar */ }
long hook_restart_syscall(void) { return fail(4); /* EINTR: nada a reiniciar */ }
long hook_rt_sigqueueinfo(int pid, int sig, void *info) {
  if (sig >= 32 && sig <= 64) {
    if (pid != 0 && pid != getpid())
      return fail(1);
    int code = -1, spid = pid ? pid : getpid();
    uint32_t suid = guest_sig_uid();
    uint64_t value = 0;
    if (info) { /* Linux siginfo: code@8, pid@16, uid@20, sigval@24 */
      const unsigned char *si = info;
      memcpy(&code, si + 8, 4);
      memcpy(&spid, si + 16, 4);
      memcpy(&suid, si + 20, 4);
      memcpy(&value, si + 24, 8);
    }
    int r = rt_enqueue(sig, code, spid, suid, value, 0);
    if (r)
      return fail(-r);
    rt_kick_tid(getpid());
    return 0;
  }
  int hs = lin_to_mac_sig(sig);
  if (hs <= 0)
    return fail(22);
  return RET(kill(pid, hs));
}
long hook_rt_tgsigqueueinfo(int tgid, int tid, int sig, void *info) {
  /* Guest TIDs are virtual and cannot be passed to Darwin kill(). */
  if (sig >= 32 && sig <= 64) {
    if (tgid != getpid())
      return fail(1);
    pthread_t th;
    if (tid != getpid() && eom_guest_tid_to_pthread(tid, &th))
      return fail(3);
    int code = -1, spid = tgid;
    uint32_t suid = guest_sig_uid();
    uint64_t value = 0;
    if (info) {
      const unsigned char *si = info;
      memcpy(&code, si + 8, 4);
      memcpy(&spid, si + 16, 4);
      memcpy(&suid, si + 20, 4);
      memcpy(&value, si + 24, 8);
    }
    int r = rt_enqueue(sig, code, spid, suid, value, tid);
    if (r)
      return fail(-r);
    rt_kick_tid(tid);
    return 0;
  }
  return hook_tgkill(tgid, tid, sig);
}

/* ---- /proc/sysvipc/<kind>: visao dos IPC SysV para o ipcs ----------- */
int eom_ipc_dump(const char *kind, char *buf, size_t cap) {
  char dir[EOM_PATH_CAP];
  if (!kind || ipc_dir(kind, dir, sizeof(dir)) < 0)
    return -1;
  int reg = ipc_reg_open(dir);
  if (reg < 0)
    return -1;
  flock(reg, LOCK_SH);
  eom_shm_t v[EOM_SHM_MAX];
  int n = ipc_reg_load(reg, v, EOM_SHM_MAX);
  flock(reg, LOCK_UN);
  close(reg);
  size_t k = 0;
  int is_shm = !strcmp(kind, "shm"), is_msg = !strcmp(kind, "msg");
  if (is_shm)
    k += (size_t)snprintf(buf + k, cap - k,
                          "       key      shmid perms       size  cpid  lpid nattch   uid   "
                          "gid  cuid  cgid      atime      dtime      ctime        rss       "
                          "swap\n");
  else if (is_msg)
    k += (size_t)snprintf(buf + k, cap - k,
                          "        key      msqid perms      cbytes       qnum lspid lrpid   "
                          "uid   gid  cuid  cgid      stime      rtime      ctime\n");
  else
    k += (size_t)snprintf(buf + k, cap - k,
                          "        key      semid perms      nsems   uid   gid  cuid  cgid      "
                          "otime      ctime\n");
  long now = (long)time(NULL);
  for (int i = 0; i < n && k < cap; i++) {
    if (is_shm)
      k += (size_t)snprintf(buf + k, cap - k,
                            "%10u %10d %4o %10llu %6u %6d %6li %6u %6u %6u %6u %10ld %10ld "
                            "%10ld %10li %10li\n",
                            v[i].key, v[i].id, v[i].mode & 0777, (unsigned long long)v[i].size,
                            v[i].cpid, 0, 0L, v[i].uid, v[i].gid, v[i].uid, v[i].gid, now, now, now,
                            0L, 0L);
    else if (is_msg) {
      char q[EOM_PATH_CAP];
      uint64_t bytes = 0;
      unsigned qnum = 0;
      snprintf(q, sizeof(q), "%s/%d", dir, v[i].id);
      int qfd = open(q, O_RDONLY);
      if (qfd >= 0) {
        struct stat st;
        if (fstat(qfd, &st) == 0)
          msg_totals(qfd, (size_t)st.st_size, &bytes, &qnum);
        close(qfd);
      }
      k += (size_t)snprintf(buf + k, cap - k,
                            "%10u %10d %4o %10llu %10u %6d %6d %6u %6u %6u %6u %10ld %10ld "
                            "%10ld\n",
                            v[i].key, v[i].id, v[i].mode & 0777, (unsigned long long)bytes, qnum, 0,
                            0, v[i].uid, v[i].gid, v[i].uid, v[i].gid, now, now, now);
    } else
      k += (size_t)snprintf(buf + k, cap - k, "%10u %10d %4o %10llu %6u %6u %6u %6u %10ld %10ld\n",
                            v[i].key, v[i].id, v[i].mode & 0777, (unsigned long long)v[i].size,
                            v[i].uid, v[i].gid, v[i].uid, v[i].gid, now, now);
  }
  return (int)k;
}
