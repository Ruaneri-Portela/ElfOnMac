/* Heap/TLS setup and Linux entry handoff, extracted from loader.c. */
#include "eom/core/loader/runtime_entry.h"

#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include "eom/guest_vm.h"
#include "eom/linuxfs.h"
#include "eom/mach_demand.h"
#include "eom/nethelper.h"
#include "eom/core/loader/process_bootstrap.h"
#include "eom/core/loader/process_title.h"
#include "eom/fex_backend.h"

#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define GUEST_HEAP_SIZE (64ULL * 1024 * 1024)
#define GUEST_MMAP_ARENA_SIZE_LOCAL (512ULL * 1024 * 1024)
#define EOM_X86_64_HWCAP \
  ((1ULL << 0) | (1ULL << 4) | (1ULL << 8) | (1ULL << 15) | \
   (1ULL << 23) | (1ULL << 24) | (1ULL << 25) | (1ULL << 26))

extern void *g_guest_stack_top;
extern uintptr_t g_host_tp;
extern const char **g_guest_envp;
extern int g_guest_envc;

static uint64_t eom_fex_dispatch_syscall(void *context, uint64_t number,
                                         const uint64_t args[6],
                                         eom_fex_syscall_result_t *out) {
  (void)context;
  if (!out) return (uint64_t)-38;
  out->error = 0;
  out->exited = 0;
  out->exit_code = 0;
  out->value = 0;
  if (getenv("EOM_FEX_DEBUG"))
    fprintf(stderr, "[eomfex] syscall %llu r0=%#llx r1=%#llx r2=%#llx\n",
            (unsigned long long)number,
            (unsigned long long)args[0],
            (unsigned long long)args[1],
            (unsigned long long)args[2]);
  switch (number) {
  case 0:
    out->value = (uint64_t)os_read((long)args[0], (long)args[1], (long)args[2]);
    break;
  case 1:
    out->value = (uint64_t)os_write((long)args[0], (long)args[1], (long)args[2]);
    break;
  case 2:
    out->value = (uint64_t)os_open(-100, (long)args[0], (long)args[1],
                                   (long)args[2]);
    break;
  case 3:
    out->value = (uint64_t)os_close((long)args[0]);
    break;
  case 5:
    out->value = (uint64_t)os_fstat((long)args[0], (long)args[1]);
    break;
  case 8:
    out->value = (uint64_t)os_lseek((long)args[0], (long)args[1],
                                    (long)args[2]);
    break;
  case 9:
    out->value = (uint64_t)(uintptr_t)os_mmap((long)args[0], (long)args[1],
                                               (long)args[2], (long)args[3],
                                               (long)args[4], (long)args[5]);
    break;
  case 10:
    out->value = (uint64_t)os_mprotect((long)args[0], (long)args[1],
                                       (long)args[2]);
    break;
  case 11:
    out->value = (uint64_t)os_munmap((long)args[0], (long)args[1]);
    break;
  case 12:
    out->value = (uint64_t)(uintptr_t)os_brk((long)args[0]);
    break;
  case 20:
    out->value = (uint64_t)hook_writev((int)args[0],
                                       (const struct iovec *)args[1],
                                       (int)args[2]);
    break;
  case 39:
    out->value = (uint64_t)os_getpid();
    break;
  case 60:
  case 231:
    out->exited = 1;
    out->exit_code = (int32_t)args[0];
    break;
  case 63:
    out->value = (uint64_t)os_uname((long)args[0]);
    break;
  case 110:
    out->value = (uint64_t)hook_getppid();
    break;
  case 257:
    out->value = (uint64_t)os_open((long)args[0], (long)args[1],
                                   (long)args[2], (long)args[3]);
    break;
  case 262:
    out->value = (uint64_t)os_fstatat((long)args[0], (long)args[1],
                                      (long)args[2], (long)args[3]);
    break;
  default:
    out->value = (uint64_t)-38;
    break;
  }
  if (out->value >= (uint64_t)-4095)
    out->error = (int32_t)-(int64_t)out->value;
  return out->value;
}

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

