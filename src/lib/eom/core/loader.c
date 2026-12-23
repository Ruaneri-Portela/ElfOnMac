/*
 * ElfOnMac — carregador de ELF64 Linux sem recompilacao e sem VM.
 * A unica diferenca em relacao ao Linux e a camada JIT que reescreve
 * cada instrucao `syscall' e transporta o contexto para o macOS.
 */
#define _XOPEN_SOURCE 700
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "eom/elf.h"
#include "eom/core/loader/elf_image.h"
#include "eom/core/loader/image_map.h"
#include "eom/core/loader/cli.h"
#include "eom/core/loader/guest_env.h"
#include "eom/core/loader/process_title.h"
#include "eom/core/loader/objdump_scan.h"
#include "eom/core/loader/process_bootstrap.h"
#include "eom/core/loader/host_services.h"
#include "eom/core/loader/runtime_diag.h"
#include "eom/core/loader/crash_handler.h"
#include "eom/core/loader/options.h"
#include "eom/core/loader/interp_loader.h"
#include "eom/core/loader/main_image.h"
#include "eom/core/loader/runtime_entry.h"
#include "eom/core/loader/main_relocs.h"
#include "eom/core/loader/libc_stub_setup.h"
#include "eom/core/loader/dyn_shims.h"
#include "eom/core/loader/image_permissions.h"
#include "eom/core/loader/jit_scan.h"
#include "eom/core/loader/main_fixups.h"
#include "eom/core/loader/thread_pointer.h"
#include "eom/core/loader/startup_services.h"
#include "eom/core/loader/root_setup.h"
#include "eom/core/loader/service_setup.h"
#include "eom/core/loader/launch_pipeline.h"
#include "eom/core/loader/process_init.h"
#include "eom/elfonmac.h"
#include "eom/crash_output.h"
#include "eom/guest_exec.h"
#include "eom/linuxfs.h"
#include "eom/core/elf/dynamic_loader.h"
#include "eom/bind/libc/libc_stub.h"
#include "eom/nethelper.h"
#include "eom/guest_paths.h"
#include "eom/gpu_interop.h"
#include "eom/guest_vm.h"
#include "eom/guest_limits.h"
#include "eom/guest_root_session.h"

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
#include "eom/mach_demand.h"
#include "eom/x18_rewrite.h"
#include "eom/x18_abi.h"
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
#include "eom/x11_window.h"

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
  uint64_t page = 0;
  int prc = eom_process_init(argc, argv, exec_mode, loader_path_saved, &page);
  if (prc)
    return prc;
  page_size = page;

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
