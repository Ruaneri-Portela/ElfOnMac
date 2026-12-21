/*
 * opengl.c — modulo OpenGL do ElfOnMac.
 *
 * O binario Linux chama o shim GL (glshim.c), que empacota cada chamada
 * OpenGL num elf_gl_call_t e dispara a syscall ELF_GL_SYSCALL. Aqui as
 * calls are handled by the limited software renderer and presented via XPutImage.
 * This is not a complete GL implementation or a native CGL backend.
 */
#include "opengl.h"
#include "elfonmac.h"
#include "x11_window.h"
#include "x11_present.h"
#include "gpu_caps.h"
#include "glx_backend.h"
#include "opencl_memory.h"
#include "guest_paths.h"
#include "guest_drm.h"
#include "gpu_interop.h"
#include <IOSurface/IOSurface.h>
#include "video_bridge.h"
#include <CoreVideo/CoreVideo.h>
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* PBO/fence entry points may come from a legacy header set. */
#ifndef GL_PIXEL_PACK_BUFFER
#define GL_PIXEL_PACK_BUFFER 0x88EB
#endif
#ifndef GL_STREAM_READ
#define GL_STREAM_READ 0x88E1
#endif
#ifndef GL_READ_ONLY
#define GL_READ_ONLY 0x88B8
#endif
#ifndef GL_SYNC_GPU_COMMANDS_COMPLETE
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#endif
#ifndef GL_SYNC_FLUSH_COMMANDS_BIT
#define GL_SYNC_FLUSH_COMMANDS_BIT 0x00000001
#endif
#ifndef GL_ALREADY_SIGNALED
#define GL_ALREADY_SIGNALED 0x911A
#endif
#ifndef GL_CONDITION_SATISFIED
#define GL_CONDITION_SATISFIED 0x911C
#endif

/* Every GL entry point used below goes through a refreshable pointer so a
 * native GLX context can be served by the XQuartz libGL dispatch (which does
 * not share dispatch with OpenGL.framework). Generated from this file. */
#include "gl_dispatch_aliases.h"

/* rasterizador de software */
extern int glsw_init(int, int);
extern void glsw_matrix(int);
extern int glsw_alloclists(int);
extern void glsw_clear(void);
extern void glsw_viewport(int, int, int, int);
extern void glsw_identity(void);
extern void glsw_push(void);
extern void glsw_pop(void);
extern void glsw_rotate(int, double);
extern void glsw_translate(double, double, double);
extern void glsw_frustum(double, double, double, double, double, double);
extern void glsw_begin(int);
extern void glsw_end(void);
extern void glsw_vertex(double, double, double);
extern void glsw_color(double, double, double);
extern void glsw_material3(double, double, double);
extern void glsw_genlist(int);
extern void glsw_endlist(void);
extern void glsw_calllist(int);
extern void glsw_deletelist(int);
extern void glsw_force(int, double, double, double);
extern uint32_t *glsw_pixels(void);
extern int glsw_width(void);
extern int glsw_height(void);
static int sw_ready;

static CGLContextObj gl_ctx;
/* Set once a CGL context exists in this process: CGL/ObjC state is not
 * fork-safe, so guest execs switch to a real re-exec from then on. */
static int g_host_gl_used;
int eom_host_gl_active(void) { return g_host_gl_used; }
/* Hardware path: a CGL context renders into an FBO; the readback is
 * presented on the guest X11 window. Opt-in through EOM_GL_HARDWARE. */
static int hw_state; /* 0 untried, 1 ready, -1 unavailable */
/* EGL apps (mpv/libplacebo) need a core-profile context. */
static int g_core_mode;
static GLuint hw_fbo, hw_color, hw_depth;
/* Core profile requires a bound VAO for vertex-attribute calls. Apps like
 * SDL never create one, so the bridge binds a default VAO and maps the
 * app's "bind VAO 0" onto it. */
static GLuint core_vao;
/* Last client-array/projection state, for the one-shot geometry dump. */
static GLint g_vp_size, g_tc_size; static GLenum g_vp_type, g_tc_type;
static GLsizei g_vp_stride, g_tc_stride, g_c_stride; static const void *g_vp_ptr, *g_tc_ptr, *g_c_ptr; static GLint g_c_size; static GLenum g_c_type;
static double g_ortho[6]; static int g_viewport[4];
static int hw_w, hw_h;
static unsigned char hw_expected[3] = {255, 255, 255};
static int hw_expected_valid;
static int hw_lighting;
/* Visual chosen by the guest GLX shim, used only when the drawable is not yet
 * queryable on the host X connection. */
static unsigned long g_glx_visual_hint;
static Display *xdisplay;
static Window xwindow;
static int g_x11_quiet_error;
static int x11_quiet_error(Display *d, XErrorEvent *e) {
  (void)d;
  (void)e;
  g_x11_quiet_error = 1;
  return 0;
}
/* Query attributes of a guest-provided id. A non-XID (EGL pbuffer sentinel,
 * stale surface) would otherwise hit Xlib's default handler and exit. */
static Status x11_window_attributes_quiet(Display *dpy, Window window,
                                         XWindowAttributes *attr) {
  XErrorHandler old = XSetErrorHandler(x11_quiet_error);
  g_x11_quiet_error = 0;
  Status ok = XGetWindowAttributes(dpy, window, attr);
  XSync(dpy, False);
  XSetErrorHandler(old);
  return ok && !g_x11_quiet_error;
}
static int win_w = 640, win_h = 480;
/* 1 when xwindow was created by elf_x11_call (shim X11); 0 for a window
 * owned by the guest's real libX11, whose size must be queried. */
static int win_owned;
static GC xgc;
static int ready;
/* Geometria da ultima janela consultada; invalidada por ConfigureNotify e
 * revalidada a cada poucas consultas: apps com a libX11 real consomem os
 * eventos fora da ponte, entao um cache sem prazo nunca veria o resize. */
static uint64_t bounds_window;
static uint32_t bounds_width, bounds_height;
static int bounds_valid;
static unsigned bounds_hits;
#define BOUNDS_CACHE_HITS 4

/* Connection opened by the loader before the guest VFS is active. */
static Display *host_display;
void eom_gl_set_host_display(void *display) { host_display = (Display *)display; }

/* Resolves a GL entry point from the active backend. While a native GLX
 * context is current the XQuartz libGL owns dispatch; otherwise the process
 * default (OpenGL.framework) is used. */
static void *eom_gl_symbol(const char *name) {
  if (eom_glx_is_current()) {
    void *fn = eom_glx_resolve(name);
    if (fn)
      return fn;
  }
  return dlsym(RTLD_DEFAULT, name);
}

static void gl_dispatch_aliases_refresh(void) {
#define EOM_LOAD(name) eom_##name = (__typeof__(&name))eom_gl_symbol(#name);
  EOM_GL_ALIASES(EOM_LOAD)
#undef EOM_LOAD
}

/* EOM_PRESENT=auto|shm|xputimage e EOM_PRESENT_BUFFERS=N (2..3). */
static void present_config_from_env(void) {
  const char *m = getenv("EOM_PRESENT");
  int mode = EOM_PRESENT_AUTO;
  if (m && *m) {
    if (!strcmp(m, "shm"))
      mode = EOM_PRESENT_SHM;
    else if (!strcmp(m, "xputimage"))
      mode = EOM_PRESENT_XPUTIMAGE;
    else if (!strcmp(m, "auto"))
      mode = EOM_PRESENT_AUTO;
    else
      fprintf(stderr, "[X11-PRESENT] EOM_PRESENT desconhecido: %s (usando auto)\n", m);
  }
  const char *b = getenv("EOM_PRESENT_BUFFERS");
  eom_x11_present_configure(mode, b ? atoi(b) : 2);
}

void elf_gl_init(void) {
  if (ready)
    return;
  ready = 1;
  eom_gpu_caps_init();
  present_config_from_env();
  if (host_display) {
    xdisplay = host_display;
    eom_gpu_caps_note_x11(1);
    gl_dispatch_aliases_refresh();
    eom_gpu_caps_report("init");
    return;
  }
  /* Xlib connects to a Unix socket in the kernel namespace, which does not
   * go through the guest VFS path translation. In an exec'd child prefer
   * the saved host socket/authority paths; the guest paths stay valid for
   * the guest's own libX11. */
  const char *display = getenv("DISPLAY");
  char *saved_auth = NULL;
  if (getenv("EOM_X11")) {
    const char *host_socket = getenv("EOM_X11_HOST_SOCKET");
    const char *forwarded = eom_x11_socket();
    if (host_socket && *host_socket)
      display = host_socket;
    else if (forwarded && *forwarded)
      display = forwarded;
    const char *host_auth = getenv("EOM_X11_HOST_AUTHORITY");
    const char *auth = getenv("XAUTHORITY");
    if (host_auth && *host_auth && auth)
      saved_auth = strdup(auth);
    if (host_auth && *host_auth && saved_auth)
      setenv("XAUTHORITY", host_auth, 1);
  }
  xdisplay = XOpenDisplay(display);
  if (saved_auth) {
    setenv("XAUTHORITY", saved_auth, 1);
    free(saved_auth);
  }
  if (!xdisplay)
    fprintf(stderr, "[GL] XOpenDisplay falhou (tried=%s DISPLAY=%s XAUTHORITY=%s): %s\n",
            display ? display : "(null)",
            getenv("DISPLAY") ? getenv("DISPLAY") : "(null)",
            getenv("XAUTHORITY") ? getenv("XAUTHORITY") : "(null)", strerror(errno));
  eom_gpu_caps_note_x11(xdisplay != NULL);
  gl_dispatch_aliases_refresh();
  eom_gpu_caps_report("init");
}

static void readback_and_put(void) {
  if (!xdisplay || !xwindow || !gl_ctx)
    return;
  if (getenv("ELFONMAC_GLTEST")) {
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glFinish();
  fprintf(stderr, "[GL] glError=%d\n", glGetError());
  unsigned char *pixels = malloc((size_t)win_w * win_h * 4);
  if (!pixels)
    return;
  glReadPixels(0, 0, win_w, win_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

  uint32_t *px = malloc((size_t)win_w * win_h * 4);
  if (!px) {
    free(pixels);
    return;
  }
  for (int y = 0; y < win_h; y++) {
    const unsigned char *src = pixels + (size_t)(win_h - 1 - y) * win_w * 4;
    uint32_t *dst = px + (size_t)y * win_w;
    for (int x = 0; x < win_w; x++) {
      unsigned char r = src[x * 4], g = src[x * 4 + 1], b = src[x * 4 + 2];
      dst[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    }
  }
  XImage *img = XCreateImage(xdisplay, DefaultVisual(xdisplay, 0), 24, ZPixmap, 0, (char *)px,
                             win_w, win_h, 32, win_w * 4);
  if (img) {
    if (!xgc)
      xgc = XCreateGC(xdisplay, xwindow, 0, NULL);
    XPutImage(xdisplay, xwindow, xgc, img, 0, 0, 0, 0, win_w, win_h);
    XFlush(xdisplay);
    img->data = NULL;
    XDestroyImage(img);
  }
  free(px);
  free(pixels);
}

static void set_window(Window window) {
  if (window != xwindow && xgc && xdisplay) {
    XFreeGC(xdisplay,xgc);
    xgc=0;
  }
  if (window != xwindow)
    bounds_valid = 0;
  xwindow=window;
}
static int present(void) {
  if(!xdisplay || !xwindow || !glsw_pixels())return 0;
  XWindowAttributes attr;
  if(!x11_window_attributes_quiet(xdisplay,xwindow,&attr))return 0;
  int w=glsw_width(), h=glsw_height();
  if(w>attr.width)w=attr.width;
  if(h>attr.height)h=attr.height;
  if(w<=0 || h<=0 || !attr.visual ||
     (attr.visual->class!=TrueColor && attr.visual->class!=DirectColor))return 0;
  return eom_x11_present_window_fmt(
      xdisplay, xwindow, (const uint8_t *)glsw_pixels(), (uint32_t)w, (uint32_t)h,
      (uint32_t)glsw_width() * 4, EOM_X11_FMT_ARGB32);
}

static int hw_enabled(void) { return getenv("EOM_GL_HARDWARE") != NULL; }

/* Native GLX is opt-in: EOM_PRESENT=glx, EOM_GLX_NATIVE=1, or an already
 * current GLX context. It is not implied by --gpu/hardware mode: measured
 * presentation into guest windows is intermittent (see docs/GPU_INTEROP.md),
 * so the CGL FBO + X11 presenter stays the default. EOM_GLX_NATIVE=0
 * disables it. */
static int glx_wanted(void) {
  const char *v = getenv("EOM_GLX_NATIVE");
  if (v && (!strcmp(v, "0") || !strcmp(v, "off")))
    return 0;
  const char *present = getenv("EOM_PRESENT");
  return (v && strcmp(v, "0")) || (present && !strcmp(present, "glx")) ||
         eom_glx_is_current();
}

/* Makes the XQuartz GLX context for the current window current. On success
 * every GL entry point is refreshed from the GLX dispatch and the bridge FBO
 * is retired (the drawable is the X11 window itself). */
static int native_make_current(int core) {
  if (!glx_wanted() || !xdisplay || !xwindow)
    return 0;
  /* The guest visual is only a hint for the case where the guest's own Xlib
   * connection has not flushed the window creation yet. */
  if (!eom_glx_make_current_visual(xdisplay, xwindow, core, g_glx_visual_hint)) {
    static int reported;
    if (!reported && (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))) {
      reported = 1;
      fprintf(stderr, "[EOM-GLX] native unavailable: %s (using CGL FBO path)\n",
              eom_glx_last_error());
    }
    return 0;
  }
  gl_dispatch_aliases_refresh();
  hw_state = 1;
  g_core_mode = core ? 1 : 0;
  hw_fbo = hw_color = hw_depth = 0;
  hw_w = win_w > 0 ? win_w : 640;
  hw_h = win_h > 0 ? win_h : 480;
  eom_gpu_caps_report("glx");
  return 1;
}

/* Creates the CGL context once and an RGBA8 FBO of the requested size. */
static int hw_init(int width, int height) {
  /* The native GLX drawable is the window: there is no bridge FBO to size,
   * and CGLSetCurrentContext would switch away from the GLX context. */
  if (eom_glx_is_current()) {
    if (width > 0 && height > 0) {
      hw_w = width;
      hw_h = height;
    }
    return 1;
  }
  if (g_core_mode)
    return 0; /* a core context is current: fixed-function setup is invalid */
  if (hw_state < 0 || width <= 0 || height <= 0 || width > 4096 || height > 4096)
    return 0;
  if (hw_state == 1 && hw_w == width && hw_h == height) {
    /* A core attempt may have left its context current: re-select ours. */
    if (gl_ctx)
      CGLSetCurrentContext(gl_ctx);
    return 1;
  }
  if (!gl_ctx) {
    CGLPixelFormatAttribute attrs[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
                                       kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
                                       kCGLPFADepthSize, (CGLPixelFormatAttribute)24,
                                       (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj pixel_format = NULL;
    GLint matching = 0;
    if (CGLChoosePixelFormat(attrs, &pixel_format, &matching) != kCGLNoError || !pixel_format) {
      fprintf(stderr, "[GL-HW] CGLChoosePixelFormat failed\n");
      hw_state = -1;
      return 0;
    }
    CGLError error = CGLCreateContext(pixel_format, NULL, &gl_ctx);
    CGLDestroyPixelFormat(pixel_format);
    if (error != kCGLNoError || !gl_ctx) {
      fprintf(stderr, "[GL-HW] CGLCreateContext failed: %s\n", CGLErrorString(error));
      gl_ctx = NULL;
      hw_state = -1;
      return 0;
    }
    g_host_gl_used = 1;
  }
  CGLSetCurrentContext(gl_ctx);
  if (hw_fbo) {
    glDeleteFramebuffersEXT(1, &hw_fbo);
    glDeleteTextures(1, &hw_color);
    glDeleteRenderbuffersEXT(1, &hw_depth);
    hw_fbo = hw_color = hw_depth = 0;
  }
  glGenFramebuffersEXT(1, &hw_fbo);
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, hw_fbo);
  glGenTextures(1, &hw_color);
  glBindTexture(GL_TEXTURE_2D, hw_color);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, hw_color,
                            0);
  /* Depth renderbuffer: without it GL_DEPTH_TEST silently always passes
   * and 3D scenes (glxgears) draw in submission order. */
  glGenRenderbuffersEXT(1, &hw_depth);
  glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, hw_depth);
  glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, width, height);
  glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT,
                              hw_depth);
  if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) {
    fprintf(stderr, "[GL-HW] incomplete FBO\n");
    hw_state = -1;
    return 0;
  }
  if (getenv("ELFONMAC_DEBUG")) {
    GLint depth_bits = 0;
    glGetIntegerv(GL_DEPTH_BITS, &depth_bits);
    fprintf(stderr, "[GL-HW] fbo=%u depth=%u depth_bits=%d err=%d\n", hw_fbo, hw_depth,
            (int)depth_bits, (int)glGetError());
  }
  glViewport(0, 0, width, height);
  hw_w = width;
  hw_h = height;
  hw_state = 1;
  return 1;
}

static void *resolve_gl_proc(const char *name);
int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height);

/* Reads the CGL framebuffer, checks the center pixel against the last guest
 * color, then presents the image to the X11 window (XPutImage/XGetImage). */
/* Debug: EOM_GL_DUMP=<file.ppm> writes every 120th presented frame so a
 * benchmark run can be inspected without an X11 screenshot tool. */
static void hw_dump_frame(const unsigned char *rgba, int w, int h, int bottom_up) {
  const char *path = getenv("EOM_GL_DUMP");
  static int frame;
  int every = 120;
  const char *ev = getenv("EOM_GL_DUMP_EVERY");
  if (ev && atoi(ev) > 0)
    every = atoi(ev);
  if (!path || !*path || (frame++ % every))
    return;
  char name[1024];
  if (strstr(path, "%"))
    snprintf(name, sizeof(name), path, frame / every);
  else
    snprintf(name, sizeof(name), "%s", path);
  FILE *f = fopen(name, "wb");
  if (!f)
    return;
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (int y = 0; y < h; y++) {
    int sy = bottom_up ? h - 1 - y : y;
    for (int x = 0; x < w; x++)
      fwrite(rgba + ((size_t)sy * w + x) * 4, 1, 3, f);
  }
  fclose(f);
}

