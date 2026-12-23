/*
 * src/lib/bind/egl_shim.c - EGL (libEGL.so.1) do ElfOnMac.
 *
 * O EGL e mapeado sobre o modulo OpenGL do host (contexto CGL + janela X11 do
 * convidado): eglMakeCurrent/eglSwapBuffers reutilizam as operacoes GL do
 * shim de libGL. Sem pbuffers, imagens ou configs reais: uma unica config
 * artificial basta para SDL/mpv/Irrlicht pedirem uma janela.
 */
#include "eom/bind/common.h"
#include "eom/guest_drm.h"

#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

#ifndef EOM_GL_SHIM_HOST_TEST
/* Toolkits resolve eglCreateImageKHR and friends through
 * dlsym(RTLD_DEFAULT); promote the already-loaded object so those lookups
 * cannot return NULL.  musl: RTLD_LAZY=1, RTLD_NOLOAD=4, RTLD_GLOBAL=0x100. */
extern void *dlopen(const char *, int);
__attribute__((constructor)) static void eom_egl_promote_global(void) {
  dlopen("libEGL.so.1", 1 | 4 | 0x100);
}
#endif

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLint;
typedef unsigned int EGLenum;
typedef void *EGLNativeDisplayType;
typedef unsigned long EGLNativeWindowType;
typedef unsigned long EGLNativePixmapType;
typedef void *EGLImageKHR;
typedef void *EGLDeviceEXT;

#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_ATTRIBUTE 0x3004
#define EGL_BAD_PARAMETER 0x300C
#define EGL_NONE 0x3038
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_DRM_DEVICE_FILE_EXT 0x3233
#define EGL_DRM_RENDER_NODE_FILE_EXT 0x3377
#define EGL_CLIENT_APIS 0x308D
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_OPENGL_API 0x30A2
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_DEPTH_SIZE 0x3025
#define EGL_SURFACE_TYPE 0x3033
#define EGL_WINDOW_BIT 0x0004
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#define EGL_OPENGL_BIT 0x0008
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#define EGL_CONFIG_ID 0x3028
#define EGL_NATIVE_VISUAL_ID 0x302E
#define EGL_BUFFER_SIZE 0x3020
#define EGL_STENCIL_SIZE 0x3026
#define EGL_SAMPLES 0x3031
#define EGL_SAMPLE_BUFFERS 0x3032
#define EGL_CONFIG_CAVEAT 0x3027
#define EGL_LEVEL 0x3029
#define EGL_MAX_PBUFFER_HEIGHT 0x302A
#define EGL_MAX_PBUFFER_PIXMAP 0x302B
#define EGL_MAX_PBUFFER_WIDTH 0x302C
#define EGL_NATIVE_RENDERABLE 0x302D
#define EGL_TRANSPARENT_TYPE 0x3034
#define EGL_BIND_TO_TEXTURE_RGB 0x3039
#define EGL_BIND_TO_TEXTURE_RGBA 0x303A
#define EGL_MIN_SWAP_INTERVAL 0x303B
#define EGL_MAX_SWAP_INTERVAL 0x303C
#define EGL_SWAP_BEHAVIOR 0x3093
#define EGL_BUFFER_PRESERVED 0x3094
#define EGL_BUFFER_DESTROYED 0x3095
#define EGL_BUFFER_AGE_KHR 0x3134
#define EGL_CONFORMANT 0x3042
#define EGL_PBUFFER_BIT 0x0001

/* Must match include/opengl.h: EGL entry points use the core-profile path. */
enum {
  EGL_MAKECURRENT = 253,
  EGL_SWAP = 254,
  EGL_SWAP_INTERVAL = 258,
  EGL_BUFFER_AGE = 259,
  EGL_CREATE_CONTEXT = 260,
  EGL_DESTROY_CONTEXT = 261,
  EGL_READ_PIXELS = 262
};
static s64 gl_call(u32 op, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
  return mod_sys6(0x1000 + op, (s64)a, (s64)b, (s64)c, (s64)d, (s64)e, (s64)f);
}

