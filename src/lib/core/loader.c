/*
 * ElfOnMac — carregador de ELF64 Linux sem recompilacao e sem VM.
 * A unica diferenca em relacao ao Linux e a camada JIT que reescreve
 * cada instrucao `syscall' e transporta o contexto para o macOS.
 */
#define _XOPEN_SOURCE 700
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "elf.h"
#include "src/lib/core/loader/elf_image.h"
#include "src/lib/core/loader/image_map.h"
#include "src/lib/core/loader/cli.h"
#include "src/lib/core/loader/guest_env.h"
#include "src/lib/core/loader/process_title.h"
#include "src/lib/core/loader/objdump_scan.h"
#include "src/lib/core/loader/process_bootstrap.h"
#include "src/lib/core/loader/host_services.h"
#include "src/lib/core/loader/runtime_diag.h"
#include "src/lib/core/loader/crash_handler.h"
#include "src/lib/core/loader/options.h"
#include "src/lib/core/loader/interp_loader.h"
#include "src/lib/core/loader/main_image.h"
#include "src/lib/core/loader/runtime_entry.h"
#include "elfonmac.h"
#include "crash_output.h"
#include "guest_exec.h"
#include "linuxfs.h"
#include "src/lib/core/elf/dynamic_loader.h"
#include "src/lib/bind/libc/libc_stub.h"
#include "nethelper.h"
#include "guest_paths.h"
#include "gpu_interop.h"
#include "guest_vm.h"
#include "guest_limits.h"
#include "guest_root_session.h"

static uint64_t elf_undyn(uint64_t v, uint64_t lo, int64_t bias) {
  return v >= lo + (uint64_t)bias ? v - (uint64_t)bias : v;
}
#include <ctype.h>
#include <execinfo.h>
#include <signal.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <mach/mach_vm.h>
#include <mach/mach_port.h>
#include <mach/mach_init.h>
#include <mach/thread_act.h>
#include <mach/thread_info.h>
#include <mach/task.h>
#include <libkern/OSCacheControl.h>
#include "mach_demand.h"
#include "x18_rewrite.h"
#include "x18_abi.h"
#include <mach-o/dyld.h>
#include <pthread.h>
#include <pwd.h>
#include <termios.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <libproc.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/file.h>
#include <spawn.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <OpenGL/OpenGL.h>
#include "x11_window.h"

/* Thread-pointer access: the guest TP shadow exists only on ARM64. On
 * x86-64 the pointer is the host pthread one, for diagnostics only. */
#if defined(__aarch64__) || defined(__arm64__)
#define EOM_READ_TP(dst) __asm__ volatile("mrs %0, tpidr_el0" : "=r"(dst))
#define EOM_READ_TPRO(dst) __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(dst))
#define EOM_WRITE_TP(val) __asm__ volatile("msr tpidr_el0, %0" ::"r"(val) : "memory")
#else
#define EOM_READ_TP(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_READ_TPRO(dst) ((dst) = (uintptr_t)pthread_self())
#define EOM_WRITE_TP(val) ((void)(val))
#endif

#ifndef MAP_ANON
#define MAP_ANON 0x1000
#endif

extern int eom_main(int, const char **);
extern uintptr_t g_host_tp;
extern uintptr_t eom_tp_slots_base(void);
extern void eom_tp_slots_dump(void);
extern int g_virtual_tp;
extern uintptr_t g_guest_tp_good;
extern __thread uintptr_t g_thread_guest_tp_good;
/* O convidado pode deixar o terminal em modo raw (apt, ncurses) e morrer
 * antes de restaurar; devolve o termios original na saida e no crash. */
static struct termios g_saved_tty;
static int g_have_tty;
void eom_tty_restore(void) {
  if (g_have_tty)
    tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tty);
}
void eom_tty_save(void) {
  if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &g_saved_tty) == 0) {
    g_have_tty = 1;
    atexit(eom_tty_restore);
  }
}

static void die(const char *msg) {
  perror(msg);
  exit(1);
}

int elfonmac_verbose;
static uint64_t page_size;
uint64_t g_guest_page_size = 4096;

/* usados pelo hook de execve: reexecuta o loader com outro applet */
const char *g_loader_path;
const char *g_guest_elf;

/* estado arm64 compartilhado com os hooks (linux_syscalls.c) */
uintptr_t g_host_tp;
/* TPIDR_EL0 always keeps the host TP; guest TP accesses are patched to a
 * per-thread shadow, so signal delivery and sigreturn always see a valid
 * Darwin TP. Set to 0 only to reproduce the legacy switching design. */
int g_virtual_tp = 1;
uintptr_t g_guest_tp;
uintptr_t g_guest_tp_good;
/* PT_GNU_STACK / PT_GNU_RELRO of the current executable. */
static int g_gnu_stack_exec;
static uint64_t g_gnu_stack_size;
static uint64_t g_gnu_relro_lo, g_gnu_relro_hi;
int eom_guest_stack_exec(void) { return g_gnu_stack_exec; }
size_t eom_guest_stack_bytes(size_t fallback) {
  uint64_t want = g_gnu_stack_size;
  if (want <= fallback)
    return fallback;
  if (want > 64ULL * 1024 * 1024)
    want = 64ULL * 1024 * 1024;
  return (size_t)want;
}
void **g_applet_main;
const char *g_applet_names;
const char *g_applet_names_end;
void *jit_stack_top;

void *guest_heap_base;
size_t guest_heap_size;
void *guest_brk_cur;
void *guest_mmap_arena;
size_t guest_mmap_used;
void *jit_region_external;
size_t jit_region_external_size;
void *g_guest_stack_top;
int jit_region_external_plain;


static uint64_t align_down(uint64_t x) { return x & ~(page_size - 1); }
static uint64_t align_up(uint64_t x) { return (x + page_size - 1) & ~(page_size - 1); }

#if defined(__aarch64__) || defined(__arm64__)
static void eom_segv(int sig, siginfo_t *info, void *ctx) {
  ucontext_t *uc = (ucontext_t *)ctx;
  fprintf(stderr, "[SEGV] addr=%p pc=%llx lr=%llx far=%llx\n", info->si_addr,
          (unsigned long long)uc->uc_mcontext->__ss.__pc,
          (unsigned long long)uc->uc_mcontext->__ss.__lr,
          (unsigned long long)uc->uc_mcontext->__es.__far);
  void *bt[40];
  int n = backtrace(bt, 40);
  backtrace_symbols_fd(bt, n, 2);
  _exit(128 + sig);
}
#endif

static int eom_cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

/* Tamanho aproximado de uma tabela de saltos lida por carga estreita
 * indexada: usa o limite do `cmp wIndex, #N` que precede o adrp.
 * Retorna 0 quando nao ha limite identificavel. */
static size_t eom_jump_table_span(const uint32_t *code, size_t adrp_k,
                                  uint32_t load_ins) {
  unsigned rm = (load_ins >> 16) & 31;
  unsigned size = (load_ins & 0xFFE00000u) == 0x78600000u   ? 2u  /* ldrh */
                  : (load_ins & 0xFFE00000u) == 0x78A00000u ? 2u  /* ldrsh */
                  : (load_ins & 0xFFE00000u) == 0xB8A00000u ? 4u  /* ldrsw */
                                                           : 1u; /* ldrb */
  unsigned shift = ((load_ins >> 12) & 1) ? (size == 4 ? 2u : size == 2 ? 1u : 0u)
                                          : 0u;
  size_t scale = (size_t)1 << shift;
  for (size_t z = adrp_k; z-- > 0 && adrp_k - z <= 12;) {
    uint32_t ins = code[z];
    if ((ins & 0xFFC00000u) == 0x71000000u /* subs imediato */ &&
        ((ins >> 5) & 31) == rm && (ins & 31) == 31 /* cmp */)
      return ((size_t)((ins >> 10) & 0xFFFu) + 1) * scale;
  }
  return 0;
}

/* Registra [start, start+span) como regiao lida por cargas estreitas
 * indexadas (tabela de saltos ou similar). */
static void eom_note_narrow(uint64_t **arr, size_t *n, size_t *cap,
                            uint64_t start, size_t span) {
  if (*n + 2 > *cap) {
    size_t next = *cap ? *cap * 2 : 256;
    uint64_t *grown = realloc(*arr, next * sizeof(uint64_t));
    if (!grown)
      return;
    *arr = grown;
    *cap = next;
  }
  (*arr)[(*n)++] = start;
  (*arr)[(*n)++] = start + span;
}

/* The rewrite implementation is selected by the strategy (--x18=rewrite or
 * EOM_X18_MODE/EOM_X18_REWRITE); it never runs under a native macOS ABI. */
static int x18_rewrite_enabled(void) {
  return eom_x18_rewrite_active();
}