/* ---- asynchronous presentation readback ------------------------------
 * The present readback goes through a two-slot PBO ring instead of a
 * blocking glFinish + glReadPixels into client memory. Each slot owns a
 * fence (GLsync in core profiles, GL_APPLE_fence in the legacy context).
 * A frame is mapped only after its fence signals; when the GPU is already
 * done it is presented immediately, otherwise it is presented on the next
 * swap while the GPU works on the new one. EOM_PBO=0 disables the ring;
 * EOM_PBO_WAIT_MS bounds how long a swap waits for an older frame. */
#define HW_PBO_SLOTS 2

typedef struct {
  GLuint buffer;
  void *fence;        /* GLsync */
  GLuint apple_fence; /* GL_APPLE_fence */
  int pending;
  int width, height;
} hw_pbo_slot;

static struct {
  int probed, ready;
  void (*gen)(GLsizei, GLuint *);
  void (*bind)(GLenum, GLuint);
  void (*data)(GLenum, GLsizeiptr, const void *, GLenum);
  void *(*map)(GLenum, GLenum);
  GLboolean (*unmap)(GLenum);
  void (*del)(GLsizei, const GLuint *);
  void *(*fence_sync)(GLenum, GLbitfield);
  GLenum (*client_wait)(void *, GLbitfield, uint64_t);
  void (*delete_sync)(void *);
  void (*flush)(void);
  void (*set_fence)(GLenum);
  GLboolean (*test_fence)(GLenum);
  void (*finish_fence)(GLenum);
  void (*gen_fences)(GLsizei, GLuint *);
  void (*delete_fences)(GLsizei, const GLuint *);
} g_pbo;

static hw_pbo_slot g_pbo_slots[HW_PBO_SLOTS];
static int g_pbo_w, g_pbo_h, g_pbo_next, g_pbo_pending = -1;

static int pbo_probe(void) {
  if (g_pbo.probed)
    return g_pbo.ready;
  g_pbo.probed = 1;
  const char *ev = getenv("EOM_PBO");
  if (ev && !atoi(ev))
    return 0;
  g_pbo.gen = (void (*)(GLsizei, GLuint *))resolve_gl_proc("glGenBuffers");
  g_pbo.bind = (void (*)(GLenum, GLuint))resolve_gl_proc("glBindBuffer");
  g_pbo.data =
      (void (*)(GLenum, GLsizeiptr, const void *, GLenum))resolve_gl_proc("glBufferData");
  g_pbo.map = (void *(*)(GLenum, GLenum))resolve_gl_proc("glMapBuffer");
  g_pbo.unmap = (GLboolean (*)(GLenum))resolve_gl_proc("glUnmapBuffer");
  g_pbo.del = (void (*)(GLsizei, const GLuint *))resolve_gl_proc("glDeleteBuffers");
  g_pbo.fence_sync = (void *(*)(GLenum, GLbitfield))resolve_gl_proc("glFenceSync");
  g_pbo.client_wait =
      (GLenum (*)(void *, GLbitfield, uint64_t))resolve_gl_proc("glClientWaitSync");
  g_pbo.delete_sync = (void (*)(void *))resolve_gl_proc("glDeleteSync");
  g_pbo.flush = (void (*)(void))resolve_gl_proc("glFlush");
  if (!g_pbo.gen || !g_pbo.bind || !g_pbo.data || !g_pbo.map || !g_pbo.unmap ||
      !g_pbo.del)
    return 0;
  if (g_core_mode) {
    if (!g_pbo.fence_sync || !g_pbo.client_wait || !g_pbo.delete_sync)
      return 0;
  } else {
    g_pbo.set_fence = (void (*)(GLenum))resolve_gl_proc("glSetFenceAPPLE");
    g_pbo.test_fence = (GLboolean (*)(GLenum))resolve_gl_proc("glTestFenceAPPLE");
    g_pbo.finish_fence = (void (*)(GLenum))resolve_gl_proc("glFinishFenceAPPLE");
    g_pbo.gen_fences = (void (*)(GLsizei, GLuint *))resolve_gl_proc("glGenFencesAPPLE");
    g_pbo.delete_fences =
        (void (*)(GLsizei, const GLuint *))resolve_gl_proc("glDeleteFencesAPPLE");
    if (!g_pbo.set_fence || !g_pbo.test_fence || !g_pbo.finish_fence)
      return 0;
  }
  g_pbo.ready = 1;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[GL-PBO] enabled fence=%s\n",
            g_pbo.fence_sync ? "glFenceSync" : "APPLE");
  return 1;
}

/* -1 when unknown, otherwise the configured bound in milliseconds. */
static int pbo_wait_ms(void) {
  const char *v = getenv("EOM_PBO_WAIT_MS");
  int ms = v ? atoi(v) : 5;
  return ms < 0 ? 0 : ms;
}

static int pbo_fence_ready(hw_pbo_slot *s, int wait_ms) {
  if (s->fence) {
    uint64_t ns = (uint64_t)wait_ms * 1000000ull;
    GLenum r = g_pbo.client_wait(s->fence, wait_ms ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, ns);
    return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
  }
  if (s->apple_fence) {
    for (int i = 0; i < wait_ms; i++) {
      if (g_pbo.test_fence(s->apple_fence))
        return 1;
      usleep(1000);
    }
    if (g_pbo.test_fence(s->apple_fence))
      return 1;
    if (!wait_ms)
      return 0;
    g_pbo.finish_fence(s->apple_fence); /* no timeout API: block once */
    return 1;
  }
  return 1;
}

static void pbo_ring_release(void) {
  if (!g_pbo.ready)
    return;
  for (int i = 0; i < HW_PBO_SLOTS; i++) {
    hw_pbo_slot *s = &g_pbo_slots[i];
    if (s->fence) {
      g_pbo.delete_sync(s->fence);
      s->fence = NULL;
    }
    if (s->apple_fence) {
      g_pbo.delete_fences(1, &s->apple_fence);
      s->apple_fence = 0;
    }
    if (s->buffer) {
      g_pbo.del(1, &s->buffer);
      s->buffer = 0;
    }
    s->pending = 0;
  }
  g_pbo_w = g_pbo_h = 0;
  g_pbo_next = 0;
  g_pbo_pending = -1;
}

static int pbo_ring_ensure(int w, int h) {
  if (g_pbo_w == w && g_pbo_h == h)
    return 1;
  pbo_ring_release();
  size_t size = (size_t)w * h * 4;
  if (!size || size > ((size_t)1 << 31))
    return 0;
  for (int i = 0; i < HW_PBO_SLOTS; i++) {
    hw_pbo_slot *s = &g_pbo_slots[i];
    g_pbo.gen(1, &s->buffer);
    if (!s->buffer) {
      pbo_ring_release();
      return 0;
    }
    g_pbo.bind(GL_PIXEL_PACK_BUFFER, s->buffer);
    g_pbo.data(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)size, NULL, GL_STREAM_READ);
  }
  g_pbo.bind(GL_PIXEL_PACK_BUFFER, 0);
  g_pbo_w = w;
  g_pbo_h = h;
  return 1;
}

/* Checks the center pixel against the guest's expected color. */
static int hw_color_check(const unsigned char *rgba, int pw, int ph) {
  const unsigned char *center = rgba + ((size_t)(ph / 2) * pw + pw / 2) * 4;
  int lit = hw_lighting;
  int color_ok = 1;
  if (lit)
    color_ok = center[0] || center[1] || center[2];
  else if (hw_expected_valid)
    for (int k = 0; k < 3; k++) {
      int delta = (int)center[k] - (int)hw_expected[k];
      if (delta < -3 || delta > 3)
        color_ok = 0;
    }
  if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GL_CALLS"))
    fprintf(stderr, "[GL-HW] %s CGL center=(%u,%u,%u) expected=(%u,%u,%u) color=%s\n",
            lit ? "lit" : "solid", center[0], center[1], center[2], hw_expected[0],
            hw_expected[1], hw_expected[2], color_ok ? "PASS" : "FAIL");
  return color_ok;
}

/* Maps a completed slot and presents it. Returns 1 when presented, 0 when
 * the fence is not ready (wait_ms == 0) or the present failed. */
static int pbo_slot_present(hw_pbo_slot *s, int wait_ms) {
  if (!s->pending)
    return 0;
  if (!pbo_fence_ready(s, wait_ms))
    return 0;
  g_pbo.bind(GL_PIXEL_PACK_BUFFER, s->buffer);
  const unsigned char *p = g_pbo.map(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
  int present_ok = 0;
  if (p) {
    hw_color_check(p, s->width, s->height);
    hw_dump_frame(p, s->width, s->height, 1);
    present_ok = eom_x11_present_window_fmt(
        xdisplay, (Window)xwindow, p, (uint32_t)s->width, (uint32_t)s->height,
        (uint32_t)s->width * 4, EOM_X11_FMT_RGBA_BOTTOMUP);
    g_pbo.unmap(GL_PIXEL_PACK_BUFFER);
  }
  g_pbo.bind(GL_PIXEL_PACK_BUFFER, 0);
  if (s->fence) {
    g_pbo.delete_sync(s->fence);
    s->fence = NULL;
  }
  if (s->apple_fence) {
    g_pbo.delete_fences(1, &s->apple_fence);
    s->apple_fence = 0;
  }
  s->pending = 0;
  return present_ok;
}

static int64_t hw_present(void) {
  if (hw_state != 1 || !xdisplay || !xwindow) {
    if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GL_CALLS"))
      fprintf(stderr, "[GL-HW] present skipped state=%d xdisplay=%p xwindow=%#lx\n",
              hw_state, (void *)xdisplay, (unsigned long)xwindow);
    return 0;
  }
  /* The X11 window can shrink after the FBO was sized (ffplay/SDL makes the
   * context at 640x480, then resizes the video window). Read back only the
   * region that still fits, or the present is rejected and the window keeps
   * its background. The app renders from the lower-left origin, so the
   * overlapping region is (0,0)-(w,h) in GL coordinates. */
  if (getenv("ELFONMAC_DEBUG")) {
    GLint fb = 0, vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    glGetIntegerv(GL_VIEWPORT, vp);
    fprintf(stderr,
            "[GL-PRESENT] bound=%d hw_fbo=%u hw=%dx%d vp=%d,%d %dx%d err=%d\n",
            (int)fb, (unsigned)hw_fbo, hw_w, hw_h, (int)vp[0], (int)vp[1],
            (int)vp[2], (int)vp[3], (int)glGetError());
  }
  int pw = hw_w, ph = hw_h;
  uint32_t win_w = 0, win_h = 0;
  if (xwindow && eom_x11_window_bounds((uint64_t)xwindow, &win_w, &win_h)) {
    if ((int)win_w > 0 && (int)win_w < pw)
      pw = (int)win_w;
    if ((int)win_h > 0 && (int)win_h < ph)
      ph = (int)win_h;
  }
  if (pw <= 0 || ph <= 0)
    return 0;
  /* Apps may have left their own framebuffer bound: present the bridge FBO. */
  if (hw_fbo && g_core_mode) {
    void (*bind_fb)(GLenum, GLuint) =
        (void (*)(GLenum, GLuint))resolve_gl_proc("glBindFramebuffer");
    if (bind_fb)
      bind_fb(GL_FRAMEBUFFER, hw_fbo);
  } else if (hw_fbo) {
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, hw_fbo);
  }
  glPixelStorei(GL_PACK_ALIGNMENT, 1);

  if (pbo_probe() && pbo_ring_ensure(pw, ph)) {
    /* An older frame still in flight: give it the bounded wait, then block
     * once (same worst case as the old glFinish) instead of dropping it. */
    if (g_pbo_pending >= 0) {
      hw_pbo_slot *old = &g_pbo_slots[g_pbo_pending];
      if (!pbo_slot_present(old, pbo_wait_ms()))
        pbo_slot_present(old, 1000);
      g_pbo_pending = -1;
    }
    int cur = g_pbo_next;
    hw_pbo_slot *s = &g_pbo_slots[cur];
    if (s->pending)
      pbo_slot_present(s, 1000);
    g_pbo.bind(GL_PIXEL_PACK_BUFFER, s->buffer);
    glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (g_pbo.fence_sync) {
      s->fence = g_pbo.fence_sync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    } else if (g_pbo.set_fence) {
      if (!s->apple_fence)
        g_pbo.gen_fences(1, &s->apple_fence);
      g_pbo.set_fence(s->apple_fence);
    }
    if (g_pbo.flush)
      g_pbo.flush();
    s->pending = 1;
    s->width = pw;
    s->height = ph;
    g_pbo.bind(GL_PIXEL_PACK_BUFFER, 0);
    g_pbo_next ^= 1;
    /* Fast case: the GPU already finished, present without added latency. */
    if (pbo_fence_ready(s, 0) && pbo_slot_present(s, 0)) {
      g_pbo_pending = -1;
      return 1;
    }
    g_pbo_pending = cur;
    return 1;
  }

  /* Compatibility path (no PBO/fence support): one blocking readback. */
  unsigned char *rgba = malloc((size_t)pw * ph * 4);
  if (!rgba)
    return 0;
  glFinish();
  glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  int color_ok = hw_color_check(rgba, pw, ph);
  hw_dump_frame(rgba, pw, ph, 1);
  int present_ok = eom_x11_present_window_fmt(
      xdisplay, (Window)xwindow, rgba, (uint32_t)pw, (uint32_t)ph, (uint32_t)pw * 4,
      EOM_X11_FMT_RGBA_BOTTOMUP);
  free(rgba);
  return color_ok && present_ok;
}

/* ---- generic GL forwarding ------------------------------------------
 * The guest shim hands over a saved register block (x0-x7, d0-d7, lr,
 * name) for any entry point it does not implement itself. Resolve the name
 * in the host's OpenGL.framework and call it with the same registers. */
typedef struct { char name[64]; void *fn; } gl_proc_cache_t;
static gl_proc_cache_t g_gl_proc_cache[512];
static int g_gl_proc_cached;

static void *resolve_gl_proc(const char *name) {
  for (int i = 0; i < g_gl_proc_cached; i++)
    if (!strcmp(g_gl_proc_cache[i].name, name))
      return g_gl_proc_cache[i].fn;
  /* The ARB shader-object API and the core API have distinct object
   * namespaces in Apple's GL: always use the core entry point when both
   * exist, or an object created with one is invalid for the other. */
  static const struct { const char *from, *to; } arb_core[] = {
      {"glCreateShaderObjectARB", "glCreateShader"},
      {"glCreateProgramObjectARB", "glCreateProgram"},
      {"glAttachObjectARB", "glAttachShader"},
      {"glDetachObjectARB", "glDetachShader"},
      {"glUseProgramObjectARB", "glUseProgram"},
      {"glLinkProgramARB", "glLinkProgram"},
      {"glValidateProgramARB", "glValidateProgram"},
      {"glShaderSourceARB", "glShaderSource"},
      {"glCompileShaderARB", "glCompileShader"},
  };
  const char *lookup = name;
  for (size_t k = 0; k < sizeof(arb_core) / sizeof(arb_core[0]); k++)
    if (!strcmp(name, arb_core[k].from)) {
      lookup = arb_core[k].to;
      break;
    }
  /* A native GLX context is dispatched by the XQuartz libGL: resolving from
   * the framework there would operate on a different context. */
  void *fn = eom_glx_is_current() ? eom_glx_resolve(lookup) : NULL;
  if (!fn)
    fn = dlsym(RTLD_DEFAULT, lookup);
  if (!fn && lookup != name)
    fn = eom_glx_is_current() ? eom_glx_resolve(name) : dlsym(RTLD_DEFAULT, name);
  if (g_gl_proc_cached < (int)(sizeof(g_gl_proc_cache) / sizeof(g_gl_proc_cache[0]))) {
    snprintf(g_gl_proc_cache[g_gl_proc_cached].name,
             sizeof(g_gl_proc_cache[0].name), "%s", name);
    g_gl_proc_cache[g_gl_proc_cached].fn = fn;
    g_gl_proc_cached++;
  }
  return fn;
}