extern char *getenv(const char *);
extern int dprintf(int, const char *, ...);
extern long write(int, const void *, unsigned long);
static void trace(const char *fn, long a, long b) {
  /* GLPROCDBG as well: EOM_* is filtered from guest exec environments.
   * EGL_TRACE uses the forwarded EGL_ prefix. */
  if (!getenv("EOM_EGL_TRACE") && !getenv("GLPROCDBG") && !getenv("EGL_TRACE"))
    return;
  char buf[96];
  unsigned n = 0;
  const char *p = "[EGL] ";
  while (*p) buf[n++] = *p++;
  while (*fn) buf[n++] = *fn++;
  buf[n++] = ' ';
  for (int k = 0; k < 2; k++) {
    unsigned long long v = (unsigned long long)(k ? b : a);
    char tmp[20];
    int t = 0;
    do { tmp[t++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    buf[n++] = '0'; buf[n++] = 'x';
    while (t) buf[n++] = tmp[--t];
    buf[n++] = ' ';
  }
  buf[n++] = '\n';
  write(2, buf, n);
}

static void trace_str(const char *fn, const char *s) {
  if (!getenv("EOM_EGL_TRACE") && !getenv("GLPROCDBG") && !getenv("EGL_TRACE"))
    return;
  char buf[160];
  unsigned n = 0;
  const char *p = "[EGL] ";
  while (*p) buf[n++] = *p++;
  while (*fn) buf[n++] = *fn++;
  buf[n++] = ' ';
  while (s && *s && n < sizeof(buf) - 2) buf[n++] = *s++;
  buf[n++] = '\n';
  write(2, buf, n);
}

/* X11 display handed to eglGetDisplay/eglGetPlatformDisplay. */
static void *x11_display;
typedef struct eom_xvisual XVisual;
/* Resolved at runtime: libEGL must load in apps that never pull in libX11
 * (pcmanfm-qt and other Qt clients), so no static X11 relocations. */
extern void *dlopen(const char *file, int mode);
extern void *dlsym(void *handle, const char *name);
typedef XVisual *(*x_default_visual_t)(void *dpy, int screen);
typedef unsigned long (*x_visual_id_t)(XVisual *visual);
static void *x11_lib;
static void *x11_symbol(const char *name) {
  if (!x11_lib)
    x11_lib = dlopen("libX11.so.6", 1);
  return x11_lib ? dlsym(x11_lib, name) : 0;
}
static EGLint native_visual_id(void) {
  if (!x11_display)
    return 0;
  x_default_visual_t def = (x_default_visual_t)x11_symbol("XDefaultVisual");
  x_visual_id_t vid = (x_visual_id_t)x11_symbol("XVisualIDFromVisual");
  XVisual *v = def ? def(x11_display, 0) : 0;
  return v && vid ? (EGLint)vid(v) : 0;
}

static EGLDisplay current_display;
static EGLSurface current_draw, current_read;
static EGLContext current_context;
static EGLSurface window_surface;
/* Pbuffer surfaces carry bit 63 so they can never collide with an XID (or a
 * stale surface handle) and the host never mistakes them for a window. */
static unsigned pbuffer_count;
static int surface_is_pbuffer(EGLSurface surface) {
  return ((unsigned long)surface & (1ul << 63)) != 0;
}
static unsigned surface_width = 320, surface_height = 240;

/* ---- Wayland presentation -------------------------------------------
 * The app hands us a wl_display (and later a wl_egl_window) instead of an
 * X11 display/window. Rendering still goes through the CGL bridge FBO; a
 * swap reads the FBO back into a wl_shm buffer and attaches it to the app's
 * wl_surface. Wayland entry points are resolved with dlopen so this shim
 * keeps building without wayland-client headers or link-time deps. */
struct eom_wl_egl_window {
  long version;
  int width, height, dx, dy, attached_width, attached_height;
  void *driver_private;
  void (*resize_callback)(struct eom_wl_egl_window *, void *);
  void (*destroy_window_callback)(void *);
  void *surface;
};
static int wayland_mode;
static void *wayland_display;
static struct eom_wl_egl_window *wayland_window;
static void *wayland_lib, *wayland_shm, *wayland_shm_interface;
static int wayland_last_w, wayland_last_h;

typedef void *(*wl_proxy_marshal_flags_t)(void *, unsigned, const void *, unsigned,
                                          unsigned, ...);
typedef int (*wl_proxy_add_listener_t)(void *, const void *, void *);
typedef unsigned (*wl_proxy_get_version_t)(void *);
typedef void (*wl_proxy_destroy_t)(void *);
typedef int (*wl_display_roundtrip_t)(void *);
typedef int (*wl_display_dispatch_pending_t)(void *);
typedef int (*wl_display_flush_t)(void *);
typedef void *(*wl_display_create_queue_t)(void *);
typedef void (*wl_proxy_set_queue_t)(void *, void *);
typedef int (*wl_display_roundtrip_queue_t)(void *, void *);
typedef int (*wl_display_dispatch_queue_pending_t)(void *, void *);
typedef void (*wl_event_queue_destroy_t)(void *);
static wl_proxy_marshal_flags_t wl_marshal;
static wl_proxy_add_listener_t wl_add_listener;
static wl_proxy_get_version_t wl_get_version;
static wl_proxy_destroy_t wl_proxy_destroy_fn;
static wl_display_roundtrip_t wl_display_roundtrip;
static wl_display_dispatch_pending_t wl_display_dispatch_pending;
static wl_display_flush_t wl_display_flush;
static wl_display_create_queue_t wl_display_create_queue;
static wl_proxy_set_queue_t wl_proxy_set_queue;
static wl_display_roundtrip_queue_t wl_display_roundtrip_queue;
static wl_display_dispatch_queue_pending_t wl_display_dispatch_queue_pending;
static wl_event_queue_destroy_t wl_event_queue_destroy;
static void *wayland_queue;
static void *wl_registry_interface, *wl_shm_pool_interface, *wl_buffer_interface,
    *wl_surface_interface;

extern void *malloc(unsigned long);
extern void free(void *);
extern void *memcpy(void *, const void *, unsigned long);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int munmap(void *, unsigned long);
extern int close(int);
extern int memfd_create(const char *, unsigned);
extern int ftruncate(int, long);

static void wl_window_size(void) {
  struct eom_wl_egl_window *w = wayland_window;
  if (!w)
    return;
  if (w->width > 0 && w->height > 0) {
    surface_width = (unsigned)w->width;
    surface_height = (unsigned)w->height;
  }
}

/* Window surfaces report the live X11 drawable size: the bridge tracks it at
 * make-current/swap, but the shim's cached value never followed a resize. */
static void window_geometry(EGLSurface surface) {
  if (wayland_mode) {
    wl_window_size();
    return;
  }
  if (!x11_display || !surface || surface_is_pbuffer(surface))
    return;
  typedef int (*x_get_geometry_t)(void *, unsigned long, unsigned long *, int *, int *,
                                  unsigned *, unsigned *, unsigned *, unsigned *);
  x_get_geometry_t get = (x_get_geometry_t)x11_symbol("XGetGeometry");
  unsigned long root = 0;
  int x = 0, y = 0;
  unsigned w = 0, h = 0, border = 0, depth = 0;
  if (get && get(x11_display, (unsigned long)surface, &root, &x, &y, &w, &h, &border,
                 &depth) && w && h) {
    surface_width = w;
    surface_height = h;
  }
}

/* Advertised configs. The single-sampled config sorts first so apps that do
 * not ask for multisampling keep the old behavior; the 2x/4x ones are backed
 * by the bridge's multisampled FBO (resolved into the presentation texture on
 * swap/present). The opaque EGLConfig handle is the id. */
typedef struct {
  EGLint id;
  EGLint samples;
  EGLint sample_buffers;
} eom_egl_config;
static const eom_egl_config egl_configs[] = {
    {1, 0, 0},
    {2, 2, 1},
    {3, 4, 1},
};
#define EGL_CONFIG_COUNT ((EGLint)(sizeof(egl_configs) / sizeof(egl_configs[0])))
static const eom_egl_config *config_from_handle(EGLConfig cfg) {
  unsigned long id = (unsigned long)cfg;
  for (EGLint k = 0; k < EGL_CONFIG_COUNT; k++)
    if ((unsigned long)egl_configs[k].id == id)
      return &egl_configs[k];
  return 0;
}
/* Config of each live surface, so eglMakeCurrent can tell the host how many
 * samples the bridge FBO needs and eglQuerySurface can answer for it. */
#define EOM_EGL_MAX_SURFACES 32
static struct {
  EGLSurface handle;
  EGLint samples;
  EGLint config_id;
} surface_configs[EOM_EGL_MAX_SURFACES];
static unsigned surface_config_next;
static void surface_config_set(EGLSurface surf, const eom_egl_config *cfg) {
  if (!surf || !cfg)
    return;
  for (int k = 0; k < EOM_EGL_MAX_SURFACES; k++)
    if (surface_configs[k].handle == surf) {
      surface_configs[k].samples = cfg->samples;
      surface_configs[k].config_id = cfg->id;
      return;
    }
  surface_configs[surface_config_next].handle = surf;
  surface_configs[surface_config_next].samples = cfg->samples;
  surface_configs[surface_config_next].config_id = cfg->id;
  surface_config_next = (surface_config_next + 1) % EOM_EGL_MAX_SURFACES;
}
static int surface_config_get(EGLSurface surf, EGLint *samples, EGLint *config_id) {
  for (int k = 0; k < EOM_EGL_MAX_SURFACES; k++)
    if (surface_configs[k].handle == surf) {
      if (samples)
        *samples = surface_configs[k].samples;
      if (config_id)
        *config_id = surface_configs[k].config_id;
      return 1;
    }
  if (samples)
    *samples = 0;
  if (config_id)
    *config_id = 0;
  return 0;
}
static void surface_config_forget(EGLSurface surf) {
  for (int k = 0; k < EOM_EGL_MAX_SURFACES; k++)
    if (surface_configs[k].handle == surf)
      surface_configs[k].handle = 0;
}

static int wl_name_eq(const char *a, const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}

static int wl_load(void) {
  if (wayland_shm)
    return 1;
  if (!wayland_lib)
    wayland_lib = dlopen("libwayland-client.so.0", 2);
  if (!wayland_lib)
    return 0;
  if (!wl_marshal) {
    wl_marshal = (wl_proxy_marshal_flags_t)dlsym(wayland_lib, "wl_proxy_marshal_flags");
    wl_add_listener = (wl_proxy_add_listener_t)dlsym(wayland_lib, "wl_proxy_add_listener");
    wl_get_version = (wl_proxy_get_version_t)dlsym(wayland_lib, "wl_proxy_get_version");
    wl_proxy_destroy_fn = (wl_proxy_destroy_t)dlsym(wayland_lib, "wl_proxy_destroy");
    wl_display_roundtrip =
        (wl_display_roundtrip_t)dlsym(wayland_lib, "wl_display_roundtrip");
    wl_display_dispatch_pending =
        (wl_display_dispatch_pending_t)dlsym(wayland_lib, "wl_display_dispatch_pending");
    wl_display_flush = (wl_display_flush_t)dlsym(wayland_lib, "wl_display_flush");
    wl_display_create_queue =
        (wl_display_create_queue_t)dlsym(wayland_lib, "wl_display_create_queue");
    wl_proxy_set_queue = (wl_proxy_set_queue_t)dlsym(wayland_lib, "wl_proxy_set_queue");
    wl_display_roundtrip_queue =
        (wl_display_roundtrip_queue_t)dlsym(wayland_lib, "wl_display_roundtrip_queue");
    wl_display_dispatch_queue_pending =
        (wl_display_dispatch_queue_pending_t)dlsym(wayland_lib,
                                                  "wl_display_dispatch_queue_pending");
    wl_event_queue_destroy =
        (wl_event_queue_destroy_t)dlsym(wayland_lib, "wl_event_queue_destroy");
    wayland_shm_interface = dlsym(wayland_lib, "wl_shm_interface");
    wl_registry_interface = dlsym(wayland_lib, "wl_registry_interface");
    wl_shm_pool_interface = dlsym(wayland_lib, "wl_shm_pool_interface");
    wl_buffer_interface = dlsym(wayland_lib, "wl_buffer_interface");
    wl_surface_interface = dlsym(wayland_lib, "wl_surface_interface");
  }
  int ok = wl_marshal && wl_add_listener && wl_get_version && wl_proxy_destroy_fn &&
         wl_display_roundtrip && wl_display_dispatch_pending && wl_display_flush &&
         wl_display_create_queue && wl_proxy_set_queue && wl_display_roundtrip_queue &&
         wl_display_dispatch_queue_pending && wl_event_queue_destroy &&
         wayland_shm_interface && wl_registry_interface && wl_shm_pool_interface &&
         wl_buffer_interface && wl_surface_interface;
  return ok;
}

/* The wayland-client protocol entry points are static inline wrappers over
 * wl_proxy_marshal_flags in the guest header, so there are no symbols to
 * dlsym: mirror the wrappers we need here. */
static void *wl_get_registry(void *display) {
  return wl_marshal(display, 1 /* WL_DISPLAY_GET_REGISTRY */, wl_registry_interface,
                    wl_get_version(display), 0, 0);
}
static void wl_registry_add_listener(void *registry, const void *listener, void *data) {
  wl_add_listener(registry, listener, data);
}
static void *wl_registry_bind(void *registry, unsigned name, const void *interface,
                             unsigned version) {
  void *r = wl_marshal(registry, 0 /* WL_REGISTRY_BIND */, interface,
                       wl_get_version(registry), 0, name,
                       *(const char *const *)interface, version, 0);
  if (!r && getenv("GLPROCDBG"))
    dprintf(2, "[WL] bind failed name=%u iface=%p v=%u\n", name, interface, version);
  return r;
}
static void wl_registry_destroy(void *registry) { wl_proxy_destroy_fn(registry); }
static void *wl_shm_create_pool(void *shm, int fd, int size) {
  return wl_marshal(shm, 0 /* WL_SHM_CREATE_POOL */, wl_shm_pool_interface,
                    wl_get_version(shm), 0, 0, fd, size);
}
static void *wl_shm_pool_create_buffer(void *pool, int offset, int width, int height,
                                      int stride, unsigned format) {
  return wl_marshal(pool, 0 /* WL_SHM_POOL_CREATE_BUFFER */, wl_buffer_interface,
                    wl_get_version(pool), 0, 0, offset, width, height, stride, format);
}
static void wl_shm_pool_destroy(void *pool) {
  wl_marshal(pool, 1 /* WL_SHM_POOL_DESTROY */, 0, wl_get_version(pool),
             1 /* WL_MARSHAL_FLAG_DESTROY */);
}
static void wl_surface_attach(void *surface, void *buffer, int x, int y) {
  wl_marshal(surface, 1 /* WL_SURFACE_ATTACH */, 0, wl_get_version(surface), 0, buffer,
             x, y);
}
static void wl_surface_damage(void *surface, int x, int y, int w, int h) {
  wl_marshal(surface, 2 /* WL_SURFACE_DAMAGE */, 0, wl_get_version(surface), 0, x, y,
             w, h);
}
static void wl_surface_commit(void *surface) {
  wl_marshal(surface, 6 /* WL_SURFACE_COMMIT */, 0, wl_get_version(surface), 0);
}
static void wl_buffer_add_listener(void *buffer, const void *listener, void *data) {
  wl_add_listener(buffer, listener, data);
}
static void wl_buffer_destroy(void *buffer) {
  wl_marshal(buffer, 0 /* WL_BUFFER_DESTROY */, 0, wl_get_version(buffer),
             1 /* WL_MARSHAL_FLAG_DESTROY */);
}

struct wl_registry_listener_local {
  void (*global)(void *, void *, unsigned, const char *, unsigned);
  void (*global_remove)(void *, void *, unsigned);
};
static void wl_global(void *data, void *registry, unsigned name, const char *interface,
                      unsigned version) {
  (void)data;
  (void)version;
  if (getenv("GLPROCDBG"))
    dprintf(2, "[WL] global %s v%u\n", interface, version);
  if (!wayland_shm && wl_name_eq(interface, "wl_shm"))
    wayland_shm = wl_registry_bind(registry, name, wayland_shm_interface, 1);
}
static void wl_global_remove(void *data, void *registry, unsigned name) {
  (void)data;
  (void)registry;
  (void)name;
}
static const struct wl_registry_listener_local wl_registry_listener = {
    wl_global, wl_global_remove};

static int wl_ensure_shm(void) {
  if (wayland_shm)
    return 1;
  if (!wl_load() || !wayland_display)
    return 0;
  /* A private queue keeps our registry/buffer events out of the app's
   * default queue: dispatching them from inside eglSwapBuffers must not
   * reenter application callbacks. */
  if (!wayland_queue)
    wayland_queue = wl_display_create_queue(wayland_display);
  if (!wayland_queue)
    return 0;
  void *registry = wl_get_registry(wayland_display);
  if (!registry)
    return 0;
  wl_proxy_set_queue(registry, wayland_queue);
  wl_registry_add_listener(registry, &wl_registry_listener, 0);
  int rt = wl_display_roundtrip_queue(wayland_display, wayland_queue);
  if (getenv("GLPROCDBG"))
    dprintf(2, "[WL] registry=%p roundtrip=%d shm=%p iface=%p\n", registry, rt,
            wayland_shm, wayland_shm_interface);
  wl_registry_destroy(registry);
  return wayland_shm != 0;
}

#define EOM_WL_SLOTS 3
typedef struct {
  void *buffer;
  unsigned char *map;
  unsigned long size;
  int busy, width, height;
} eom_wl_slot;
static eom_wl_slot wayland_slots[EOM_WL_SLOTS];
static unsigned wayland_slot_next;
struct wl_buffer_listener_local {
  void (*release)(void *, void *);
};
static void wl_buffer_released(void *data, void *buffer) {
  (void)buffer;
  ((eom_wl_slot *)data)->busy = 0;
}
static const struct wl_buffer_listener_local wl_buffer_listener = {wl_buffer_released};

static eom_wl_slot *wl_slot_get(int w, int h) {
  unsigned long size = (unsigned long)w * (unsigned long)h * 4;
  for (int attempt = 0; attempt < 2; attempt++) {
    for (unsigned k = 0; k < EOM_WL_SLOTS; k++) {
      eom_wl_slot *s = &wayland_slots[(wayland_slot_next + k) % EOM_WL_SLOTS];
      if (s->busy)
        continue;
      if (s->buffer && (s->width != w || s->height != h)) {
        wl_buffer_destroy(s->buffer);
        munmap(s->map, s->size);
        s->buffer = 0;
        s->map = 0;
      }
      if (!s->buffer) {
        void *map, *pool, *buffer;
        int fd = memfd_create("eom-egl-wayland", 1);
        if (fd < 0) {
          if (getenv("GLPROCDBG"))
            dprintf(2, "[WL] memfd_create failed\n");
          return 0;
        }
        if (ftruncate(fd, (long)size)) {
          if (getenv("GLPROCDBG"))
            dprintf(2, "[WL] ftruncate failed size=%lu\n", size);
          close(fd);
          return 0;
        }
        map = mmap(0, size, 3 /* PROT_READ|PROT_WRITE */, 1 /* MAP_SHARED */, fd, 0);
        pool = wl_shm_create_pool(wayland_shm, fd, (int)size);
        buffer = pool ? wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, 0) : 0;
        if (pool)
          wl_shm_pool_destroy(pool);
        close(fd);
        if (map == (void *)-1 || !buffer) {
          if (getenv("GLPROCDBG"))
            dprintf(2, "[WL] slot create failed fd=%d map=%p pool=%p buffer=%p\n", fd,
                    map, pool, buffer);
          if (map != (void *)-1)
            munmap(map, size);
          return 0;
        }
        s->buffer = buffer;
        s->map = map;
        s->size = size;
        s->width = w;
        s->height = h;
        wl_proxy_set_queue(buffer, wayland_queue);
        wl_buffer_add_listener(buffer, &wl_buffer_listener, s);
      }
      s->busy = 1;
      wayland_slot_next = (unsigned)(s - wayland_slots) + 1;
      return s;
    }
    /* Every buffer is still held by the compositor: dispatch releases. */
    wl_display_dispatch_queue_pending(wayland_display, wayland_queue);
    wl_display_roundtrip_queue(wayland_display, wayland_queue);
  }
  return 0;
}

static int wl_present(void) {
  struct eom_wl_egl_window *win = wayland_window;
  if (!win || !win->surface) {
    if (getenv("GLPROCDBG"))
      dprintf(2, "[WL] no window win=%p surface=%p\n", (void *)win,
              win ? win->surface : 0);
    return 0;
  }
  wl_window_size();
  int w = (int)surface_width, h = (int)surface_height;
  if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
    if (getenv("GLPROCDBG"))
      dprintf(2, "[WL] bad size %dx%d\n", w, h);
    return 0;
  }
  if (!wl_ensure_shm()) {
    if (getenv("GLPROCDBG"))
      dprintf(2, "[WL] no wl_shm display=%p\n", wayland_display);
    return 0;
  }
  if (w != wayland_last_w || h != wayland_last_h) {
    EGLint samples = 0;
    surface_config_get(window_surface, &samples, 0);
    gl_call(EGL_MAKECURRENT, 0, 1, (u64)samples,
            (u64)(unsigned long)current_context, (u64)w, (u64)h);
    wayland_last_w = w;
    wayland_last_h = h;
  }
  wl_display_dispatch_queue_pending(wayland_display, wayland_queue);
  eom_wl_slot *s = wl_slot_get(w, h);
  if (!s) {
    if (getenv("GLPROCDBG"))
      dprintf(2, "[WL] no slot %dx%d\n", w, h);
    return 0;
  }
  unsigned char *tmp = malloc((unsigned long)w * (unsigned long)h * 4);
  if (!tmp) {
    s->busy = 0;
    return 0;
  }
  if (!gl_call(EGL_READ_PIXELS, (u64)(unsigned long)tmp, (u64)w, (u64)h, 0, 0, 0)) {
    if (getenv("GLPROCDBG"))
      dprintf(2, "[WL] read pixels failed %dx%d\n", w, h);
    free(tmp);
    s->busy = 0;
    return 0;
  }
  if (getenv("GLPROCDBG")) {
    unsigned long sum = 0;
    for (int y = 0; y < h; y += 16)
      for (int x = 0; x < w; x += 16)
        sum += tmp[((unsigned long)y * w + x) * 4 + 2];
    dprintf(2, "[WL] present %dx%d red-sum=%lu\n", w, h, sum);
  }
  /* glReadPixels is bottom-up; Wayland buffers are top-down. */
  for (int y = 0; y < h; y++)
    memcpy(s->map + (unsigned long)y * w * 4,
           tmp + (unsigned long)(h - 1 - y) * w * 4, (unsigned long)w * 4);
  free(tmp);
  wl_surface_attach(win->surface, s->buffer, 0, 0);
  wl_surface_damage(win->surface, 0, 0, w, h);
  wl_surface_commit(win->surface);
  wl_display_flush(wayland_display);
  return 1;
}