int eom_main(int argc, const char **argv) {
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-START] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  eom_x18_capture_host();  if (getenv("ELFONMAC_DEBUG")) {
    Dl_info info;
    if (dladdr((void *)eom_main, &info) && info.dli_fbase)
      fprintf(stderr, "[BASE] ElfOnMac %p\n", info.dli_fbase);
  }
  eom_title_prepare(argc, argv);
  eom_tty_save();
  /* Resolve the x18 strategy once (the CLI may already have done it). */
  if (eom_x18_configure(NULL) != 0) {
    fprintf(stderr, "[-] x18 strategy requested by EOM_X18_MODE is not available\n");
    return 1;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  /* EOM_NO_CRASH_HANDLER leaves SEGV/BUS/ILL to an outer debugger. */
  if (!getenv("EOM_NO_CRASH_HANDLER"))
    eom_install_crash_handler();
  /* Servidor de excecoes Mach ativo por padrao no arm64: demanda de
   * paginas e emulacao de instrucoes ilegais (MRS de ID regs).
   * EOM_NO_DEMAND desliga (diagnostico). */
  if (!getenv("EOM_NO_DEMAND"))
    eom_demand_start();
  {
    const char *pr = getenv("EOM_PROGRESS_REPORT");
    if (pr && *pr) {
      long secs = strtol(pr, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_progress_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *sd = getenv("EOM_SPIN_DUMP");
    if (sd && *sd) {
      long secs = strtol(sd, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_spin_dump_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *wl = getenv("EOM_WALLCLOCK_LIMIT");
    if (wl && *wl) {
      char *end = NULL;
      errno = 0;
      long secs = strtol(wl, &end, 10);
      if (!errno && end && !*end && secs > 0 && secs <= 86400) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_watchdog_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
  }
  /* --root DIR: chroot emulado antes de carregar o convidado */
  const char *loader_path_saved = argv[0];
  {
    char real[1024], exe[1024];
    uint32_t exe_len = sizeof(exe);
    if (realpath(argv[0], real) ||
        (_NSGetExecutablePath(exe, &exe_len) == 0 && realpath(exe, real)))
      g_loader_abs = strdup(real);
    else
      g_loader_abs = argv[0];
    eom_launcher_exec_set(g_loader_abs);
  }
  /* Opcoes do loader antes do binario do convidado. */
  eom_loader_options opts = {0};
  int opt_rc = eom_parse_loader_options(&argc, &argv, &opts, loader_path_saved);
  if (opt_rc > 0)
    return 0;
  if (opt_rc < 0)
    return opt_rc == -2 ? 2 : 1;
  int exec_mode = opts.exec_mode;
  int exec_argv0 = opts.exec_argv0;
  int kill_mode = opts.kill_mode;
  int enable_x11 = opts.enable_x11;
  int x11_mode = opts.x11_mode;
  int enable_pulseaudio = opts.enable_pulseaudio;
  int enable_wayland = opts.enable_wayland;
  int enable_gpu = opts.enable_gpu;
  int enable_vaapi = opts.enable_vaapi;
  const char *tmp_dir = opts.tmp_dir;
  if (kill_mode) {
    int killed = eom_root_session_kill(g_chroot_dir, SIGKILL);
    if (killed < 0) {
      fprintf(stderr, "[-] --kill: %s\n", strerror(errno));
      return 1;
    }
    printf("killed %d process(es)%s\n", killed,
           (g_chroot_dir && *g_chroot_dir) ? " in root" : "");
    return 0;
  }
  int rooted = g_chroot_dir && *g_chroot_dir;
  /* Forwarded services stage their mounts under the session tmp root. */
  if ((rooted || tmp_dir || getenv("EOM_TMP_DIR") || enable_x11 || enable_pulseaudio) &&
      eom_tmp_init(tmp_dir))
    die("init /tmp");
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-EARLY] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  /* Publish the cross-process memory service for this guest process. */
  eom_peer_server_start();
  if ((enable_x11 || enable_pulseaudio || enable_wayland || enable_gpu || enable_vaapi) &&
      eom_hard_mode() == EOM_HARD_MACOS) {
    fprintf(stderr, "[-] graphics forwarding requires an emulated root, not --chroot-hard macos\n");
    return 1;
  }
  /* Reexec of a guest: the forwarded-service masks lived in the previous
   * process image. Rebuild them from the EOM_* environment. */
  if (exec_mode && eom_forwarded_replay()) {
    fprintf(stderr, "[-] exec: cannot rebuild forwarded services: %s\n", strerror(errno));
    return 1;
  }
  /* X11 graphical apps default to the host GPU shims: Apple's CGL OpenGL
   * for GL/GLX/GLES and MoltenVK/KosmicKrisp for Vulkan. EOM_NO_GPU=1 keeps
   * the guest Mesa stack (llvmpipe/lavapipe). */
  int gpu_auto = 0;
  if (!enable_gpu && enable_x11 && !getenv("EOM_NO_GPU")) {
    enable_gpu = 1;
    gpu_auto = 1;
  }
  if (enable_gpu && eom_enable_guest_gpu(rooted)) {
    if (!gpu_auto) {
      fprintf(stderr, "[-] --gpu: cannot expose the host GPU OpenGL: %s "
                      "(build the guest shims and point ELFONMAC_LIB_PATH at them)\n",
              strerror(errno));
      return 1;
    }
    /* No shims available: keep --x11 usable with the guest Mesa stack. */
    enable_gpu = 0;
  }
  if (enable_vaapi && eom_enable_guest_vaapi(rooted)) {
    fprintf(stderr, "[-] --vaapi: %s (run cmake --build build --target modules-va "
                    "or set ELFONMAC_VAAPI_LIB_PATH)\n", strerror(errno));
    return 1;
  }
  int x11_embedded = 0;
  if (enable_x11) {
    x11_embedded = x11_mode == 1;
    if (x11_mode == 2) {
      char xserver[EOM_PATH_CAP];
      x11_embedded = eom_find_eomxserver(xserver, sizeof(xserver)) == 0;
    }
  }
  if (enable_x11 && eom_enable_guest_x11(rooted, x11_embedded)) {
    fprintf(stderr, "[-] --x11%s: cannot use DISPLAY=%s: %s (%s)\n",
            x11_embedded ? "=embedded" : "",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)", strerror(errno),
            x11_embedded ? "check eomxserver/EOM_XSERVER"
                         : "check XQuartz and XAUTHORITY");
    return 1;
  }
  if (enable_pulseaudio && eom_enable_guest_pulseaudio(rooted)) {
    fprintf(stderr, "[-] --pulseaudio: %s (check pactl, PULSE_COOKIE and PULSE_SERVER)\n",
            strerror(errno));
    return 1;
  }
  if (enable_wayland && eom_enable_guest_wayland()) {
    fprintf(stderr, "[-] --wayland: cannot find a running Wayland compositor: %s "
                    "(start Cocoa-Way or set WAYLAND_DISPLAY)\n", strerror(errno));
    return 1;
  }
  /* Sem chroot o convidado acessa tudo como um processo macOS normal: /dev,
   * /tmp, mounts, pids e rede do host. No chroot, /dev e /tmp passam a ser
   * mapeados (--tmp/--tmp_path forcam um diretorio fixo). */
  int hard = eom_hard_mode();
  if (hard == EOM_HARD_MACOS) {
    if (eom_bind_count()) {
      fprintf(stderr, "[-] --chroot-hard macos cannot be combined with --bind\n");
      return 1;
    }
    if (!g_chroot_dir || !*g_chroot_dir) {
      fprintf(stderr, "[-] --chroot-hard macos requires --root DIR\n");
      return 1;
    }
    /* chroot(2) nativo: depois dele o /dev do host deixa de existir, por
     * isso preparamos device nodes reais dentro da raiz. Numa reentrada
     * em processo o chroot ja esta ativo. */
    if (!eom_hard_entered()) {
      if (eom_hard_prepare(g_chroot_dir, hard)) {
        fprintf(stderr, "[-] chroot-hard (macos) prepare: %s\n",
                strerror(errno));
        return 1;
      }
      if (eom_hard_enter(g_chroot_dir)) {
        fprintf(stderr, "[-] chroot-hard (macos) enter: %s\n",
                strerror(errno));
        return 1;
      }
    }
    g_chroot_dir = "/"; /* daqui em diante a traducao e identidade */
  } else if (hard == EOM_HARD_USERLAND) {
    if (!g_chroot_dir || !*g_chroot_dir) {
      fprintf(stderr, "[-] --chroot-hard userland requires --root DIR\n");
      return 1;
    }
  } else if (hard == EOM_HARD_ONESHOT) {
    if (g_chroot_dir && *g_chroot_dir) {
      fprintf(stderr,
              "[-] --chroot-hard one-shot runs without a chroot; remove "
              "--root\n");
      return 1;
    }
  }
  if (hard == EOM_HARD_MACOS && !exec_mode) {
    /* Modo macOS: binario nativo da raiz e execv direto; um ELF segue para
     * o carregador do ElfOnMac (exec em processo para os filhos). */
    const char *cmd = (argc > 1 && argv[1]) ? argv[1] : "/bin/sh";
    int is_elf = 0;
    if (argc > 1) {
      int fd = open(cmd, O_RDONLY);
      unsigned char magic[4] = {0};
      int n = fd >= 0 ? (int)read(fd, magic, 4) : 0;
      if (fd >= 0) close(fd);
      is_elf = n == 4 && !memcmp(magic, ELFMAG, SELFMAG);
    }
    if (!is_elf) {
      if (argc > 1)
        execv(cmd, (char *const *)(argv + 1));
      else {
        char *def[] = {"/bin/sh", NULL};
        execv(def[0], def);
      }
      fprintf(stderr, "[-] chroot-hard macos exec %s: %s\n", cmd,
              strerror(errno));
      return 1;
    }
  }
  if (rooted && eom_dev_init(g_chroot_dir))
    die("init /dev");
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-LATE] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  if (g_chroot_dir) {
    char cwd[EOM_PATH_CAP], guest_cwd[EOM_PATH_CAP];
    /* A cwd inside a bind source is still a guest cwd, so ask the path
     * resolver instead of comparing against the root prefix only. */
    int inside = getcwd(cwd, sizeof(cwd)) &&
                 !eom_path_reverse(g_chroot_dir, NULL, cwd, guest_cwd,
                                   sizeof(guest_cwd));
    /* Exec preserves the guest cwd, but a host cwd outside the root must not
     * leak (or become a chroot escape): fall back to the guest /. */
    if ((!exec_mode || !inside) && chdir(g_chroot_dir) != 0)
      die("chdir root");
  }
  /* Nao alterar o grupo de processo do terminal: isso faz o zsh suspender
   * o loader quando o shell convidado manipula o foreground. */
  elfonmac_verbose = getenv("ELFONMAC_VERBOSE") != NULL;
#if defined(__aarch64__) || defined(__arm64__)
  /* Captura o TP do host antes de construir trampolines: o valor e injetado
   * como imediato absoluto em cada trampoline para trocar o TLS. */
  {
    pthread_key_t hk;
    pthread_key_create(&hk, NULL);
    pthread_setspecific(hk, (void *)1);
    EOM_READ_TP(g_host_tp);

  }
#endif
  /* AArch64 uses TLS above TP; x86-64 Variant II uses TLS below TP.
   * Both stub paths share the centered 1 MiB reservation. */
  {
    void *tls = mmap(NULL, 1ULL << 20, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (tls == MAP_FAILED)
      die("mmap guest tls");
    g_guest_tp = (uintptr_t)tls + (1ULL << 19);
    g_guest_tp_good = g_guest_tp;
#if defined(__x86_64__)
    *(uintptr_t *)g_guest_tp=g_guest_tp;
#endif
  }
  g_loader_path = loader_path_saved;
  if (argc > 1 && !exec_mode)
    g_guest_elf = argv[1];
  if (g_guest_elf && !(g_chroot_dir && g_chroot_dir[0])) {
    char guest_real[1024];
    if (realpath(g_guest_elf, guest_real))
      g_guest_elf = strdup(guest_real);
  }
  /* A child re-exec'd through /proc/self/exe: resolve it now, while the
   * inherited VFS context still knows the real executable path. Storing
   * /proc/self/exe as the new context would make the next resolution loop. */
  if (g_guest_elf && !strcmp(g_guest_elf, "/proc/self/exe")) {
    char exe[EOM_PATH_CAP];
    int n = lfs_readlink(g_guest_elf, exe, sizeof(exe) - 1);
    if (n > 0 && strcmp(exe, "/proc/self/exe")) {
      exe[n] = '\0';
      g_guest_elf = strdup(exe);
    }
  }
  init_proc_fs();
  /* Applets de dump de bytes: implementacao nativa no host (o caminho
   * readv/TLS do musl nao e suportado pelo Darwin). */
  if (argc > 2 && getenv("EOM_NATIVE_HELPERS") && !g_chroot_dir && !eom_bind_count()) {
    extern int dumphelper(const char *, int, char **);
    const char *base = strrchr(argv[2], '/');
    base = base ? base + 1 : argv[2];
    if (!strcmp(base, "xxd") || !strcmp(base, "hexdump") ||
        !strcmp(base, "od")) {
      dumphelper(base, argc - 2, (char **)(argv + 2));
      return 0;
    }
  }
  if (argc < 2) {
    fprintf(stderr,
            "usage: %s [options] <linux.elf> [args...]\n"
            "try '%s --help' for more information\n",
            loader_path_saved, loader_path_saved);
    return 1;
  }

  if (eom_session_init()) die("guest session limits");
  /* llvmpipe's multi-worker pool deadlocks under the guest threading
   * emulation (futex/pthread lock cycle), so default to a single worker
   * unless the user asked for another value. */
  if (!getenv("LP_NUM_THREADS"))
    setenv("LP_NUM_THREADS", "1", 1);
  if (g_chroot_dir && *g_chroot_dir &&
      eom_root_session_open(g_chroot_dir))
    die("root process registry");
  eom_guest_threads_init();
  eom_guest_cred_init();
  page_size = (uint64_t)sysconf(_SC_PAGESIZE);
  g_guest_page_size = page_size;
  {
    const char *guest_ps = getenv("ELFONMAC_GUEST_PAGE_SIZE");
    if (guest_ps && *guest_ps) {
      char *end = NULL;
      unsigned long long requested = strtoull(guest_ps, &end, 0);
      if (end && !*end && requested >= 4096 && requested <= 65536 &&
          (requested & (requested - 1)) == 0)
        g_guest_page_size = (uint64_t)requested;
    }
  }

  /* Com chroot/binds, um caminho absoluto do convidado normalmente e
   * relativo a raiz; se so existir no host, mantem o caminho como veio (o
   * argumento costuma ser o caminho do binario no host). */
  eom_main_image mi;
  int mi_rc = eom_main_image_load(argc, argv, exec_mode, page_size, &mi);
  if (mi_rc)
    return mi_rc;
  int fd = mi.fd;
  Elf64_Ehdr eh = mi.eh;
  uint64_t elf_size = mi.elf_size;
  const char *elf_path = mi.elf_path;
  int is_script = mi.is_script;
  eom_exec_plan script = mi.script;
  void *base = mi.base;
  uint64_t lo = mi.lo, hi = mi.hi;
  int64_t bias = mi.bias;
  void *arm_arena = mi.arm_arena;
  size_t arm_arena_size = mi.arm_arena_size;
  uint64_t vmin = mi.vmin, vmax = mi.vmax;
  const char *guest_title = strrchr(elf_path, '/');
  guest_title = guest_title ? guest_title + 1 : elf_path;
  eom_interp_params ip = {.fd = fd,
                          .eh = &eh,
                          .elf_size = elf_size,
                          .page = page_size,
                          .base = base,
                          .lo = lo,
                          .hi = hi,
                          .arm_arena = arm_arena,
                          .arm_arena_size = arm_arena_size,
                          .elf_path = elf_path,
                          .guest_elf = g_guest_elf};
  eom_interp_result ir;
  if (eom_load_interp(&ip, &ir)) {
    close(fd);
    return 1;
  }
  int use_libc_stub = ir.use_libc_stub;
  int has_interp = ir.has_interp;
  void *interp_base = ir.interp_base;
  int64_t interp_bias = ir.interp_bias;
  uint64_t interp_entry = ir.interp_entry;
  /*
   * ET_EXEC nao tem relocacoes: ponteiros para dados/code ficam com os
   * enderecos virtuais originais. Aplicamos o bias a todo qword que aponta
   * para dentro da imagem (segmentos gravaveis).
   */
  if (getenv("ELFONMAC_FIXDBG") && eh.e_type == ET_EXEC) {
    uint32_t *gh = (uint32_t *)((uint8_t *)base + 0x2d0);
    fprintf(stderr, "[FIX] gnu.hash mem: %08x %08x %08x %08x\n", gh[0], gh[1],
            gh[2], gh[3]);
  }
  size_t fixed_up = 0;
  /* Simbolos definidos do .dynsym (para o scan saber quais qwords em
   * secoes gravaveis sao ponteiros de verdade, sem tocar em dados
   * empacotados que apenas parecem enderecos). */
  uint64_t *sym_vas = NULL;
  size_t n_sym_vas = 0;
  uint64_t *obj8_vas = NULL;
  size_t n_obj8_vas = 0;
  uint64_t *obj_va = NULL, *obj_sz = NULL;
  size_t n_obj = 0;
  uint64_t nobits_va[64], nobits_sz[64];
  size_t n_nobits = 0;
  uint64_t *sym_tab_val = NULL; /* per-index defined sym VA (0=undef) */
  size_t n_sym_tab = 0;
  uint64_t *reloc_slots = NULL; /* r_offsets cobertos por DT_RELA */
  size_t n_reloc_slots = 0;
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type != SHT_DYNSYM)
        continue;
      size_t cnt = sh.sh_size / sizeof(Elf64_Sym);
      sym_vas = malloc(cnt * sizeof(uint64_t));
      obj8_vas = malloc(cnt * sizeof(uint64_t));
      obj_va = malloc(cnt * sizeof(uint64_t));
      obj_sz = malloc(cnt * sizeof(uint64_t));
      if (!sym_vas || !obj8_vas || !obj_va || !obj_sz)
        break;
      sym_tab_val = calloc(cnt, sizeof(uint64_t));
      n_sym_tab = cnt;
      if (getenv("EOM_DEBUG_SYMS"))
        fprintf(stderr,
                "[SYMS] cnt=%zu sym_vas=%p obj8=%p obj=%p sz=%p pid=%d\n", cnt,
                (void *)sym_vas, (void *)obj8_vas, (void *)obj_va,
                (void *)obj_sz, getpid());
      for (size_t j = 0; j < cnt; j++) {
        Elf64_Sym sym;
        if (pread(fd, &sym, sizeof(sym), sh.sh_offset + j * sizeof(sym)) !=
            sizeof(sym))
          continue;
        if (sym.st_shndx == SHN_UNDEF || !sym.st_value)
          continue;
        if (sym_tab_val)
          sym_tab_val[j] = sym.st_value;
        sym_vas[n_sym_vas++] = sym.st_value;
        unsigned char type = ELF64_ST_TYPE(sym.st_info);
        if (type == STT_OBJECT) {
          if (sym.st_size == 8)
            obj8_vas[n_obj8_vas++] = sym.st_value;
          if (sym.st_size > 8) {
            if (n_obj >= cnt || (uintptr_t)obj_va < 0x10000 ||
                (uintptr_t)obj_sz < 0x10000) {
              fprintf(stderr,
                      "[SYMS] reject cnt=%zu n_obj=%zu va=%p sz=%p val=%#llx\n",
                      cnt, n_obj, (void *)obj_va, (void *)obj_sz,
                      (unsigned long long)sym.st_value);
              break;
            }
            obj_va[n_obj] = sym.st_value;
            obj_sz[n_obj] = sym.st_size;
            n_obj++;
          }
        }
      }
      break;
    }
    for (int i = 0; i < eh.e_shnum && n_nobits < 64; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_type == SHT_NOBITS && (sh.sh_flags & SHF_ALLOC) && sh.sh_size) {
        nobits_va[n_nobits] = sh.sh_addr;
        nobits_sz[n_nobits] = sh.sh_size;
        n_nobits++;
      }
    }
    /* Aplica as relocacoes do proprio binario (ABS64/RELATIVE definidos):
     * o ld.so as refara depois por cima, mas registrar os r_offsets
     * permite ao scan nao biasar duas vezes slots ja cobertos. */
    {
      uint64_t rela_va = 0, relasz = 0, jmprel_va = 0, pltrelsz = 0;
      for (int i = 0; i < eh.e_phnum; i++) {
        Elf64_Phdr ph;
        if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
          continue;
        if (ph.p_type != PT_DYNAMIC)
          continue;
        for (uint64_t off = 0; off + 16 <= ph.p_filesz; off += 16) {
          Elf64_Dyn dyn;
          if (pread(fd, &dyn, sizeof(dyn), ph.p_offset + off) != sizeof(dyn))
            break;
          if (dyn.d_tag == DT_RELA) rela_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_RELASZ) relasz = dyn.d_un.d_val;
          else if (dyn.d_tag == DT_JMPREL) jmprel_va = dyn.d_un.d_ptr;
          else if (dyn.d_tag == DT_PLTRELSZ) pltrelsz = dyn.d_un.d_val;
          if (dyn.d_tag == DT_NULL) break;
        }
        break;
      }
      if ((rela_va && relasz) || (jmprel_va && pltrelsz)) {
        /* VA -> offset no ficheiro via PT_LOAD */
        int64_t rela_off = -1, plt_off = -1;
        for (int i = 0; i < eh.e_phnum; i++) {
          Elf64_Phdr ph;
          if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph)) != sizeof(ph))
            continue;
          if (ph.p_type != PT_LOAD)
            continue;
          if (rela_va >= ph.p_vaddr && rela_va < ph.p_vaddr + ph.p_filesz)
            rela_off = (int64_t)(ph.p_offset + (rela_va - ph.p_vaddr));
          if (jmprel_va >= ph.p_vaddr && jmprel_va < ph.p_vaddr + ph.p_filesz)
            plt_off = (int64_t)(ph.p_offset + (jmprel_va - ph.p_vaddr));
        }
        if (rela_off >= 0 || plt_off >= 0) {
          size_t nrel = rela_off >= 0 ? relasz / sizeof(Elf64_Rela) : 0;
          /* JUMP_SLOTs do .rela.plt: o ld.so faz *slot += l_addr no lazy
           * binding, por isso o scan nao pode biasar estes slots antes. */
          size_t nplt = plt_off >= 0 ? pltrelsz / sizeof(Elf64_Rela) : 0;
          reloc_slots = malloc((nrel + nplt) * sizeof(uint64_t));
          if (reloc_slots) {
            size_t applied = 0;
            for (size_t j = 0; j < nrel; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), rela_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
              uint32_t type = (uint32_t)rel.r_info;
              uint64_t *slot = (uint64_t *)((uint8_t *)base + (rel.r_offset - lo));
              if (rel.r_offset < lo || !eom_elf_range_ok(rel.r_offset-lo,8,hi-lo))
                continue;
              if (type == 1027) { /* R_AARCH64_RELATIVE */
                *slot = (uint64_t)bias + (uint64_t)rel.r_addend;
                applied++;
              } else if (type == 1024) { /* R_AARCH64_ABS64 */
                uint64_t si = rel.r_info >> 32;
                if (si < n_sym_tab && sym_tab_val && sym_tab_val[si]) {
                  *slot = (uint64_t)bias + sym_tab_val[si] +
                          (uint64_t)rel.r_addend;
                  applied++;
                }
              }
            }
            for (size_t j = 0; j < nplt; j++) {
              Elf64_Rela rel;
              if (pread(fd, &rel, sizeof(rel), plt_off + j * sizeof(rel)) !=
                  sizeof(rel))
                break;
              reloc_slots[n_reloc_slots++] = rel.r_offset;
            }
            /* ordena para busca binaria no scan (insercao, n pequeno) */
            for (size_t a = 1; a < n_reloc_slots; a++) {
              uint64_t key = reloc_slots[a];
              size_t b = a;
              while (b > 0 && reloc_slots[b - 1] > key) {
                reloc_slots[b] = reloc_slots[b - 1];
                b--;
              }
              reloc_slots[b] = key;
            }
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] DT_RELA applied=%zu slots=%zu (plt=%zu)\n",
                      applied, n_reloc_slots, nplt);
          }
        }
      }
    }
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] dynsym defined=%zu obj8=%zu objs=%zu nobits=%zu\n", n_sym_vas,
              n_obj8_vas, n_obj, n_nobits);
  }
  /* O patch do interprete esvaziou os intervalos executaveis (reset em
   * 982): recoloca os do executavel principal antes do scan, senao
   * arch_is_exec_addr() aceita qualquer valor e o scan corrompe qwords
   * de dados que apenas parecem enderecos de codigo. */
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (sh.sh_flags & SHF_EXECINSTR)
        arch_add_exec_range(sh.sh_addr, sh.sh_size);
    }
  }
  /* Slots referenciados pelo codigo (adrp+ldr e adrp+add+ldr nas secoes
   * executaveis): evidencia de uso real como ponteiro, sem depender de
   * heuristicas de valor. */
  uint64_t *ref_slots = NULL;
  size_t n_ref_slots = 0, cap_ref_slots = 0;
  /* Regioes de dados acessadas por cargas estreitas indexadas (ldrh/ldrsh/
   * ldrsw). Tabelas de saltos guardam deslocamentos de 16/32 bits, nao
   * ponteiros: um qword com duas entradas pode parecer um endereco da
   * imagem e ser biasado por engano. */
  uint64_t *narrow_tables = NULL;
  size_t n_narrow_tables = 0, cap_narrow_tables = 0;
  size_t narrow_skipped = 0;