int eom_runtime_enter(const eom_runtime_entry_params *params) {
  int argc = params->argc;
  const char **argv = params->argv;
  int is_script = params->is_script;
  eom_exec_plan script = params->script;
  int exec_mode = params->exec_mode;
  int exec_argv0 = params->exec_argv0;
  int fd = params->fd;
  Elf64_Ehdr eh = params->eh;
  void *base = params->base;
  uint64_t lo = params->lo, hi = params->hi;
  const char *elf_path = params->elf_path;
  const char *guest_title = params->guest_title;
  int use_libc_stub = params->use_libc_stub;
  int has_interp = params->has_interp;
  void *interp_base = params->interp_base;
  uint64_t interp_size = params->interp_size;
  int64_t interp_bias = params->interp_bias;
  uint64_t interp_entry = params->interp_entry;

  int guest_argc = argc - 1;
  const char **guest_argv = argv + 1;
  if (is_script) {
    guest_argc = (int)script.argc;
    guest_argv = script.argv;
  }
  const char **exec_guest_argv = NULL;
  if (exec_mode) {
    const char *target_base = strrchr(g_guest_elf, '/');
    target_base = target_base ? target_base + 1 : g_guest_elf;
    const char *argv0_base = argc > 1 ? strrchr(argv[1], '/') : NULL;
    argv0_base = argv0_base ? argv0_base + 1 : (argc > 1 ? argv[1] : NULL);
    if (exec_argv0 || (argv0_base && !strcmp(argv0_base, target_base))) {
      /* execve reentry carries the caller's argv[0] after the target path. */
      guest_argv = argv + 1;
      guest_argc = argc - 1;
    } else {
      /* CLI --exec takes the guest arguments, not an explicit argv[0]. */
      exec_guest_argv = calloc((size_t)argc, sizeof(*exec_guest_argv));
      if (!exec_guest_argv)
        die("alloc exec argv");
      exec_guest_argv[0] = g_guest_elf;
      for (int i = 1; i < argc; i++)
        exec_guest_argv[i] = argv[i];
      guest_argv = exec_guest_argv;
      guest_argc = argc;
    }
  }
  if (getenv("EOM_DEBUG_EXEC")) {
    fprintf(stderr, "[EXECDBG] loader exec_mode guest_argc=%d\n", guest_argc);
    for (int k = 0; k < guest_argc; k++)
      fprintf(stderr, "[EXECDBG] argv[%d]=%s\n", k, guest_argv[k]);
  }
  static const char *default_argv[] = {"busybox", NULL};
  if (guest_argc < 1) {
    guest_argv = default_argv;
    guest_argc = 1;
  }
  if (elfonmac_verbose) {
    fprintf(stderr, "[+] entering Linux entry with argc=%d\n", guest_argc);
    for (int k = 0; k < guest_argc; k++)
      fprintf(stderr, "[+] argv[%d]=%s\n", k, guest_argv[k]);
  }

  /* traceroute precisa de socket raw (so root no host): usa o traceroute
   * nativo do macOS, como ja se fazia no dispatcher x86-64. */
  if (getenv("EOM_NATIVE_HELPERS") && !g_chroot_dir && !eom_bind_count() &&
      eh.e_machine == EM_AARCH64 && guest_argc >= 2 &&
      (!strcmp(guest_argv[1], "traceroute") ||
       !strcmp(guest_argv[1], "traceroute6"))) {
    const char *args[64];
    int k = 0;
    args[k++] = "/usr/sbin/traceroute";
    for (int i = 2; i < guest_argc && k < 62; i++)
      args[k++] = guest_argv[i];
    args[k] = NULL;
    elf_nethelper(1, args);
    return 0;
  }

  /* Guest shell input must not be interpreted by a host shell. */

  /* Heap e TLS emulados para o convidado arm64 e x86-64 */
  if (eh.e_machine == EM_AARCH64 || eh.e_machine == EM_X86_64) {
    guest_heap_base = mmap(NULL, GUEST_HEAP_SIZE, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON, -1, 0);
    if (guest_heap_base == MAP_FAILED) die("guest heap");
    guest_heap_size = GUEST_HEAP_SIZE;
    if (eom_vm_register_image(guest_heap_base, guest_heap_size)) die("register guest heap");
    guest_brk_cur = guest_heap_base;
    guest_mmap_arena = mmap(NULL, GUEST_MMAP_ARENA_SIZE_LOCAL,
                            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
                            -1, 0);
    if (guest_mmap_arena == MAP_FAILED) die("guest mmap arena");
    guest_mmap_used = 0;
    if (elfonmac_verbose)
      fprintf(stderr,
              "[+] ranges: image %p-%p heap %p-%p arena %p\n", base,
              (void *)((uintptr_t)base + (hi - lo)), guest_heap_base,
              (void *)((uintptr_t)guest_heap_base + guest_heap_size),
              guest_mmap_arena);
    if (elfonmac_verbose) fprintf(stderr, "[+] host_tp=%#llx\n", (unsigned long long)g_host_tp);
    /* tabela de applets do BusyBox (somente ET_EXEC conhecido) */
    const char *elf_basename = strrchr(elf_path, '/');
    elf_basename = elf_basename ? elf_basename + 1 : elf_path;
    if ((!strcmp(elf_basename, "busybox") || !strcmp(elf_basename, "busybox.elf")) &&
        !use_libc_stub && eh.e_type == ET_EXEC && hi - lo >= 0x123000 &&
        lo <= 0x5035bc && hi > 0x51f498 + sizeof(void *)) {
      g_applet_names = (const char *)((uint8_t *)base + (0x5035bc - lo));
      g_applet_names_end = g_applet_names + 4096;
      if (g_applet_names_end > (const char *)base + (hi-lo))
        g_applet_names_end = (const char *)base + (hi-lo);
      g_applet_main = (void **)((uint8_t *)base + (0x51f498 - lo));
    }
  }

  /* Lazy AArch64 PLT resolution can escape the guest link map on Darwin.
   * glibc's eager JUMP_SLOT resolution stays within guest mappings. */
  if (has_interp && !getenv("LD_BIND_NOW"))
    setenv("LD_BIND_NOW", "1", 1);

  /* Build an auxv matching the guest ISA; FEX guests use the x86-64 ABI. */
  uint64_t phdr_vaddr = lo + eh.e_phoff;
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    pread(fd, &ph, sizeof(ph), eh.e_phoff + i * sizeof(ph));
    if (ph.p_type == PT_PHDR) {
      phdr_vaddr = ph.p_vaddr;
      break;
    }
  }
  const char *guest_platform =
      eh.e_machine == EM_X86_64 ? "x86_64" : "aarch64";
  eom_bootstrap_auxv_params bp = {
      .page_size = g_guest_page_size,
      .phdr = (uint64_t)base + (phdr_vaddr - lo),
      .phent = eh.e_phentsize,
      .phnum = eh.e_phnum,
      .base = has_interp ? (uint64_t)interp_bias : 0,
      .entry = (uint64_t)base + (eh.e_entry - lo),
      .uid = (uint32_t)hook_getuid(),
      .euid = (uint32_t)hook_geteuid(),
      .gid = (uint32_t)hook_getgid(),
      .egid = (uint32_t)hook_getegid(),
      .execfn = g_guest_elf ? g_guest_elf : guest_argv[0],
      .platform = guest_platform,
      .hwcap = eh.e_machine == EM_X86_64 ? EOM_X86_64_HWCAP : 0,
  };
  eom_bootstrap_auxv(&bp);
  lfs_set_context(g_guest_elf ? g_guest_elf : argv[1], guest_argv,
                  guest_argc, (uint64_t)base, (uint64_t)(hi - lo));
  if (lfs_guest_is_applet("udhcpc6")) {
    int wants_help = 0;
    for (int i = 1; i < guest_argc; i++)
      if (!strcmp(guest_argv[i], "--help") || !strcmp(guest_argv[i], "-h"))
        wants_help = 1;
    if (!wants_help) {
      fprintf(stderr, "udhcpc6: Operation not permitted (DHCPv6 sockets are unavailable)\n");
      close(fd);
      return 1;
    }
  }
  close(fd);

  /* Give the guest an independent stack; never reuse the host C stack. */
  void *guest_stack_base = NULL;
  size_t guest_stack_size = 0;
