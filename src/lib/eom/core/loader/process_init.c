/* Per-process initialization, extracted from loader.c. */
#include "eom/core/loader/process_init.h"

#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include "eom/guest_limits.h"
#include "eom/guest_root_session.h"
#include "eom/linuxfs.h"
#include "eom/gamepad.h"
#include "eom/serial.h"
#include "eom/core/loader/thread_pointer.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

int eom_process_init(int argc, const char **argv, int exec_mode,
                     const char *loader_path,
                     uint64_t *page_out) {
  /* Nao alterar o grupo de processo do terminal: isso faz o zsh suspender
   * o loader quando o shell convidado manipula o foreground. */
  elfonmac_verbose = getenv("ELFONMAC_VERBOSE") != NULL;
  eom_thread_pointer_init();
  if (eom_serial_warm() < 0)
    die("serial device enumeration");
  if (eom_gamepad_initialize() < 0)
    die("gamepad initialization");
  g_loader_path = loader_path;
  if (argc > 1 && !exec_mode)
    g_guest_elf = argv[1];
  if (g_guest_elf) {
    char guest_real[EOM_PATH_CAP];
    if (!eom_path_canonicalize(g_chroot_dir, NULL, g_guest_elf,
                               guest_real, sizeof(guest_real)) &&
        strcmp(guest_real, g_guest_elf)) {
      char *canonical = strdup(guest_real);
      if (!canonical)
        die("canonical guest executable path");
      if (getenv("EOM_DEBUG_EXEC"))
        fprintf(stderr, "[EXECDBG] canonical executable %s -> %s\n",
                g_guest_elf, canonical);
      g_guest_elf = canonical;
    }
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
            loader_path, loader_path);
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
  uint64_t page_size = (uint64_t)sysconf(_SC_PAGESIZE);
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

  *page_out = page_size;
  return 0;
}