#define EOM_NARROW_INDEXED(ins)                                      \
  ((((ins) & 0xFFE00000u) == 0x78600000u) /* ldrh  reg */            \
   || (((ins) & 0xFFE00000u) == 0x78A00000u) /* ldrsh reg */         \
   || (((ins) & 0xFFE00000u) == 0xB8A00000u)) /* ldrsw reg */
  if (has_interp && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_EXECINSTR) || sh.sh_size < 8)
        continue;
      const uint32_t *code =
          (const uint32_t *)((uint8_t *)base + (sh.sh_addr - lo));
      size_t nins = sh.sh_size / 4;
      for (size_t k = 0; k + 1 < nins; k++) {
        uint32_t ins = code[k];
        if ((ins & 0x9F000000u) != 0x90000000u)
          continue; /* nao ADRP */
        uint64_t va = sh.sh_addr + k * 4;
        int64_t imm21 = (int64_t)(((ins >> 5) & 0x7FFFFu) << 2) |
                        ((ins >> 29) & 3u);
        if (imm21 & (1 << 20))
          imm21 -= (1 << 21);
        uint64_t page = (va & ~0xfffULL) + (uint64_t)(imm21 * 4096);
        unsigned rd = ins & 31;
        for (size_t j = k + 1; j < nins && j <= k + 6; j++) {
          uint32_t n2 = code[j];
          uint64_t slot = 0;
          int have = 0;
          if (EOM_NARROW_INDEXED(n2) && ((n2 >> 5) & 31) == rd && j == k + 1) {
            int has_br = 0;
            for (size_t z = j + 1; z < nins && z <= j + 4; z++)
              if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                has_br = 1;
                break;
              }
            size_t span = has_br ? eom_jump_table_span(code, k, n2) : 0;
            if (span)
              eom_note_narrow(&narrow_tables, &n_narrow_tables,
                              &cap_narrow_tables, page, span);
          }
          if ((n2 & 0xFFC00000u) == 0xF9400000u && ((n2 >> 5) & 31) == rd) {
            slot = page + (uint64_t)((n2 >> 10) & 0xFFF) * 8; /* ldr direto */
            have = 1;
          } else if ((n2 & 0xFF800000u) == 0x91000000u &&
                     ((n2 >> 5) & 31) == rd) {
            unsigned rd2 = n2 & 31;
            uint64_t imm12 = (n2 >> 10) & 0xFFF;
            if ((n2 >> 22) & 1)
              imm12 <<= 12;
            uint64_t tgt = page + imm12;
            for (size_t m = j + 1; m < nins && m <= j + 6; m++) {
              uint32_t n3 = code[m];
              if (EOM_NARROW_INDEXED(n3) && ((n3 >> 5) & 31) == rd2) {
                /* So trate como tabela de saltos se o valor lido virar
                 * alvo de um salto indireto logo em seguida (idioma
                 * adr/add sbfm/br). */
                int has_br = 0;
                for (size_t z = m + 1; z < nins && z <= m + 4; z++)
                  if ((code[z] & 0xFFFFFC1Fu) == 0xD61F0000u) {
                    has_br = 1;
                    break;
                  }
                size_t span =
                    has_br ? eom_jump_table_span(code, k, n3) : 0;
                if (span)
                  eom_note_narrow(&narrow_tables, &n_narrow_tables,
                                  &cap_narrow_tables, tgt, span);
                if (span && getenv("ELFONMAC_FIXDBG"))
                  fprintf(stderr,
                          "[FIX] narrow-mark base=%#llx span=%#zx code=%#llx\n",
                          (unsigned long long)tgt, span,
                          (unsigned long long)va);
              }
              if ((n3 & 0xFFC00000u) == 0xF9400000u &&
                  ((n3 >> 5) & 31) == rd2) {
                slot = tgt + (uint64_t)((n3 >> 10) & 0xFFF) * 8;
                have = 1;
                break;
              }
            }
          }
          if (!have)
            continue;
          if (slot < vmin || slot >= vmax)
            continue;
          if (n_ref_slots == cap_ref_slots) {
            if (cap_ref_slots >= EOM_ELF_METADATA_MAX / sizeof(uint64_t)) break;
            size_t next = cap_ref_slots ? cap_ref_slots * 2 : 4096;
            uint64_t *grown = realloc(ref_slots, next * sizeof(uint64_t));
            if (!grown) break;
            ref_slots = grown;
            cap_ref_slots = next;
          }
          ref_slots[n_ref_slots++] = slot;
          break;
        }
      }
    }
    if (ref_slots && n_ref_slots > 1)
      qsort(ref_slots, n_ref_slots, sizeof(uint64_t), eom_cmp_u64);
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] referenced slots=%zu\n", n_ref_slots);
  }
  /* ET_EXEC nao e relocalizavel pelo ld.so: com bias forcado (macOS exige
   * enderecos altos), corrigimos os ponteiros absolutos. Secoes que o
   * proprio ld.so interpreta como vaddrs (.dynamic, tabelas dyn) ficam
   * intactas. Para ET_DYN com interprete, o ld.so faz tudo. */
  /* O scan so faz sentido para ET_EXEC: binarios ET_DYN sao relocados
   * pelo proprio ld.so (inclusive quando ele e o programa principal,
   * caso em que varrer .dynamic corromperia os d_tag). ET_EXEC nao tem
   * relocacoes RELATIVE para os ponteiros absolutos, entao o scan e a
   * unica correcao possivel (com ou sem interprete). */
  int do_fixup = (eh.e_type == ET_EXEC &&
                  !getenv("EOM_NO_ETEXEC_FIXUP"));
  if (do_fixup && eh.e_shoff && eh.e_shentsize == sizeof(Elf64_Shdr)) {
    /* intervalos executaveis (para nao tocar em dados que parecem
     * ponteiros quando ha interprete) */
    struct { uint64_t a, s; } exr[64];
    int nexr = 0;
    for (int i = 0; i < eh.e_shnum && nexr < 64; i++) {
      Elf64_Shdr xs;
      if (pread(fd, &xs, sizeof(xs), eh.e_shoff + i * sizeof(xs)) != sizeof(xs))
        continue;
      if (xs.sh_flags & SHF_EXECINSTR) {
        exr[nexr].a = xs.sh_addr;
        exr[nexr].s = xs.sh_size;
        nexr++;
      }
    }
    /* Intervalos gravaveis da imagem: alvos plausiveis de ponteiros
     * absolutos guardados em .data (tabelas de specs, vtables estaticas). */
    struct { uint64_t a, s; } wrr[8];
    int nwrr = 0;
    for (int i = 0; i < eh.e_phnum && nwrr < 8; i++) {
      Elf64_Phdr wp;
      if (pread(fd, &wp, sizeof(wp), eh.e_phoff + i * sizeof(wp)) != sizeof(wp))
        continue;
      if (wp.p_type == PT_LOAD && (wp.p_flags & PF_W)) {
        wrr[nwrr].a = wp.p_vaddr;
        wrr[nwrr].s = wp.p_memsz;
        nwrr++;
      }
    }
    for (int i = 0; i < eh.e_shnum; i++) {
      Elf64_Shdr sh;
      if (pread(fd, &sh, sizeof(sh), eh.e_shoff + i * sizeof(sh)) != sizeof(sh))
        continue;
      if (!(sh.sh_flags & SHF_ALLOC) || (sh.sh_flags & SHF_EXECINSTR) ||
          sh.sh_size < 8)
        continue;
      /* so secoes de dados: nunca .interp/.dynamic/.hash/.dynsym... */
      char name[64] = {0};
      /* e_shstrndx pode vir como SHN_XINDEX (0xffff): o indice real
       * esta em sh_link da secao 0. */
      unsigned shstrndx = eh.e_shstrndx;
      if (shstrndx == 0xffff && eh.e_shnum > 0) {
        Elf64_Shdr s0;
        pread(fd, &s0, sizeof(s0), eh.e_shoff);
        shstrndx = s0.sh_link;
      }
      if (shstrndx < eh.e_shnum) {
        Elf64_Shdr strsh;
        pread(fd, &strsh, sizeof(strsh),
              eh.e_shoff + shstrndx * sizeof(strsh));
        pread(fd, name, sizeof(name) - 1, strsh.sh_offset + sh.sh_name);
      }
      int writable = (sh.sh_flags & SHF_WRITE) != 0;
      /* ld.so of the guest relocates the main image with l_addr = bias, so
       * R_AARCH64_RELATIVE writes bias + addend. Biasing the addend here
       * would apply the bias twice. */
      if (has_interp && !strcmp(name, ".rela.dyn"))
        continue;
      int is_data = writable || !strncmp(name, ".rodata", 7) ||
                    !strncmp(name, ".data.rel.ro", 12);
      if (!is_data)
        continue;
      if (has_interp &&
          (!strncmp(name, ".dynamic", 8) || !strncmp(name, ".dyn", 4) ||
           !strncmp(name, ".hash", 5) || !strncmp(name, ".gnu", 4) ||
           !strncmp(name, ".rel", 4) || !strncmp(name, ".eh_frame", 9)))
        continue;
      /* .got NAO e excluido: para ET_EXEC com bias forcado, slots GOT que
       * apontam para dados do proprio binario (sem relocacao) contem VAs
       * absolutos que so o nosso scan corrige; slots geridos pelo ld.so
       * via relocacoes sao sobrescritos depois, sem dano. */
      uint8_t *seg = (uint8_t *)base + (sh.sh_addr - lo);
      /* Coleta os qwords de .rodata que apontam para a imagem: sao os
       * candidatos a ponteiro absoluto nao rebaseado que a recuperacao
       * em runtime pode corrigir com mprotect temporario. */
      if (!writable && !strncmp(name, ".rodata", 7)) {
        static size_t cap;
        for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
          uint64_t v;
          memcpy(&v, seg + off, 8);
          if (v < vmin || v >= vmax)
            continue;
          if (g_ro_ptr_count == cap) {
            size_t ncap = cap ? cap * 2 : 4096;
            eom_ro_ptr_t *np = realloc(g_ro_ptrs, ncap * sizeof(*np));
            if (!np)
              break;
            g_ro_ptrs = np;
            cap = ncap;
          }
          g_ro_ptrs[g_ro_ptr_count].value = v;
          g_ro_ptrs[g_ro_ptr_count].slot = (uintptr_t)(seg + off);
          g_ro_ptr_count++;
        }
      }
      size_t data_slots = sh.sh_size / sizeof(uint64_t);
      uint8_t *array_ptr_slots = NULL;
      if (has_interp && writable && !strcmp(name, ".data") &&
          ref_slots && n_ref_slots) {
        array_ptr_slots = calloc(data_slots, 1);
        if (array_ptr_slots) {
          /* Stripped ET_EXEC files can keep pointer tables in .data without
           * relocations or local symbols. Recognize repeated pointer fields
           * only when code references their table base and at least five
           * entries at a regular stride contain in-image addresses. */
          for (size_t start = 0; start < data_slots; start++) {
            uint64_t first = 0;
            memcpy(&first, seg + start * sizeof(uint64_t), sizeof(first));
            if (first < vmin || first >= vmax)
              continue;
            uint64_t slot_va = sh.sh_addr + start * sizeof(uint64_t);
            size_t lo_i = 0, hi_i = n_ref_slots;
            while (lo_i < hi_i) {
              size_t mid = (lo_i + hi_i) / 2;
              if (ref_slots[mid] + 0x20 < slot_va)
                lo_i = mid + 1;
              else
                hi_i = mid;
            }
            if (lo_i >= n_ref_slots || ref_slots[lo_i] > slot_va + 0x20)
              continue;
            for (size_t stride = 8; stride <= 0x100; stride += 8) {
              size_t count = 0;
              for (size_t j = start; j < data_slots; j += stride / 8) {
                uint64_t value = 0;
                memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                if (value < vmin || value >= vmax)
                  break;
                count++;
              }
              if (count >= 5)
                for (size_t j = start; j < data_slots; j += stride / 8) {
                  uint64_t value = 0;
                  memcpy(&value, seg + j * sizeof(uint64_t), sizeof(value));
                  if (value < vmin || value >= vmax)
                    break;
                  array_ptr_slots[j] = 1;
                }
              }
          }
        }
      }
      if (getenv("ELFONMAC_FIXDBG"))
        fprintf(stderr, "[FIX] secao %s @%llx size=%llu base=%p\n", name,
                (unsigned long long)sh.sh_addr, (unsigned long long)sh.sh_size,
                base);
      for (size_t off = 0; off + 8 <= sh.sh_size; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (reloc_slots && n_reloc_slots) {
          uint64_t sva = sh.sh_addr + off;
          size_t lo_i = 0, hi_i = n_reloc_slots;
          while (lo_i < hi_i) {
            size_t mid = (lo_i + hi_i) / 2;
            if (reloc_slots[mid] < sva) lo_i = mid + 1; else hi_i = mid;
          }
          if (lo_i < n_reloc_slots && reloc_slots[lo_i] == sva)
            continue; /* ld.so (ou nos) ja tratou este slot */
        }
        if (v >= vmin && v < vmax) {
          int narrow = 0;
          for (size_t k = 0; k + 1 < n_narrow_tables; k += 2)
            if (sh.sh_addr + off >= narrow_tables[k] &&
                sh.sh_addr + off < narrow_tables[k + 1]) {
              narrow = 1;
              break;
            }
          if (narrow) {
            narrow_skipped++;
            if (getenv("ELFONMAC_FIXDBG"))
              fprintf(stderr, "[FIX] narrow-skip %s+%#llx %#llx\n", name, off,
                      (unsigned long long)v);
            continue; /* tabela lida em pedacos estreitos: nao e ponteiro */
          }
          /* Densidade de ponteiros na vizinhanca do slot: distingue uma
           * tabela de ponteiros de bytes empacotados que apenas parecem um
           * endereco. */
          int neighbor_ptr = 0, isolated = 0;
          if (!writable) {
            for (int q = -4; q <= 4; q++) {
              if (q == 0) continue;
              int64_t no = (int64_t)off + (int64_t)q * 8;
              if (no < 0 || (uint64_t)no + 8 > sh.sh_size) continue;
              uint64_t nv;
              memcpy(&nv, seg + no, 8);
              /* Slots anteriores ja foram biasados nesta varredura: aceite
               * os dois estados, senao a ultima entrada de um bloco de
               * ponteiros fica sem vizinhos e e pulada. */
              if ((nv >= vmin && nv < vmax) ||
                  (nv >= vmin + (uint64_t)bias &&
                   nv < vmax + (uint64_t)bias)) {
                neighbor_ptr = 1;
                break;
              }
            }
            isolated = !neighbor_ptr;
          }
          /* Packed, NUL-padded literals can numerically resemble a low
           * ET_EXEC address (for example the qword "GiB"). Isso vale
           * tambem quando ha vizinhos-ponteiro: so um alvo executavel
           * pode ser um ponteiro de verdade nesse caso (uma string como
           * "FLT\\0" aponta para .rodata e nao pode ser endereco de codigo). */
          if ((!neighbor_ptr || !arch_is_exec_addr(v)) && !writable &&
              !strncmp(name, ".rodata", 7)) {
            /* Se o valor aponta para uma string imprimivel valida, ele e um
             * ponteiro para string, nao um literal empacotado tipo "GiB". */
            int target_string = 0;
            if (v >= vmin && v < vmax) {
              const unsigned char *tp =
                  (const unsigned char *)((uint8_t *)base + (v - lo));
              int tn = 0;
              while (tn < 48 && tp[tn] >= 0x20 && tp[tn] <= 0x7e) tn++;
              if (tn > 1 && tn < 48 && tp[tn] == 0) target_string = 1;
            }
            const unsigned char *bytes = (const unsigned char *)&v;
            size_t n = 0;
            while (n < sizeof(v) && bytes[n] >= 0x20 && bytes[n] <= 0x7e)
              n++;
            if (!target_string && n >= 2 && n < sizeof(v) && bytes[n] == 0) {
              size_t tail = n + 1;
              while (tail < sizeof(v) && bytes[tail] == 0)
                tail++;
              if (tail == sizeof(v))
                continue;
            }
          }
          /* Com interprete, so corrige ponteiros para codigo em secoes
           * genericas: valores em .rodata que apenas parecem enderecos
           * (strings, tabelas) ficariam corrompidos. Mas .data.rel.ro e
           * .got sao tabelas de ponteiros por construcao: ai biasamos
           * tambem ponteiros para dados (sem relocacao em ET_EXEC, o
           * ld.so nao os corrige). */
          if (has_interp) {
            int ptr_section =
                !strncmp(name, ".data.rel.ro", 12) || !strncmp(name, ".got", 4);
            /* Um alvo executavel desalinhado nunca e ponteiro de codigo:
             * instrucoes sao 4-alinhadas. Campos empacotados em tabelas de
             * .data.rel.ro (ex.: flags|len da tabela de diretivas do libcpp)
             * caem na faixa de .text e seriam biasados por engano. */
            if (ptr_section && arch_is_exec_addr(v) && (v & 3))
              continue;
            /* Descritor {nome, flags|len, handler}: o qword anterior aponta
             * para um identificador curto e os 16 bits baixos de v sao o
             * comprimento desse identificador. E um campo empacotado (ex.:
             * 0x1000004 para "else"), nao um ponteiro de codigo. */
            if (ptr_section && arch_is_exec_addr(v) && off >= 8) {
              uint64_t prev = 0;
              memcpy(&prev, seg + off - 8, 8);
              /* O slot do nome pode ja ter sido biasado nesta varredura. */
              if (prev >= vmin + (uint64_t)bias &&
                  prev < vmax + (uint64_t)bias)
                prev -= (uint64_t)bias;
              if (prev >= vmin && prev + 24 <= vmax) {
                const unsigned char *pn =
                    (const unsigned char *)((uint8_t *)base + (prev - lo));
                size_t pl = 0;
                while (pl < 24 && pn[pl] &&
                       ((pn[pl] >= 'a' && pn[pl] <= 'z') ||
                        (pn[pl] >= 'A' && pn[pl] <= 'Z') ||
                        (pn[pl] >= '0' && pn[pl] <= '9') || pn[pl] == '_'))
                  pl++;
                if (pl > 0 && pl < 24 && pn[pl] == 0 && (v & 0xffff) == pl)
                  continue;
              }
            }
            /* Ponteiro exato para simbolo definido, ou valor inicial de
             * um objeto global de 8 bytes (variavel ponteiro em .data):
             * so nesses casos biasamos em secoes gravaveis genericas. */
            int sym_ptr = array_ptr_slots && off / sizeof(uint64_t) < data_slots &&
                          array_ptr_slots[off / sizeof(uint64_t)];
            /* Simbolo definido exato identifica um ponteiro em qualquer
             * secao (inclusive .rodata com vtables/tabelas const). */
            int dyn_ptr = 0;
            if (!ptr_section) {
              for (size_t k = 0; k < n_sym_vas; k++)
                if (v == sym_vas[k]) { dyn_ptr = 1; break; }
            }
            if (dyn_ptr)
              sym_ptr = 1;
            if (writable && !ptr_section) {
              uint64_t slot_va = sh.sh_addr + off;
              if (!sym_ptr)
                for (size_t k = 0; k < n_obj8_vas; k++)
                  if (slot_va == obj8_vas[k]) { sym_ptr = 1; break; }
              if (!sym_ptr) {
                /* Campo ponteiro dentro de objeto global definido cujo
                 * alvo cai em .bss: padrao de variaveis ponteiro para
                 * objetos estaticos (ex.: contexto de diagnostico). */
                int in_obj = 0, in_bss = 0;
                for (size_t k = 0; k < n_obj; k++)
                  if (slot_va >= obj_va[k] &&
                      slot_va < obj_va[k] + obj_sz[k]) { in_obj = 1; break; }
                if (in_obj)
                  for (size_t k = 0; k < n_nobits; k++)
                    if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k]) {
                      in_bss = 1;
                      break;
                    }
                if (in_obj && in_bss)
                  sym_ptr = 1;
              }
            }
            /* A code reference identifies pointer slots in read-only tables
             * too (e.g. .rodata pointer arrays); use it for data and text
             * targets without scanning unrelated aligned constants. */
            if (!sym_ptr && ref_slots && n_ref_slots) {
              uint64_t slot_va = sh.sh_addr + off;
              size_t lo_i = 0, hi_i = n_ref_slots;
              while (lo_i < hi_i) {
                size_t mid = (lo_i + hi_i) / 2;
                if (ref_slots[mid] < slot_va) lo_i = mid + 1;
                else hi_i = mid;
              }
              if (lo_i < n_ref_slots && ref_slots[lo_i] == slot_va)
                sym_ptr = 1;
            }
            /* Legacy fallback: bias every in-image qword in .data. This can
             * corrupt integer state that merely resembles an image VA, so
             * keep it opt-in; symbol and instruction-referenced slots above
             * remain the default targeted fixups. */
            int data_all = getenv("EOM_SCAN_DATA_ALL") != NULL;
            /* Tabelas de ponteiros em .rodata (const com enderecos
             * absolutos, ex.: static_spec_functions): o alvo e 8-alinhado,
             * ao contrario das strings - literais empacotados ja foram
             * filtrados acima. */
            if (!sym_ptr && !writable && (v & 7) == 0)
              sym_ptr = 1;
            int code_ptr = arch_is_exec_addr(v) &&
                           (writable || ((v & 3) == 0 && neighbor_ptr));
            if (!ptr_section && !sym_ptr && !data_all && !code_ptr) {
              /* Ponteiro em secao gravavel para outro objeto gravavel da
               * imagem (.bss/.data: variavel global estatica nao
               * exportada). Inteiros raramente caem nesse intervalo. */
              int data_ptr = 0;
              {
                for (size_t k = 0; k < n_nobits && !data_ptr; k++)
                  if (v >= nobits_va[k] && v < nobits_va[k] + nobits_sz[k])
                    data_ptr = 1;
                for (int k = 0; k < nwrr && !data_ptr; k++)
                  if (v >= wrr[k].a && v < wrr[k].a + wrr[k].s)
                    data_ptr = 1;
              }
              /* Nome de spec/string: aponta para um identificador C curto em
               * .rodata (ex.: tabelas {nome, funcao}). Inteiros que caem
               * exatamente num inicio de string valida sao raros. */
              int str_ptr = 0;
              if (!data_ptr) {
                const unsigned char *sp =
                    (const unsigned char *)((uint8_t *)base + (v - lo));
                int n = 0;
                while (n < 32) {
                  unsigned char ch = sp[n];
                  if (!ch) break;
                  if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
                        ch == '.'))
                    break;
                  n++;
                }
                if (n > 0 && n < 32 && sp[n] == 0)
                  str_ptr = 1;
              }
              if (!data_ptr && !str_ptr)
                continue;
            }
            /* Descritor de opcao de linha de comando (cl_option):
             * {neg_index=-1, bitfields|flag_var_offset|var_enum, var_type=0}.
             * O qword do meio e um campo u16 empacotado, nao um ponteiro,
             * mesmo com vizinhos-ponteiro da entrada seguinte da tabela. */
            if (!writable && arch_is_exec_addr(v) && off >= 8 &&
                off + 16 <= sh.sh_size) {
              uint64_t prev, next;
              memcpy(&prev, seg + off - 8, 8);
              memcpy(&next, seg + off + 8, 8);
              if (prev >= (uint64_t)bias &&
                  prev < (uint64_t)bias + vmax)
                prev -= (uint64_t)bias;
              if ((prev & 0xffffffffu) == 0xffffffffu && next < 0x100 &&
                  (v >> 32) == 0 && (v & 0xffff) < 0x400)
                continue;
            }
            /* Um valor de .text isolado em .rodata (sem vizinhos que sejam
             * ponteiros da imagem) e tipicamente um campo empacotado, nao um
             * ponteiro de codigo. */
            if (!writable && (isolated || arch_is_exec_addr(v)) &&
                !code_ptr && !dyn_ptr)
              continue;
          }
          v += (uint64_t)bias;
          if (getenv("ELFONMAC_FIXDBG"))
            fprintf(stderr, "[FIX] bias %s+%#llx %#llx base=%p\n", name,
                    (unsigned long long)off,
                    (unsigned long long)(v - (uint64_t)bias), base);
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
      free(array_ptr_slots);
    }
    if (getenv("ELFONMAC_FIXDBG"))
      fprintf(stderr, "[FIX] narrow tables=%zu skipped=%zu base=%p bias=%#llx\n",
              n_narrow_tables / 2, narrow_skipped, base,
              (unsigned long long)bias);
    free(narrow_tables);
    narrow_tables = NULL;
    n_narrow_tables = cap_narrow_tables = 0;
    free(ref_slots);
    ref_slots = NULL;
    n_ref_slots = cap_ref_slots = 0;
  } else if (do_fixup) {
    for (int i = 0; i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_LOAD || (ph.p_flags & PF_X))
        continue;
      uint8_t *seg = (uint8_t *)base + (ph.p_vaddr - lo);
      for (size_t off = 0; off + 8 <= ph.p_memsz; off += 8) {
        uint64_t v;
        memcpy(&v, seg + off, 8);
        if (v >= vmin && v < vmax) {
          if (has_interp && !arch_is_exec_addr(v))
            continue;
          v += (uint64_t)bias;
          memcpy(seg + off, &v, 8);
          fixed_up++;
        }
      }
    }
  }
  if (elfonmac_verbose && fixed_up)
    fprintf(stderr, "[+] fixed up %zu absolute pointer(s)\n", fixed_up);
  if (getenv("ELFONMAC_DEBUG")) {
    size_t near = 0;
    for (size_t i = 0; i < g_ro_ptr_count; i++)
      if (g_ro_ptrs[i].value >= 0x1f00000 && g_ro_ptrs[i].value < 0x1f60000)
        near++;
    fprintf(stderr, "[FIX] candidatos .rodata=%zu (~0x1fxxxxx=%zu)\n",
            g_ro_ptr_count, near);
    if (vmin <= 0x2422fe0 && 0x2422fe0 < vmax) {
      uintptr_t want_slot = (uintptr_t)((uint8_t *)base + (0x2422fe0 - lo));
      uint64_t mem = 0;
      memcpy(&mem, (void *)want_slot, sizeof(mem));
      long found = -1;
      for (size_t i = 0; i < g_ro_ptr_count; i++)
        if (g_ro_ptrs[i].slot == want_slot) { found = (long)i; break; }
      fprintf(stderr, "[FIX] slot-0x2422fe0 host=%p mem=%#llx cand=%ld",
              (void *)want_slot, (unsigned long long)mem, found);
      if (found >= 0)
        fprintf(stderr, " candval=%#llx",
                (unsigned long long)g_ro_ptrs[found].value);
      fputc('\n', stderr);
    }
  }
  {
    const char *fa = getenv("ELFONMAC_FIXADDR");
    if (fa) {
      uint64_t a = strtoull(fa, NULL, 0);
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (a - lo));
      fprintf(stderr, "[FIXADDR] slot %#llx = %#llx (base=%p lo=%#llx)\n",
              (unsigned long long)a, (unsigned long long)*slot, base,
              (unsigned long long)lo);
    }
  }

  /*
   * Program headers carregam p_vaddr/p_paddr absolutos: o proprio glibc
   * le a sua tabela atraves de AT_PHDR, entao precisam do nosso bias.
   */
  if (bias && eh.e_type == ET_EXEC && !has_interp && !use_libc_stub) {
    uint64_t *e = (uint64_t *)base;
    e[3] += (uint64_t)bias; /* e_entry */
    Elf64_Phdr *ph = (Elf64_Phdr *)((uint8_t *)base + eh.e_phoff);
    for (int i = 0; i < eh.e_phnum; i++) {
      ph[i].p_vaddr += (uint64_t)bias;
      ph[i].p_paddr += (uint64_t)bias;
    }
  }

  /* Relocations such as R_AARCH64_COPY for __environ need the guest
   * environment before the libc stub links the image. */
  {
    extern char **environ;
    extern void eom_libc_set_invocation(char *);
    if (g_chroot_dir && *g_chroot_dir) {
      /* Ambiente do Linux dentro do chroot: nada do macOS atravessa. Os
       * servicos encaminhados sobrevivem ao exec pelos marcadores EOM_*. */
      if (getenv("EOM_GUEST_ENV")) {
        g_guest_envp = eom_guest_env_reentry(&g_guest_envc);
      } else {
        g_guest_envp = eom_chroot_env_snapshot(
            &g_guest_envc, enable_x11 || getenv("EOM_X11"),
            enable_pulseaudio || getenv("EOM_PULSE_HOST_SOCKET"),
            enable_wayland || getenv("EOM_WAYLAND"),
            enable_vaapi || getenv("EOM_VAAPI"), enable_gpu || getenv("EOM_GL"));
        setenv("EOM_GUEST_ENV", "1", 1);
      }
    } else {
      int ne = 0;
      while (environ && environ[ne]) ne++;
      g_guest_envp = eom_env_snapshot((const char *const *)environ, ne);
      g_guest_envc = ne;
      /* TMPDIR do host aponta para fora da visao do convidado (chroot) ou para
       * um /tmp compartilhado; /tmp do convidado e sempre o diretorio gerado.
       * HOME em /Users/<user> vira /home/<user> dentro do chroot. */
      {
        const char *tmpdir = getenv("TMPDIR");
        const char *home = getenv("HOME");
        const char *x11 = NULL;
        if (getenv("EOM_X11")) {
          x11 = eom_x11_display();
          if (!x11 || !*x11)
            x11 = eom_x11_socket();
        }
        int fix_tmp = tmpdir && strcmp(tmpdir, "/tmp") != 0;
        int fix_home = 0;
        static char fixed_home[EOM_PATH_CAP];
        static char fixed_display[EOM_PATH_CAP];
        if (g_chroot_dir && g_chroot_dir[0] && home &&
            !strncmp(home, "/Users", 6) && (!home[6] || home[6] == '/')) {
          snprintf(fixed_home, sizeof(fixed_home), "HOME=/home%s", home + 6);
          fix_home = 1;
        }
        int fix_display = x11 && x11[0] &&
                          snprintf(fixed_display, sizeof(fixed_display), "DISPLAY=%s", x11) <
                              (int)sizeof(fixed_display);
        if (fix_tmp || fix_home || fix_display) {
          static const char fixed_tmp[] = "TMPDIR=/tmp";
          static const char *patched_env[4096];
          int np = 0;
          for (int i = 0; i < ne && np < 4095; i++) {
            if (fix_tmp && !strncmp(environ[i], "TMPDIR=", 7))
              patched_env[np++] = fixed_tmp;
            else if (fix_home && !strncmp(environ[i], "HOME=", 5))
              patched_env[np++] = fixed_home;
            else if (fix_display && !strncmp(environ[i], "DISPLAY=", 8))
              patched_env[np++] = fixed_display;
            else
              patched_env[np++] = environ[i];
          }
          patched_env[np] = NULL;
          g_guest_envp = eom_env_snapshot(patched_env, np);
          g_guest_envc = np;
        }
      }
    }
    eom_libc_set_invocation((char *)(g_guest_elf ? g_guest_elf : elf_path));
  }

  if (use_libc_stub) {
    void *storage = MAP_FAILED;
    if (arm_arena != MAP_FAILED &&
        mprotect(arm_arena, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE) == 0)
      storage = arm_arena;
    if (storage == MAP_FAILED)
      storage = mmap(NULL, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (storage == MAP_FAILED) {
      fprintf(stderr, "[-] libc stub: cannot allocate trampoline storage: %s\n",
              strerror(errno));
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_prepare(storage, EOM_LIBC_CODE_SIZE)) {
      fprintf(stderr, "[-] libc stub: trampoline initialization failed\n");
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_relocate(fd, &eh, base, lo, hi)) {
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (elfonmac_verbose)
      fprintf(stderr, "[+] using built-in Linux ABI -> Darwin libc stub\n");
  }

  /* Native guest ld.so owns its dependencies; these shims are x86-64 only. */
  if (!use_libc_stub && !has_interp && eh.e_machine == EM_X86_64) {
    const char *libdir = getenv("ELFONMAC_LIB_PATH");
    for (int i = 0; libdir && i < eh.e_phnum; i++) {
      Elf64_Phdr ph;
      pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
      if (ph.p_type != PT_DYNAMIC) continue;
      Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
      Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
      for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag != DT_NEEDED) continue;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] NEEDED val=%llu\n",
                  (unsigned long long)dyn->d_un.d_val);
        const char *name = 0;
        /* string vem da tabela dinamica; procuramos em .dynstr via DT_STRTAB */
        Elf64_Dyn *d2 = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
        uint64_t strtab = 0, strsz = 0;
        for (; d2 < end && d2->d_tag != DT_NULL; d2++) {
          if (d2->d_tag == DT_STRTAB) strtab = d2->d_un.d_ptr;
          if (d2->d_tag == DT_STRSZ) strsz = d2->d_un.d_val;
        }
        strtab = elf_undyn(strtab, lo, bias);
        uint64_t noff = dyn->d_un.d_val;
        if (strtab < lo || !eom_elf_range_ok(strtab-lo,strsz,hi-lo) || noff >= strsz)
          return 1;
        name = (const char *)((uint8_t *)base + strtab - lo + noff);
        if (!memchr(name,0,strsz-noff) || !*name || strchr(name,'/')) return 1;
        if (getenv("ELFONMAC_DYNDBG"))
          fprintf(stderr, "[DYNDBG] name=%s strtab=%llx\n", name,
                  (unsigned long long)strtab);
        char path[512];
        if (snprintf(path, sizeof(path), "%s/%s", libdir, name) >= (int)sizeof(path))
          return 1;
        if (elf_dyn_load(path) == 0 && elfonmac_verbose)
          fprintf(stderr, "[+] modulo %s carregado\n", name);
      }
    }
  }

  /* Relocacoes R_X86_64_RELATIVE de binarios PIE/ET_DYN.
   * Com interprete, quem relocaliza e o ld.so do convidado. */
  for (int i = 0; !use_libc_stub && !has_interp && i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_DYNAMIC)
      continue;
    Elf64_Dyn *dyn = (Elf64_Dyn *)((uint8_t *)base + (ph.p_vaddr - lo));
    uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
    uint64_t symtab_off = 0, strtab_off = 0, strsz = 0;
    uint64_t jmprel = 0, pltrelsz = 0;
    Elf64_Dyn *end = dyn + ph.p_memsz / sizeof(*dyn);
    for (; dyn < end && dyn->d_tag != DT_NULL; dyn++) {
      if (dyn->d_tag == DT_RELA) rela = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_RELASZ) relasz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_RELAENT) relaent = dyn->d_un.d_val;
      if (dyn->d_tag == DT_JMPREL) jmprel = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_PLTRELSZ) pltrelsz = dyn->d_un.d_val;
      if (dyn->d_tag == DT_SYMTAB) symtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRTAB) strtab_off = dyn->d_un.d_ptr;
      if (dyn->d_tag == DT_STRSZ) strsz = dyn->d_un.d_val;
    }
    rela = elf_undyn(rela, lo, bias);
    jmprel = elf_undyn(jmprel, lo, bias);
    symtab_off = elf_undyn(symtab_off, lo, bias);
    strtab_off = elf_undyn(strtab_off, lo, bias);
    size_t nreloc = 0;
    if (getenv("ELFONMAC_RELDBG"))
      fprintf(stderr, "[RELTAB] rela=%llx relasz=%llx jmprel=%llx pltrelsz=%llx\n",
              (unsigned long long)rela, (unsigned long long)relasz,
              (unsigned long long)jmprel, (unsigned long long)pltrelsz);
    for (int tab = 0; tab < 2; tab++) {
    uint64_t table = tab ? jmprel : rela;
    uint64_t tablesz = tab ? pltrelsz : relasz;
    if (!tablesz) continue;
    if (relaent != sizeof(Elf64_Rela) || tablesz % relaent || table < lo ||
        !eom_elf_range_ok(table-lo,tablesz,hi-lo)) return 1;
    for (uint64_t off = 0; off < tablesz; off += relaent) {
      Elf64_Rela *r = (Elf64_Rela *)((uint8_t *)base + table - lo + off);
      uint32_t type = ELF64_R_TYPE(r->r_info);
      if (!type) continue;
      if (r->r_offset < lo || !eom_elf_range_ok(r->r_offset-lo,8,hi-lo)) return 1;
      uint64_t *slot = (uint64_t *)((uint8_t *)base + (r->r_offset - lo));
      if (getenv("ELFONMAC_RELDBG"))
        fprintf(stderr, "[REL] tab=%d off=%llx roff=%llx type=%u slot=%p\n",
                tab, (unsigned long long)off, (unsigned long long)r->r_offset,
                type, (void*)slot);
      if ((eh.e_machine == EM_X86_64 && type == R_X86_64_RELATIVE) ||
          (eh.e_machine == EM_AARCH64 && type == R_AARCH64_RELATIVE))
        *slot = (uint64_t)base + (r->r_addend - lo);
      else if (eh.e_machine == EM_X86_64 && type == R_X86_64_IRELATIVE) {
        fprintf(stderr,"[-] legacy loader cannot safely execute an unpatched IFUNC\n");
        return 1;
      } else if (eh.e_machine == EM_X86_64 && (type == 6 || type == 7 || type == 1)) {
        uint64_t idx = ELF64_R_SYM(r->r_info);
        if (symtab_off < lo || idx > (UINT64_MAX-symtab_off)/sizeof(Elf64_Sym) ||
            !eom_elf_range_ok(symtab_off-lo+idx*sizeof(Elf64_Sym),sizeof(Elf64_Sym),hi-lo) ||
            strtab_off < lo || !eom_elf_range_ok(strtab_off-lo,strsz,hi-lo)) return 1;
        Elf64_Sym *sym = (Elf64_Sym *)((uint8_t *)base + symtab_off - lo) + idx;
        if (sym->st_name >= strsz) return 1;
        const char *nm = (const char *)((uint8_t *)base + strtab_off - lo + sym->st_name);
        if (!memchr(nm,0,strsz-sym->st_name)) return 1;
        /* A directly executed dynamic linker defines its own data symbols
         * (musl's __daylight, for example); no dependency owns them. */
        uint64_t v = sym->st_shndx == SHN_ABS ? sym->st_value
                     : sym->st_shndx != SHN_UNDEF ? (uint64_t)bias + sym->st_value
                                                 : elf_dyn_resolve(nm);
        if (!v && ELF64_ST_BIND(sym->st_info) != STB_WEAK) {
          fprintf(stderr, "[DYN] unresolved symbol: %s\n", nm); return 1;
        }
        *slot = v + (type == R_X86_64_64 ? r->r_addend : 0);
      } else
        continue;
      nreloc++;
    }
    }
    if (nreloc)
      if (elfonmac_verbose)
        fprintf(stderr, "[+] applied %zu RELATIVE relocation(s)\n", nreloc);
  }


  /* JIT por ultimo: os bytes dos patches nao podem ser alterados depois */