/* Load the argument registers and stack args from blk, call fn, store the
 * return registers back into blk[0]/blk[8]. */
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
#if defined(__aarch64__) || defined(__arm64__)
__attribute__((naked)) static void eom_gl_invoke(void *fn, uint64_t *blk) {
  __asm__ volatile(
      /* 64 bytes of stack arguments + room for the saved block/lr. */
      "sub sp, sp, #96\n"
      "ldp x8, x9, [x1, #144]\n"
      "stp x8, x9, [sp, #0]\n"
      "ldp x8, x9, [x1, #160]\n"
      "stp x8, x9, [sp, #16]\n"
      "ldp x8, x9, [x1, #176]\n"
      "stp x8, x9, [sp, #32]\n"
      "ldp x8, x9, [x1, #192]\n"
      "stp x8, x9, [sp, #48]\n"
      "stp x1, x30, [sp, #64]\n"
      "mov x9, x0\n"
      "ldp d6, d7, [x1, #112]\n"
      "ldp d4, d5, [x1, #96]\n"
      "ldp d2, d3, [x1, #80]\n"
      "ldp d0, d1, [x1, #64]\n"
      "ldp x6, x7, [x1, #48]\n"
      "ldp x4, x5, [x1, #32]\n"
      "ldp x2, x3, [x1, #16]\n"
      "ldp x0, x1, [x1, #0]\n"
      "blr x9\n"
      "ldr x9, [sp, #64]\n"
      "str x0, [x9, #0]\n"
      "str d0, [x9, #64]\n"
      "ldr x30, [sp, #72]\n"
      "add sp, sp, #96\n"
      "ret\n");
}
#elif defined(__x86_64__)
__attribute__((naked)) static void eom_gl_invoke(void *fn, uint64_t *blk) {
  __asm__ volatile(
      "push %rbx\n"
      "sub $64, %rsp\n"
      "mov %rsi, %rbx\n"
      /* Stack arguments (arg 7+) for the callee. */
      "mov 144(%rbx), %rax\n"
      "mov %rax, 0(%rsp)\n"
      "mov 152(%rbx), %rax\n"
      "mov %rax, 8(%rsp)\n"
      "mov 160(%rbx), %rax\n"
      "mov %rax, 16(%rsp)\n"
      "mov 168(%rbx), %rax\n"
      "mov %rax, 24(%rsp)\n"
      "mov 176(%rbx), %rax\n"
      "mov %rax, 32(%rsp)\n"
      "mov 184(%rbx), %rax\n"
      "mov %rax, 40(%rsp)\n"
      "mov 192(%rbx), %rax\n"
      "mov %rax, 48(%rsp)\n"
      "mov 200(%rbx), %rax\n"
      "mov %rax, 56(%rsp)\n"
      "movsd 64(%rbx), %xmm0\n"
      "movsd 72(%rbx), %xmm1\n"
      "movsd 80(%rbx), %xmm2\n"
      "movsd 88(%rbx), %xmm3\n"
      "movsd 96(%rbx), %xmm4\n"
      "movsd 104(%rbx), %xmm5\n"
      "movsd 112(%rbx), %xmm6\n"
      "movsd 120(%rbx), %xmm7\n"
      "mov %rdi, %r11\n"
      "mov 40(%rbx), %r9\n"
      "mov 32(%rbx), %r8\n"
      "mov 24(%rbx), %rcx\n"
      "mov 16(%rbx), %rdx\n"
      "mov 8(%rbx), %rsi\n"
      "mov 0(%rbx), %rdi\n"
      "call *%r11\n"
      "mov %rax, 0(%rbx)\n"
      "movsd %xmm0, 64(%rbx)\n"
      "add $64, %rsp\n"
      "pop %rbx\n"
      "ret\n");
}
#endif

/* ---- GLSL ES -> desktop compatibility -------------------------------
 * macOS only offers desktop OpenGL contexts, but many Linux GL apps are
 * built for GLES and submit ES shaders (`#version 300 es`, `#version 100`,
 * or legacy sources with attribute/varying/gl_FragColor). Rewrite the
 * source to a desktop dialect the Apple compiler accepts. */
typedef struct {
  GLuint id;
  GLenum type;
  char *source;
} eom_shader_t;
#define EOM_MAX_SHADERS 256
static eom_shader_t eom_shaders[EOM_MAX_SHADERS];
static pthread_mutex_t eom_shader_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
  char *p;
  size_t len, cap;
} eom_sb;

static void sb_mem(eom_sb *sb, const char *s, size_t n) {
  if (sb->len + n + 1 > sb->cap) {
    size_t cap = sb->cap ? sb->cap : 512;
    while (cap < sb->len + n + 1)
      cap *= 2;
    char *p = realloc(sb->p, cap);
    if (!p)
      return;
    sb->p = p;
    sb->cap = cap;
  }
  memcpy(sb->p + sb->len, s, n);
  sb->len += n;
  sb->p[sb->len] = 0;
}
static void sb_str(eom_sb *sb, const char *s) { sb_mem(sb, s, strlen(s)); }

static int shader_ident_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

/* Prefix a macro line only when the shader actually uses the token, so a
 * clean 330 shader is not polluted. */
static int shader_has_token(const char *src, const char *tok) {
  size_t n = strlen(tok);
  for (const char *p = src; (p = strstr(p, tok)); p += n) {
    if ((p == src || !shader_ident_char(p[-1])) && !shader_ident_char(p[n]))
      return 1;
  }
  return 0;
}

static char *shader_translate(const char *src, GLenum type) {
  if (!src)
    return NULL;
  int vmaj = 0, es = 0;
  for (const char *line = src; *line;) {
    const char *nl = strchr(line, '\n');
    const char *end = nl ? nl : line + strlen(line);
    const char *p = line;
    while (p < end && (*p == ' ' || *p == '\t'))
      p++;
    if ((size_t)(end - p) >= 8 && !strncmp(p, "#version", 8)) {
      char tag[16] = "";
      sscanf(p + 8, "%d %15s", &vmaj, tag);
      es = strstr(tag, "es") != NULL;
      break;
    }
    if (!nl)
      break;
    line = nl + 1;
  }
  /* Desktop GLSL 1.40+ is mostly fine as-is, but some apps mix legacy
   * qualifiers/globals into a modern #version (Luanti does:
   * `#define ATTRIBUTE_(n) attribute` under #version 150). Alias them when
   * the shader itself does not redefine them. */
  if (vmaj && !es && vmaj >= 140) {
    int fragment = type == GL_FRAGMENT_SHADER;
    eom_sb defs = {0};
    if (shader_has_token(src, "varying") && !strstr(src, "#define varying"))
      sb_str(&defs, fragment ? "#define varying in\n" : "#define varying out\n");
    if (shader_has_token(src, "attribute") && !strstr(src, "#define attribute"))
      sb_str(&defs, "#define attribute in\n");
    if (fragment && shader_has_token(src, "gl_FragColor") &&
        !strstr(src, "#define gl_FragColor"))
      sb_str(&defs, "out vec4 eom_FragColor;\n#define gl_FragColor eom_FragColor\n");
    if (fragment && shader_has_token(src, "gl_FragData") &&
        !strstr(src, "#define gl_FragData"))
      sb_str(&defs, "out vec4 eom_FragData[4];\n#define gl_FragData eom_FragData\n");
    if (shader_has_token(src, "texture2D") && !strstr(src, "#define texture2D"))
      sb_str(&defs, "#define texture2D texture\n");
    if (shader_has_token(src, "textureCube") && !strstr(src, "#define textureCube"))
      sb_str(&defs, "#define textureCube texture\n");
    if (!defs.p)
      return strdup(src);
    eom_sb out = {0};
    int inserted = 0;
    for (const char *line = src; *line;) {
      const char *nl = strchr(line, '\n');
      size_t n = nl ? (size_t)(nl - line) + 1 : strlen(line);
      sb_mem(&out, line, n);
      if (!inserted) {
        const char *p = line;
        while (p < line + n && (*p == ' ' || *p == '\t'))
          p++;
        if ((size_t)(line + n - p) >= 8 && !strncmp(p, "#version", 8)) {
          sb_str(&out, defs.p);
          inserted = 1;
        }
      }
      if (!nl)
        break;
      line = nl + 1;
    }
    free(defs.p);
    return out.p ? out.p : strdup(src);
  }

  int legacy = !vmaj || (es && vmaj < 300) || (!es && vmaj < 140);
  int fragment = type == GL_FRAGMENT_SHADER;
  /* The legacy CGL context is GL 2.1 (GLSL 1.20): a 330 core shader cannot
   * compile there. Keep ES/compat syntax and only strip ES-only lines. */
  int core_ctx = g_core_mode != 0;

  eom_sb out = {0};
  sb_str(&out, core_ctx ? "#version 330 core\n" : "#version 120\n");
  sb_str(&out, "/* rewritten by ElfOnMac GLSL compatibility */\n");
  sb_str(&out, "#define lowp\n#define mediump\n#define highp\n");
  if (!core_ctx) {
    /* GLSL 1.20 has no textureGrad/textureLod core functions: degrade to plain
     * sampling (fine for video blits). */
    sb_str(&out, "#define textureGrad(t,p,dx,dy) texture2D(t,p)\n"
                 "#define textureLod(t,p,l) texture2D(t,p)\n"
                 "#define textureProj texture2DProj\n");
  }
  if (core_ctx) {
    sb_str(&out, "#define texture2D texture\n#define textureCube texture\n");
    sb_str(&out, "#define texture2DProj textureProj\n"
                 "#define texture2DLod textureLod\n"
                 "#define textureCubeLod textureLod\n"
                 "#define shadow2D texture\n#define shadow2DProj textureProj\n");
    if (legacy) {
      sb_str(&out, fragment ? "#define varying in\n" : "#define varying out\n");
      sb_str(&out, "#define attribute in\n");
    }
    if (fragment) {
      if (shader_has_token(src, "gl_FragColor"))
        sb_str(&out, "out vec4 eom_FragColor;\n#define gl_FragColor eom_FragColor\n");
      if (shader_has_token(src, "gl_FragData"))
        sb_str(&out, "out vec4 eom_FragData[4];\n#define gl_FragData eom_FragData\n");
      sb_str(&out, "#define gl_FragDepthEXT gl_FragDepth\n");
    }
  }

  for (const char *line = src; *line;) {
    const char *nl = strchr(line, '\n');
    size_t n = nl ? (size_t)(nl - line) : strlen(line);
    const char *p = line;
    size_t left = n;
    while (left && (*p == ' ' || *p == '\t')) { p++; left--; }
    int skip = 0;
    if (left >= 8 && !strncmp(p, "#version", 8))
      skip = 1;
    else if (left >= 10 && !strncmp(p, "precision ", 10))
      skip = 1; /* precision statements are ES-only */
    else if (left >= 10 && !strncmp(p, "#extension", 10) &&
             (strstr(p, "_OES_") || strstr(p, "GL_EXT_shader_texture_lod") ||
              strstr(p, "GL_EXT_frag_depth") || strstr(p, "GL_EXT_draw_buffers")))
      skip = 1;
    if (!skip) {
      sb_mem(&out, line, n);
      sb_str(&out, "\n");
    }
    if (!nl)
      break;
    line = nl + 1;
  }
  return out.p ? out.p : strdup(src);
}

static eom_shader_t *shader_slot(GLuint id) {
  for (int k = 0; k < EOM_MAX_SHADERS; k++)
    if (eom_shaders[k].id == id)
      return &eom_shaders[k];
  return NULL;
}

static GLenum shader_type_of(GLuint id) {
  pthread_mutex_lock(&eom_shader_lock);
  eom_shader_t *s = shader_slot(id);
  GLenum type = s ? s->type : 0;
  pthread_mutex_unlock(&eom_shader_lock);
  return type;
}

static void shader_remember(GLuint id, GLenum type) {
  pthread_mutex_lock(&eom_shader_lock);
  eom_shader_t *s = shader_slot(id);
  if (!s)
    for (int k = 0; k < EOM_MAX_SHADERS; k++)
      if (!eom_shaders[k].id) { s = &eom_shaders[k]; break; }
  if (s) {
    s->id = id;
    s->type = type;
    free(s->source);
    s->source = NULL;
  }
  pthread_mutex_unlock(&eom_shader_lock);
}

static void shader_forget(GLuint id) {
  pthread_mutex_lock(&eom_shader_lock);
  eom_shader_t *s = shader_slot(id);
  if (s) {
    s->id = 0;
    s->type = 0;
    free(s->source);
    s->source = NULL;
  }
  pthread_mutex_unlock(&eom_shader_lock);
}

static void shader_store_source(GLuint id, const char *source) {
  pthread_mutex_lock(&eom_shader_lock);
  eom_shader_t *s = shader_slot(id);
  if (s) {
    free(s->source);
    s->source = source ? strdup(source) : NULL;
  }
  pthread_mutex_unlock(&eom_shader_lock);
}

static void shader_report(GLuint id) {
  GLint ok = 1;
  void (*getiv)(GLuint, GLenum, GLint *) =
      (void (*)(GLuint, GLenum, GLint *))resolve_gl_proc("glGetShaderiv");
  void (*getlog)(GLuint, GLsizei, GLsizei *, char *) =
      (void (*)(GLuint, GLsizei, GLsizei *, char *))resolve_gl_proc("glGetShaderInfoLog");
  if (getiv)
    getiv(id, GL_COMPILE_STATUS, &ok);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[GL-SH] report id=%u ok=%d err=%#x\n", id, ok,
            (unsigned)glGetError());
  if (ok)
    return;
  char log[4096] = "";
  if (getlog) {
    GLsizei n = 0;
    getlog(id, (GLsizei)sizeof(log) - 1, &n, log);
  }
  fprintf(stderr, "[GL-SHADER] compile failed id=%u:\n%s\n", id, log);
  if (getenv("ELFONMAC_DEBUG")) {
    char *src = NULL;
    pthread_mutex_lock(&eom_shader_lock);
    eom_shader_t *s = shader_slot(id);
    if (s && s->source)
      src = strdup(s->source);
    pthread_mutex_unlock(&eom_shader_lock);
    if (src) {
      fprintf(stderr, "[GL-SHADER] translated source:\n%s\n", src);
      free(src);
    }
  }
}

/* Intercepts the shader object entry points. Returns 1 when blk has
 * already been dispatched. */
static int shader_call(const char *name, void *fn, uint64_t *blk) {
  const char *orig_name = name;
  /* SDL uses the ARB shader-object entry points; treat them as their core
   * equivalents so translation, source tracking and status reports apply. */
  if (!strcmp(name, "glCreateShaderObjectARB"))
    name = "glCreateShader";
  else if (!strcmp(name, "glShaderSourceARB"))
    name = "glShaderSource";
  else if (!strcmp(name, "glCompileShaderARB"))
    name = "glCompileShader";
  else if (!strcmp(name, "glDeleteObjectARB"))
    name = "glDeleteShader";
  if (!strcmp(name, "glCreateShader")) {
    GLenum type = (GLenum)blk[0];
    eom_gl_invoke(fn, blk);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-SH] create %s type=%#x ctx=%p core=%d -> %lu\n", orig_name,
              type, (void *)CGLGetCurrentContext(), g_core_mode, (unsigned long)blk[0]);
    if (blk[0])
      shader_remember((GLuint)blk[0], type);
    return 1;
  }
  if (!strcmp(name, "glDeleteShader")) {
    GLuint id = (GLuint)blk[0];
    eom_gl_invoke(fn, blk);
    shader_forget(id);
    return 1;
  }
  if (!strcmp(name, "glShaderSource")) {
    GLuint id = (GLuint)blk[0];
    GLsizei count = (GLsizei)blk[1];
    const char *const *strings = (const char *const *)(uintptr_t)blk[2];
    const GLint *lengths = (const GLint *)(uintptr_t)blk[3];
    size_t total = 0;
    for (GLsizei k = 0; k < count && strings; k++)
      total += lengths && lengths[k] >= 0 ? (size_t)lengths[k] : strlen(strings[k]);
    char *joined = malloc(total + 1);
    if (!joined)
      return 1;
    size_t pos = 0;
    for (GLsizei k = 0; k < count && strings; k++) {
      size_t n = lengths && lengths[k] >= 0 ? (size_t)lengths[k] : strlen(strings[k]);
      memcpy(joined + pos, strings[k], n);
      pos += n;
    }
    joined[pos] = 0;
    if (getenv("ELFONMAC_DEBUG")) {
      const char *q = joined;
      for (int l = 0; l < 4 && *q; l++) {
        const char *e = strchr(q, '\n');
        int n = e ? (int)(e - q) : (int)strlen(q);
        fprintf(stderr, "[GL-SHADER-SRC] %.*s\n", n, q);
        if (!e)
          break;
        q = e + 1;
      }
    }
    char *translated = shader_translate(joined, shader_type_of(id));
    if (!translated) {
      free(joined);
      return 1;
    }
    if (!strcmp(translated, joined)) {
      /* Nothing to rewrite: hand the original arguments to the driver so the
       * submitted bytes are exactly the ones the app built. */
      shader_store_source(id, joined);
      free(translated);
      free(joined);
      eom_gl_invoke(fn, blk);
      return 1;
    }
    free(joined);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-SHADER] id=%u type=%#x %zu -> %zu bytes\n", id,
              (unsigned)shader_type_of(id), total, strlen(translated));
    shader_store_source(id, translated);
    const char *p = translated;
    GLint len = (GLint)strlen(translated);
    blk[0] = id;
    blk[1] = 1;
    blk[2] = (uint64_t)(uintptr_t)&p;
    blk[3] = (uint64_t)(uintptr_t)&len;
    eom_gl_invoke(fn, blk);
    free(translated);
    return 1;
  }
  if (!strcmp(name, "glCompileShader")) {
    /* eom_gl_invoke overwrites blk[0] with the return register; keep the
     * shader name before the call (glCompileShader returns void). */
    GLuint id = (GLuint)blk[0];
    eom_gl_invoke(fn, blk);
    shader_report(id);
    return 1;
  }
  return 0;
}

/* Executable stub for one GL entry point: x16 = name, x17 = shim
 * trampoline, br x17. The same page can already be executing on another
 * guest thread while this thread creates a new stub. */
static unsigned char *g_stub_mem;
static pthread_mutex_t g_stub_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
  char *name;
  void *trampoline;
} g_stubs[512];
static unsigned g_stub_count;

#if defined(__aarch64__) || defined(__arm64__)
static void emit_imm(uint32_t *p, uint32_t rd, uint64_t v) {
  p[0] = 0xd2800000u | (uint32_t)(v & 0xffff) << 5 | rd;
  p[1] = 0xf2800000u | (1u << 21) | (uint32_t)((v >> 16) & 0xffff) << 5 | rd;
  p[2] = 0xf2800000u | (2u << 21) | (uint32_t)((v >> 32) & 0xffff) << 5 | rd;
  p[3] = 0xf2800000u | (3u << 21) | (uint32_t)((v >> 48) & 0xffff) << 5 | rd;
}
#endif