/* libGL may not be loaded yet: weak so libEGL can load alone. */
extern void *glXGetProcAddressARB(const char *name) __attribute__((weak));
extern void *dlopen(const char *file, int mode);
extern void *dlsym(void *handle, const char *name);
/* mpv (and other EGL-only clients) never load libGL themselves, so pull it
 * in on demand to resolve gl* entry points. */
static void *gl_symbol(const char *name) {
  if (glXGetProcAddressARB)
    return glXGetProcAddressARB(name);
  /* Go through libGL's glXGetProcAddressARB, not dlsym: it also serves
   * entry points generated on demand (e.g. glGetStringi). */
  static void *(*glx_proc)(const char *);
  if (!glx_proc) {
    void *gl_handle = dlopen("libGL.so.1", 2 /* RTLD_NOW */);
    if (gl_handle)
      glx_proc = dlsym(gl_handle, "glXGetProcAddressARB");
  }
  return glx_proc ? glx_proc(name) : 0;
}

static int name_eq(const char *a, const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}
EGLDisplay eglGetDisplay(EGLNativeDisplayType display) {
  trace("getDisplay", (long)display, 0);
  if (display) {
    /* eglGetDisplay does not carry the platform: a Wayland session has
     * WAYLAND_DISPLAY and no X11 DISPLAY, while a combined session keeps the
     * X11 fallback (eglGetPlatformDisplay still selects Wayland explicitly). */
    if (getenv("WAYLAND_DISPLAY") && !getenv("DISPLAY")) {
      wayland_mode = 1;
      wayland_display = display;
    } else {
      wayland_mode = 0;
      x11_display = display;
    }
  }
  return (EGLDisplay)1;
}
EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native, const EGLint *attrib) {
  trace("getPlatformDisplay", (long)platform, (long)native);
  (void)attrib;
  if (platform == 0x31D8 /* EGL_PLATFORM_WAYLAND_KHR */) {
    wayland_mode = 1;
    wayland_display = native;
    return (EGLDisplay)1;
  }
  wayland_mode = 0;
  if (native)
    x11_display = native;
  return (EGLDisplay)1;
}
EGLDisplay eglGetPlatformDisplayEXT(EGLenum platform, void *native, const EGLint *attrib) {
  return eglGetPlatformDisplay(platform, native, attrib);
}
EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor) {
  trace("eglInitialize", (long)(dpy), (long)(0));
  if (dpy != (EGLDisplay)1)
    return 0;
  if (major) *major = 1;
  if (minor) *minor = 5;
  return 1;
}
EGLBoolean eglTerminate(EGLDisplay dpy) { return dpy == (EGLDisplay)1; }
const char *eglQueryString(EGLDisplay dpy, EGLint name) {
  trace("queryString", (long)dpy, (long)name);
  if (dpy == (EGLDisplay)0) {
    /* Client extensions: only EGL_EXTENSIONS/EGL_VERSION are valid
     * without a display. libplacebo checks these before initializing. */
    if (name == EGL_EXTENSIONS)
      return "EGL_EXT_platform_base EGL_EXT_platform_x11 EGL_KHR_platform_x11 "
             "EGL_EXT_platform_wayland EGL_KHR_platform_wayland "
             "EGL_EXT_device_base EGL_EXT_device_enumeration EGL_EXT_device_query "
             "EGL_EXT_device_drm EGL_EXT_device_drm_render_node "
             "EGL_KHR_image_base EGL_KHR_image_pixmap "
             "EGL_EXT_image_dma_buf_import";
    if (name == EGL_VERSION)
      return "1.5";
    return "";
  }
  if (dpy != (EGLDisplay)1)
    return 0;
  switch (name) {
  case EGL_VENDOR: return "ElfOnMac";
  case EGL_VERSION: return "1.5 ElfOnMac";
  case EGL_EXTENSIONS:
    trace_str("extensions", "EGL_KHR_create_context EGL_KHR_surfaceless_context "
              "EGL_EXT_platform_base EGL_KHR_image_base EGL_KHR_image_pixmap "
              "EGL_EXT_image_dma_buf_import EGL_KHR_buffer_age");
    /* EGL_EXT_platform_x11 is a display extension, not a client one: apps that
     * see it in the client string (VLC) pass a pointer to the XID instead of
     * the XID itself to eglCreatePlatformWindowSurfaceEXT. */
    return "EGL_KHR_create_context EGL_KHR_surfaceless_context "
           "EGL_EXT_platform_base EGL_KHR_image_base EGL_EXT_image_dma_buf_import "
           "EGL_KHR_buffer_age EGL_EXT_device_base EGL_EXT_device_enumeration "
           "EGL_EXT_device_query EGL_EXT_device_drm EGL_EXT_device_drm_render_node";
  case EGL_CLIENT_APIS: return "OpenGL_ES OpenGL";
  default: return "";
  }
}
/* Device enumeration over the virtual DRM device: Firefox's glxtest takes the
 * render node from here and hands it to its VA-API probe. */
