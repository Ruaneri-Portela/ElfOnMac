/*
 * src/lib/bind/egl_shim.c - EGL (libEGL.so.1) do ElfOnMac.
 *
 * O EGL e mapeado sobre o modulo OpenGL do host (contexto CGL + janela X11 do
 * convidado): eglMakeCurrent/eglSwapBuffers reutilizam as operacoes GL do
 * shim de libGL. Sem pbuffers, imagens ou configs reais: uma unica config
 * artificial basta para SDL/mpv/Irrlicht pedirem uma janela.
 */
#include "common.h"
#include "guest_drm.h"

#include <stdlib.h>
#include <unistd.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLint;
typedef unsigned int EGLenum;
typedef int EGLNativeDisplayType;
typedef unsigned long EGLNativeWindowType;
typedef unsigned long EGLNativePixmapType;
typedef void *EGLImageKHR;

#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_ATTRIBUTE 0x3004
#define EGL_BAD_PARAMETER 0x300C
#define EGL_NONE 0x3038
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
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
#define EGL_OPENGL_BIT 0x0008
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
#define EGL_CONFORMANT 0x3042
#define EGL_PBUFFER_BIT 0x0001

/* Must match include/opengl.h: EGL entry points use the core-profile path. */
enum { EGL_MAKECURRENT = 253, EGL_SWAP = 254 };
static s64 gl_call(u32 op, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
  return mod_sys6(0x1000 + op, (s64)a, (s64)b, (s64)c, (s64)d, (s64)e, (s64)f);
}

extern char *getenv(const char *);
extern long write(int, const void *, unsigned long);
static void trace(const char *fn, long a, long b) {
  /* GLPROCDBG as well: EOM_* is filtered from guest exec environments. */
  if (!getenv("EOM_EGL_TRACE") && !getenv("GLPROCDBG"))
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
  if (!getenv("EOM_EGL_TRACE") && !getenv("GLPROCDBG"))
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
/* Pbuffer surfaces are not X11 windows: the host must not treat their
 * sentinel handle as an XID. */
static EGLSurface pbuffer_surface;
static unsigned surface_width = 320, surface_height = 240;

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
  if (display)
    x11_display = (void *)(long)display;
  return (EGLDisplay)1;
}
EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native, const EGLint *attrib) {
  trace("getPlatformDisplay", (long)platform, (long)native);
  (void)platform; (void)attrib;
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
      return "EGL_EXT_platform_base EGL_EXT_platform_x11 EGL_KHR_platform_x11";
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
    return "EGL_KHR_create_context EGL_KHR_surfaceless_context "
           "EGL_EXT_platform_base EGL_EXT_platform_x11 "
           "EGL_KHR_image_base EGL_EXT_image_dma_buf_import";
  case EGL_CLIENT_APIS: return "OpenGL_ES OpenGL";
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
EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib, EGLConfig *configs,
                           EGLint size, EGLint *num) {
  trace("eglChooseConfig", (long)(dpy), (long)(num ? *num : -1));
  (void)attrib;
  if (dpy != (EGLDisplay)1)
    return 0;
  if (configs && size > 0)
    configs[0] = (EGLConfig)1;
  if (num)
    *num = 1;
  return 1;
}
EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint size, EGLint *num) {
  return eglChooseConfig(dpy, 0, configs, size, num);
}
EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig cfg, EGLint attr, EGLint *value) {
  trace("eglGetConfigAttrib", (long)(attr), (long)(value ? *value : -1));
  if (dpy != (EGLDisplay)1 || cfg != (EGLConfig)1 || !value)
    return 0;
  switch (attr) {
  case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE:
    *value = 8; break;
  case EGL_BUFFER_SIZE: *value = 32; break;
  case EGL_DEPTH_SIZE: *value = 24; break;
  case EGL_STENCIL_SIZE: *value = 8; break;
  case EGL_SAMPLES: case EGL_SAMPLE_BUFFERS: *value = 0; break;
  case EGL_SURFACE_TYPE: *value = EGL_WINDOW_BIT | EGL_PBUFFER_BIT; break;
  case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
    *value = EGL_OPENGL_ES2_BIT | EGL_OPENGL_BIT; break;
  case EGL_CONFIG_ID: *value = 1; break;
  case EGL_NATIVE_VISUAL_ID: *value = native_visual_id(); break;
  case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE: *value = EGL_NONE; break;
  case EGL_LEVEL: *value = 0; break;
  case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: case EGL_MAX_PBUFFER_PIXMAP:
    *value = 4096; break;
  case EGL_NATIVE_RENDERABLE: *value = 1; break;
  case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA: *value = 1; break;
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
  if (dpy != (EGLDisplay)1 || cfg != (EGLConfig)1)
    return 0;
  window_surface = (EGLSurface)win;
  return window_surface;
}
EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig cfg, const EGLint *attrib) {
  if (dpy != (EGLDisplay)1 || cfg != (EGLConfig)1)
    return 0;
  for (const EGLint *a = attrib; a && a[0] != EGL_NONE; a += 2) {
    if (a[0] == EGL_WIDTH && a[1] > 0)
      surface_width = (unsigned)a[1];
    else if (a[0] == EGL_HEIGHT && a[1] > 0)
      surface_height = (unsigned)a[1];
  }
  pbuffer_surface = (EGLSurface)1;
  return pbuffer_surface;
}
/* Pixmap surfaces are not backed by this shim (the GL bridge presents to an
 * X11 window); the entry point exists so ES2 apps relocate and can fall back. */
EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativePixmapType pixmap,
                                 const EGLint *attrib) {
  (void)dpy; (void)cfg; (void)pixmap; (void)attrib;
  return 0;
}
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig cfg, EGLContext share,
                            const EGLint *attrib) {
  trace("eglCreateContext", (long)(dpy), (long)(attrib ? attrib[1] : -1));
  (void)share; (void)attrib;
  return dpy == (EGLDisplay)1 && cfg == (EGLConfig)1 ? (EGLContext)1 : 0;
}
EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
  (void)dpy; (void)ctx;
  return 1;
}
EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
  (void)dpy;
  if (surf == window_surface)
    window_surface = 0;
  if (surf == pbuffer_surface)
    pbuffer_surface = 0;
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
  if (ctx && draw) {
    /* The host receives the drawable plus a flag saying whether it is an X11
     * window (0) or an offscreen pbuffer sentinel (1). */
    int offscreen = draw == pbuffer_surface && draw != window_surface;
    gl_call(EGL_MAKECURRENT, (u64)draw, (u64)offscreen, 0, 0, 0, 0);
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
  /* A pbuffer has no window to present to; swap is a no-op. */
  if (surf && surf == pbuffer_surface && surf != window_surface)
    return 1;
  return gl_call(EGL_SWAP, 0, 0, 0, 0, 0, 0) != 0;
}
EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
  (void)dpy; (void)interval;
  return 1;
}
EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint *value) {
  (void)dpy; (void)surf;
  if (!value)
    return 0;
  if (attr == EGL_WIDTH)
    *value = (EGLint)surface_width;
  else if (attr == EGL_HEIGHT)
    *value = (EGLint)surface_height;
  else
    *value = 0;
  return 1;
}
EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surf, EGLint attr, EGLint value) {
  (void)dpy; (void)surf; (void)attr; (void)value;
  return 1;
}
EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attr, EGLint *value) {
  (void)dpy; (void)ctx; (void)attr;
  if (value) *value = 0;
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
  X(eglCreatePbufferSurface) X(eglCreatePixmapSurface) X(eglCreateContext) X(eglMakeCurrent) \
  X(eglQueryContext) X(eglQuerySurface) X(eglSwapBuffers) X(eglSwapInterval) \
  X(eglDestroySurface) X(eglDestroyContext) X(eglReleaseThread) \
  X(eglWaitGL) X(eglWaitClient) X(eglWaitNative) X(eglGetCurrentContext) \
  X(eglGetCurrentDisplay) X(eglGetCurrentSurface) X(eglCreateImageKHR) \
  X(eglDestroyImageKHR) X(eglBindTexImage) X(eglReleaseTexImage) \
  X(eglSurfaceAttrib) X(eglGetProcAddress)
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
    unsigned size = image->planes[plane].width * image->planes[plane].height;
    if (plane)
      size *= 2; /* interleaved U/V bytes */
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