static void *make_stub(const char *name, void *trampoline) {
  if (!name || !trampoline)
    return NULL;
  /* Only advertise entry points the host really has: apps probe optional
   * extensions through glXGetProcAddress and a non-NULL stub would make
   * them believe an unsupported extension exists. */
  if (!resolve_gl_proc(name))
    return NULL;
#if defined(__aarch64__) || defined(__arm64__)
  const size_t stub_size = 9 * sizeof(uint32_t);
#else
  const size_t stub_size = 23;
#endif
  pthread_mutex_lock(&g_stub_lock);
  void *result = NULL;
  for (unsigned i = 0; i < g_stub_count; i++) {
    if (g_stubs[i].trampoline == trampoline && !strcmp(g_stubs[i].name, name)) {
      result = g_stub_mem + i * stub_size;
      goto done;
    }
  }
  if (g_stub_count == sizeof(g_stubs) / sizeof(g_stubs[0]))
    goto done;
  if (!g_stub_mem) {
    g_stub_mem = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (g_stub_mem == MAP_FAILED) {
      g_stub_mem = NULL;
      goto done;
    }
  }
#if defined(__aarch64__) || defined(__arm64__)
  uint32_t *p = (uint32_t *)(g_stub_mem + g_stub_count * stub_size);
#else
  uint8_t *p = g_stub_mem + g_stub_count * stub_size;
#endif
  /* The caller's string may be temporary (std::string::c_str): the stub
   * outlives the lookup, so keep a private copy. */
  char *stable = strdup(name);
  if (!stable)
    goto done;
  eom_jit_protect(0);
#if defined(__aarch64__) || defined(__arm64__)
  emit_imm(p, 16, (uint64_t)(uintptr_t)stable);
  emit_imm(p + 4, 17, (uint64_t)(uintptr_t)trampoline);
  p[8] = 0xd61f0220u; /* br x17 */
#else
  /* movabs $stable, %r10; movabs $trampoline, %r11; jmp *%r11 */
  {
    uint64_t name_addr = (uint64_t)(uintptr_t)stable;
    uint64_t tramp_addr = (uint64_t)(uintptr_t)trampoline;
    p[0] = 0x49; p[1] = 0xba;
    memcpy(p + 2, &name_addr, sizeof(name_addr));
    p[10] = 0x49; p[11] = 0xbb;
    memcpy(p + 12, &tramp_addr, sizeof(tramp_addr));
    p[20] = 0x41; p[21] = 0xff; p[22] = 0xe3;
  }
#endif
  eom_jit_protect(1);
  __builtin___clear_cache((char *)p, (char *)p + stub_size);
  g_stubs[g_stub_count].name = stable;
  g_stubs[g_stub_count].trampoline = trampoline;
  g_stub_count++;
  result = p;
done:
  pthread_mutex_unlock(&g_stub_lock);
  return result;
}
#endif

/* ---- core-profile context for EGL apps ------------------------------
 * mpv/libplacebo create a desktop OpenGL context through EGL. The legacy
 * CGL context cannot provide GL 3.3+, so EGL gets its own 4.1 (or 3.2)
 * core context and a core FBO used as the presented default framebuffer. */
static CGLContextObj core_ctx;
static int core_state; /* 0 untried, 1 ready, -1 unavailable */
static GLuint core_fbo, core_color, core_depth;
static int core_w, core_h;
static int core_viewport_set;

static int core_create_context(void) {
  if (core_state)
    return core_state > 0;
  CGLPixelFormatAttribute attrs[] = {
      kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
      kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
      kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
      kCGLPFADepthSize, (CGLPixelFormatAttribute)24,
      (CGLPixelFormatAttribute)0};
  CGLPixelFormatObj pix = NULL;
  GLint npix = 0;
  CGLError err = CGLChoosePixelFormat(attrs, &pix, &npix);
  if (err != kCGLNoError || !pix) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-CORE] CGLChoosePixelFormat(GL4) failed: %s\n",
              CGLErrorString(err));
    attrs[1] = (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core;
    err = CGLChoosePixelFormat(attrs, &pix, &npix);
    if (err != kCGLNoError || !pix) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[GL-CORE] CGLChoosePixelFormat(GL3.2) failed: %s\n",
                CGLErrorString(err));
      core_state = -1;
      return 0;
    }
  }
  err = CGLCreateContext(pix, NULL, &core_ctx);
  CGLDestroyPixelFormat(pix);
  if (err != kCGLNoError || !core_ctx) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-CORE] CGLCreateContext failed: %s\n", CGLErrorString(err));
    core_ctx = NULL;
    core_state = -1;
    return 0;
  }
  core_state = 1;
  g_host_gl_used = 1;
  return 1;
}

/* (Re)creates the core FBO at width x height. The guest EGL config advertises
 * a 24-bit depth buffer, so the FBO must have one: without it GL_DEPTH_TEST
 * silently always passes and 3D ES2 scenes draw in submission order. */
static int core_fbo_ensure(int width, int height) {
  if (width <= 0 || height <= 0 || width > 4096 || height > 4096)
    return 0;
  if (core_fbo && core_w == width && core_h == height)
    return 1;
  typedef void (*gen_t)(GLsizei, GLuint *);
  typedef void (*bind_t)(GLenum, GLuint);
  typedef void (*tex2d_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum,
                          GLenum, const void *);
  typedef void (*texpar_t)(GLenum, GLenum, GLint);
  typedef void (*fbtex_t)(GLenum, GLenum, GLenum, GLuint, GLint);
  typedef void (*fbrb_t)(GLenum, GLenum, GLenum, GLuint);
  typedef void (*rbstore_t)(GLenum, GLenum, GLsizei, GLsizei);
  typedef GLenum (*check_t)(GLenum);
  gen_t gen_fb = (gen_t)resolve_gl_proc("glGenFramebuffers");
  bind_t bind_fb = (bind_t)resolve_gl_proc("glBindFramebuffer");
  gen_t gen_tex = (gen_t)resolve_gl_proc("glGenTextures");
  bind_t bind_tex = (bind_t)resolve_gl_proc("glBindTexture");
  tex2d_t tex2d = (tex2d_t)resolve_gl_proc("glTexImage2D");
  texpar_t texpar = (texpar_t)resolve_gl_proc("glTexParameteri");
  fbtex_t fbtex = (fbtex_t)resolve_gl_proc("glFramebufferTexture2D");
  gen_t gen_rb = (gen_t)resolve_gl_proc("glGenRenderbuffers");
  bind_t bind_rb = (bind_t)resolve_gl_proc("glBindRenderbuffer");
  rbstore_t rbstore = (rbstore_t)resolve_gl_proc("glRenderbufferStorage");
  fbrb_t fbrb = (fbrb_t)resolve_gl_proc("glFramebufferRenderbuffer");
  check_t check = (check_t)resolve_gl_proc("glCheckFramebufferStatus");
  if (!gen_fb || !bind_fb || !gen_tex || !bind_tex || !tex2d || !texpar ||
      !fbtex || !check)
    return 0;
  if (core_fbo) {
    void (*del_fb)(GLsizei, const GLuint *) =
        (void (*)(GLsizei, const GLuint *))resolve_gl_proc("glDeleteFramebuffers");
    void (*del_tex)(GLsizei, const GLuint *) =
        (void (*)(GLsizei, const GLuint *))resolve_gl_proc("glDeleteTextures");
    void (*del_rb)(GLsizei, const GLuint *) =
        (void (*)(GLsizei, const GLuint *))resolve_gl_proc("glDeleteRenderbuffers");
    if (del_fb)
      del_fb(1, &core_fbo);
    if (del_tex)
      del_tex(1, &core_color);
    if (del_rb && core_depth)
      del_rb(1, &core_depth);
    core_fbo = core_color = core_depth = 0;
  }
  gen_fb(1, &core_fbo);
  bind_fb(GL_FRAMEBUFFER, core_fbo);
  gen_tex(1, &core_color);
  bind_tex(GL_TEXTURE_2D, core_color);
  tex2d(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
        GL_UNSIGNED_BYTE, NULL);
  texpar(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  texpar(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  fbtex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, core_color, 0);
  if (gen_rb && bind_rb && rbstore && fbrb) {
    gen_rb(1, &core_depth);
    bind_rb(GL_RENDERBUFFER, core_depth);
    rbstore(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
    fbrb(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER, core_depth);
  }
  if (check(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    fprintf(stderr, "[GL-EGL] incomplete FBO\n");
    return 0;
  }
  if (getenv("ELFONMAC_DEBUG")) {
    GLint depth_type = 0, tex_w = 0, tex_h = 0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT_EXT,
                                         GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                                         &depth_type);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tex_w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &tex_h);
    fprintf(stderr, "[GL-EGL] fbo=%u color=%u depth=%u %dx%d tex=%dx%d "
            "depth_attach=%d err=%d\n",
            core_fbo, core_color, core_depth, width, height, (int)tex_w,
            (int)tex_h, (int)depth_type, (int)glGetError());
  }
  core_w = width;
  core_h = height;
  return 1;
}

static int core_make_current(int width, int height) {
  if (width <= 0 || height <= 0 || width > 4096 || height > 4096)
    return 0;
  if (!core_create_context())
    return 0;
  CGLSetCurrentContext(core_ctx);
  g_core_mode = 1;
  if (!core_vao) {
    void (*gen_va)(GLsizei, GLuint *) =
        (void (*)(GLsizei, GLuint *))resolve_gl_proc("glGenVertexArrays");
    void (*bind_va)(GLuint) = (void (*)(GLuint))resolve_gl_proc("glBindVertexArray");
    if (gen_va && bind_va) {
      gen_va(1, &core_vao);
      bind_va(core_vao);
    }
  }
  if (!core_fbo_ensure(width, height))
    return 0;
  void (*bind_fb)(GLenum, GLuint) =
      (void (*)(GLenum, GLuint))resolve_gl_proc("glBindFramebuffer");
  if (!bind_fb)
    return 0;
  bind_fb(GL_FRAMEBUFFER, core_fbo);
  /* Default viewport of a fresh drawable; later resizes keep the app's
   * glViewport state untouched. */
  if (!core_viewport_set) {
    glViewport(0, 0, width, height);
    core_viewport_set = 1;
  }
  hw_fbo = core_fbo;
  hw_w = width;
  hw_h = height;
  hw_state = 1;
  return 1;
}

/* Tracks a resized X11 drawable without touching the app's viewport. */
static int core_resize(int width, int height) {
  if (!g_core_mode || width <= 0 || height <= 0)
    return 0;
  if (core_fbo && core_w == width && core_h == height) {
    hw_w = width;
    hw_h = height;
    return 1;
  }
  if (!core_fbo_ensure(width, height))
    return 0;
  void (*bind_fb)(GLenum, GLuint) =
      (void (*)(GLenum, GLuint))resolve_gl_proc("glBindFramebuffer");
  if (bind_fb)
    bind_fb(GL_FRAMEBUFFER, core_fbo);
  hw_fbo = core_fbo;
  hw_w = width;
  hw_h = height;
  return 1;
}

/* An app that created a "core" GLX context but then issues fixed-function
 * commands is really a legacy app (glxgears is the classic case: its gears
 * are display lists, which a core profile rejects). Demote to the 2.1
 * compatibility CGL context before the command is lost. */
static int g_legacy_demoted;
/* Evidence that the app really uses the GL3+ pipeline (shader objects, VAOs):
 * such apps mix modern rendering with fixed-function helpers and must keep the
 * core context; pure fixed-function apps are the ones to demote. */
static int g_core_evidence;
static void note_core_evidence(const char *name) {
  static const char *const evidence[] = {
      "glCreateShader", "glCreateShaderObjectARB", "glCreateProgram",
      "glCreateProgramObjectARB", "glUseProgram", "glUseProgramObjectARB",
      "glGenVertexArrays", "glBindVertexArray", "glVertexAttribPointer",
      "glGenBuffers", "glUniform"};
  if (!name)
    return;
  for (size_t i = 0; i < sizeof(evidence) / sizeof(evidence[0]); i++)
    if (!strncmp(name, evidence[i], strlen(evidence[i]))) {
      g_core_evidence = 1;
      return;
    }
}

static int legacy_only_op(uint32_t op, const int64_t *i) {
  switch (op) {
  case GL_OP_MATRIXMODE: case GL_OP_LOADIDENTITY: case GL_OP_PUSHMATRIX:
  case GL_OP_POPMATRIX: case GL_OP_ROTATEF: case GL_OP_TRANSLATEF:
  case GL_OP_TRANSLATED: case GL_OP_FRUSTUM: case GL_OP_BEGIN: case GL_OP_END:
  case GL_OP_VERTEX3F: case GL_OP_NORMAL3F: case GL_OP_COLOR3F:
  case GL_OP_SHADMODEL: case GL_OP_GENLISTS: case GL_OP_NEWLIST:
  case GL_OP_ENDLIST: case GL_OP_CALLLIST: case GL_OP_DELETELISTS:
  case GL_OP_LIGHTFV: case GL_OP_MATERIALFV: case GL_OP_LOADMATRIXF:
  case GL_OP_MULTMATRIXF: case GL_OP_ORTHO: case GL_OP_COLOR4UB:
  case GL_OP_RECTF: case GL_OP_ALPHAFUNC: case GL_OP_FOGF:
  case GL_OP_FOGFV: case GL_OP_FOGI: case GL_OP_TEXENVF:
  case GL_OP_TEXENVI:
  case GL_OP_PUSHATTRIB: case GL_OP_POPATTRIB:
  case GL_OP_SCALEF: case GL_OP_COLOR3D: case GL_OP_COLOR3UB:
  case GL_OP_COLOR4UBV: case GL_OP_TEXCOORD2I: case GL_OP_TEXENVFV:
  case GL_OP_VERTEX2D:
    return 1;
  case GL_OP_ENABLE: case GL_OP_DISABLE:
    switch ((GLenum)i[0]) {
    case GL_LIGHTING: case GL_LIGHT0: case GL_LIGHT1: case GL_LIGHT2:
    case GL_LIGHT3: case GL_LIGHT4: case GL_LIGHT5: case GL_LIGHT6:
    case GL_LIGHT7: case GL_TEXTURE_2D: case GL_ALPHA_TEST: case GL_FOG:
    case GL_COLOR_MATERIAL: case GL_NORMALIZE: case GL_AUTO_NORMAL:
    case GL_POLYGON_STIPPLE: case GL_LINE_STIPPLE:
      return 1;
    default:
      return 0;
    }
  case GL_OP_GETSTRING:
    /* A core profile returns NULL for GL_EXTENSIONS; answer it empty
     * instead of dropping to the compatibility context. */
    return 0;
  default:
    return 0;
  }
}

static void leave_core_mode(uint32_t op) {
  if (!g_core_mode)
    return;
  if (eom_glx_is_current()) {
    if (getenv("EOM_KEEP_CORE") || (g_core_evidence && !getenv("EOM_FORCE_LEGACY")))
      return;
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[EOM-GLX] fixed-function op %u (evidence=%d): legacy GLX context\n",
              op, g_core_evidence);
    g_legacy_demoted = 1;
    g_core_mode = 0;
    if (native_make_current(0))
      return;
    /* A core GLX context cannot serve fixed-function calls; keep it. */
    g_core_mode = 1;
    return;
  }
  /* Diagnostic: keep the core context even when the app issues
   * fixed-function commands (they become GL errors instead of switching to
   * the 2.1 compatibility context). */
  if (getenv("EOM_KEEP_CORE") ||
      (g_core_evidence && !getenv("EOM_FORCE_LEGACY")))
    return;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[GL-CORE] fixed-function op %u (evidence=%d): back to the compatibility context\n",
            op, g_core_evidence);
  g_legacy_demoted = 1;
  g_core_mode = 0;
  hw_state = 0;
  /* hw_fbo aliases core_fbo while the core context is current; the legacy
   * context has its own names. */
  hw_fbo = hw_color = hw_depth = 0;
  if (gl_ctx)
    CGLSetCurrentContext(gl_ctx);
  hw_init(win_w > 0 ? win_w : 640, win_h > 0 ? win_h : 480);
}

/* ---- client vertex arrays -> VBO ------------------------------------
 * SDL's GL renderer streams vertices from client memory. A core profile
 * rejects glVertexAttribPointer without a bound buffer, so record the
 * client pointer and upload it to a scratch VBO just before the draw. */
typedef struct {
  int active;
  GLint size;
  GLenum type;
  GLboolean normalized;
  GLsizei stride;
  const void *ptr;
  GLuint vbo;
} eom_client_attr_t;
static eom_client_attr_t g_client_attr[16];
static GLuint g_array_buffer_binding, g_element_buffer_binding;
static GLuint g_index_vbo;

static size_t gl_attr_type_size(GLenum type) {
  switch (type) {
  case GL_UNSIGNED_BYTE:
  case GL_BYTE:
    return 1;
  case GL_UNSIGNED_SHORT:
  case GL_SHORT:
  case GL_HALF_FLOAT:
    return 2;
  default:
    return 4;
  }
}

static unsigned eom_read_index(GLenum type, const void *p, GLsizei k) {
  if (type == GL_UNSIGNED_SHORT)
    return ((const unsigned short *)p)[k];
  if (type == GL_UNSIGNED_INT)
    return ((const unsigned int *)p)[k];
  return ((const unsigned char *)p)[k];
}

/* Uploads every recorded client array used by the draw. Returns 1 when at
 * least one array was converted. */