static int g_egl_device;
EGLBoolean eglQueryDevicesEXT(EGLint max_devices, EGLDeviceEXT *devices,
                             EGLint *num_devices) {
  trace("queryDevicesEXT", max_devices, 0);
  if (num_devices)
    *num_devices = 1;
  if (devices && max_devices > 0)
    devices[0] = (EGLDeviceEXT)&g_egl_device;
  return 1;
}
const char *eglQueryDeviceStringEXT(EGLDeviceEXT device, EGLint name) {
  (void)device;
  switch (name) {
  case EGL_EXTENSIONS: return "EGL_EXT_device_drm EGL_EXT_device_drm_render_node";
  case EGL_DRM_DEVICE_FILE_EXT: return "/dev/dri/card0";
  case EGL_DRM_RENDER_NODE_FILE_EXT: return "/dev/dri/renderD128";
  default: return "";
  }
}
static EGLenum bound_api = EGL_OPENGL_ES_API;
EGLBoolean eglBindAPI(EGLenum api) {
  trace("eglBindAPI", (long)(api), (long)(0));
  if (api != EGL_OPENGL_ES_API && api != EGL_OPENGL_API)
    return 0;
  bound_api = api;
  return 1;
}
EGLenum eglQueryAPI(void) { return bound_api; }
/* Does a config satisfy every attribute the app asked for? Sizes and sample
 * counts are minimums (EGL 1.5 §3.4.1), bitmasks must be subsets and
 * EGL_CONFIG_ID/EGL_LEVEL/EGL_CONFIG_CAVEAT are exact; unknown attributes are
 * ignored, as before. */