#if defined(__aarch64__) || defined(__arm64__)
  {
    guest_stack_size = eom_guest_stack_bytes(16ULL * 1024 * 1024);
    int stack_exec = eom_guest_stack_exec();
    void *guest_stack = mmap(NULL, guest_stack_size,
                             PROT_READ | PROT_WRITE | (stack_exec ? PROT_EXEC : 0),
                             MAP_PRIVATE | MAP_ANON, -1, 0);
    if (guest_stack == MAP_FAILED && stack_exec) {
      fprintf(stderr, "[-] executable guest stack unavailable: %s\n", strerror(errno));
      guest_stack = mmap(NULL, guest_stack_size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANON, -1, 0);
    }
    if (guest_stack == MAP_FAILED)
      die("mmap guest stack");
    guest_stack_base = guest_stack;
    g_guest_stack_top = (uint8_t *)guest_stack + guest_stack_size;
  }
#endif

  /* TPIDR_EL0 stays on the host TP: the guest TP is virtualized through
   * the patched MRS/MSR tpidr_el0 trampolines (arch_enter registers the
   * initial value in the per-thread shadow). */

  /* The image (and any patched svc sites) was written with plain stores;
   * publish it to the instruction stream before the first fetch. */
  sys_icache_invalidate((void *)base, (size_t)(hi - lo));