static int prepare_client_arrays(int indexed, GLint first, GLsizei count, GLenum index_type,
                                 const void *indices) {
  if (count <= 0)
    return 0;
  void (*ptr_fn)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) =
      (void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))
          resolve_gl_proc("glVertexAttribPointer");
  void (*bind_fn)(GLenum, GLuint) = (void (*)(GLenum, GLuint))resolve_gl_proc("glBindBuffer");
  void (*data_fn)(GLenum, GLsizeiptr, const void *, GLenum) =
      (void (*)(GLenum, GLsizeiptr, const void *, GLenum))resolve_gl_proc("glBufferData");
  void (*gen_fn)(GLsizei, GLuint *) = (void (*)(GLsizei, GLuint *))resolve_gl_proc("glGenBuffers");
  if (!ptr_fn || !bind_fn || !data_fn || !gen_fn)
    return 0;
  unsigned max_index = 0;
  if (indexed) {
    /* An index-buffer offset is not a pointer: leave the draw untouched. */
    if (!indices || (uintptr_t)indices < 0x10000)
      return 0;
    for (GLsizei k = 0; k < count; k++) {
      unsigned idx = eom_read_index(index_type, indices, k);
      if (idx > max_index)
        max_index = idx;
    }
  }
  int converted = 0;
  for (int a = 0; a < 16; a++) {
    eom_client_attr_t *attr = &g_client_attr[a];
    if (!attr->active)
      continue;
    size_t elem = gl_attr_type_size(attr->type) * (size_t)attr->size;
    size_t stride = attr->stride > 0 ? (size_t)attr->stride : elem;
    /* The array base is index 0, so the whole prefix is valid guest memory. */
    size_t span = indexed ? (size_t)max_index * stride + elem
                          : (size_t)(first + count - 1) * stride + elem;
    if (!attr->vbo) {
      gen_fn(1, &attr->vbo);
      if (!attr->vbo)
        continue;
    }
    bind_fn(GL_ARRAY_BUFFER, attr->vbo);
    data_fn(GL_ARRAY_BUFFER, (GLsizeiptr)span, attr->ptr, GL_STREAM_DRAW);
    ptr_fn((GLuint)a, attr->size, attr->type, attr->normalized, attr->stride, 0);
    converted = 1;
  }
  return converted;
}

static void restore_client_buffers(void) {
  void (*bind_fn)(GLenum, GLuint) = (void (*)(GLenum, GLuint))resolve_gl_proc("glBindBuffer");
  if (!bind_fn)
    return;
  bind_fn(GL_ARRAY_BUFFER, g_array_buffer_binding);
  bind_fn(GL_ELEMENT_ARRAY_BUFFER, g_element_buffer_binding);
}

/* Uploads a client index array into the scratch element buffer. Returns 1
 * when the indices were uploaded (caller passes 0 as the offset). */
static int upload_client_indices(GLenum type, GLsizei count, const void *indices) {
  if (g_element_buffer_binding || count <= 0 || !indices)
    return 0;
  void (*bind_fn)(GLenum, GLuint) = (void (*)(GLenum, GLuint))resolve_gl_proc("glBindBuffer");
  void (*data_fn)(GLenum, GLsizeiptr, const void *, GLenum) =
      (void (*)(GLenum, GLsizeiptr, const void *, GLenum))resolve_gl_proc("glBufferData");
  void (*gen_fn)(GLsizei, GLuint *) = (void (*)(GLsizei, GLuint *))resolve_gl_proc("glGenBuffers");
  if (!bind_fn || !data_fn || !gen_fn)
    return 0;
  size_t isz = type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_INT ? 4 : 1;
  if (!g_index_vbo)
    gen_fn(1, &g_index_vbo);
  if (!g_index_vbo)
    return 0;
  bind_fn(GL_ELEMENT_ARRAY_BUFFER, g_index_vbo);
  data_fn(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)((size_t)count * isz), indices, GL_STREAM_DRAW);
  return 1;
}

#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
static int64_t gl_generic_call(uint64_t *blk) {
  const char *name = (const char *)(uintptr_t)blk[17];
  if (!name || !*name)
    return 0;
  note_core_evidence(name);
  /* The app's default framebuffer is the bridge FBO. */
  if (hw_fbo && blk[1] == 0 &&
      (!strcmp(name, "glBindFramebuffer") || !strcmp(name, "glBindFramebufferEXT"))) {
    /* The app's default framebuffer is the bridge FBO. The X11 window can be
     * resized after eglMakeCurrent (mpv sizes it to the video), so follow the
     * window bounds instead of keeping the FBO from make-current time. */
    uint32_t bw = 0, bh = 0;
    if (g_core_mode && xwindow &&
        eom_x11_window_bounds((uint64_t)xwindow, &bw, &bh) &&
        ((int)bw != core_w || (int)bh != core_h))
      core_resize((int)bw, (int)bh);
    blk[1] = hw_fbo;
  }
  /* Same idea for VAOs: the app's 0 means "no VAO", which is invalid in a
   * core profile, so keep the bridge's default VAO bound instead. */
  if (core_vao && blk[1] == 0 && !strcmp(name, "glBindVertexArray"))
    blk[1] = core_vao;
  /* Track buffer bindings and emulate client-side vertex arrays. */
  if (!strcmp(name, "glBindBuffer")) {
    if (blk[1] == 0x8892)
      g_array_buffer_binding = (GLuint)blk[2];
    else if (blk[1] == 0x8893)
      g_element_buffer_binding = (GLuint)blk[2];
  }
  if (!strcmp(name, "glVertexAttribPointer")) {
    unsigned idx = (unsigned)blk[0];
    if (idx < 16) {
      const void *ptr = (const void *)(uintptr_t)blk[5];
      /* Small values are offsets into a bound VBO, not client memory. The
       * binding tracking can miss calls made through other shim entries, so
       * also require a plausible user-space pointer. */
      if (!g_array_buffer_binding && ptr && (uintptr_t)ptr >= 0x10000) {
        eom_client_attr_t *attr = &g_client_attr[idx];
        attr->active = 1;
        attr->size = (GLint)blk[1];
        attr->type = (GLenum)blk[2];
        attr->normalized = (GLboolean)blk[3];
        attr->stride = (GLsizei)blk[4];
        attr->ptr = ptr;
        return 0; /* deferred: a client pointer is invalid without a buffer */
      }
      g_client_attr[idx].active = 0;
    }
  }
  int is_draw_arrays = !strcmp(name, "glDrawArrays");
  int is_draw_elements = !strcmp(name, "glDrawElements");
  int converted = 0, uploaded_indices = 0;
  if (is_draw_arrays) {
    converted = prepare_client_arrays(0, (GLint)blk[1], (GLsizei)blk[2], 0, NULL);
  } else if (is_draw_elements) {
    const void *indices = (const void *)(uintptr_t)blk[3];
    converted = prepare_client_arrays(1, 0, (GLsizei)blk[1], (GLenum)blk[2], indices);
    if (upload_client_indices((GLenum)blk[2], (GLsizei)blk[1], indices)) {
      blk[3] = 0;
      uploaded_indices = 1;
    }
  }
  /* The app's framebuffer 0 is really hw_fbo, but it still queries it with
   * default-framebuffer attachment enums (GL_BACK_LEFT...), which are
   * invalid for a user FBO. Answer for the FBO it actually got. */
  if (!strcmp(name, "glGetFramebufferAttachmentParameteriv")) {
    unsigned attachment = (unsigned)blk[1], pname = (unsigned)blk[2];
    int *out = (int *)(uintptr_t)blk[3];
    if (out && attachment >= 0x400 && attachment <= 0x405) {
      if (pname == 0x8cd0) /* GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE */
        *out = 0x1702;    /* GL_TEXTURE */
      else if (pname == 0x8cd1) /* GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME */
        *out = (int)hw_color;
      else
        *out = 0;
      return 0;
    }
  }
  void *fn = resolve_gl_proc(name);
  if (fn && !strcmp(name, "glGetIntegerv") && (GLenum)blk[0] == GL_NUM_EXTENSIONS) {
    GLint *out = (GLint *)(uintptr_t)blk[1];
    eom_gl_invoke(fn, blk);
    if (out)
      *out += 2;
    return (int64_t)blk[0];
  }
  if (fn && !strcmp(name, "glGetStringi") && (GLenum)blk[0] == GL_EXTENSIONS) {
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    GLuint index = (GLuint)blk[1];
    if (index >= (GLuint)count) {
      static const char *extra[] = {"GL_OES_EGL_image", "GL_EXT_EGL_image_storage"};
      unsigned k = index - (GLuint)count;
      blk[0] = (uint64_t)(uintptr_t)(k < 2 ? extra[k] : "");
      return (int64_t)blk[0];
    }
  }
  if (!fn) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-MISS] %s\n", name);
    return 0;
  }

  if (shader_call(name, fn, blk))
    return (int64_t)blk[0];

  if (getenv("EOM_GL_CALLS"))
    fprintf(stderr, "[GL-CALL] %s(%#llx, %#llx, %#llx, %#llx)\n", name,
            (unsigned long long)blk[0], (unsigned long long)blk[1],
            (unsigned long long)blk[2], (unsigned long long)blk[3]);
  if (getenv("EOM_GL_CALLS") &&
      (!strcmp(name, "glGetObjectParameterivARB") || !strcmp(name, "glGetInfoLogARB"))) {
    /* eom_gl_invoke overwrites blk with the return registers: keep the
     * object, pname and output pointers before the call. */
    uint64_t obj = blk[0], pname = blk[1];
    int *out = (int *)(uintptr_t)blk[2];
    const char *logbuf = (const char *)(uintptr_t)blk[3];
    eom_gl_invoke(fn, blk);
    if (!strcmp(name, "glGetObjectParameterivARB"))
      fprintf(stderr, "[GL-CALL]   -> obj=%#llx pname=%#x value=%d\n",
              (unsigned long long)obj, (unsigned)pname, out ? *out : -1);
    else
      fprintf(stderr, "[GL-CALL]   -> info=%s\n", logbuf ? logbuf : "(null)");
    return (int64_t)blk[0];
  }
  uint64_t a0 = blk[0], a1 = blk[1];
  eom_gl_invoke(fn, blk);
  if (converted || uploaded_indices)
    restore_client_buffers();
  if (getenv("ELFONMAC_DEBUG")) {
    GLenum e = glGetError();
    if (e)
      fprintf(stderr, "[GL-GEN-ERR] %s -> %#x\n", name, e);
    if (!strncmp(name, "glCreateShader", 14) || !strncmp(name, "glGetShaderiv", 13))
      fprintf(stderr, "[GL-SH] %s a0=%#lx a1=%#lx ret=%#lx ctx=%p core=%d\n",
              name, a0, a1, blk[0], (void *)CGLGetCurrentContext(), g_core_mode);
  }
  return (int64_t)blk[0];
}
#else
/* The universal bridge is ARM64-only for now (register ABI trampoline). */
static int64_t gl_generic_call(uint64_t *blk) {
  (void)blk;
  return 0;
}
static void *make_stub(const char *name, void *trampoline) {
  (void)name;
  (void)trampoline;
  return NULL;
}
#endif


/* Binds one plane of an eom_egl_image (EGL DMA-BUF import) to a GL texture.
 * Y goes to GL_R8, interleaved UV to GL_RG8, so the application's own YUV
 * shader keeps working. */
static GLuint egl_image_texture(GLenum target, uint64_t address) {
  const struct eom_egl_image *img = (const void *)(uintptr_t)address;
  if (getenv("EOM_GPU_PROBE")) {
    IOSurfaceRef probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    CGLContextObj probe_cgl = CGLGetCurrentContext();
    int direct = probe_surface && probe_cgl
                     ? (int)CGLTexImageIOSurface2D(probe_cgl, GL_TEXTURE_2D, GL_RGBA8, 64, 64,
                                                  GL_BGRA, GL_UNSIGNED_BYTE, probe_surface, 0)
                     : -1;
    GLuint rect_texture = 0;
    int rect = -1;
    if (probe_surface && probe_cgl) {
      glGenTextures(1, &rect_texture);
      glBindTexture(GL_TEXTURE_RECTANGLE_ARB, rect_texture);
      rect = (int)CGLTexImageIOSurface2D(probe_cgl, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, 64, 64,
                                        GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, probe_surface, 0);
      glDeleteTextures(1, &rect_texture);
    }
    fprintf(stderr, "[EGL-PROBE] direct=%d rect=%d thread=%d\n", direct, rect,
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[EGL-IMG] address=%#llx img=%p magic=%#x plane=%u\n",
            (unsigned long long)address, (const void *)img, img ? img->magic : 0,
            img ? img->plane : 0);
  if (!img || img->magic != EOM_EGL_IMAGE_MAGIC || img->plane >= EOM_DRM_MAX_PLANES)
    return 0;
  unsigned plane = img->plane;
  unsigned pw = img->planes[plane].width, ph = img->planes[plane].height;
  if (!pw || !ph)
    return 0;
  const uint8_t *data = NULL;
  size_t stride = img->planes[plane].pitch;
  void *frame = NULL;
  if (img->token) {
    unsigned fw = 0, fh = 0;
    if (eom_video_token_retain(img->token, &frame, &fw, &fh))
      return 0;
    CVPixelBufferRef pb = (CVPixelBufferRef)frame;
    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly)) {
      eom_video_token_release(frame);
      return 0;
    }
    data = CVPixelBufferGetBaseAddressOfPlane(pb, plane);
    stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
    if (getenv("GLPROCDBG") && data) {
      const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
      const uint8_t *uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
      fprintf(stderr, "[EGL-NV12] plane=%u Y=%u U=%u V=%u\n", plane,
              y ? y[0] : 0, uv ? uv[0] : 0, uv ? uv[1] : 0);
    }
    if (!data) {
      CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
      eom_video_token_release(frame);
      return 0;
    }
  } else if (img->pixels) {
    data = (const uint8_t *)(uintptr_t)img->pixels;
  } else {
    return 0;
  }
  /* EGLImageTargetTexture2DOES fills the texture already bound to the
   * target (the application owns its name). Only create one when the app
   * never bound anything, as in a bare probe. */
  GLuint texture = 0;
  if (target == GL_TEXTURE_2D)
    glGetIntegerv(0x8069 /* GL_TEXTURE_BINDING_2D */, (GLint *)&texture);
  if (!texture) {
    glGenTextures(1, &texture);
    glBindTexture(target, texture);
  }
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[EGL-TEX] plane=%u %ux%u target=%#x texture=%u stride=%zu token=%#llx\n",
            plane, pw, ph, (unsigned)target, texture, stride,
            (unsigned long long)img->token);
  glBindTexture(target, texture);
  int gpu_imported = 0;
  /* GPU upload is the default; EOM_GPU_IMPORT=0 forces the CPU path. */
  const char *gpu_import = getenv("EOM_GPU_IMPORT");
  if (frame && plane < 2 && target == GL_TEXTURE_2D &&
      (!gpu_import || strcmp(gpu_import, "0"))) {
    IOSurfaceRef surface = eom_gpu_nv12_plane_surface(plane, pw, ph);
    int upload = surface ? eom_gpu_nv12_plane_upload(frame, plane, surface, pw, ph, target,
                                                    texture)
                         : -1;
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[EGL-GPU] plane=%u surface=%p cgl=%p upload=%d %ux%u\n", plane,
              surface, (void *)CGLGetCurrentContext(), upload, pw, ph);
    if (upload == 0)
      gpu_imported = 1;
  }
  if (!gpu_imported) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, plane ? (GLint)(stride / 2) : (GLint)stride);
    while (glGetError() != GL_NO_ERROR) { }
    glTexImage2D(target, 0, plane ? GL_RG8 : GL_R8, (GLsizei)pw, (GLsizei)ph, 0,
                 plane ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, data);
  } else if (getenv("EOM_GPU_VERIFY") && data) {
    /* Diagnostic: the GPU-uploaded texture must hold the same plane bytes the
     * CPU upload would have produced. */
    unsigned channels = plane ? 2 : 1;
    unsigned char *readback = malloc((size_t)pw * ph * channels);
    if (readback) {
      glGetTexImage(target, 0, plane ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, readback);
      unsigned bad = 0, max_diff = 0;
      for (unsigned y = 0; y < ph; y++)
        for (unsigned x = 0; x < pw; x++)
          for (unsigned c = 0; c < channels; c++) {
            unsigned got = readback[((size_t)y * pw + x) * channels + c];
            unsigned want = data[(size_t)y * stride + (size_t)x * channels + c];
            unsigned diff = got > want ? got - want : want - got;
            if (diff) bad++;
            if (diff > max_diff) max_diff = diff;
          }
      fprintf(stderr, "[EGL-GPU-VERIFY] plane=%u %ux%u bad=%u/%u max_diff=%u\n", plane, pw, ph,
              bad, pw * ph * channels, max_diff);
      if (bad) {
        fprintf(stderr, "[EGL-GPU-VERIFY] sample want=(%u,%u) got=(%u,%u)\n",
                data[0], data[1], readback[0], readback[1]);
        if (plane)
          fprintf(stderr, "[EGL-GPU-VERIFY] sample want=(%u,%u) got=(%u,%u)\n",
                  data[stride], data[stride + 1], readback[pw * 2], readback[pw * 2 + 1]);
      }
      free(readback);
    }
  }
  if (getenv("GLPROCDBG")) {
    GLenum e = glGetError();
    GLint w = 0, h = 0, ifmt = 0;
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &h);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_INTERNAL_FORMAT, &ifmt);
    fprintf(stderr, "[EGL-TEX-POST] plane=%u err=%#x size=%dx%d ifmt=%#x gpu=%d\n", plane, e, w, h,
            ifmt, gpu_imported);
  }
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (frame) {
    CVPixelBufferUnlockBaseAddress((CVPixelBufferRef)frame, kCVPixelBufferLock_ReadOnly);
    eom_video_token_release(frame);
  }
  return texture;
}

/* Routes the supported fixed-function subset to the CGL context. Returns 1
 * when the operation was handled by the hardware path. */
/* Core profiles dropped the luminance/alpha texture formats, but SDL
 * uploads YUV planes with them. Map to single/dual-channel formats and
 * reproduce the old sampling with a texture swizzle. */
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_TEXTURE_SWIZZLE_R
#define GL_TEXTURE_SWIZZLE_R 0x8E42
#define GL_TEXTURE_SWIZZLE_G 0x8E43
#define GL_TEXTURE_SWIZZLE_B 0x8E44
#define GL_TEXTURE_SWIZZLE_A 0x8E45
#endif

