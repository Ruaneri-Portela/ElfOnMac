/* Host service orchestration, extracted from loader.c. */
#include "eom/core/loader/service_setup.h"

#include "eom/elfonmac.h"
#include "eom/gpu_interop.h"
#include "eom/guest_paths.h"
#include "eom/core/loader/host_services.h"
#include "eom/peer_channel.h"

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

int eom_setup_host_services(int *enable_x11, int x11_mode,
                            int *enable_pulseaudio, int *enable_wayland,
                            int *enable_gpu, int *enable_vaapi, int rooted,
                            int exec_mode, const char *tmp_dir) {
  /* Forwarded services stage their mounts under the session tmp root. */
  if ((rooted || tmp_dir || getenv("EOM_TMP_DIR") || (*enable_x11) || (*enable_pulseaudio)) &&
      eom_tmp_init(tmp_dir))
    die("init /tmp");
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-EARLY] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  /* Publish the cross-process memory service for this guest process. */
  eom_peer_server_start();
  if (((*enable_x11) || (*enable_pulseaudio) || (*enable_wayland) || (*enable_gpu) || (*enable_vaapi)) &&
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
  if (!(*enable_gpu) && (*enable_x11) && !getenv("EOM_NO_GPU")) {
    (*enable_gpu) = 1;
    gpu_auto = 1;
  }
  if ((*enable_gpu) && eom_enable_guest_gpu(rooted)) {
    if (!gpu_auto) {
      fprintf(stderr, "[-] --gpu: cannot expose the host GPU OpenGL: %s "
                      "(build the guest shims and point ELFONMAC_LIB_PATH at them)\n",
              strerror(errno));
      return 1;
    }
    /* No shims available: keep --x11 usable with the guest Mesa stack. */
    (*enable_gpu) = 0;
  }
  if ((*enable_vaapi) && eom_enable_guest_vaapi(rooted)) {
    fprintf(stderr, "[-] --vaapi: %s (run cmake --build build --target modules-va "
                    "or set ELFONMAC_VAAPI_LIB_PATH)\n", strerror(errno));
    return 1;
  }
  int x11_embedded = 0;
  if ((*enable_x11)) {
    x11_embedded = x11_mode == 1;
    if (x11_mode == 2) {
      char xserver[EOM_PATH_CAP];
      x11_embedded = eom_find_eomxserver(xserver, sizeof(xserver)) == 0;
    }
  }
  if ((*enable_x11) && eom_enable_guest_x11(rooted, x11_embedded)) {
    fprintf(stderr, "[-] --x11%s: cannot use DISPLAY=%s: %s (%s)\n",
            x11_embedded ? "=embedded" : "",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)", strerror(errno),
            x11_embedded ? "check eomxserver/EOM_XSERVER"
                         : "check XQuartz and XAUTHORITY");
    return 1;
  }
  if ((*enable_pulseaudio) && eom_enable_guest_pulseaudio(rooted)) {
    fprintf(stderr, "[-] --pulseaudio: %s (check pactl, PULSE_COOKIE and PULSE_SERVER)\n",
            strerror(errno));
    return 1;
  }
  if ((*enable_wayland) && eom_enable_guest_wayland()) {
    fprintf(stderr, "[-] --wayland: cannot find a running Wayland compositor: %s "
                    "(start Cocoa-Way or set WAYLAND_DISPLAY)\n", strerror(errno));
    return 1;
  }
  return 0;
}