static int config_matches(const eom_egl_config *cfg, const EGLint *attrib) {
  for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2) {
    EGLint v = a[1];
    switch (a[0]) {
    case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE:
    case EGL_ALPHA_SIZE:
      if (8 < v) return 0;
      break;
    case EGL_BUFFER_SIZE:
      if (32 < v) return 0;
      break;
    case EGL_DEPTH_SIZE:
      if (24 < v) return 0;
      break;
    case EGL_STENCIL_SIZE:
      if (8 < v) return 0;
      break;
    case EGL_SAMPLES:
      if (cfg->samples < v) return 0;
      break;
    case EGL_SAMPLE_BUFFERS:
      if (cfg->sample_buffers < v) return 0;
      break;
    case EGL_SURFACE_TYPE:
      if ((v & (EGL_WINDOW_BIT | EGL_PBUFFER_BIT)) != v) return 0;
      break;
    case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
      if ((v & (EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT_KHR | EGL_OPENGL_BIT)) != v)
        return 0;
      break;
    case EGL_CONFIG_ID:
      if (cfg->id != v) return 0;
      break;
    case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE:
      if (v != EGL_NONE) return 0;
      break;
    case EGL_LEVEL:
      if (v != 0) return 0;
      break;
    case EGL_NATIVE_VISUAL_ID:
      if (v && v != native_visual_id()) return 0;
      break;
    case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA:
      if (v && cfg->samples) return 0;
      break;
    default:
      break;
    }
  }
  return 1;
}

/* EGL 1.5 sort precedence after EGL_CONFIG_CAVEAT (all our configs are
 * NONE) and EGL_BUFFER_SIZE (equal): fewer sample buffers, then more samples,
 * then the smaller config id. */
static int config_better(const eom_egl_config *a, const eom_egl_config *b) {
  if (a->sample_buffers != b->sample_buffers)
    return a->sample_buffers < b->sample_buffers;
  if (a->samples != b->samples)
    return a->samples > b->samples;
  return a->id < b->id;
}

EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib, EGLConfig *configs,
                           EGLint size, EGLint *num) {
  trace("eglChooseConfig", (long)(dpy), (long)(num ? *num : -1));
  if (dpy != (EGLDisplay)1)
    return 0;
  const eom_egl_config *matched[EGL_CONFIG_COUNT];
  EGLint total = 0;
  for (EGLint k = 0; k < EGL_CONFIG_COUNT; k++) {
    if (!config_matches(&egl_configs[k], attrib))
      continue;
    EGLint pos = total++;
    matched[pos] = &egl_configs[k];
    while (pos > 0 && config_better(matched[pos], matched[pos - 1])) {
      const eom_egl_config *tmp = matched[pos];
      matched[pos] = matched[pos - 1];
      matched[pos - 1] = tmp;
      pos--;
    }
  }
  if (!configs) {
    /* Count-only query: report every match. */
    if (num)
      *num = total;
    return 1;
  }
  EGLint written = total < size ? total : size;
  for (EGLint k = 0; k < written; k++)
    configs[k] = (EGLConfig)(unsigned long)matched[k]->id;
  if (num)
    *num = written;
  return 1;
}
EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint size, EGLint *num) {
  return eglChooseConfig(dpy, 0, configs, size, num);
}
EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig cfg, EGLint attr, EGLint *value) {
  trace("eglGetConfigAttrib", (long)(attr), (long)(value ? *value : -1));
  const eom_egl_config *info = config_from_handle(cfg);
  if (dpy != (EGLDisplay)1 || !info || !value)
    return 0;
  switch (attr) {
  case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE:
    *value = 8; break;
  case EGL_BUFFER_SIZE: *value = 32; break;
  case EGL_DEPTH_SIZE: *value = 24; break;
  case EGL_STENCIL_SIZE: *value = 8; break;
  case EGL_SAMPLES: *value = info->samples; break;
  case EGL_SAMPLE_BUFFERS: *value = info->sample_buffers; break;
  case EGL_SURFACE_TYPE: *value = EGL_WINDOW_BIT | EGL_PBUFFER_BIT; break;
  case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
    /* The bridge context is desktop OpenGL 4.1 core; ES2 and ES3 calls are
     * served through the same entry points (the GLES shim translates
     * ES shaders). The 2x/4x configs are backed by a multisampled bridge
     * FBO resolved before presentation. */
    *value = EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT_KHR | EGL_OPENGL_BIT; break;
  case EGL_CONFIG_ID: *value = info->id; break;
  case EGL_NATIVE_VISUAL_ID: *value = native_visual_id(); break;
  case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE: *value = EGL_NONE; break;
  case EGL_LEVEL: *value = 0; break;
  case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: case EGL_MAX_PBUFFER_PIXMAP:
    *value = 4096; break;
  case EGL_NATIVE_RENDERABLE: *value = 1; break;
  case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA:
    *value = info->samples ? 0 : 1; break;
  case EGL_MIN_SWAP_INTERVAL: *value = 0; break;
  case EGL_MAX_SWAP_INTERVAL: *value = 1; break;
  default: *value = 0; break;
  }
  return 1;
}
EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativeWindowType win,
                                  const EGLint *attrib) {
  trace("eglCreateWindowSurface", (long)(win), (long)(0));
  (void)attrib;
  const eom_egl_config *info = config_from_handle(cfg);
  if (dpy != (EGLDisplay)1 || !info)
    return 0;
  if (wayland_mode) {
    wayland_window = (struct eom_wl_egl_window *)(unsigned long)win;
    window_surface = (EGLSurface)win;
    surface_config_set(window_surface, info);
    wl_window_size();
    wayland_last_w = wayland_last_h = 0;
    return window_surface;
  }
  window_surface = (EGLSurface)win;
  surface_config_set(window_surface, info);
  window_geometry(window_surface);
  trace("eglCreateWindowSurface-ok", (long)window_surface, (long)surface_width);
  return window_surface;
}
/* Core/EXT platform variants: apps that ask eglGetProcAddress for these (VLC)
 * would otherwise get NULL and never create a window surface. */
EGLSurface eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg, void *win,
                                             const EGLint *attrib);
EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *win,
                                         const EGLint *attrib);
EGLSurface eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg, void *win,
                                             const EGLint *attrib) {
  if (wayland_mode) {
    /* The Wayland platform entry point receives the wl_egl_window pointer;
     * some clients still pass a pointer to it, so accept both shapes. */
    struct eom_wl_egl_window *native = win;
    if (native && (native->version < 0 || native->version > 16))
      native = win ? *(struct eom_wl_egl_window **)win : 0;
    trace("eglCreatePlatformWindowSurfaceEXT", (long)native, (long)(win));
    return eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)(unsigned long)native,
                                  attrib);
  }
  /* For the X11 platform, the platform entry point takes a *pointer* to the
   * X11 Window (unlike eglCreateWindowSurface, which takes the XID itself). */
  EGLNativeWindowType xid = win ? *(EGLNativeWindowType *)win : 0;
  trace("eglCreatePlatformWindowSurfaceEXT", (long)xid, (long)(win));
  return eglCreateWindowSurface(dpy, cfg, xid, attrib);
}
EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *win,
                                         const EGLint *attrib) {
  return eglCreatePlatformWindowSurfaceEXT(dpy, cfg, win, attrib);
}
EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig cfg, const EGLint *attrib) {
  const eom_egl_config *info = config_from_handle(cfg);
  if (dpy != (EGLDisplay)1 || !info)
    return 0;
  for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2) {
    if (a[0] == EGL_WIDTH && a[1] > 0)
      surface_width = (unsigned)a[1];
    else if (a[0] == EGL_HEIGHT && a[1] > 0)
      surface_height = (unsigned)a[1];
  }
  EGLSurface surface = (EGLSurface)((1ul << 63) | (unsigned long)++pbuffer_count);
  surface_config_set(surface, info);
  return surface;
}
/* Pixmap surfaces are not backed by this shim (the GL bridge presents to an
 * X11 window); the entry point exists so ES2 apps relocate and can fall back. */
EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativePixmapType pixmap,
                                 const EGLint *attrib) {
  (void)dpy; (void)cfg; (void)pixmap; (void)attrib;
  return 0;
}
/* Client-buffer pbuffers (OpenVG/ES images) are not backed by this shim: the
 * GL bridge works on X11 windows. The entry point exists so EGL 1.2 clients
 * relocate and can fall back. */
EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype, void *buffer,
                                           EGLConfig cfg, const EGLint *attrib) {
  (void)buftype; (void)buffer; (void)attrib;
  if (dpy != (EGLDisplay)1 || !config_from_handle(cfg))
    return 0;
  return 0;
}
/* No native pixmap presentation: the surface is an X11 window. */
EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, EGLNativePixmapType target) {
  (void)dpy; (void)surface; (void)target;
  return 0;
}
static EGLint context_client_version = 2;
static uintptr_t next_context_handle = 1;
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig cfg, EGLContext share,
                            const EGLint *attrib) {
  trace("eglCreateContext", (long)(dpy), (long)(attrib ? attrib[1] : -1));
  if (dpy != (EGLDisplay)1 || !config_from_handle(cfg))
    return 0;
  if (getenv("ELFONMAC_DEBUG")) {
    fprintf(stderr, "[EGLCTX] attribs:");
    for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2)
      fprintf(stderr, " %#x=%d", a[0], a[1]);
    fprintf(stderr, "\n");
  }
  EGLint major = 2, minor = 0;
  for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2) {
    if (a[0] == EGL_CONTEXT_CLIENT_VERSION) {
      major = a[1];
      minor = 0;
    } else if (a[0] == EGL_CONTEXT_MINOR_VERSION_KHR) {
      minor = a[1];
    }
  }
  /* The host context is desktop GL 4.1 core: ES 3.x entry points and shaders
   * are translated onto it, but nothing newer than ES 3.0 is claimed. */
  if (major < 2)
    major = 2;
  if (major > 3)
    major = 3;
  if (major == 3 && minor > 0)
    minor = 0;
  context_client_version = major;
  /* Reserve the handle before asking the host: a failed create must not
   * retry the same handle forever (the GLX path may already own it). */
  EGLContext handle = (EGLContext)next_context_handle++;
  /* The host creates one CGL context per EGL handle, sharing objects with the
   * parent's context when a share handle is given (CGLCreateContext). */
  if (!gl_call(EGL_CREATE_CONTEXT, (u64)(uintptr_t)handle, (u64)(uintptr_t)share, 0, 0, 0, 0)) {
    trace("eglCreateContext-fail", (long)major, (long)minor);
    return 0;
  }
  trace("eglCreateContext-ok", (long)handle, (long)major);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[EGLCTX] -> handle=%lu share=%lu major=%d minor=%d client=%d\n",
            (unsigned long)handle, (unsigned long)(uintptr_t)share, (int)major, (int)minor,
            (int)context_client_version);
  return handle;
}
EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
  (void)dpy;
  if (!ctx)
    return 0;
  gl_call(EGL_DESTROY_CONTEXT, (u64)(uintptr_t)ctx, 0, 0, 0, 0, 0);
  if (ctx == current_context)
    current_context = 0;
  return 1;
}
EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
  (void)dpy;
  if (surf == window_surface)
    window_surface = 0;
  surface_config_forget(surf);
  return 1;
}
EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
  trace("eglMakeCurrent", (long)(draw), (long)(ctx));
  if (dpy != (EGLDisplay)1)
    return 0;
  current_display = dpy;
  current_draw = draw;
  current_read = read;
  current_context = ctx;
  if (ctx) {
    /* The host receives the drawable plus a flag saying whether it is an X11
     * window (0) or an offscreen buffer (1), and the sample count of the
     * surface's EGL config so it can size the bridge FBO accordingly. The
     * last two arguments carry the Wayland drawable size (ignored by X11).
     * EGL_KHR_surfaceless_context is advertised, so draw may be 0. */
    EGLint samples = 0;
    surface_config_get(draw, &samples, 0);
    if (wayland_mode && draw && draw == window_surface) {
      wl_window_size();
      gl_call(EGL_MAKECURRENT, 0, 1, (u64)samples,
              (u64)(unsigned long)ctx, (u64)surface_width, (u64)surface_height);
      wayland_last_w = (int)surface_width;
      wayland_last_h = (int)surface_height;
    } else {
      u64 w = draw ? surface_width : 640;
      u64 h = draw ? surface_height : 480;
      gl_call(EGL_MAKECURRENT, (u64)draw,
              (u64)(draw ? surface_is_pbuffer(draw) : 1), (u64)samples,
              (u64)(unsigned long)ctx, w, h);
    }
  }
  return 1;
}
EGLContext eglGetCurrentContext(void) { return current_context; }
EGLSurface eglGetCurrentSurface(EGLint readdraw) {
  return readdraw == 0x305A ? current_read : current_draw; /* EGL_READ */
}
EGLDisplay eglGetCurrentDisplay(void) { return current_display; }
EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
  (void)dpy;
  if (wayland_mode && surf == window_surface)
    return wl_present() ? 1 : 0;
  /* A pbuffer has no window to present to; swap is a no-op. */
  if (surf && surface_is_pbuffer(surf))
    return 1;
  return gl_call(EGL_SWAP, 0, 0, 0, 0, 0, 0) != 0;
}
EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
  (void)dpy;
  if (interval < 0)
    return 0;
  /* Forwarded to the active backend: GLX swap control when the native GLX
   * context is current, kCGLCPSwapInterval otherwise. */
  return gl_call(EGL_SWAP_INTERVAL, (u64)interval, 0, 0, 0, 0, 0) != 0;
}
EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint *value) {
  (void)dpy;
  if (!value)
    return 0;
  EGLint samples = 0, config_id = 0;
  surface_config_get(surf, &samples, &config_id);
  switch (attr) {
  case EGL_WIDTH:
    window_geometry(surf);
    *value = (EGLint)surface_width;
    break;
  case EGL_HEIGHT:
    window_geometry(surf);
    *value = (EGLint)surface_height;
    break;
  case EGL_CONFIG_ID:
    *value = config_id;
    break;
  case EGL_SAMPLES:
    *value = samples;
    break;
  case EGL_SAMPLE_BUFFERS:
    *value = samples > 0 ? 1 : 0;
    break;
  case EGL_SWAP_BEHAVIOR:
    /* The presented buffer is not preserved after a swap: the GLX window
     * back buffer is undefined and the CGL path redraws the FBO. */
    *value = EGL_BUFFER_DESTROYED;
    break;
  case EGL_BUFFER_AGE_KHR:
    *value = surface_is_pbuffer(surf) ? 0 : (EGLint)gl_call(EGL_BUFFER_AGE, 0, 0, 0, 0, 0, 0);
    break;
  default:
    *value = 0;
    break;
  }
  return 1;
}
EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint value) {
  (void)dpy;
  (void)surf;
  if (attr == EGL_SWAP_BEHAVIOR)
    return value == EGL_BUFFER_DESTROYED;
  return 1;
}
EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attr, EGLint *value) {
  (void)dpy; (void)ctx;
  if (!value)
    return 0;
  *value = attr == EGL_CONTEXT_CLIENT_VERSION ? context_client_version : 0;
  return 1;
}
/* Defined after eglGetProcAddress below. */
EGLint eglGetError(void);
EGLBoolean eglReleaseThread(void);
EGLBoolean eglWaitClient(void);
EGLBoolean eglWaitGL(void);
EGLBoolean eglWaitNative(EGLint engine);
EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buffer);
EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buffer);
EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                             void *buffer, const EGLint *attrib);
EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image);

/* Every entry point this shim exports, answered locally by
 * eglGetProcAddress (libplacebo/SDL fetch most EGL functions this way). */
