/* Guest launch pipeline, extracted from loader.c. */
#include "eom/core/loader/launch_pipeline.h"

#include "eom/core/loader/dyn_shims.h"
#include "eom/elfonmac.h"
#include "eom/core/loader/guest_env.h"
#include "eom/guest_paths.h"
#include "eom/core/loader/image_permissions.h"
#include "eom/core/loader/interp_loader.h"
#include "eom/core/loader/jit_scan.h"
#include "eom/core/loader/libc_stub_setup.h"
#include "eom/core/loader/main_fixups.h"
#include "eom/core/loader/main_image.h"
#include "eom/core/loader/main_relocs.h"
#include "eom/core/loader/runtime_entry.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

int eom_launch_image(const eom_launch_params *p, uint64_t page) {
  int argc = p->argc;
  const char **argv = p->argv;
  int exec_mode = p->exec_mode;
  int exec_argv0 = p->exec_argv0;
  int enable_x11 = p->enable_x11;
  int enable_pulseaudio = p->enable_pulseaudio;
  int enable_wayland = p->enable_wayland;
  int enable_gpu = p->enable_gpu;
  int enable_vaapi = p->enable_vaapi;
  uint64_t page_size = page;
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
  int64_t interp_bias = ir.interp_bias;
  uint64_t interp_entry = ir.interp_entry;
  size_t fixed_up = eom_fixup_main_image(fd, &eh, base, lo, hi, vmin, vmax,
                                         bias, has_interp, use_libc_stub);
  if (elfonmac_verbose && fixed_up)
    fprintf(stderr, "[+] fixed up %zu absolute pointer(s)\n", fixed_up);
  eom_fixup_report((uint8_t *)base, lo, vmin, vmax);
  if (bias && eh.e_type == ET_EXEC && !has_interp && !use_libc_stub)
    eom_main_image_bias_headers((uint8_t *)base, &eh, bias);
  eom_guest_env_build(enable_x11, enable_pulseaudio, enable_wayland,
                      enable_vaapi, enable_gpu,
                      g_guest_elf ? g_guest_elf : elf_path);
  if (use_libc_stub &&
      eom_prepare_libc_stub(fd, &eh, base, lo, hi, arm_arena))
    return 1;

  if (eom_load_dynamic_shims(fd, &eh, base, lo, hi, bias, has_interp,
                             use_libc_stub))
    return 1;

  if (eom_apply_main_relative_relocs(fd, &eh, base, lo, hi, bias, has_interp,
                                     use_libc_stub))
    return 1;

  if (eh.e_machine == EM_AARCH64)
    eom_scan_main_image(elf_path, vmin, vmax, eh.e_type == ET_EXEC);
  eom_apply_image_permissions(fd, &eh, base, lo, page_size, use_libc_stub);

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
      .interp_base = ir.interp_base,
      .interp_size = ir.interp_size,
      .interp_bias = interp_bias,
      .interp_entry = interp_entry,
  };
  return eom_runtime_enter(&ep);
}
