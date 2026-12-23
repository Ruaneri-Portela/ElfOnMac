#ifndef EOM_LOADER_LAUNCH_PIPELINE_H
#define EOM_LOADER_LAUNCH_PIPELINE_H

/* End-to-end launch of one guest image: main image, interpreter, fixups,
 * environment, libc stub, shims, relocations, JIT scan, permissions and the
 * Linux entry handoff. Split out of loader.c. */

#include <stdint.h>

typedef struct {
  int argc;
  const char **argv;
  int exec_mode, exec_argv0;
  int enable_x11, enable_pulseaudio, enable_wayland, enable_gpu, enable_vaapi;
} eom_launch_params;

/* Returns the launcher/guest exit code. */
int eom_launch_image(const eom_launch_params *p, uint64_t page);

#endif
