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
#include "src/lib/core/loader/main_relocs.h"
#include "src/lib/core/loader/libc_stub_setup.h"
#include "src/lib/core/loader/dyn_shims.h"
#include "src/lib/core/loader/image_permissions.h"
#include "src/lib/core/loader/jit_scan.h"
#include "src/lib/core/loader/main_fixups.h"
#include "src/lib/core/loader/thread_pointer.h"
#include "src/lib/core/loader/startup_services.h"
#include "src/lib/core/loader/root_setup.h"
#include "src/lib/core/loader/service_setup.h"
#include "src/lib/core/loader/launch_pipeline.h"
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

/* The rewrite implementation is selected by the strategy (--x18=rewrite or
 * EOM_X18_MODE/EOM_X18_REWRITE); it never runs under a native macOS ABI. */
static int x18_rewrite_enabled(void) {
  return eom_x18_rewrite_active();
}


int eom_main(int argc, const char **argv) {
  if (eom_startup_services(argc, argv))
    return 1;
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
  if (eom_setup_host_services(&enable_x11, x11_mode, &enable_pulseaudio,
                              &enable_wayland, &enable_gpu, &enable_vaapi,
                              rooted, exec_mode, tmp_dir))
    return 1;
  if (eom_prepare_root(exec_mode, argc, argv, rooted))
    return 1;
  /* Nao alterar o grupo de processo do terminal: isso faz o zsh suspender
   * o loader quando o shell convidado manipula o foreground. */
  elfonmac_verbose = getenv("ELFONMAC_VERBOSE") != NULL;
  eom_thread_pointer_init();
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

  eom_launch_params lp = {.argc = argc,
                          .argv = argv,
                          .exec_mode = exec_mode,
                          .exec_argv0 = exec_argv0,
                          .enable_x11 = enable_x11,
                          .enable_pulseaudio = enable_pulseaudio,
                          .enable_wayland = enable_wayland,
                          .enable_gpu = enable_gpu,
                          .enable_vaapi = enable_vaapi};
  return eom_launch_image(&lp, page_size);
}
