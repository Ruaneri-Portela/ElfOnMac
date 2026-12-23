/* Guest root and cwd preparation, extracted from loader.c. */
#include "eom/core/loader/root_setup.h"

#include "eom/elf.h"
#include "eom/elfonmac.h"
#include "eom/gpu_interop.h"
#include "eom/guest_paths.h"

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

int eom_prepare_root(int exec_mode, int argc, const char **argv, int rooted) {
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
  return 0;
}