#if defined(__x86_64__)
  /* Scan the main image right before patching it: the interpreter pass
   * above replaces the ISA address lists, which are global per process. */
  arch_reset_isa_lists();
  {
    const char *list_path = getenv("ELFONMAC_IMM_ADDRS");
    /* objdump runs on the host: a guest path like /mnt/abs only opens after
     * translation. Without this the ISA address lists stayed empty. */
    const char *scan_path = elf_host_path[0] ? elf_host_path : elf_path;
    eom_auto_instruction_lists(scan_path, vmin, vmax,
                               !list_path && eh.e_type == ET_EXEC);
    if (list_path) {
      FILE *f = fopen(list_path, "r");
      if (!f)
        die("open ELFONMAC_IMM_ADDRS");
      char line[128];
      size_t added = 0;
      while (fgets(line, sizeof(line), f)) {
        uint64_t a = strtoull(line, NULL, 16);
        if (a) {
          arch_add_imm_addr(a);
          added++;
        }
      }
      fclose(f);
      if (elfonmac_verbose)
        fprintf(stderr, "[+] %zu enderecos de imediato carregados\n", added);
    }
  }
#endif
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X))
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    arch_patch_segment(seg, ph.p_memsz);
  }
  /* Stack and RELRO policy come from the program headers. GNU_STACK's
   * p_memsz is normally 0 and only PF_X matters; RELRO is applied below
   * after every relocation has run. */
  g_gnu_stack_exec = 0;
  g_gnu_stack_size = 0;
  g_gnu_relro_lo = g_gnu_relro_hi = 0;
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type == PT_GNU_STACK) {
      g_gnu_stack_exec = (ph.p_flags & PF_X) != 0;
      g_gnu_stack_size = ph.p_memsz;
    } else if (ph.p_type == PT_GNU_RELRO && ph.p_memsz) {
      g_gnu_relro_lo = (uint64_t)(uintptr_t)((uint8_t *)base + (ph.p_vaddr - lo));
      g_gnu_relro_hi = g_gnu_relro_lo + ph.p_memsz;
    }
  }
  if (elfonmac_verbose && (g_gnu_stack_exec || g_gnu_stack_size || g_gnu_relro_hi))
    fprintf(stderr, "[+] GNU_STACK exec=%d size=%llu RELRO=%#llx-%#llx\n",
            g_gnu_stack_exec, (unsigned long long)g_gnu_stack_size,
            (unsigned long long)g_gnu_relro_lo,
            (unsigned long long)g_gnu_relro_hi);
  /* MAP_JIT: a protecao W^X e alternada por thread em jit_write_callback. */
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;
    void *seg = (uint8_t *)base + (ph.p_vaddr - lo);
    int prot = 0;
    if (ph.p_flags & PF_R) prot |= PROT_READ;
    if (ph.p_flags & PF_W) prot |= PROT_WRITE;
    if (ph.p_flags & PF_X) prot |= PROT_EXEC;
    uint64_t s = align_down((uint64_t)seg);
    uint64_t e = align_up((uint64_t)seg + ph.p_memsz);
    if (eom_vm_protect((void *)s, e - s, prot) < 0)
      die("mprotect segment");
  }
  /* PT_GNU_RELRO is applied by the guest runtime itself (the dynamic
   * interpreter, or a static program's libc startup) after its final
   * relocations. Doing it here breaks static glibc binaries and ld.so:
   * both still write to their GOT during self-relocation. The exception is
   * the built-in libc stub: it performed every relocation already and no
   * guest startup remains, so RELRO must be enforced by the loader (after
   * the PT_LOAD permissions above, which would otherwise restore it). */
  if (use_libc_stub && g_gnu_relro_hi > g_gnu_relro_lo) {
    long hp = sysconf(_SC_PAGESIZE);
    uintptr_t pg = (uintptr_t)(hp > 0 ? hp : 4096);
    uintptr_t ps = (uintptr_t)g_gnu_relro_lo & ~(pg - 1);
    uintptr_t pe = ((uintptr_t)g_gnu_relro_hi + pg - 1) & ~(pg - 1);
    if (eom_vm_protect((void *)ps, pe - ps, PROT_READ) < 0)
      die("libc stub RELRO mprotect");
  }
  eom_runtime_entry_params ep = {
      .argc = argc,
      .argv = argv,
      .is_script = is_script,
      .script = script,
      .exec_mode = exec_mode,
      .exec_argv0 = exec_argv0,
      .fd = fd,
      .eh = eh,
      .base = base,
      .lo = lo,
      .hi = hi,
      .elf_path = elf_path,
      .guest_title = guest_title,
      .use_libc_stub = use_libc_stub,
      .has_interp = has_interp,
      .interp_bias = interp_bias,
      .interp_entry = interp_entry,
  };
  return eom_runtime_enter(&ep);
}
