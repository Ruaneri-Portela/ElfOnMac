#ifndef EOM_GPU_CAPS_H
#define EOM_GPU_CAPS_H

#include <stdint.h>
#include <X11/Xlib.h>

/* Runtime graphics capabilities and backend policy.
 *
 * Everything here is per-process and probed lazily: nothing is assumed from
 * the build host. The X11 presenter (x11_present.c), the native GLX backend
 * (glx_backend.c) and the Vulkan bridge consult these values instead of
 * duplicating probes.
 *
 * Environment:
 *   EOM_PRESENT=auto|glx|xshm|xputimage   presentation backend
 *   EOM_PRESENT_BUFFERS=1..3              presenter ring size
 *   EOM_GPU_INTEROP=auto|off|required     IOSurface interop policy
 *   EOM_GPU_REPORT=1                     print the capability record
 *   EOM_PRESENT_METRICS=1                per-window presentation metrics
 */

typedef struct {
  /* X11 / XQuartz */
  int x11_available;
  int shm_available;       /* MIT-SHM advertised and attached successfully */
  int shm_completion;      /* server delivers ShmCompletion events */
  /* GLX (stock XQuartz libGL) */
  int glx_available;       /* library and GLX extension present */
  int glx_hardware;        /* renderer is a hardware AppleGL renderer */
  int glx_direct;
  /* IOSurface interoperability */
  int iosurface;
  int metal;
  int vulkan_metal_objects;
  /* Policy */
  int present_mode;        /* EOM_PRESENT_* from x11_present.h */
  int present_buffers;
  int interop_policy;      /* 0 auto, 1 off, 2 required */
} eom_gpu_caps;

enum { EOM_INTEROP_AUTO = 0, EOM_INTEROP_OFF = 1, EOM_INTEROP_REQUIRED = 2 };

/* Reads the environment and resets the cached record. Safe to call once at
 * startup; later calls re-read the policy fields only. */
void eom_gpu_caps_init(void);
eom_gpu_caps *eom_gpu_caps_get(void);

/* Records a probe result (first successful observation wins). */
void eom_gpu_caps_note_x11(int available);
void eom_gpu_caps_note_shm(int available, int completion);
void eom_gpu_caps_note_glx(int available, int direct, int hardware);
void eom_gpu_caps_note_iosurface(int available);
void eom_gpu_caps_note_metal(int available);
void eom_gpu_caps_note_vulkan_metal_objects(int available);

/* Renderer/version strings captured from the current GLX context. */
void eom_gpu_caps_set_renderer(const char *vendor, const char *renderer,
                               const char *version);

/* Structured one-line record, printed when EOM_GPU_REPORT=1 or
 * ELFONMAC_VERBOSE=1. Rate-limited to once per distinct state. */
void eom_gpu_caps_report(const char *tag);

/* Backend policy helpers. */
int eom_gpu_present_allowed(int mode); /* EOM_PRESENT_* */
int eom_gpu_interop_allowed(void);      /* auto/required with a working bridge */

#endif
