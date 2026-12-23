/* Loader option parsing, extracted from loader.c. */
#include "eom/core/loader/options.h"

#include "eom/core/loader/cli.h"
#include "eom/elfonmac.h"
#include "eom/guest_paths.h"
#include "eom/linuxfs.h"
#include "eom/x18_abi.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Separa "--opcao=valor": devolve o valor e guarda o nome em name. */
static const char *opt_inline_value(const char *opt, char *name,
                                    size_t namesz) {
  if (opt[0] != '-' || opt[1] != '-') return NULL;
  const char *eq = strchr(opt, '=');
  if (!eq || eq == opt + 2) return NULL;
  size_t n = (size_t)(eq - opt);
  if (n >= namesz) return NULL;
  memcpy(name, opt, n);
  name[n] = 0;
  return eq + 1;
}

int eom_parse_loader_options(int *argc_p, const char ***argv_p,
                             eom_loader_options *opts, const char *prog) {
  int argc = *argc_p;
  const char **argv = *argv_p;
  while (argc > 1) {
    const char *opt = argv[1];
    if (!strcmp(opt, "--")) { argv++; argc--; break; }
    if (opt[0] != '-') break;
    char name[64];
    const char *inline_val = opt_inline_value(opt, name, sizeof(name));
    if (inline_val) opt = name;

    if (!strcmp(opt, "-h") || !strcmp(opt, "--help")) {
      eom_print_help(prog);
      return 1;
    }
    if (!strcmp(opt, "-V") || !strcmp(opt, "--version")) {
      eom_print_version();
      return 1;
    }
    if (!strcmp(opt, "--x18")) {
      const char *val = inline_val;
      if (!val) {
        if (argc < 3) {
          fprintf(stderr, "[-] %s requires an argument (try --help)\n", opt);
          return -1;
        }
        val = argv[2];
        argv += 2; argc -= 2;
      } else {
        argv++; argc--;
      }
      if (eom_x18_configure(val) != 0) {
        fprintf(stderr, "[-] x18 strategy '%s' is not available (try --x18=auto|off)\n", val);
        return -1;
      }
      continue;
    }
    if (!strcmp(opt, "--sensors")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return -1;
      }
      /* Environment, not a local: execve reentry forwards environ only. */
      setenv("EOM_SENSORS", "1", 1);
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--x11")) {
      const char *mode = inline_val;
      if (!mode && argc >= 3 &&
          (!strcmp(argv[2], "xquartz") || !strcmp(argv[2], "embedded") ||
           !strcmp(argv[2], "auto"))) {
        mode = argv[2];
        argv++;
        argc--;
      }
      if (mode && strcmp(mode, "xquartz") && strcmp(mode, "embedded") &&
          strcmp(mode, "auto")) {
        fprintf(stderr, "[-] --x11: unknown mode '%s' (use xquartz, embedded or auto)\n", mode);
        return -1;
      }
      opts->enable_x11 = 1;
      /* Bare --x11 prefers the custom eomxserver (shared, idle-exiting)
       * when it is available and falls back to the host XQuartz display.
       * --x11=xquartz forces the host display; --x11=embedded forces the
       * custom server. */
      opts->x11_mode = !mode || !strcmp(mode, "auto")     ? 2
                       : !strcmp(mode, "embedded")       ? 1
                                                        : 0;
      argv++;
      argc--;
      continue;
    }
    if (!strcmp(opt, "--pulseaudio") ||
        !strcmp(opt, "--wayland") || !strcmp(opt, "--gpu") ||
        !strcmp(opt, "--vaapi")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return -1;
      }
      if (!strcmp(opt, "--pulseaudio"))
        opts->enable_pulseaudio = 1;
      else if (!strcmp(opt, "--wayland"))
        opts->enable_wayland = 1;
      else if (!strcmp(opt, "--vaapi"))
        opts->enable_vaapi = 1;
      else
        opts->enable_gpu = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--root") || !strcmp(opt, "--chroot") ||
        !strcmp(opt, "--bind") || !strcmp(opt, "--net") ||
        !strcmp(opt, "--block") || !strcmp(opt, "--chroot-hard") ||
        !strcmp(opt, "--tmp") || !strcmp(opt, "--tmp_path")) {
      const char *val = inline_val;
      if (!val) {
        if (argc < 3) {
          fprintf(stderr, "[-] %s requires an argument (try --help)\n", opt);
          return -1;
        }
        val = argv[2];
        argv += 2; argc -= 2;
      } else {
        argv++; argc--;
      }
      if (!strcmp(opt, "--root") || !strcmp(opt, "--chroot")) {
        if (g_chroot_dir) {
          fprintf(stderr, "[-] --root given more than once\n");
          return -1;
        }
        char *real = realpath(val, NULL);
        struct stat st;
        if (!real || stat(real, &st) || !S_ISDIR(st.st_mode)) {
          fprintf(stderr, "[-] invalid root directory: %s\n", val);
          free(real);
          return -1;
        }
        g_chroot_dir = real;
      } else if (!strcmp(opt, "--bind")) {
        if (eom_bind_add(val)) { perror("--bind HOST:GUEST"); return -1; }
      } else if (!strcmp(opt, "--net")) {
        if (lfs_net_config(val)) {
          fprintf(stderr, "[-] invalid --net policy: %s\n", val);
          return -2;
        }
      } else if (!strcmp(opt, "--block")) {
        if (eom_block_add(val)) {
          fprintf(stderr, "[-] invalid --block list: %s\n", val);
          return -1;
        }
      } else if (!strcmp(opt, "--chroot-hard")) {
        if (eom_hard_mode_set(val)) {
          fprintf(stderr,
                  "[-] invalid --chroot-hard mode: %s (use one-shot, "
                  "userland or macos)\n",
                  val);
          return -1;
        }
      } else {
        opts->tmp_dir = val;
      }
      continue;
    }
    if (!strcmp(opt, "--no-root")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return -1;
      }
      g_guest_forward_user = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--kill")) {
      if (inline_val) {
        fprintf(stderr, "[-] --kill takes no argument\n");
        return -1;
      }
      opts->kill_mode = 1;
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--libc-stub") || !strcmp(opt, "--no-libc-stub")) {
      if (inline_val) {
        fprintf(stderr, "[-] %s takes no argument\n", opt);
        return -1;
      }
      setenv("ELFONMAC_LIBC_STUB", !strcmp(opt, "--libc-stub") ? "1" : "0", 1);
      argv++; argc--;
      continue;
    }
    if (!strcmp(opt, "--exec") || !strcmp(opt, "--exec-argv0")) {
      /* Interno: reentrada do execve do convidado. */
      if (inline_val || argc < 4) return -1;
      opts->exec_mode = 1;
      opts->exec_argv0 = !strcmp(opt, "--exec-argv0");
      g_guest_elf = argv[2];
      argv += 2; argc -= 2;
      break;
    }
    fprintf(stderr, "[-] unknown option: %s (try --help)\n", opt);
    return -1;
  }
  *argc_p = argc;
  *argv_p = argv;
  return 0;
}