static void core_tex_formats(GLint *internal, GLenum *format, int has_internal) {
  int swz = 0; /* 1 luminance, 2 luminance-alpha, 3 alpha, 4 intensity */
  if (has_internal && internal) {
    switch (*internal) {
    case GL_LUMINANCE:
    case 1: *internal = GL_R8; swz = 1; break;
    case GL_LUMINANCE_ALPHA:
    case 2: *internal = GL_RG8; swz = 2; break;
    case GL_ALPHA: *internal = GL_R8; swz = 3; break;
    case GL_INTENSITY: *internal = GL_R8; swz = 4; break;
    case 3: *internal = GL_RGB8; break;
    case 4: *internal = GL_RGBA8; break;
    default: break;
    }
  }
  switch (*format) {
  case GL_LUMINANCE:
  case GL_INTENSITY:
  case GL_ALPHA: *format = GL_RED; break;
  case GL_LUMINANCE_ALPHA: *format = GL_RG; break;
  default: break;
  }
  if (!swz)
    return;
  GLint tex = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
  if (!tex)
    return;
  GLint r = GL_RED, g = GL_RED, b = GL_RED, a = GL_ONE;
  if (swz == 2) {
    a = GL_GREEN;
  } else if (swz == 3) {
    r = g = b = GL_ZERO;
    a = GL_RED;
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, r);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, g);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, b);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, a);
}