#if defined(__aarch64__)
  eom_bootstrap_stack_fixup(g_guest_stack_top,
                            g_guest_elf ? g_guest_elf : guest_argv[0],
                            guest_platform);
#endif
  if (getenv("EOM_DEMAND_STACK") && g_guest_stack_top)
    eom_demand_guard((uint8_t *)g_guest_stack_top - 16ULL * 1024 * 1024,
                     (size_t)(16ULL * 1024 * 1024 - 0x10000),
                     PROT_READ | PROT_WRITE);
  arch_set_auxv((uint64_t)base + eh.e_phoff, eh.e_phentsize, eh.e_phnum,
                (uint64_t)base + (eh.e_entry - lo));
  if (getenv("EOM_JIT_WRITE_OPEN") && pthread_jit_write_protect_supported_np())
    eom_jit_protect(0);
  void *entry = has_interp ? (void *)interp_entry
                           : (void *)((uint8_t *)base + (eh.e_entry - lo));
  /* Diagnostic: hardware watchpoint on an absolute guest address from the
   * very start of the guest lifetime. */
  if (getenv("EOM_HW_WATCH_ADDR")) {
    extern __thread int g_hw_watch_on;
    extern __thread uintptr_t g_hw_watch_at;
    uintptr_t wa = (uintptr_t)strtoull(getenv("EOM_HW_WATCH_ADDR"), NULL, 0);
    if (wa && eom_hw_watch(wa) == 0) {
      g_hw_watch_on = 1;
      g_hw_watch_at = wa;
      fprintf(stderr, "[HW-WATCH] armed %#llx from start\n",
              (unsigned long long)wa);
    }
  }
  /* Diagnostic: keep the sem_t pointer field page read-only for the whole
   * guest lifetime, so the first write (wherever it happens) faults. */
  if (getenv("EOM_GUARD_SEM_ADDR")) {
    uintptr_t a = (uintptr_t)strtoull(getenv("EOM_GUARD_SEM_ADDR"), NULL, 0);
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    if (a && mprotect((void *)(a & ~(uintptr_t)(pg - 1)), 2 * pg,
                      PROT_READ) == 0)
      fprintf(stderr, "[GUARD] armed at %#llx\n", (unsigned long long)a);
  }
  eom_title_apply(guest_title);
  {
    const char *hwa = getenv("EOM_HW_WATCH_ABS");
    if (hwa) {
      uint64_t hoff = strtoull(hwa, NULL, 0);
      if (hoff >= lo && hoff < hi) {
        uintptr_t hva = (uintptr_t)base + (hoff - lo);
        int hr = eom_hw_watch(hva);
        /* Register the slot with the crash handler so it steps over the
         * watched store and re-arms instead of treating SIGTRAP as fatal. */
        if (hr == 0) {
          extern __thread int g_hw_watch_on;
          extern __thread uintptr_t g_hw_watch_at;
          g_hw_watch_on = 1;
          g_hw_watch_at = hva;
        }
        fprintf(stderr, "[HW-WATCH] armed %#llx rc=%d\n",
                (unsigned long long)hva, hr);
#if defined(__x86_64__)
        const char *hwe = getenv("EOM_HW_WATCH_EXTRA");
        if (hwe) {
          uint64_t off2 = strtoull(hwe, NULL, 0);
          if (off2 >= lo && off2 < hi) {
            uintptr_t va2 = (uintptr_t)base + (off2 - lo);
            int hr2 = eom_hw_watch_extra(va2);
            fprintf(stderr, "[HW-WATCH] armed2 %#llx rc=%d\n",
                    (unsigned long long)va2, hr2);
          }
        }
#endif
      }
    }
  }
  {
    extern void eom_sys_materialize(void);
    /* /sys is built on first access by map_guest_path_at, which skips the
     * ~200 ms tree build for the many guests that never read it.
     * EOM_SYS_EAGER=1 keeps the old eager behaviour; it runs here, with all
     * the loader state initialized, because an early build in init_proc_fs
     * can fail on state it depends on. */
    if (getenv("EOM_SYS_EAGER"))
      eom_sys_materialize();
  }
  {
    /* Diagnostico: torna somente-leitura a pagina de um endereco do convidado
     * para capturar o PC do primeiro escritor (usado no caso do cc1). */
    const char *ga = getenv("EOM_RO_GUARD_ADDR");
    if (ga && *ga) {
      size_t pg = (size_t)sysconf(_SC_PAGESIZE);
      uintptr_t ad = (uintptr_t)strtoull(ga, NULL, 0) & ~(uintptr_t)(pg - 1);
      if (mprotect((void *)ad, pg, PROT_READ) != 0)
        fprintf(stderr, "[!] guard RO %#lx: %s\n", (unsigned long)ad,
                strerror(errno));
      else if (elfonmac_verbose)
        fprintf(stderr, "[+] guard RO em %#lx\n", (unsigned long)ad);
    }
  }
  if (eh.e_machine == EM_X86_64 && eom_fex_enabled()) {
    eom_fex_backend_t *backend = NULL;
    if (eom_fex_backend_open(NULL, &backend) == 0 &&
        eom_fex_backend_abi(backend) == EOM_FEX_ABI_VERSION) {
      int exit_status = 0;
      eom_fex_config_t config = {
          .abi_version = EOM_FEX_ABI_VERSION,
          .entry = (uint64_t)(uintptr_t)entry,
          .guest_entry = eh.e_entry,
          .stack_pointer = (uint64_t)(uintptr_t)g_guest_stack_top - 512,
          .stack_base = (uint64_t)(uintptr_t)guest_stack_base,
          .stack_size = guest_stack_size,
          .image_base = (uint64_t)(uintptr_t)base,
          .image_guest_base = lo,
          .image_size = hi - lo,
          .interp_base = (uint64_t)(uintptr_t)interp_base,
          .interp_size = interp_size,
          .needs_rebase = 1,
          .rebase = (uint64_t)(int64_t)((uintptr_t)base - lo),
          .tls_base = 0,
          .guest_argc = guest_argc,
          .guest_argv = guest_argv,
          .guest_envc = g_guest_envc,
          .guest_envp = g_guest_envp,
          .guest_auxv = g_guest_auxv,
          .guest_auxv_words = 80,
          .exit_status = &exit_status,
          .dispatch_syscall = eom_fex_dispatch_syscall,
          .syscall_context = NULL,
      };
      if (getenv("EOM_FEX_DEBUG"))
        fprintf(stderr,
                "[eomfex] config image=%#llx image_size=%#llx stack=%#llx-%#llx\n",
                (unsigned long long)config.image_base,
                (unsigned long long)config.image_size,
                (unsigned long long)config.stack_base,
                (unsigned long long)(config.stack_base + config.stack_size));
      int rc = eom_fex_backend_run(backend, &config);
      eom_fex_backend_close(backend);
      if (rc == 0) return exit_status;
      fprintf(stderr, "[-] EOM FEX runtime failed: %d\n", rc);
      return 1;
    }
    fprintf(stderr, "[-] EOM FEX backend unavailable or incompatible\n");
    eom_fex_backend_close(backend);
    return 1;
  }
  arch_enter(entry, guest_argc, guest_argv);
  return 0;
}