#define EGL_PROC_FUNCS(X) \
  X(eglGetError) X(eglGetDisplay) X(eglGetPlatformDisplay) \
  X(eglGetPlatformDisplayEXT) X(eglInitialize) X(eglTerminate) \
  X(eglQueryString) X(eglBindAPI) X(eglQueryAPI) X(eglChooseConfig) \
  X(eglGetConfigs) X(eglGetConfigAttrib) X(eglCreateWindowSurface) \
  X(eglCreatePlatformWindowSurface) X(eglCreatePlatformWindowSurfaceEXT) \
  X(eglCreatePbufferSurface) X(eglCreatePixmapSurface) X(eglCreatePbufferFromClientBuffer) \
  X(eglCopyBuffers) X(eglCreateContext) X(eglMakeCurrent) \
  X(eglQueryContext) X(eglQuerySurface) X(eglSwapBuffers) X(eglSwapInterval) \
  X(eglDestroySurface) X(eglDestroyContext) X(eglReleaseThread) \
  X(eglWaitGL) X(eglWaitClient) X(eglWaitNative) X(eglGetCurrentContext) \
  X(eglGetCurrentDisplay) X(eglGetCurrentSurface) X(eglCreateImageKHR) \
  X(eglDestroyImageKHR) X(eglBindTexImage) X(eglReleaseTexImage) \
  X(eglSurfaceAttrib) X(eglGetProcAddress) X(eglQueryDevicesEXT) \
  X(eglQueryDeviceStringEXT)
void *eglGetProcAddress(const char *name) {
  trace_str("getProcAddress", name);
  if (!name)
    return 0;
  /* EGL's own entry points are answered locally. */
  if (name[0] == 'e' && name[1] == 'g' && name[2] == 'l') {
#define EGL_PROC_MATCH(fn) \
    if (name_eq(name, #fn)) \
      return (void *)fn;
    EGL_PROC_FUNCS(EGL_PROC_MATCH)
#undef EGL_PROC_MATCH
    return 0;
  }
  return gl_symbol(name);
}
EGLint eglGetError(void) { return EGL_SUCCESS; }
EGLBoolean eglReleaseThread(void) { return 1; }
EGLBoolean eglWaitClient(void) { return 1; }
EGLBoolean eglWaitGL(void) { return 1; }
EGLBoolean eglWaitNative(EGLint engine) { (void)engine; return 1; }
EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buffer) {
  (void)dpy; (void)surf; (void)buffer;
  return 0;
}
EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buffer) {
  (void)dpy; (void)surf; (void)buffer;
  return 0;
}
EGLImageKHR eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                              void *buffer, const EGLint *attrib) {
  (void)ctx;
  trace("createImageKHR", (long)dpy, (long)target);
  if (dpy != (EGLDisplay)1)
    return 0;
  if (target != 0x3270 /* EGL_LINUX_DMA_BUF_EXT */)
    return 0;
  EGLint width = 0, height = 0, fourcc = 0;
  EGLint plane_fd[4] = {-1, -1, -1, -1};
  EGLint plane_offset[4] = {0, 0, 0, 0};
  EGLint plane_pitch[4] = {0, 0, 0, 0};
  for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2) {
    if (a[0] == EGL_WIDTH) { width = a[1]; continue; }
    if (a[0] == EGL_HEIGHT) { height = a[1]; continue; }
    if (a[0] == 0x3271 /* EGL_LINUX_DRM_FOURCC_EXT */) { fourcc = a[1]; continue; }
    for (int p = 0; p < 4; p++) {
      EGLint base = p < 3 ? (0x3272 + p * 3) : 0x3440;
      if (a[0] == base) plane_fd[p] = a[1];
      else if (a[0] == base + 1) plane_offset[p] = a[1];
      else if (a[0] == base + 2) plane_pitch[p] = a[1];
    }
  }
  int plane = 0;
  for (int p = 3; p >= 0; p--)
    if ((int)plane_fd[p] >= 0 || plane_pitch[p]) { plane = p; break; }
  int fd = (int)plane_fd[plane] >= 0 ? (int)plane_fd[plane] : (int)(long)buffer;
  trace("dmabuf-plane", (long)plane, (long)fd);
  if (fd < 0)
    return 0;
  struct eom_drm_descriptor d = {0};
  long got = pread(fd, &d, sizeof(d), 0);
  trace("dmabuf-hdr", got, ((long)d.magic << 32) | (long)d.abi);
  trace("dmabuf-id", ((long)d.kind << 32) | (long)d.pid, (long)getpid());
  trace("dmabuf-geom", ((long)d.num_objects << 32) | (long)d.num_planes, (long)plane);
  if (got != (long)sizeof(d) || !eom_drm_descriptor_valid(&d) ||
      d.kind != EOM_DRM_KIND_SURFACE || d.pid != (uint32_t)getpid())
    return 0;
  /* Consumers such as mpv always fill the PLANE0_* attribute slots, even for
   * the chroma image. Match the requested offset/pitch against the exported
   * plane layout to recover the real plane index. */
  if (plane == 0) {
    for (unsigned p = 1; p < d.num_planes; p++)
      if ((EGLint)d.planes[p].offset == plane_offset[0] &&
          (!plane_pitch[0] || (EGLint)d.planes[p].pitch == plane_pitch[0])) {
        plane = (int)p;
        break;
      }
  }
  if (plane >= (int)d.num_planes)
    return 0;
  trace("dmabuf-plane2", (long)plane, (long)d.num_planes);
  if (!width) width = (EGLint)d.width;
  if (!height) height = (EGLint)d.height;
  if (!fourcc) fourcc = (EGLint)d.fourcc;
  struct eom_egl_image *image = calloc(1, sizeof(*image));
  if (!image)
    return 0;
  image->magic = EOM_EGL_IMAGE_MAGIC;
  image->abi = EOM_DRM_ABI;
  image->width = (unsigned)width;
  image->height = (unsigned)height;
  image->fourcc = (uint32_t)fourcc;
  image->plane = (unsigned)plane;
  image->num_planes = d.num_planes;
  image->flags = d.flags;
  image->token = d.objects[0];
  for (unsigned p = 0; p < d.num_planes && p < EOM_DRM_MAX_PLANES; p++) {
    image->planes[p].offset = d.planes[p].offset;
    image->planes[p].pitch = d.planes[p].pitch;
    image->planes[p].width = p ? (d.width + 1) / 2 : d.width;
    image->planes[p].height = p ? (d.height + 1) / 2 : d.height;
  }
  if (d.flags & EOM_DRM_FLAG_CPU_PIXELS) {
    /* Row bytes come from the plane pitch: NV12 and P010 share the two-plane
     * shape but P010 samples are 16-bit. */
    unsigned pitch = image->planes[plane].pitch ? image->planes[plane].pitch
                                                : image->planes[plane].width;
    unsigned size = pitch * image->planes[plane].height;
    void *pixels = malloc(size);
    if (!pixels) {
      free(image);
      return 0;
    }
    if (pread(fd, pixels, size, (long)sizeof(d) + d.planes[plane].offset) != (long)size) {
      free(pixels);
      free(image);
      return 0;
    }
    image->pixels = (uint64_t)(unsigned long)pixels;
  }
  trace("dmabuf-image", (long)(unsigned long)image, (long)plane);
  return (EGLImageKHR)image;
}
EGLBoolean eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR image) {
  (void)dpy;
  struct eom_egl_image *img = (struct eom_egl_image *)image;
  if (!img || img->magic != EOM_EGL_IMAGE_MAGIC)
    return 0;
  if (img->pixels)
    free((void *)(unsigned long)img->pixels);
  img->magic = 0;
  free(img);
  return 1;
}