static int hw_dispatch(elf_gl_call_t *c, int64_t *result) {
  double *d = c->d;
  int64_t *i = c->i;
  if (g_core_mode && legacy_only_op(c->op, i))
    leave_core_mode(c->op);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[GL-HW-OP] op=%u state=%d\n", c->op, hw_state);
  switch (c->op) {
  case GL_OP_VIEWPORT: {
    int width = (int)d[2], height = (int)d[3];
    g_viewport[0] = (int)d[0]; g_viewport[1] = (int)d[1];
    g_viewport[2] = width; g_viewport[3] = height;
    if (eom_glx_is_current()) {
      if (width > 0 && height > 0) { hw_w = width; hw_h = height; }
      glViewport((GLint)d[0], (GLint)d[1], (GLsizei)width, (GLsizei)height);
      *result = 0;
      return 1;
    }
    if (g_core_mode) {
      /* The EGL drawable can grow after make-current: track the X11 window
       * bounds for the core FBO, but keep the app's viewport coordinates. */
      uint32_t bw = 0, bh = 0;
      if (xwindow && eom_x11_window_bounds_refresh((uint64_t)xwindow, &bw, &bh) &&
          bw && bh && ((int)bw != core_w || (int)bh != core_h)) {
        GLint bound = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
        if (core_resize((int)bw, (int)bh) && bound && (GLuint)bound != core_fbo) {
          void (*bind_fb)(GLenum, GLuint) =
              (void (*)(GLenum, GLuint))resolve_gl_proc("glBindFramebuffer");
          if (bind_fb)
            bind_fb(GL_FRAMEBUFFER, (GLuint)bound);
        }
      }
      glViewport((GLint)d[0], (GLint)d[1], (GLsizei)width, (GLsizei)height);
      *result = 0;
      return 1;
    }
    if (!hw_init(width, height))
      return 0;
    glViewport(0, 0, width, height);
    *result = 0;
    return 1;
  }
  case GL_OP_CLEAR:
    if (hw_state != 1)
      return 0;
    /* The guest's glClearColor is forwarded as its own op (default is
     * transparent black, like OpenGL); do not override it here. Forward the
     * caller's mask: clearing depth on a color-only clear would also hide
     * geometry the app expects to keep. */
    glClear((GLbitfield)i[0]);
    *result = 0;
    return 1;
  case GL_OP_MAKECURRENT:
    xwindow = (Window)(uintptr_t)i[0];
    if (i[1])
      g_glx_visual_hint = (unsigned long)i[1];
    if (!i[0]) {
      if (eom_glx_is_current()) {
        eom_glx_release_current();
        gl_dispatch_aliases_refresh();
        hw_state = 0;
        *result = 1;
        return 1;
      }
      break;
    }
    if (native_make_current(0)) {
      *result = 1;
      return 1;
    }
    /* A legacy context request after a failed GL3+ attempt: go back to the
     * legacy CGL context (and its own FBO). */
    if (g_core_mode) {
      g_core_mode = 0;
      hw_state = 0;
      hw_fbo = 0;
      if (gl_ctx)
        CGLSetCurrentContext(gl_ctx);
    }
    /* Make the CGL context current here: guests issue GL calls before the
     * first glViewport. The window size is the initial render target. */
    hw_init(win_w > 0 ? win_w : 640, win_h > 0 ? win_h : 480);
    return 0; /* the common path performs the assignment */
  case GL_OP_MATRIXMODE:
    if (hw_state != 1)
      return 0;
    glMatrixMode((GLenum)i[0]);
    if (getenv("EOM_GL_CALLS")) {
      GLint mm = 0;
      glGetIntegerv(GL_MATRIX_MODE, &mm);
      fprintf(stderr, "[GL-MM] th=%p arg=%#llx mode=%#x\n", (void *)pthread_self(), (unsigned long long)i[0], (unsigned)mm);
    }
    break;
  case GL_OP_LOADIDENTITY:
    if (hw_state != 1)
      return 0;
    glLoadIdentity();
    break;
  case GL_OP_PUSHMATRIX:
    if (hw_state != 1)
      return 0;
    glPushMatrix();
    break;
  case GL_OP_POPMATRIX:
    if (hw_state != 1)
      return 0;
    glPopMatrix();
    break;
  case GL_OP_ROTATEF:
    if (hw_state != 1)
      return 0;
    glRotatef((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2], (GLfloat)d[3]);
    break;
  case GL_OP_TRANSLATEF:
    if (hw_state != 1)
      return 0;
    glTranslatef((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2]);
    break;
  case GL_OP_TRANSLATED:
    if (hw_state != 1)
      return 0;
    glTranslated(d[0], d[1], d[2]);
    break;
  case GL_OP_FRUSTUM:
    if (hw_state != 1)
      return 0;
    glFrustum(d[0], d[1], d[2], d[3], d[4], d[5]);
    break;
  case GL_OP_BEGIN:
    if (hw_state != 1)
      return 0;
    glBegin((GLenum)i[0]);
    break;
  case GL_OP_END:
    if (hw_state != 1)
      return 0;
    glEnd();
    break;
  case GL_OP_VERTEX3F:
    if (hw_state != 1)
      return 0;
    glVertex3f((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2]);
    break;
  case GL_OP_NORMAL3F:
    if (hw_state != 1)
      return 0;
    glNormal3f((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2]);
    break;
  case GL_OP_COLOR3F:
    if (hw_state != 1)
      return 0;
    glColor3f((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2]);
    for (int k = 0; k < 3; k++) {
      double scaled = d[k] * 255.0 + 0.5;
      hw_expected[k] = (unsigned char)(scaled < 0 ? 0 : scaled > 255 ? 255 : scaled);
    }
    hw_expected_valid = 1;
    break;
  case GL_OP_SHADMODEL:
    if (hw_state != 1)
      return 0;
    glShadeModel((GLenum)i[0]);
    break;
  case GL_OP_ENABLE:
  case GL_OP_DISABLE:
    if (hw_state != 1)
      return 0;
    if ((GLenum)i[0] == GL_LIGHTING)
      hw_lighting = c->op == GL_OP_ENABLE;
    if (c->op == GL_OP_ENABLE)
      glEnable((GLenum)i[0]);
    else
      glDisable((GLenum)i[0]);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-HW] %s(%#llx) depth_test=%d err=%d\n",
              c->op == GL_OP_ENABLE ? "enable" : "disable", (unsigned long long)i[0],
              (int)glIsEnabled(GL_DEPTH_TEST), (int)glGetError());
    break;
  case GL_OP_GENLISTS: {
    if (hw_state != 1)
      return 0;
    GLuint id = glGenLists((GLsizei)(i[0] > 0 ? i[0] : 1));
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-LIST] gen range=%lld -> id=%u\n", (long long)i[0], id);
    *result = (int64_t)id;
    return 1;
  }
  case GL_OP_NEWLIST:
    if (hw_state != 1)
      return 0;
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-LIST] new id=%lld mode=%#llx\n", (long long)i[0], (unsigned long long)i[1]);
    glNewList((GLuint)i[0], (GLenum)i[1]);
    break;
  case GL_OP_ENDLIST:
    if (hw_state != 1)
      return 0;
    glEndList();
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-LIST] end err=%d\n", (int)glGetError());
    break;
  case GL_OP_CALLLIST: {
    if (hw_state != 1)
      return 0;
    static int calls;
    if (getenv("ELFONMAC_DEBUG") && calls++ < 4)
      fprintf(stderr, "[GL-LIST] call id=%lld islist=%d\n", (long long)i[0],
              (int)glIsList((GLuint)i[0]));
    glCallList((GLuint)i[0]);
    break;
  }
  case GL_OP_DELETELISTS:
    if (hw_state != 1)
      return 0;
    glDeleteLists((GLuint)i[0], (GLsizei)i[1]);
    break;
  case GL_OP_LIGHTFV: {
    if (hw_state != 1 || !i[2])
      return 0;
    glLightfv((GLenum)i[0], (GLenum)i[1], (const GLfloat *)(uintptr_t)i[2]);
    break;
  }
  case GL_OP_MATERIALFV: {
    if (hw_state != 1)
      return 0;
    unsigned rgb = (unsigned)i[0];
    GLfloat color[4] = {(GLfloat)((rgb >> 16) & 255) / 255.0f, (GLfloat)((rgb >> 8) & 255) / 255.0f,
                        (GLfloat)(rgb & 255) / 255.0f, 1.0f};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, color);
    break;
  }
  case GL_OP_FLUSH:
    if (hw_state != 1)
      return 0;
    glFlush();
    break;
  case GL_OP_DRAWBUFFER:
    if (hw_state != 1)
      return 0;
    /* The bridge FBO has a single color attachment; a GLX default drawable
     * keeps the app's requested buffer (GL_BACK/GL_FRONT). */
    glDrawBuffer(eom_glx_is_current() ? (GLenum)i[0] : GL_COLOR_ATTACHMENT0_EXT);
    break;
  case GL_OP_GETSTRING: {
    if (hw_state != 1)
      return 0;
    const GLubyte *s = glGetString((GLenum)i[0]);
#if defined(__x86_64__)
    /* The generic entry-point bridge is ARM64-only here: advertising the
     * compat context's extension list makes legacy apps fetch entry points
     * the shim cannot provide (glActiveTextureARB, ...) and call NULL.
     * Keep the fixed-function path, which is fully bridged. */
    if ((GLenum)i[0] == GL_EXTENSIONS)
      s = (const GLubyte *)"";
#endif
    if (!s)
      s = (const GLubyte *)"";
    if ((GLenum)i[0] == GL_EXTENSIONS) {
      /* EGL images are implemented by the shim (see egl_shim.c). These two
       * names let mpv's dmabuf interop select the entry points we provide. */
      static char extensions[65536];
      snprintf(extensions, sizeof(extensions), "%s GL_OES_EGL_image GL_EXT_EGL_image_storage",
               (const char *)s);
      s = (const GLubyte *)extensions;
    }
    *result = (int64_t)(uintptr_t)s;
    return 1;
  }
  case GL_OP_GETINTEGERV: {
    if (hw_state != 1 || !i[1])
      return 0;
    GLint *out = (GLint *)(uintptr_t)i[1];
    switch ((GLenum)i[0]) {
    case 0x9126: /* GL_CONTEXT_PROFILE_MASK: Apple only has the legacy context
                  * or a core one, but Irrlicht's GL3 driver refuses a core
                  * profile outright. Report compatibility; fixed-function
                  * calls are still handled by the demotion/evidence logic. */
      *out = 0x2;
      break;
    case 0x821B: /* GL_CONTEXT_MAJOR_VERSION */
      *out = g_core_mode ? 4 : 2;
      break;
    case 0x821C: /* GL_CONTEXT_MINOR_VERSION */
      *out = 1;
      break;
    case 0x821E: /* GL_CONTEXT_FLAGS */
      *out = 0;
      break;
    default:
      glGetIntegerv((GLenum)i[0], out);
      if ((GLenum)i[0] == GL_NUM_EXTENSIONS)
        *out += 2; /* the two EGL-image names appended by glGetStringi */
      break;
    }
    break;
  }
  case GL_OP_SWAPBUFFERS:
    if (eom_glx_is_current()) {
      /* i[1] is the guest's drawable: follow it when it is not the window
       * that was made current (multi-window apps). i[0] is the guest
       * Display*, which is not a host Xlib pointer and is never used. */
      Window target = (Window)(uintptr_t)i[1];
      if (target && target != xwindow) {
        xwindow = target;
        native_make_current(g_core_mode);
      }
      *result = eom_glx_swap();
      return 1;
    }
    *result = hw_present();
    return 1;
  case GL_OP_GETFLOATV:
    if (hw_state != 1 || !i[1])
      return 0;
    glGetFloatv((GLenum)i[0], (GLfloat *)(uintptr_t)i[1]);
    break;
  case GL_OP_GETERROR:
    *result = (int64_t)glGetError();
    return 1;
  case GL_OP_LOADMATRIXF:
    if (hw_state != 1 || !i[0])
      return 0;
    glLoadMatrixf((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_MULTMATRIXF:
    if (hw_state != 1 || !i[0])
      return 0;
    glMultMatrixf((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_CLEARCOLOR:
    if (hw_state != 1)
      return 0;
    glClearColor((GLclampf)d[0], (GLclampf)d[1], (GLclampf)d[2], (GLclampf)d[3]);
    break;
  case GL_OP_CLEARDEPTH:
    if (hw_state != 1)
      return 0;
    glClearDepth(d[0]);
    break;
  case GL_OP_CLEARSTENCIL:
    if (hw_state != 1)
      return 0;
    glClearStencil((GLint)i[0]);
    break;
  case GL_OP_COLOR4UB: {
    if (hw_state != 1)
      return 0;
    unsigned p = (unsigned)i[0];
    glColor4ub((GLubyte)(p & 255), (GLubyte)((p >> 8) & 255), (GLubyte)((p >> 16) & 255),
               (GLubyte)((p >> 24) & 255));
    break;
  }
  case GL_OP_RECTF:
    if (hw_state != 1)
      return 0;
    glRectf((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2], (GLfloat)d[3]);
    break;
  case GL_OP_FRONTFACE:
    if (hw_state != 1)
      return 0;
    glFrontFace((GLenum)i[0]);
    break;
  case GL_OP_HINT:
    if (hw_state != 1)
      return 0;
    glHint((GLenum)i[0], (GLenum)i[1]);
    break;
  case GL_OP_ALPHAFUNC:
    if (hw_state != 1)
      return 0;
    glAlphaFunc((GLenum)i[0], (GLclampf)d[1]);
    break;
  case GL_OP_FOGF:
    if (hw_state != 1)
      return 0;
    glFogf((GLenum)i[0], (GLfloat)d[1]);
    break;
  case GL_OP_FOGFV:
    if (hw_state != 1 || !i[1])
      return 0;
    glFogfv((GLenum)i[0], (const GLfloat *)(uintptr_t)i[1]);
    break;
  case GL_OP_FOGI:
    if (hw_state != 1)
      return 0;
    glFogi((GLenum)i[0], (GLint)i[1]);
    break;
  case GL_OP_TEXENVF:
    if (hw_state != 1)
      return 0;
    glTexEnvf((GLenum)i[0], (GLenum)i[1], (GLfloat)d[2]);
    break;
  case GL_OP_TEXENVI:
    if (hw_state != 1)
      return 0;
    glTexEnvi((GLenum)i[0], (GLenum)i[1], (GLint)i[2]);
    break;
  case GL_OP_TEXPARAMETERF:
    if (hw_state != 1)
      return 0;
    glTexParameterf((GLenum)i[0], (GLenum)i[1], (GLfloat)d[2]);
    break;
  case GL_OP_TEXPARAMETERI:
    if (hw_state != 1)
      return 0;
    glTexParameteri((GLenum)i[0], (GLenum)i[1], (GLint)i[2]);
    break;
  case GL_OP_PIXELSTOREI:
    if (hw_state != 1)
      return 0;
    glPixelStorei((GLenum)i[0], (GLint)i[1]);
    break;
  case GL_OP_LINEWIDTH:
    if (hw_state != 1)
      return 0;
    glLineWidth((GLfloat)d[0]);
    break;
  case GL_OP_POINTSIZE:
    if (hw_state != 1)
      return 0;
    glPointSize((GLfloat)d[0]);
    break;
  case GL_OP_POLYGONMODE:
    if (hw_state != 1)
      return 0;
    glPolygonMode((GLenum)i[0], (GLenum)i[1]);
    break;
  case GL_OP_POLYGONOFFSET:
    if (hw_state != 1)
      return 0;
    glPolygonOffset((GLfloat)d[0], (GLfloat)d[1]);
    break;
  case GL_OP_SCISSOR:
    if (hw_state != 1)
      return 0;
    glScissor((GLint)i[0], (GLint)i[1], (GLsizei)i[2], (GLsizei)i[3]);
    break;
  case GL_OP_READPIXELS: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    glReadPixels((GLint)a[0], (GLint)a[1], (GLsizei)a[2], (GLsizei)a[3], (GLenum)a[4],
                 (GLenum)a[5], (void *)(uintptr_t)a[6]);
    break;
  }
  case GL_OP_COPYTEXSUBIMAGE2D: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    glCopyTexSubImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3], (GLint)a[4],
                        (GLint)a[5], (GLsizei)a[6], (GLsizei)a[7]);
    break;
  }
  case GL_OP_DRAWARRAYS:
    if (hw_state != 1)
      return 0;
    int converted = prepare_client_arrays(0, (GLint)i[1], (GLsizei)i[2], 0, NULL);
    glDrawArrays((GLenum)i[0], (GLint)i[1], (GLsizei)i[2]);
    if (converted)
      restore_client_buffers();
    if (getenv("EOM_GL_CALLS")) {
      unsigned char px[4] = {0, 0, 0, 0};
      glReadPixels(hw_w / 2, hw_h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
      fprintf(stderr, "[GL-DRAW] mode=%llu first=%lld count=%lld center=(%u,%u,%u) err=%#x\n",
              (unsigned long long)i[0], (long long)i[1], (long long)i[2], px[0], px[1], px[2],
              (unsigned)glGetError());
      static int geo_dumped;
      if (!geo_dumped) {
        geo_dumped = 1;
        extern int eom_vm_can_read(void *, size_t);
        fprintf(stderr, "[GL-GEO] viewport=%d,%d %dx%d ortho=%g,%g,%g,%g,%g,%g\n",
                g_viewport[0], g_viewport[1], g_viewport[2], g_viewport[3], g_ortho[0],
                g_ortho[1], g_ortho[2], g_ortho[3], g_ortho[4], g_ortho[5]);
        fprintf(stderr, "[GL-GEO] vptr size=%d type=%#x stride=%d ptr=%p tptr size=%d type=%#x "
                        "stride=%d ptr=%p\n",
                g_vp_size, g_vp_type, g_vp_stride, g_vp_ptr, g_tc_size, g_tc_type, g_tc_stride,
                g_tc_ptr);
        {
          GLboolean on = glIsEnabled(GL_TEXTURE_2D);
          GLint bind = 0, unit = 0, tw = 0, th = 0, tmin = 0, tfmt = 0, tenv = 0;
          glGetIntegerv(GL_TEXTURE_BINDING_2D, &bind);
          glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
          glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw);
          glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th);
          glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &tfmt);
          glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &tmin);
          glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &tenv);
          fprintf(stderr, "[GL-GEO] tex2d=%d bind=%d unit=%#x size=%dx%d ifmt=%#x min=%#x env=%#x\n",
                  (int)on, bind, (unsigned)unit, tw, th, (unsigned)tfmt, (unsigned)tmin,
                  (unsigned)tenv);
          GLint blend = 0, bsrc = 0, bdst = 0, prog = 0, depth = 0;
          blend = glIsEnabled(GL_BLEND);
          depth = glIsEnabled(GL_DEPTH_TEST);
          glGetIntegerv(GL_BLEND_SRC, &bsrc);
          glGetIntegerv(GL_BLEND_DST, &bdst);
          glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
          fprintf(stderr, "[GL-GEO] blend=%d src=%#x dst=%#x depth=%d prog=%d cptr=%p csize=%d "
                          "ctype=%#x cstride=%d\n",
                  blend, (unsigned)bsrc, (unsigned)bdst, depth, prog, g_c_ptr, g_c_size,
                  (unsigned)g_c_type, g_c_stride);
          if (g_c_ptr) {
            const unsigned char *cp = g_c_ptr;
            int cs = g_c_stride ? g_c_stride : g_c_size * 4;
            for (int k = 0; k < 6; k++, cp += cs)
              fprintf(stderr, "[GL-GEO] c%d = %u %u %u %u\n", k, cp[0], cp[1], cp[2], cp[3]);
          }
          {
            GLint cmask[4] = {0, 0, 0, 0}, afunc = 0, aref = 0;
            glGetIntegerv(GL_COLOR_WRITEMASK, cmask);
            glGetIntegerv(GL_ALPHA_TEST_FUNC, &afunc);
            glGetIntegerv(GL_ALPHA_TEST_REF, &aref);
            fprintf(stderr,
                    "[GL-GEO] mask=%d,%d,%d,%d alpha_test=%d func=%#x ref=%d stencil=%d "
                    "scissor=%d\n",
                    cmask[0], cmask[1], cmask[2], cmask[3], (int)glIsEnabled(GL_ALPHA_TEST),
                    (unsigned)afunc, aref, (int)glIsEnabled(GL_STENCIL_TEST),
                    (int)glIsEnabled(GL_SCISSOR_TEST));
            unsigned char block[32 * 32 * 4];
            glReadPixels(hw_w / 2 - 16, hw_h / 2 - 16, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, block);
            int nb = 0, distinct = 0;
            unsigned char seen[64][3];
            for (int q = 0; q < 32 * 32; q++) {
              unsigned char *px = block + q * 4;
              if (px[0] || px[1] || px[2])
                nb++;
              int dup = 0;
              for (int k = 0; k < distinct; k++)
                if (seen[k][0] == px[0] && seen[k][1] == px[1] && seen[k][2] == px[2])
                  dup = 1;
              if (!dup && distinct < 64) {
                seen[distinct][0] = px[0]; seen[distinct][1] = px[1]; seen[distinct][2] = px[2];
                distinct++;
              }
            }
            fprintf(stderr, "[GL-GEO] fbo32 nonblack=%d distinct=%d first=%u,%u,%u\n", nb,
                    distinct, block[0], block[1], block[2]);
            GLint mmode = 0;
            GLdouble proj[16] = {0}, mv[16] = {0};
            glGetIntegerv(GL_MATRIX_MODE, &mmode);
            glGetDoublev(GL_PROJECTION_MATRIX, proj);
            glGetDoublev(GL_MODELVIEW_MATRIX, mv);
            fprintf(stderr,
                    "[GL-GEO] matrix_mode=%#x proj=[%g %g %g %g | %g %g %g %g] mv=[%g %g %g %g]\n",
                    (unsigned)mmode, proj[0], proj[5], proj[10], proj[15], proj[12], proj[13],
                    proj[14], mv[0], mv[5], mv[10], mv[12], mv[13], mv[14]);
          }
          if (tw > 0 && th > 0) {
            unsigned char *tbuf = malloc((size_t)tw * (size_t)th * 4);
            if (tbuf) {
              glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, tbuf);
              size_t nb = 0;
              for (size_t q = 0; q < (size_t)tw * (size_t)th; q++)
                if (tbuf[q * 4] || tbuf[q * 4 + 1] || tbuf[q * 4 + 2])
                  nb++;
              fprintf(stderr, "[GL-GEO] tex nonblack=%zu/%zu first=%u,%u,%u center=%u,%u,%u\n", nb,
                      (size_t)tw * (size_t)th, tbuf[0], tbuf[1], tbuf[2],
                      tbuf[((size_t)(th / 2) * tw + tw / 2) * 4],
                      tbuf[((size_t)(th / 2) * tw + tw / 2) * 4 + 1],
                      tbuf[((size_t)(th / 2) * tw + tw / 2) * 4 + 2]);
              free(tbuf);
            }
          }
        }
        int vstride = g_vp_stride ? g_vp_stride : g_vp_size * 4;
        int tstride = g_tc_stride ? g_tc_stride : g_tc_size * 4;
        if (g_vp_ptr && vstride > 0) {
          for (int k = 0; k < 6; k++) {
            const float *q = (const float *)((const char *)g_vp_ptr + (size_t)k * vstride);
            fprintf(stderr, "[GL-GEO] v%d = %g %g %g\n", k, q[0], q[1], q[2]);
          }
        }
        if (g_tc_ptr && tstride > 0) {
          for (int k = 0; k < 6; k++) {
            const float *q = (const float *)((const char *)g_tc_ptr + (size_t)k * tstride);
            fprintf(stderr, "[GL-GEO] t%d = %g %g\n", k, q[0], q[1]);
          }
        }
      }
    }
    break;
  case GL_OP_DRAWELEMENTS: {
    if (hw_state != 1)
      return 0;
    const void *indices = (const void *)(uintptr_t)i[3];
    int converted = prepare_client_arrays(1, 0, (GLsizei)i[1], (GLenum)i[2], indices);
    int uploaded = upload_client_indices((GLenum)i[2], (GLsizei)i[1], indices);
    glDrawElements((GLenum)i[0], (GLsizei)i[1], (GLenum)i[2],
                   uploaded ? 0 : indices);
    if (converted || uploaded)
      restore_client_buffers();
    break;
  }
  case GL_OP_VERTEXPOINTER:
    if (hw_state != 1)
      return 0;
    g_vp_size=(GLint)i[0]; g_vp_type=(GLenum)i[1]; g_vp_stride=(GLsizei)i[2];
    g_vp_ptr=(const void *)(uintptr_t)i[3];
    glVertexPointer((GLint)i[0], (GLenum)i[1], (GLsizei)i[2], (const void *)(uintptr_t)i[3]);
    break;
  case GL_OP_COLORPOINTER:
    if (hw_state != 1)
      return 0;
    g_c_size=(GLint)i[0]; g_c_type=(GLenum)i[1]; g_c_stride=(GLsizei)i[2];
    g_c_ptr=(const void *)(uintptr_t)i[3];
    glColorPointer((GLint)i[0], (GLenum)i[1], (GLsizei)i[2], (const void *)(uintptr_t)i[3]);
    break;
  case GL_OP_NORMALPOINTER:
    if (hw_state != 1)
      return 0;
    glNormalPointer((GLenum)i[0], (GLsizei)i[1], (const void *)(uintptr_t)i[2]);
    break;
  case GL_OP_TEXCOORDPOINTER:
    if (hw_state != 1)
      return 0;
    g_tc_size=(GLint)i[0]; g_tc_type=(GLenum)i[1]; g_tc_stride=(GLsizei)i[2];
    g_tc_ptr=(const void *)(uintptr_t)i[3];
    glTexCoordPointer((GLint)i[0], (GLenum)i[1], (GLsizei)i[2], (const void *)(uintptr_t)i[3]);
    break;
  case GL_OP_ENABLECLIENTSTATE:
    if (hw_state != 1)
      return 0;
    glEnableClientState((GLenum)i[0]);
    break;
  case GL_OP_DISABLECLIENTSTATE:
    if (hw_state != 1)
      return 0;
    glDisableClientState((GLenum)i[0]);
    break;
  case GL_OP_COLOR4F:
    if (hw_state != 1)
      return 0;
    glColor4f((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2], (GLfloat)d[3]);
    break;
  case GL_OP_COLOR3FV:
    if (hw_state != 1 || !i[0])
      return 0;
    glColor3fv((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_COLOR4FV:
    if (hw_state != 1 || !i[0])
      return 0;
    glColor4fv((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_VERTEX2F:
    if (hw_state != 1)
      return 0;
    glVertex2f((GLfloat)d[0], (GLfloat)d[1]);
    break;
  case GL_OP_VERTEX3FV:
    if (hw_state != 1 || !i[0])
      return 0;
    glVertex3fv((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_NORMAL3FV:
    if (hw_state != 1 || !i[0])
      return 0;
    glNormal3fv((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_TEXCOORD2F:
    if (hw_state != 1)
      return 0;
    glTexCoord2f((GLfloat)d[0], (GLfloat)d[1]);
    break;
  case GL_OP_TEXCOORD2FV:
    if (hw_state != 1 || !i[0])
      return 0;
    glTexCoord2fv((const GLfloat *)(uintptr_t)i[0]);
    break;
  case GL_OP_MATERIALF:
    if (hw_state != 1)
      return 0;
    glMaterialf((GLenum)i[0], (GLenum)i[1], (GLfloat)d[2]);
    break;
  case GL_OP_LIGHTF:
    if (hw_state != 1)
      return 0;
    glLightf((GLenum)i[0], (GLenum)i[1], (GLfloat)d[2]);
    break;
  case GL_OP_LIGHTMODELFV:
    if (hw_state != 1 || !i[1])
      return 0;
    glLightModelfv((GLenum)i[0], (const GLfloat *)(uintptr_t)i[1]);
    break;
  case GL_OP_COLORMATERIAL:
    if (hw_state != 1)
      return 0;
    glColorMaterial((GLenum)i[0], (GLenum)i[1]);
    break;
  case GL_OP_GENTEXTURES:
    if (hw_state != 1 || !i[1])
      return 0;
    glGenTextures((GLsizei)i[0], (GLuint *)(uintptr_t)i[1]);
    break;
  case GL_OP_BINDTEXTURE:
    if (hw_state != 1)
      return 0;
    glBindTexture((GLenum)i[0], (GLuint)i[1]);
    break;
  case GL_OP_DELETETEXTURES:
    if (hw_state != 1 || !i[1])
      return 0;
    glDeleteTextures((GLsizei)i[0], (const GLuint *)(uintptr_t)i[1]);
    break;
  case GL_OP_TEXIMAGE2D: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    GLint ifmt = (GLint)a[2];
    GLenum fmt = (GLenum)a[6];
    core_tex_formats(&ifmt, &fmt, 1);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-TEX] image %dx%d ifmt=%#x->%#x fmt=%#x->%#x\n", (int)a[3], (int)a[4],
              (unsigned)a[2], (unsigned)ifmt, (unsigned)a[6], (unsigned)fmt);
    glTexImage2D((GLenum)a[0], (GLint)a[1], ifmt, (GLsizei)a[3], (GLsizei)a[4],
                 (GLint)a[5], fmt, (GLenum)a[7], (const void *)(uintptr_t)a[8]);
    break;
  }
  case GL_OP_TEXSUBIMAGE2D: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    GLint ifmt = 0;
    GLenum fmt = (GLenum)a[6];
    core_tex_formats(&ifmt, &fmt, 0);
    glTexSubImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3], (GLsizei)a[4],
                    (GLsizei)a[5], fmt, (GLenum)a[7], (const void *)(uintptr_t)a[8]);
    break;
  }
  case GL_OP_COMPRESSEDTEXSUBIMAGE2D: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    glCompressedTexSubImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3],
                             (GLsizei)a[4], (GLsizei)a[5], (GLenum)a[6], (GLsizei)a[7],
                             (const void *)(uintptr_t)a[8]);
    break;
  }
  case GL_OP_COMPRESSEDTEXIMAGE2D: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    if (glCompressedTexImage2D)
      glCompressedTexImage2D((GLenum)a[0], (GLint)a[1], (GLenum)a[2], (GLsizei)a[3],
                             (GLsizei)a[4], (GLint)a[5], (GLsizei)a[6],
                             (const void *)(uintptr_t)a[7]);
    break;
  }
  case GL_OP_GENERATEMIPMAP:
    if (hw_state == 1 && glGenerateMipmap)
      glGenerateMipmap((GLenum)i[0]);
    break;
  case GL_OP_TEXPARAMETERFV:
    if (hw_state != 1 || !i[2])
      return 0;
    glTexParameterfv((GLenum)i[0], (GLenum)i[1], (const GLfloat *)(uintptr_t)i[2]);
    break;
  case GL_OP_TEXPARAMETERIV:
    if (hw_state != 1 || !i[2])
      return 0;
    glTexParameteriv((GLenum)i[0], (GLenum)i[1], (const GLint *)(uintptr_t)i[2]);
    break;
  case GL_OP_BLENDFUNC:
    if (hw_state != 1)
      return 0;
    glBlendFunc((GLenum)i[0], (GLenum)i[1]);
    break;
  case GL_OP_DEPTHFUNC:
    if (hw_state != 1)
      return 0;
    glDepthFunc((GLenum)i[0]);
    break;
  case GL_OP_DEPTHMASK:
    if (hw_state != 1)
      return 0;
    glDepthMask((GLboolean)i[0]);
    break;
  case GL_OP_CULLFACE:
    if (hw_state != 1)
      return 0;
    glCullFace((GLenum)i[0]);
    break;
  case GL_OP_STENCILFUNC:
    if (hw_state != 1)
      return 0;
    glStencilFunc((GLenum)i[0], (GLint)i[1], (GLuint)i[2]);
    break;
  case GL_OP_STENCILOP:
    if (hw_state != 1)
      return 0;
    glStencilOp((GLenum)i[0], (GLenum)i[1], (GLenum)i[2]);
    break;
  case GL_OP_STENCILMASK:
    if (hw_state != 1)
      return 0;
    glStencilMask((GLuint)i[0]);
    break;
  case GL_OP_COLORMASK: {
    if (hw_state != 1)
      return 0;
    unsigned p = (unsigned)i[0];
    glColorMask((GLboolean)(p & 255), (GLboolean)((p >> 8) & 255),
                (GLboolean)((p >> 16) & 255), (GLboolean)((p >> 24) & 255));
    break;
  }
  case GL_OP_FINISH:
    if (hw_state != 1)
      return 0;
    glFinish();
    break;
  case GL_OP_READBUFFER:
    if (hw_state != 1)
      return 0;
    glReadBuffer((GLenum)i[0]);
    break;
  case GL_OP_PUSHATTRIB:
    if (hw_state != 1)
      return 0;
    glPushAttrib((GLbitfield)i[0]);
    break;
  case GL_OP_POPATTRIB:
    if (hw_state != 1)
      return 0;
    glPopAttrib();
    break;
  case GL_OP_MULTMATRIXD:
    if (hw_state != 1 || !i[0])
      return 0;
    glMultMatrixd((const GLdouble *)(uintptr_t)i[0]);
    break;
  case GL_OP_LOADMATRIXD:
    if (hw_state != 1 || !i[0])
      return 0;
    glLoadMatrixd((const GLdouble *)(uintptr_t)i[0]);
    break;
  case GL_OP_ORTHO:
    if (hw_state != 1)
      return 0;
    for (int k = 0; k < 6; k++) g_ortho[k] = d[k];
    if (getenv("EOM_GL_CALLS")) {
      GLint mm = 0;
      glGetIntegerv(GL_MATRIX_MODE, &mm);
      fprintf(stderr, "[GL-ORTHO] th=%p mode=%#x args=%g,%g,%g,%g\n", (void *)pthread_self(), (unsigned)mm, d[0],
              d[1], d[2], d[3]);
    }
    glOrtho(d[0], d[1], d[2], d[3], d[4], d[5]);
    break;
  case GL_OP_SCALEF:
    if (hw_state != 1)
      return 0;
    glScalef((GLfloat)d[0], (GLfloat)d[1], (GLfloat)d[2]);
    break;
  case GL_OP_COLOR3D:
    if (hw_state != 1)
      return 0;
    glColor3d(d[0], d[1], d[2]);
    break;
  case GL_OP_COLOR3UB:
    if (hw_state != 1)
      return 0;
    glColor3ub((GLubyte)((uint64_t)i[0] & 255), (GLubyte)(((uint64_t)i[0] >> 8) & 255),
               (GLubyte)(((uint64_t)i[0] >> 16) & 255));
    break;
  case GL_OP_COLOR4UBV:
    if (hw_state != 1 || !i[0])
      return 0;
    glColor4ubv((const GLubyte *)(uintptr_t)i[0]);
    break;
  case GL_OP_GETTEXIMAGE: {
    if (hw_state != 1 || !i[0])
      return 0;
    const int64_t *a = (const int64_t *)(uintptr_t)i[0];
    glGetTexImage((GLenum)a[0], (GLint)a[1], (GLenum)a[2], (GLenum)a[3],
                  (void *)(uintptr_t)a[4]);
    break;
  }
  case GL_OP_TEXCOORD2I:
    if (hw_state != 1)
      return 0;
    glTexCoord2i((GLint)i[0], (GLint)i[1]);
    break;
  case GL_OP_TEXENVFV:
    if (hw_state != 1 || !i[2])
      return 0;
    glTexEnvfv((GLenum)i[0], (GLenum)i[1], (const GLfloat *)(uintptr_t)i[2]);
    break;
  case GL_OP_VERTEX2D:
    if (hw_state != 1)
      return 0;
    glVertex2d(d[0], d[1]);
    break;
  case GL_OP_GENERIC:
    if (hw_state != 1 || !i[0])
      return 0;
    *result = gl_generic_call((uint64_t *)(uintptr_t)i[0]);
    return 1;
  case GL_OP_GENERIC_STUB:
    *result = (int64_t)(uintptr_t)make_stub((const char *)(uintptr_t)i[0],
                                           (void *)(uintptr_t)i[1]);
    return 1;
  case GL_OP_CREATE_CONTEXT:
    if (glx_wanted() && xdisplay) {
      *result = 1; /* created per drawable at make-current time */
      return 1;
    }
    *result = core_create_context();
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-CORE] create context -> %lld\n", (long long)*result);
    return 1;
  case GL_OP_EGL_MAKECURRENT: {
    if (!i[0]) { /* release current */
      if (eom_glx_is_current()) {
        eom_glx_release_current();
        gl_dispatch_aliases_refresh();
        hw_state = 0;
      }
      *result = 1;
      return 1;
    }
    /* i[1] marks a pbuffer/surfaceless EGL surface: its handle is not an XID,
     * so it must never reach Xlib. Render offscreen at the last window size. */
    int offscreen = i[1] != 0;
    if (!offscreen)
      xwindow = (Window)(uintptr_t)i[0];
    uint32_t ww = win_w > 0 ? (uint32_t)win_w : 640;
    uint32_t hh = win_h > 0 ? (uint32_t)win_h : 480;
    int bounds = 0;
    if (!offscreen) {
      bounds = eom_x11_window_bounds((uint64_t)xwindow, &ww, &hh);
      if (!bounds) {
        ww = win_w > 0 ? (uint32_t)win_w : 640;
        hh = win_h > 0 ? (uint32_t)win_h : 480;
      }
    }
    win_w = (int)ww;
    win_h = (int)hh;
    if (g_legacy_demoted) {
      /* The app already proved it is fixed-function: never go back to core. */
      if (hw_state != 1)
        hw_init(win_w, win_h);
      *result = hw_state == 1;
      return 1;
    }
    if (!offscreen && native_make_current(1)) {
      *result = 1;
      return 1;
    }
    *result = core_make_current(win_w, win_h);
    if (getenv("EOM_GL_CALLS")) {
      GLint mm = 0;
      GLdouble pr[16] = {0}, mvd[16] = {0};
      glGetIntegerv(GL_MATRIX_MODE, &mm);
      glGetDoublev(GL_PROJECTION_MATRIX, pr);
      glGetDoublev(GL_MODELVIEW_MATRIX, mvd);
      fprintf(stderr, "[GL-MC] win=%#lx mode=%#x proj0=%g mv0=%g mv5=%g mv12=%g\n",
              (unsigned long)xwindow, (unsigned)mm, pr[0], mvd[0], mvd[5], mvd[12]);
    }
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[GL-EGL] makecurrent win=%#lx offscreen=%d bounds=%d %dx%d ok=%lld\n",
              (unsigned long)xwindow, offscreen, bounds, win_w, win_h, (long long)*result);
    return 1;
  }
  case GL_OP_EGL_SWAP:
    if (eom_glx_is_current()) {
      *result = eom_glx_swap();
      return 1;
    }
    /* The X11 drawable may have been resized without an app viewport call:
     * present the whole (resized) drawable, as a real EGL surface would. */
    if (g_core_mode && xwindow) {
      uint32_t bw = 0, bh = 0;
      if (eom_x11_window_bounds_refresh((uint64_t)xwindow, &bw, &bh) && bw && bh)
        core_resize((int)bw, (int)bh);
    }
    *result = hw_present();
    return 1;
  case GL_OP_EGL_IMAGE_TEXTURE:
    *result = (int64_t)egl_image_texture((GLenum)i[0], (uint64_t)i[1]);
    return 1;
  default:
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[GL-OP-UNKNOWN] op=%u a0=%#llx a1=%#llx\n", c->op,
              (unsigned long long)i[0], (unsigned long long)i[1]);
    return 0;
  }
  if (getenv("ELFONMAC_DEBUG")) {
    GLenum e = glGetError();
    if (e)
      fprintf(stderr, "[GL-OP-ERR] op=%u err=%#x\n", c->op, e);
  }
  *result = 0;
  return 1;
}

