/*
 * gpu_caps.c - capacidades de graficos em runtime e politica de backend.
 *
 * Nenhum valor e deduzido do host de build: cada campo e preenchido pelo
 * modulo que realmente fez a sondagem (presenter, GLX, IOSurface, Vulkan) e
 * os relatorios distinguem "nao testado" de "testado e indisponivel".
 */
#include "eom/bind/graphics/gpu_caps.h"

#include "eom/x11_present.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static eom_gpu_caps g_caps;
static int g_initialized;
static char g_vendor[128], g_renderer[128], g_version[128];
static char g_last_report[512];

static int env_flag(const char *name) {
  const char *v = getenv(name);
  return v && *v && strcmp(v, "0") != 0;
}

void eom_gpu_caps_init(void) {
  if (g_initialized)
    return;
  g_initialized = 1;
  memset(&g_caps, 0, sizeof(g_caps));
  g_caps.present_mode = EOM_PRESENT_AUTO;
  g_caps.present_buffers = 2;
  const char *m = getenv("EOM_PRESENT");
  if (m && *m) {
    if (!strcmp(m, "glx"))
      g_caps.present_mode = EOM_PRESENT_GLX;
    else if (!strcmp(m, "shm") || !strcmp(m, "xshm"))
      g_caps.present_mode = EOM_PRESENT_SHM;
    else if (!strcmp(m, "xputimage"))
      g_caps.present_mode = EOM_PRESENT_XPUTIMAGE;
    else if (!strcmp(m, "auto"))
      g_caps.present_mode = EOM_PRESENT_AUTO;
  }
  const char *b = getenv("EOM_PRESENT_BUFFERS");
  if (b && *b) {
    int n = atoi(b);
    if (n >= 1 && n <= 3)
      g_caps.present_buffers = n;
  }
  const char *ip = getenv("EOM_GPU_INTEROP");
  if (ip && *ip) {
    if (!strcmp(ip, "off"))
      g_caps.interop_policy = EOM_INTEROP_OFF;
    else if (!strcmp(ip, "required"))
      g_caps.interop_policy = EOM_INTEROP_REQUIRED;
  }
}

eom_gpu_caps *eom_gpu_caps_get(void) {
  eom_gpu_caps_init();
  return &g_caps;
}

/* First positive observation wins so a later fallback probe cannot erase a
 * capability that was already demonstrated. */
void eom_gpu_caps_note_x11(int available) {
  if (available)
    g_caps.x11_available = 1;
}
void eom_gpu_caps_note_shm(int available, int completion) {
  if (available)
    g_caps.shm_available = 1;
  g_caps.shm_completion = completion ? 1 : g_caps.shm_completion;
}
void eom_gpu_caps_note_glx(int available, int direct, int hardware) {
  if (!available)
    return;
  g_caps.glx_available = 1;
  g_caps.glx_direct = direct ? 1 : g_caps.glx_direct;
  g_caps.glx_hardware = hardware ? 1 : g_caps.glx_hardware;
}
void eom_gpu_caps_note_iosurface(int available) {
  if (available)
    g_caps.iosurface = 1;
}
void eom_gpu_caps_note_metal(int available) {
  if (available)
    g_caps.metal = 1;
}
void eom_gpu_caps_note_vulkan_metal_objects(int available) {
  if (available)
    g_caps.vulkan_metal_objects = 1;
}

void eom_gpu_caps_set_renderer(const char *vendor, const char *renderer,
                               const char *version) {
  snprintf(g_vendor, sizeof(g_vendor), "%s", vendor ? vendor : "");
  snprintf(g_renderer, sizeof(g_renderer), "%s", renderer ? renderer : "");
  snprintf(g_version, sizeof(g_version), "%s", version ? version : "");
}

static const char *yes_no(int v) { return v ? "yes" : "no"; }

void eom_gpu_caps_report(const char *tag) {
  eom_gpu_caps_init();
  if (!env_flag("EOM_GPU_REPORT") && !env_flag("ELFONMAC_VERBOSE"))
    return;
  char line[512];
  snprintf(line, sizeof(line),
           "[EOM-GPU] %s x11=%s shm=%s shm_completion=%s glx=%s glx_direct=%s "
           "glx_hw=%s iosurface=%s metal=%s vk_metal_objects=%s present=%d "
           "buffers=%d interop=%d renderer=%s version=%s",
           tag ? tag : "caps", yes_no(g_caps.x11_available),
           yes_no(g_caps.shm_available), yes_no(g_caps.shm_completion),
           yes_no(g_caps.glx_available), yes_no(g_caps.glx_direct),
           yes_no(g_caps.glx_hardware), yes_no(g_caps.iosurface),
           yes_no(g_caps.metal), yes_no(g_caps.vulkan_metal_objects),
           g_caps.present_mode, g_caps.present_buffers, g_caps.interop_policy,
           g_renderer[0] ? g_renderer : "?", g_version[0] ? g_version : "?");
  /* Rate-limit: the same capability record is only printed once. */
  if (!strcmp(line, g_last_report))
    return;
  snprintf(g_last_report, sizeof(g_last_report), "%s", line);
  fprintf(stderr, "%s\n", line);
}

int eom_gpu_present_allowed(int mode) {
  eom_gpu_caps_init();
  if (mode != EOM_PRESENT_AUTO && g_caps.present_mode != EOM_PRESENT_AUTO &&
      mode != g_caps.present_mode)
    return 0;
  return 1;
}

int eom_gpu_interop_allowed(void) {
  eom_gpu_caps_init();
  if (g_caps.interop_policy == EOM_INTEROP_OFF)
    return 0;
  /* auto/required need a working IOSurface backing; the caller still has to
   * verify the specific producer/consumer pair. */
  return g_caps.iosurface != 0;
}