static _Thread_local uint64_t glx_current[3];

int64_t elf_gl_dispatch(elf_gl_call_t *c) {
  if (!c) return 0;
  if (c->op == GL_OP_GLX_CURRENT)
    return (uint64_t)c->i[0] < 3 ? (int64_t)glx_current[c->i[0]] : 0;
  if (c->op == GL_OP_GLX_BIND) {
    if (!c->i[2]) {
      if (eom_glx_is_current()) {
        eom_glx_release_current();
        gl_dispatch_aliases_refresh();
        hw_state = 0;
      } else if (hw_enabled() && CGLSetCurrentContext(NULL) != kCGLNoError) {
        return 0;
      }
    }
    for (size_t i = 0; i < 3; i++)
      glx_current[i] = (uint64_t)c->i[i];
    return 1;
  }
  elf_gl_init();
  if (hw_enabled() || eom_glx_is_current()) {
    int64_t result = 0;
    /* CGL is not thread-safe and several guest threads can reach the
     * bridge: serialize the host GL calls. */
    static pthread_mutex_t gl_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&gl_lock);
    int handled = hw_dispatch(c, &result);
    pthread_mutex_unlock(&gl_lock);
    if (handled) {
      if (getenv("EOM_GL_CALLS"))
        fprintf(stderr, "[GL-OP] op=%u a0=%#llx a1=%#llx -> %lld\n", c->op,
                (unsigned long long)c->i[0], (unsigned long long)c->i[1],
                (long long)result);
      return result;
    }
  }
  double *d = c->d;
  int64_t *i = c->i;
  switch (c->op) {
    case GL_OP_CLEAR: if(!sw_ready)sw_ready=glsw_init(640,480); glsw_clear(); break;
    case GL_OP_VIEWPORT: {
      if(d[2]>=1 && d[2]<=8192 && d[3]>=1 && d[3]<=8192 &&
         glsw_init((int)d[2],(int)d[3]))sw_ready=1;
      break;
    }
    case GL_OP_MATRIXMODE: glsw_matrix((int)i[0]); break;
    case GL_OP_LOADIDENTITY: glsw_identity(); break;
    case GL_OP_PUSHMATRIX: glsw_push(); break;
    case GL_OP_POPMATRIX: glsw_pop(); break;
    case GL_OP_ROTATEF: {
      int ax = (d[1] >= d[2] && d[1] >= d[3]) ? 0 :
               (d[2] >= d[3]) ? 1 : 2;
      glsw_rotate(ax,d[0]); break;
    }
    case GL_OP_TRANSLATEF: case GL_OP_TRANSLATED:
      glsw_translate(d[0],d[1],d[2]); break;
    case GL_OP_FRUSTUM: glsw_frustum(d[0],d[1],d[2],d[3],d[4],d[5]); break;
    case GL_OP_BEGIN: glsw_begin((int)i[0]); break;
    case GL_OP_END: glsw_end(); break;
    case GL_OP_VERTEX3F: glsw_vertex(d[0],d[1],d[2]); break;
    case GL_OP_NORMAL3F: break;
    case GL_OP_COLOR3F: glsw_color(d[0],d[1],d[2]); break;
    case GL_OP_SHADMODEL: break;
    case GL_OP_GENLISTS:
      if(i[0]<=0 || i[0]>=64)return 0;
      return glsw_alloclists((int)i[0]);
    case GL_OP_NEWLIST: glsw_genlist((int)i[0]); break;
    case GL_OP_ENDLIST: glsw_endlist(); break;
    case GL_OP_CALLLIST: glsw_calllist((int)i[0]); break;
    case GL_OP_DELETELISTS:
      if(i[0]>0 && i[0]<64 && i[1]>0)
        for(int k=(int)i[0];k<64 && k-i[0]<i[1];k++)glsw_deletelist(k);
      break;
    case GL_OP_ENABLE: case GL_OP_DISABLE: break;
    case GL_OP_LIGHTFV: break;
    case GL_OP_MATERIALFV: {
      uint32_t rgb=(uint32_t)i[0];
      glsw_material3(((rgb>>16)&255)/255.0,((rgb>>8)&255)/255.0,
                     (rgb&255)/255.0);
      break;
    }
    case GL_OP_GETSTRING: return 0;
    case GL_OP_DRAWBUFFER: case GL_OP_FLUSH: break;
    case GL_OP_GETINTEGERV: if(i[1]) *(int *)(uintptr_t)i[1]=0; break;
    case GL_OP_MAKECURRENT:
      if(!i[0]) { set_window(0); return 1; }
      if(!xdisplay)return 0;
      if(!sw_ready)sw_ready=glsw_init(640,480);
      if(!sw_ready)return 0;
      set_window((Window)(uintptr_t)i[0]);
      return 1;
    case GL_OP_SWAPBUFFERS: return present();
    default: break;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Ponte X11 para o host: o shim X11 encaminha operacoes basics aqui.  */
int64_t elf_x11_call(uint64_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
  elf_gl_init();
  if (op == 0)
    return xdisplay != NULL;
  if (!xdisplay)
    return 0;
  switch (op) {
  case 1: /* cria janela: x,y,w,h */
    set_window(XCreateSimpleWindow(xdisplay, DefaultRootWindow(xdisplay), (int)a0, (int)a1,
                                  (unsigned int)a2, (unsigned int)a3, 2, 0, 0));
    win_w = (int)a2;
    win_h = (int)a3;
    win_owned = 1;
    bounds_valid = 0;
    XFlush(xdisplay);
    return (int64_t)xwindow;
  case 2: /* mapeia */
    XMapWindow(xdisplay, xwindow);
    XFlush(xdisplay);
    return 1;
  case 3:
    XFlush(xdisplay);
    return 1;
  case 4: /* proximo evento: copia 32 bytes para a0 */
    for (;;) {
      if (!XPending(xdisplay))
        return 0;
      XEvent ev;
      XNextEvent(xdisplay, &ev);
      /* Completions do anel MIT-SHM sao do presenter, nao do convidado. */
      if (eom_x11_present_event(xdisplay, &ev))
        continue;
      if (ev.type == ConfigureNotify || ev.type == DestroyNotify)
        bounds_valid = 0;
      memcpy((void *)(uintptr_t)a0, &ev, sizeof(XEvent));
      return 1;
    }
  case 5:
    if (xwindow)
      XDestroyWindow(xdisplay, xwindow);
    set_window(0);
    return 1;
  case 6: {
    uint64_t window = a0;
    uint32_t width = (uint32_t)a2;
    uint32_t height = (uint32_t)a3;
    size_t size = (size_t)width * height * 4;
    if (!a1 || !width || !height || width > 4096 || height > 4096 || size / 4 / width != height ||
        !eom_opencl_guest_range((uintptr_t)a1, size, 0))
      return 0;
    return eom_x11_present_rgba(window, (const uint8_t *)(uintptr_t)a1, width, height);
  }
  default:
    return 0;
  }
}

/* Vulkan guests reach the X11 helpers without ever loading the GL shim, so
 * make sure the host connection opened by --x11 is wired up on demand. */
static int ensure_xdisplay(void) {
  if (!xdisplay && (host_display || getenv("EOM_X11")))
    elf_gl_init();
  return xdisplay != NULL;
}

static int window_bounds_query(uint64_t window, uint32_t *width,
                               uint32_t *height, int refresh) {
  if (!ensure_xdisplay() || !window || !width || !height)
    return 0;
  if (!refresh && bounds_valid && bounds_window == window &&
      bounds_hits++ < BOUNDS_CACHE_HITS) {
    *width = bounds_width;
    *height = bounds_height;
    return 1;
  }
  if (!refresh && win_owned && (uint64_t)xwindow == window && win_w > 0 && win_h > 0) {
    *width = (uint32_t)win_w;
    *height = (uint32_t)win_h;
    bounds_window = window;
    bounds_width = *width;
    bounds_height = *height;
    bounds_valid = 1;
    bounds_hits = 0;
    return 1;
  }
  /* --gl with the real guest libX11: the window was created by another X
   * client on the same server, so ask the server for its geometry. A window
   * can be destroyed between makecurrent and swap: a BadDrawable must not
   * reach Xlib's default handler (which exits the process). */
  Window root;
  int x, y;
  unsigned int w = 0, h = 0, border = 0, depth = 0;
  XErrorHandler old_handler = XSetErrorHandler(x11_quiet_error);
  g_x11_quiet_error = 0;
  Status ok = XGetGeometry(xdisplay, (Window)window, &root, &x, &y, &w, &h,
                           &border, &depth);
  XSync(xdisplay, False);
  XSetErrorHandler(old_handler);
  if (!ok || g_x11_quiet_error)
    return 0;
  if (!w || !h || w > 4096 || h > 4096)
    return 0;
  if (refresh && getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[BOUNDS] refresh win=%#llx -> %ux%u\n",
            (unsigned long long)window, w, h);
  *width = w;
  *height = h;
  bounds_window = window;
  bounds_width = w;
  bounds_height = h;
  bounds_valid = 1;
  bounds_hits = 0;
  return 1;
}

int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height) {
  return window_bounds_query(window, width, height, 0);
}

/* Resize tracking cannot use the short-lived cache or the size recorded at
 * window creation: right after the app resized its window both are stale. */
int eom_x11_window_bounds_refresh(uint64_t window, uint32_t *width, uint32_t *height) {
  return window_bounds_query(window, width, height, 1);
}

static uint8_t mask_to_channel(unsigned long pixel, unsigned long mask) {
  if (!mask)
    return 0;
  unsigned shift = (unsigned)__builtin_ctzl(mask);
  unsigned long range = mask >> shift;
  return (uint8_t)((((pixel & mask) >> shift) * 255 + range / 2) / range);
}

int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width, uint32_t height) {
  uint32_t window_width = 0, window_height = 0;
  if (!pixels || !eom_x11_window_bounds(window, &window_width, &window_height) ||
      width > window_width || height > window_height || !ensure_xdisplay()) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[X11-PRESENT] early return win=%#llx req=%ux%u have=%ux%u pixels=%p "
                      "xdisplay=%p\n",
              (unsigned long long)window, width, height, window_width, window_height,
              (const void *)pixels, (void *)xdisplay);
    return 0;
  }

  if (!eom_x11_present_window(xdisplay, (Window)window, pixels, width, height))
    return 0;
  if (!getenv("EOM_PRESENT_VERIFY"))
    return 1;
  /* Diagnostico opt-in: nunca leia de volta um quadro em producao. */
  XSync(xdisplay, False);
  XImage *readback = XGetImage(xdisplay, (Window)window, (int)(width / 2), (int)(height / 2), 1, 1,
                               AllPlanes, ZPixmap);
  int matches = 0;
  if (readback) {
    const uint8_t *expected = pixels + ((size_t)(height / 2) * width + width / 2) * 4;
    unsigned long actual = XGetPixel(readback, 0, 0);
    matches = mask_to_channel(actual, readback->red_mask) == expected[0] &&
              mask_to_channel(actual, readback->green_mask) == expected[1] &&
              mask_to_channel(actual, readback->blue_mask) == expected[2];
    if (!matches)
      fprintf(stderr, "[X11-PRESENT] mismatch win=%#llx size=%ux%u expected=(%u,%u,%u) actual=%#lx "
                      "masks=(%#lx,%#lx,%#lx)\n",
              (unsigned long long)window, width, height, expected[0], expected[1], expected[2],
              actual, readback->red_mask, readback->green_mask, readback->blue_mask);
    XDestroyImage(readback);
  } else {
    fprintf(stderr, "[X11-PRESENT] XGetImage failed win=%#llx size=%ux%u\n",
            (unsigned long long)window, width, height);
  }
  return matches;
}

int eom_x11_present_argb32(uint64_t window, const uint8_t *pixels, uint32_t width,
                           uint32_t height) {
  uint32_t window_width = 0, window_height = 0;
  if (!pixels || !eom_x11_window_bounds(window, &window_width, &window_height) ||
      width > window_width || height > window_height || !ensure_xdisplay())
    return 0;
  return eom_x11_present_window_fmt(xdisplay, (Window)window, pixels, width, height, width * 4,
                                    EOM_X11_FMT_ARGB32);
}

/* Chamada GL com argumentos em registradores (shim register-based). */
int64_t elf_gl_regcall(uint32_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                       uint64_t a5) {
  elf_gl_call_t c;
  memset(&c, 0, sizeof(c));
  c.op = op;
  c.i[0] = (int64_t)a0;
  c.i[1] = (int64_t)a1;
  c.i[2] = (int64_t)a2;
  c.i[3] = (int64_t)a3;
  c.i[4] = (int64_t)a4;
  c.i[5] = (int64_t)a5;
  for (int k = 0; k < 6; k++)
    memcpy(&c.d[k], &c.i[k], sizeof(double));
  return elf_gl_dispatch(&c);
}
