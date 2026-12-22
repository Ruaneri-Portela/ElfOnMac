/*
 * glx_backend.c - contexto GLX nativo no XQuartz instalado.
 *
 * O XQuartz nao e modificado: usamos apenas a biblioteca cliente libGL.1.dylib,
 * como qualquer aplicacao X11. O swap do drawable e hardware-acelerado e
 * dispensa o readback/XPutImage do bridge CGL.
 *
 * Dois fatos medidos guiam o desenho:
 *  - OpenGL.framework e o libGL do XQuartz nao compartilham dispatch para um
 *    contexto GLX; opengl.c resolve todos os entry points GL pelo handle desta
 *    biblioteca enquanto este backend esta corrente (gl_dispatch_aliases.h).
 *  - O libGL do XQuartz depende do libX11 instalado com o XQuartz. Misturar
 *    com outro libX11 no mesmo processo corrompe o estado da extensao GLX
 *    (glXQueryVersion devolve 0.0). Por isso o GLX usa uma conexao propria,
 *    aberta pela Xlib do proprio XQuartz; os XIDs sao globais no servidor e a
 *    janela do convidado continua valida nessa conexao.
 */
#include "glx_backend.h"

#include "gpu_caps.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EOM_GLX_MAX_CONTEXTS 16

/* The host build uses the project's minimal GLX header, which omits the
 * FBConfig and ARB-create-context constants. Values from the GLX 1.3/ARB
 * registry; the real XQuartz header defines the same ones. */
#ifndef GLX_VISUAL_ID
#define GLX_VISUAL_ID 0x800B
#endif
#ifndef GLX_DRAWABLE_TYPE
#define GLX_DRAWABLE_TYPE 0x8010
#endif
#ifndef GLX_WINDOW_BIT
#define GLX_WINDOW_BIT 0x1
#endif
#ifndef GLX_RENDER_TYPE
#define GLX_RENDER_TYPE 0x8011
#endif
#ifndef GLX_RGBA_BIT
#define GLX_RGBA_BIT 0x1
#endif
#ifndef GLX_RGBA_TYPE
#define GLX_RGBA_TYPE 0x8014
#endif
#ifndef GLX_DEPTH_SIZE
#define GLX_DEPTH_SIZE 12
#endif
#ifndef GLX_STENCIL_SIZE
#define GLX_STENCIL_SIZE 13
#endif
#ifndef GLX_RED_SIZE
#define GLX_RED_SIZE 8
#endif
#ifndef GLX_ALPHA_SIZE
#define GLX_ALPHA_SIZE 11
#endif
#ifndef GLX_DOUBLEBUFFER
#define GLX_DOUBLEBUFFER 5
#endif
#ifndef GLX_CONTEXT_MAJOR_VERSION_ARB
#define GLX_CONTEXT_MAJOR_VERSION_ARB 0x2091
#endif
#ifndef GLX_CONTEXT_MINOR_VERSION_ARB
#define GLX_CONTEXT_MINOR_VERSION_ARB 0x2092
#endif
#ifndef GLX_CONTEXT_FLAGS_ARB
#define GLX_CONTEXT_FLAGS_ARB 0x2094
#endif
#ifndef GLX_CONTEXT_PROFILE_MASK_ARB
#define GLX_CONTEXT_PROFILE_MASK_ARB 0x9126
#endif
#ifndef GLX_CONTEXT_CORE_PROFILE_BIT_ARB
#define GLX_CONTEXT_CORE_PROFILE_BIT_ARB 0x1
#endif
#ifndef GLX_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB
#define GLX_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB 0x2
#endif

typedef struct {
  Display *dpy;
  Window win;         /* application drawable requested by the guest */
  GLXContext ctx;
  GLXDrawable drawable; /* drawable the context is currently bound to */
  Window temp_win;    /* internal drawable used before win exists */
  Window overlay;     /* child drawable created on the GLX connection */
  int overlay_w, overlay_h;
  int overlay_viewable; /* last observed map_state == IsViewable */
  int parent_viewable;  /* last observed map_state of the application window */
  int width, height;
  int core;
  int used;
} glx_context_slot;

static void *g_glx_lib;
static void *g_xlib_lib;
/* Dedicated GLX connection, opened with the XQuartz Xlib. */
static Display *g_glx_dpy;
/* Caller's connection (the ElfOnMac presenter connection), diagnostics only. */
static Display *g_app_dpy;
static int g_glx_checked;
static int g_glx_ready;
static int g_glx_mode = EOM_GLX_AUTO;
static glx_context_slot g_slots[EOM_GLX_MAX_CONTEXTS];
static pthread_mutex_t g_glx_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread int tls_slot = -1;
static char g_last_error[192];
static char g_renderer[128];
static char g_version[128];
static uint64_t g_swap_frames, g_swap_start_ns;
/* EOM_GLX_SWAP_TRACE=1 logs every swap (geometry, map state, timing, checksum).
 * Cached at init: the swap path must not call getenv per frame. */
static int g_trace_swaps;
static int g_swap_sync = 1; /* XSync after swap: swap completion before the next frame */
/* Windows created on the GLX connection: their creator shares the GLX Xlib. */
#define EOM_GLX_OWNED_WINDOWS 8
static Window g_owned_windows[EOM_GLX_OWNED_WINDOWS];

/* GLX entry points. */
static XVisualInfo *(*p_choose_visual)(Display *, int, int *);
static int (*p_query_extension)(Display *, int *, int *);
static GLXFBConfig *(*p_get_fbconfigs)(Display *, int, int *);
static int (*p_get_fbconfig_attrib)(Display *, GLXFBConfig, int, int *);
static GLXContext (*p_create_new_context)(Display *, GLXFBConfig, int, GLXContext, int);
static GLXContext (*p_create_context)(Display *, XVisualInfo *, GLXContext, int);
static GLXContext (*p_create_context_attribs)(Display *, GLXFBConfig, GLXContext, int,
                                             const int *);
static int (*p_make_current)(Display *, GLXDrawable, GLXContext);
static void (*p_destroy_context)(Display *, GLXContext);
static void (*p_swap_buffers)(Display *, GLXDrawable);
static GLXContext (*p_get_current_context)(void);
static GLXDrawable (*p_get_current_drawable)(void);
static int (*p_is_direct)(Display *, GLXContext);
static int (*p_query_version)(Display *, int *, int *);
static const char *(*p_query_extensions_string)(Display *, int);
static void *(*p_get_proc_address)(const char *);
static int (*p_query_drawable)(Display *, GLXDrawable, int, unsigned int *);

/* Xlib entry points of the XQuartz libX11, used for the GLX connection. */
static Display *(*x_open_display)(const char *);
static int (*x_close_display)(Display *);
static XErrorHandler (*x_set_error_handler)(XErrorHandler);
static int (*x_sync)(Display *, Bool);
static Status (*x_get_window_attributes)(Display *, Window, XWindowAttributes *);
static VisualID (*x_visual_id_from_visual)(Visual *);
static Visual *(*x_default_visual)(Display *, int);
static int (*x_default_screen)(Display *);
static XVisualInfo *(*x_get_visual_info)(Display *, long, XVisualInfo *, int *);
static int (*x_free)(void *);
static int (*x_init_threads)(void);
static Window (*x_create_window)(Display *, Window, int, int, unsigned, unsigned, unsigned,
                                 int, unsigned, Visual *, unsigned long,
                                 XSetWindowAttributes *);
static int (*x_map_window)(Display *, Window);
static int (*x_destroy_window)(Display *, Window);
static Colormap (*x_create_colormap)(Display *, Window, Visual *, int);
static Window (*x_root_window)(Display *);
static int (*x_flush)(Display *);
static int (*x_default_depth)(Display *, int);
static int (*x_translate_coordinates)(Display *, Window, Window, int, int, int *, int *,
                                     Window *);

static const char *glx_mode_name(int mode) {
  return mode == EOM_GLX_OFF ? "off" : mode == EOM_GLX_ON ? "on" : "auto";
}

static int glx_mode_from_env(void) {
  const char *v = getenv("EOM_GLX_NATIVE");
  if (!v || !*v)
    return EOM_GLX_AUTO;
  if (!strcmp(v, "0") || !strcmp(v, "off") || !strcmp(v, "no"))
    return EOM_GLX_OFF;
  return EOM_GLX_ON;
}

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_last_error, sizeof(g_last_error), fmt, ap);
  va_end(ap);
}

const char *eom_glx_last_error(void) { return g_last_error; }
const char *eom_glx_renderer(void) { return g_renderer[0] ? g_renderer : NULL; }
const char *eom_glx_version(void) { return g_version[0] ? g_version : NULL; }

/* Scoped X error handler on the GLX connection. XSetErrorHandler is global
 * per Xlib image; the backend serializes its GLX calls with g_glx_lock. */
static int g_probe_xerror;
static int probe_error_handler(Display *dpy, XErrorEvent *ev) {
  (void)dpy;
  g_probe_xerror = ev->error_code;
  return 0;
}

/* GLX loses rendering silently when the drawable was created by a different
 * libX11 image than the one libGL uses (measured: glXMakeCurrent succeeds but
 * the read buffer is GL_NONE and pixels are discarded). The backend therefore
 * only accepts drawables from the Xlib that libGL itself loaded. */
static int same_xlib_image(void) {
  Dl_info glx_info = {0}, app_info = {0};
  if (!x_open_display || !dladdr((void *)x_open_display, &glx_info))
    return 0;
  if (!dladdr((void *)XOpenDisplay, &app_info))
    return 0;
  return glx_info.dli_fbase == app_info.dli_fbase;
}

static int load_glx_symbol(void **out, const char *name) {
  *out = dlsym(g_glx_lib, name);
  if (!*out && p_get_proc_address)
    *out = p_get_proc_address(name);
  return *out != NULL;
}

static int load_x_symbol(void **out, const char *name) {
  *out = g_xlib_lib ? dlsym(g_xlib_lib, name) : NULL;
  return *out != NULL;
}

/* Opens the dedicated GLX connection with the XQuartz Xlib. The authority and
 * socket handling mirrors elf_gl_init: in rooted mode the guest-visible paths
 * are not usable by host Xlib. */
static int open_glx_connection(void) {
  if (g_glx_dpy)
    return 1;
  /* Sharing the application's connection is the default when both use the
   * same Xlib image: XQuartz renders GLX output into a drawable only when the
   * GLX context lives on that drawable's connection. Measured with a window on
   * the app connection: separate connection -> swap displayed nothing;
   * same connection -> swap displayed the rendered frame. Set
   * EOM_GLX_USE_APP_DPY=0 to keep the old dedicated connection for debugging
   * (rendering still works, presentation does not). */
  const char *use_app = getenv("EOM_GLX_USE_APP_DPY");
  if ((!use_app || strcmp(use_app, "0")) && g_app_dpy && same_xlib_image()) {
    g_glx_dpy = g_app_dpy;
    return 1;
  }
  if (!g_xlib_lib || !x_open_display) {
    /* No separate XQuartz Xlib: only safe if the process shares one Xlib. */
    g_glx_dpy = g_app_dpy;
    return g_glx_dpy != NULL;
  }
  const char *display = getenv("EOM_X11_HOST_SOCKET");
  if (!display || !*display)
    display = getenv("DISPLAY");
  char *saved_auth = NULL;
  const char *host_auth = getenv("EOM_X11_HOST_AUTHORITY");
  if (host_auth && *host_auth) {
    const char *auth = getenv("XAUTHORITY");
    if (auth)
      saved_auth = strdup(auth);
    setenv("XAUTHORITY", host_auth, 1);
  }
  if (x_init_threads)
    x_init_threads();
  g_glx_dpy = x_open_display(display);
  if (saved_auth) {
    setenv("XAUTHORITY", saved_auth, 1);
    free(saved_auth);
  }
  if (!g_glx_dpy) {
    set_error("cannot open a GLX connection to %s", display ? display : "(default)");
    return 0;
  }
  return 1;
}

int eom_glx_init(Display *dpy) {
  pthread_mutex_lock(&g_glx_lock);
  if (g_glx_checked) {
    int ready = g_glx_ready;
    pthread_mutex_unlock(&g_glx_lock);
    return ready;
  }
  g_glx_checked = 1;
  g_app_dpy = dpy;
  g_glx_mode = glx_mode_from_env();
  g_trace_swaps = getenv("EOM_GLX_SWAP_TRACE") != NULL;
  {
    const char *sync = getenv("EOM_GLX_SWAP_SYNC");
    if (sync && (!strcmp(sync, "0") || !strcmp(sync, "off")))
      g_swap_sync = 0;
  }
  if (g_glx_mode == EOM_GLX_OFF) {
    set_error("disabled by EOM_GLX_NATIVE=0");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  if (!dpy) {
    set_error("no X display");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  const char *explicit_path = getenv("EOM_GLX_LIBRARY");
  const char *candidates[] = {explicit_path, "/opt/X11/lib/libGL.1.dylib", "libGL.1.dylib",
                              "libGL.dylib"};
  const char *last_error = "no candidate";
  char loaded_path[1024] = "";
  for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]) && !g_glx_lib; i++) {
    if (!candidates[i] || !*candidates[i])
      continue;
    g_glx_lib = dlopen(candidates[i], RTLD_NOW | RTLD_LOCAL);
    if (g_glx_lib)
      snprintf(loaded_path, sizeof(loaded_path), "%s", candidates[i]);
    else {
      const char *e = dlerror();
      last_error = e ? e : "unknown";
      if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))
        fprintf(stderr, "[EOM-GLX] dlopen(%s) failed: %s\n", candidates[i], last_error);
    }
  }
  if (!g_glx_lib) {
    set_error("libGL not found: %s", last_error);
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  int ok = load_glx_symbol((void **)&p_query_extension, "glXQueryExtension") &&
           load_glx_symbol((void **)&p_get_proc_address, "glXGetProcAddressARB") &&
           load_glx_symbol((void **)&p_choose_visual, "glXChooseVisual") &&
           load_glx_symbol((void **)&p_get_fbconfigs, "glXGetFBConfigs") &&
           load_glx_symbol((void **)&p_get_fbconfig_attrib, "glXGetFBConfigAttrib") &&
           load_glx_symbol((void **)&p_create_new_context, "glXCreateNewContext") &&
           load_glx_symbol((void **)&p_create_context, "glXCreateContext") &&
           load_glx_symbol((void **)&p_make_current, "glXMakeCurrent") &&
           load_glx_symbol((void **)&p_destroy_context, "glXDestroyContext") &&
           load_glx_symbol((void **)&p_swap_buffers, "glXSwapBuffers") &&
           load_glx_symbol((void **)&p_get_current_context, "glXGetCurrentContext") &&
           load_glx_symbol((void **)&p_get_current_drawable, "glXGetCurrentDrawable") &&
           load_glx_symbol((void **)&p_query_version, "glXQueryVersion") &&
           load_glx_symbol((void **)&p_query_extensions_string, "glXQueryExtensionsString");
  if (ok)
    load_glx_symbol((void **)&p_is_direct, "glXIsDirect");
  if (ok)
    load_glx_symbol((void **)&p_query_drawable, "glXQueryDrawable");
  if (ok)
    load_glx_symbol((void **)&p_create_context_attribs, "glXCreateContextAttribsARB");
  if (!ok) {
    set_error("libGL is missing required GLX entry points");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  /* The Xlib beside the GLX library keeps both halves of the GLX state in the
   * same Xlib image. */
  {
    char xlib_path[1200];
    char *slash = strrchr(loaded_path, '/');
    if (slash)
      snprintf(xlib_path, sizeof(xlib_path), "%.*s/libX11.6.dylib",
               (int)(slash - loaded_path), loaded_path);
    else
      snprintf(xlib_path, sizeof(xlib_path), "libX11.6.dylib");
    g_xlib_lib = dlopen(xlib_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_xlib_lib)
      g_xlib_lib = dlopen("libX11.6.dylib", RTLD_NOW | RTLD_LOCAL);
    load_x_symbol((void **)&x_open_display, "XOpenDisplay");
    load_x_symbol((void **)&x_close_display, "XCloseDisplay");
    load_x_symbol((void **)&x_set_error_handler, "XSetErrorHandler");
    load_x_symbol((void **)&x_sync, "XSync");
    load_x_symbol((void **)&x_get_window_attributes, "XGetWindowAttributes");
    load_x_symbol((void **)&x_visual_id_from_visual, "XVisualIDFromVisual");
    load_x_symbol((void **)&x_default_visual, "XDefaultVisual");
    load_x_symbol((void **)&x_default_screen, "XDefaultScreen");
    load_x_symbol((void **)&x_get_visual_info, "XGetVisualInfo");
    load_x_symbol((void **)&x_free, "XFree");
    load_x_symbol((void **)&x_init_threads, "XInitThreads");
    load_x_symbol((void **)&x_create_window, "XCreateWindow");
    load_x_symbol((void **)&x_map_window, "XMapWindow");
    load_x_symbol((void **)&x_destroy_window, "XDestroyWindow");
    load_x_symbol((void **)&x_create_colormap, "XCreateColormap");
    load_x_symbol((void **)&x_root_window, "XDefaultRootWindow");
    load_x_symbol((void **)&x_flush, "XFlush");
    load_x_symbol((void **)&x_default_depth, "XDefaultDepth");
    load_x_symbol((void **)&x_translate_coordinates, "XTranslateCoordinates");
  }
  if (!open_glx_connection()) {
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  int err = 0, ev = 0;
  int ext = p_query_extension(g_glx_dpy, &err, &ev);
  if (!ext) {
    set_error("server does not advertise the GLX extension");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  int major = 0, minor = 0;
  if (p_query_version)
    p_query_version(g_glx_dpy, &major, &minor);
  if (major == 0) {
    set_error("GLX extension present but not initialized (version 0.0); "
              "XQuartz libGL needs its own libX11");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  g_glx_ready = 1;
  eom_gpu_caps_note_x11(1);
  if (g_trace_swaps) {
    XWindowAttributes root_attr = {0};
    Window root = x_root_window ? x_root_window(g_glx_dpy) : 0;
    if (root && x_get_window_attributes &&
        x_get_window_attributes(g_glx_dpy, root, &root_attr))
      fprintf(stderr, "[EOM-GLX] X root %#lx %dx%d screen=%d\n", (unsigned long)root,
              root_attr.width, root_attr.height,
              x_default_screen ? x_default_screen(g_glx_dpy) : 0);
  }
  if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))
    fprintf(stderr, "[EOM-GLX] libGL=%s GLX %d.%d mode=%s extensions=%s\n", loaded_path, major,
            minor, glx_mode_name(g_glx_mode),
            p_query_extensions_string ? p_query_extensions_string(g_glx_dpy, 0) : "?");
  pthread_mutex_unlock(&g_glx_lock);
  return 1;
}

/* The guest may issue glXMakeCurrent before its own Xlib connection has
 * flushed the window creation, so a cross-connection lookup can see
 * BadWindow for a window that is about to exist. Query with a scoped error
 * handler and a short bounded retry instead of letting Xlib's default
 * handler exit the process. */
static int window_attributes(Display *dpy, Window win, XWindowAttributes *attr) {
  for (int attempt = 0; attempt < 20; attempt++) {
    g_probe_xerror = 0;
    XErrorHandler old = x_set_error_handler ? x_set_error_handler(probe_error_handler)
                                            : XSetErrorHandler(probe_error_handler);
    Status ok = x_get_window_attributes ? x_get_window_attributes(dpy, win, attr)
                                        : XGetWindowAttributes(dpy, win, attr);
    if (x_sync)
      x_sync(dpy, False);
    else
      XSync(dpy, False);
    if (x_set_error_handler)
      x_set_error_handler(old);
    else
      XSetErrorHandler(old);
    if (ok && !g_probe_xerror && attr->visual)
      return 1;
    usleep(1000);
  }
  return 0;
}

/* Matches the drawable's visual against the server's FBConfigs. A context
 * made current on a window with a different visual raises BadMatch, so a
 * missing exact match is a hard failure, not a guess. visual_hint is the
 * visual the guest shim selected when the window itself is not queryable yet. */
static GLXFBConfig choose_config(Display *dpy, Window win, unsigned long visual_hint) {
  XWindowAttributes attr;
  VisualID target = 0;
  int screen = x_default_screen ? x_default_screen(dpy) : DefaultScreen(dpy);
  if (window_attributes(dpy, win, &attr)) {
    target = x_visual_id_from_visual ? x_visual_id_from_visual(attr.visual)
                                     : XVisualIDFromVisual(attr.visual);
    screen = XScreenNumberOfScreen(attr.screen);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,
              "[EOM-GLX] win=%#lx attr %dx%d+%d+%d depth=%d class=%d map=%d visual=%#lx "
              "cmap=%#lx border=%d override=%d backing=%d\n",
              (unsigned long)win, attr.width, attr.height, attr.x, attr.y, attr.depth,
              attr.class, attr.map_state, (unsigned long)target,
              (unsigned long)attr.colormap, attr.border_width, attr.override_redirect,
              attr.backing_store);
  } else if (visual_hint) {
    XVisualInfo tmpl = {.visualid = visual_hint};
    int found = 0;
    XVisualInfo *vi = x_get_visual_info ? x_get_visual_info(dpy, VisualIDMask, &tmpl, &found)
                                       : XGetVisualInfo(dpy, VisualIDMask, &tmpl, &found);
    if (vi && found) {
      target = vi->visualid;
      screen = vi->screen;
    }
    if (vi)
      (x_free ? x_free : XFree)(vi);
  }
  if (!target) {
    Visual *dv = x_default_visual ? x_default_visual(dpy, screen) : DefaultVisual(dpy, screen);
    target = (x_visual_id_from_visual ? x_visual_id_from_visual(dv) : XVisualIDFromVisual(dv));
  }
  int count = 0;
  GLXFBConfig *configs = p_get_fbconfigs(dpy, screen, &count);
  if (!configs)
    return NULL;
  GLXFBConfig best = NULL;
  int best_score = -1;
  for (int i = 0; i < count; i++) {
    int visual = 0, drawable = 0, rgba = 0, depth = 0, stencil = 0, red = 0, alpha = 0,
        doublebuf = 0;
    p_get_fbconfig_attrib(dpy, configs[i], GLX_VISUAL_ID, &visual);
    if ((VisualID)visual != target)
      continue;
    p_get_fbconfig_attrib(dpy, configs[i], GLX_DRAWABLE_TYPE, &drawable);
    if (!(drawable & GLX_WINDOW_BIT))
      continue;
    p_get_fbconfig_attrib(dpy, configs[i], GLX_RENDER_TYPE, &rgba);
    if (!(rgba & GLX_RGBA_BIT))
      continue;
    p_get_fbconfig_attrib(dpy, configs[i], GLX_DEPTH_SIZE, &depth);
    p_get_fbconfig_attrib(dpy, configs[i], GLX_STENCIL_SIZE, &stencil);
    p_get_fbconfig_attrib(dpy, configs[i], GLX_RED_SIZE, &red);
    p_get_fbconfig_attrib(dpy, configs[i], GLX_ALPHA_SIZE, &alpha);
    p_get_fbconfig_attrib(dpy, configs[i], GLX_DOUBLEBUFFER, &doublebuf);
    int score = (doublebuf ? 8 : 0) + (depth >= 24 ? 4 : depth >= 16 ? 2 : 0) +
                (stencil >= 8 ? 2 : 0) + (red >= 8 ? 2 : 0) + (alpha >= 8 ? 1 : 0);
    if (score > best_score) {
      best_score = score;
      best = configs[i];
    }
  }
  (x_free ? x_free : XFree)(configs);
  if (!best)
    set_error("no GLX FBConfig matches visual %#lx", (unsigned long)target);
  return best;
}

/* Syncs the GLX connection under the probe handler and returns the X error
 * code seen since the last reset (0 = none). Debug aid for context setup. */
static int probe_sync(Display *dpy) {
  g_probe_xerror = 0;
  XErrorHandler old = x_set_error_handler ? x_set_error_handler(probe_error_handler)
                                          : XSetErrorHandler(probe_error_handler);
  if (x_sync)
    x_sync(dpy, False);
  else
    XSync(dpy, False);
  if (x_set_error_handler)
    x_set_error_handler(old);
  else
    XSetErrorHandler(old);
  return g_probe_xerror;
}

static glx_context_slot *slot_for(Display *dpy, Window win, int core) {
  glx_context_slot *free_slot = NULL;
  for (int i = 0; i < EOM_GLX_MAX_CONTEXTS; i++) {
    glx_context_slot *s = &g_slots[i];
    if (s->used && s->dpy == dpy && s->win == win && s->core == core)
      return s;
    if (!s->used && !free_slot)
      free_slot = s;
  }
  return free_slot;
}

static void capture_strings(void) {
  typedef const unsigned char *(*get_string_t)(unsigned);
  get_string_t get_string = (get_string_t)dlsym(g_glx_lib, "glGetString");
  if (!get_string && p_get_proc_address)
    get_string = (get_string_t)p_get_proc_address("glGetString");
  if (!get_string)
    return;
  const unsigned char *renderer = get_string(0x1F01 /* GL_RENDERER */);
  const unsigned char *version = get_string(0x1F02 /* GL_VERSION */);
  const unsigned char *vendor = get_string(0x1F00 /* GL_VENDOR */);
  if (renderer)
    snprintf(g_renderer, sizeof(g_renderer), "%s", (const char *)renderer);
  if (version)
    snprintf(g_version, sizeof(g_version), "%s", (const char *)version);
  if (vendor)
    eom_gpu_caps_set_renderer((const char *)vendor, g_renderer, g_version);
  int hardware = renderer && !strstr((const char *)renderer, "Software") &&
                 !strstr((const char *)renderer, "swrast");
  eom_gpu_caps_note_glx(1, p_is_direct && p_is_direct(g_glx_dpy, p_get_current_context()),
                       hardware);
}

/* Binds the slot's context to a drawable with scoped X error handling. */
static int bind_drawable(glx_context_slot *slot, GLXDrawable drawable) {
  g_probe_xerror = 0;
  XErrorHandler old = x_set_error_handler ? x_set_error_handler(probe_error_handler)
                                          : XSetErrorHandler(probe_error_handler);
  int made = p_make_current(slot->dpy, drawable, slot->ctx);
  if (x_sync)
    x_sync(slot->dpy, False);
  else
    XSync(slot->dpy, False);
  if (x_set_error_handler)
    x_set_error_handler(old);
  else
    XSetErrorHandler(old);
  if (!made || g_probe_xerror)
    return 0;
  slot->drawable = drawable;
  return 1;
}

/* The guest window belongs to the guest's own X11 connection (its real Linux
 * libX11 talks to XQuartz over the socket), while GLX runs on the connection
 * opened by ElfOnMac. XQuartz displays GLX output only for drawables created
 * on the GLX connection (measured), so presentation targets an override-redirect
 * child of the guest window, created here, sized to its client area. The child
 * selects no events and has an empty input shape when XShape is available, so
 * the guest keeps receiving all input. Returns 0 when the parent is not
 * viewable or the child cannot be created. */
static Window overlay_ensure(glx_context_slot *slot, XWindowAttributes *wa) {
  Display *dpy = slot->dpy;
  if (!dpy || !slot->win || !wa || !wa->visual || wa->width <= 0 || wa->height <= 0)
    return 0;
  if (!slot->overlay) {
    XSetWindowAttributes swa = {0};
    swa.colormap = wa->colormap;
    swa.background_pixel = 0;
    swa.border_pixel = 0;
    swa.override_redirect = True;
    swa.event_mask = 0;
    slot->overlay = XCreateWindow(
        dpy, slot->win, 0, 0, (unsigned)wa->width, (unsigned)wa->height, 0, wa->depth,
        InputOutput, wa->visual,
        CWColormap | CWBackPixel | CWBorderPixel | CWOverrideRedirect | CWEventMask, &swa);
    if (!slot->overlay)
      return 0;
    int shape_event = 0, shape_error = 0;
    if (XShapeQueryExtension(dpy, &shape_event, &shape_error))
      XShapeCombineRectangles(dpy, slot->overlay, ShapeInput, 0, 0, NULL, 0, ShapeSet,
                              Unsorted);
    XMapWindow(dpy, slot->overlay);
    XFlush(dpy);
    /* The map is asynchronous: drawing/swap before the overlay is viewable
     * can be lost, which made presentation intermittent. Wait (bounded) for
     * IsViewable, exactly once at creation. */
    int viewable = 0;
    for (int attempt = 0; attempt < 500; attempt++) {
      XWindowAttributes child;
      if (XGetWindowAttributes(dpy, slot->overlay, &child) && child.map_state == IsViewable) {
        viewable = 1;
        break;
      }
      usleep(1000);
      XSync(dpy, False);
    }
    slot->overlay_viewable = viewable;
    slot->overlay_w = wa->width;
    slot->overlay_h = wa->height;
    if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT") || g_trace_swaps)
      fprintf(stderr,
              "[EOM-GLX] overlay %#lx on guest window %#lx %dx%d parent_map=%d "
              "viewable=%d wait_ms=%d\n",
              (unsigned long)slot->overlay, (unsigned long)slot->win, wa->width, wa->height,
              wa->map_state, viewable, viewable ? 0 : 500);
  } else if (slot->overlay_w != wa->width || slot->overlay_h != wa->height) {
    XResizeWindow(dpy, slot->overlay, (unsigned)wa->width, (unsigned)wa->height);
    /* The resize must be processed before the next swap targets the new
     * geometry; re-read the server's view instead of trusting the request. */
    XSync(dpy, False);
    XWindowAttributes child;
    if (XGetWindowAttributes(dpy, slot->overlay, &child)) {
      slot->overlay_w = child.width;
      slot->overlay_h = child.height;
      slot->overlay_viewable = child.map_state == IsViewable;
    } else {
      slot->overlay_w = wa->width;
      slot->overlay_h = wa->height;
    }
    if (getenv("ELFONMAC_DEBUG") || g_trace_swaps)
      fprintf(stderr, "[EOM-GLX] overlay %#lx resized to %dx%d viewable=%d\n",
              (unsigned long)slot->overlay, slot->overlay_w, slot->overlay_h,
              slot->overlay_viewable);
  }
  /* The server can unmap the child behind the backend's back (parent
   * withdrawn and re-mapped, window-manager transition). Swapping into an
   * unmapped drawable is silently lost, so re-validate when the parent
   * becomes viewable again instead of trusting the state recorded at
   * creation. The check runs on that transition only: a per-swap round trip
   * would tax every frame. */
  int parent_viewable = wa->map_state == IsViewable;
  if (slot->overlay && parent_viewable && !slot->parent_viewable) {
    XWindowAttributes child;
    int have_child = XGetWindowAttributes(dpy, slot->overlay, &child) != 0;
    if (have_child && child.map_state != IsViewable) {
      XMapWindow(dpy, slot->overlay);
      XFlush(dpy);
      int viewable = 0;
      for (int attempt = 0; attempt < 500; attempt++) {
        if (XGetWindowAttributes(dpy, slot->overlay, &child) &&
            child.map_state == IsViewable) {
          viewable = 1;
          break;
        }
        usleep(1000);
        XSync(dpy, False);
      }
      slot->overlay_viewable = viewable;
      if (getenv("ELFONMAC_DEBUG") || g_trace_swaps)
        fprintf(stderr, "[EOM-GLX] overlay %#lx re-mapped viewable=%d wait_ms=%d\n",
                (unsigned long)slot->overlay, viewable, viewable ? 0 : 500);
    } else if (have_child) {
      slot->overlay_viewable = child.map_state == IsViewable;
    }
  }
  slot->parent_viewable = parent_viewable;
  return slot->overlay;
}

static void overlay_destroy(glx_context_slot *slot) {
  if (slot->overlay && slot->dpy) {
    XDestroyWindow(slot->dpy, slot->overlay);
    XFlush(slot->dpy);
  }
  slot->overlay = 0;
  slot->overlay_w = slot->overlay_h = 0;
}

/* Internal drawable with the context's visual, used only while the guest's
 * window has not reached the server. Switching the drawable of the same
 * context later preserves all GL state. */
static Window ensure_temp_window(glx_context_slot *slot, unsigned long visual_hint) {
  if (slot->temp_win)
    return slot->temp_win;
  Display *dpy = slot->dpy;
  int screen = x_default_screen ? x_default_screen(dpy) : DefaultScreen(dpy);
  XVisualInfo tmpl = {.visualid = visual_hint};
  int found = 0;
  XVisualInfo *vi = visual_hint && x_get_visual_info
                        ? x_get_visual_info(dpy, VisualIDMask, &tmpl, &found)
                        : NULL;
  Visual *visual = vi ? vi->visual
                      : (x_default_visual ? x_default_visual(dpy, screen)
                                          : DefaultVisual(dpy, screen));
  int depth = vi ? vi->depth
                 : (x_default_depth ? x_default_depth(dpy, screen)
                                    : DefaultDepth(dpy, screen));
  Colormap cmap = x_create_colormap ? x_create_colormap(dpy, x_root_window(dpy), visual,
                                                        AllocNone)
                                    : None;
  XSetWindowAttributes swa = {0};
  swa.colormap = cmap;
  swa.border_pixel = 0;
  int w = slot->width > 0 ? slot->width : 1;
  int h = slot->height > 0 ? slot->height : 1;
  slot->temp_win = x_create_window
                       ? x_create_window(dpy, x_root_window(dpy), 0, 0, (unsigned)w,
                                         (unsigned)h, 0, depth, InputOutput, visual,
                                         CWColormap | CWBorderPixel, &swa)
                       : 0;
  if (slot->temp_win && x_map_window) {
    x_map_window(dpy, slot->temp_win);
    if (x_flush)
      x_flush(dpy);
  }
  if (vi)
    (x_free ? x_free : XFree)(vi);
  return slot->temp_win;
}

int eom_glx_make_current(Display *dpy, Window win, int core_request) {
  return eom_glx_make_current_visual(dpy, win, core_request, 0);
}

int eom_glx_make_current_visual(Display *dpy, Window win, int core_request,
                               unsigned long visual_hint) {
  if (!eom_glx_init(dpy) || !win)
    return 0;
  int owned = 0;
  for (int i = 0; i < EOM_GLX_OWNED_WINDOWS; i++)
    if (g_owned_windows[i] == win)
      owned = 1;
  if (!owned && !same_xlib_image()) {
    set_error("GLX uses a different libX11 image than the X11 client; "
              "presentation into this drawable would be silently lost");
    return 0;
  }
  pthread_mutex_lock(&g_glx_lock);
  Display *gdp = g_glx_dpy;
  if (tls_slot >= 0) {
    glx_context_slot *cur = &g_slots[tls_slot];
    if (cur->dpy == gdp && cur->win == win && cur->core == (core_request != 0)) {
      pthread_mutex_unlock(&g_glx_lock);
      return 1;
    }
    p_make_current(gdp, None, NULL);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[EOM-GLX] released slot %d xerror=%d\n", tls_slot, probe_sync(gdp));
    tls_slot = -1;
  }
  glx_context_slot *slot = slot_for(gdp, win, core_request != 0);
  if (!slot) {
    set_error("context table full");
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  if (!slot->ctx) {
    GLXFBConfig config = choose_config(gdp, win, visual_hint);
    if (!config) {
      pthread_mutex_unlock(&g_glx_lock);
      return 0;
    }
    g_probe_xerror = 0;
    XErrorHandler old = x_set_error_handler ? x_set_error_handler(probe_error_handler)
                                            : XSetErrorHandler(probe_error_handler);
    if (core_request && p_create_context_attribs) {
      int attribs[] = {GLX_CONTEXT_MAJOR_VERSION_ARB, 4, GLX_CONTEXT_MINOR_VERSION_ARB, 1,
                       GLX_CONTEXT_PROFILE_MASK_ARB, GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
                       GLX_CONTEXT_FLAGS_ARB, GLX_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
      slot->ctx = p_create_context_attribs(gdp, config, NULL, True, attribs);
      if (!slot->ctx) {
        attribs[1] = 3;
        attribs[3] = 2;
        slot->ctx = p_create_context_attribs(gdp, config, NULL, True, attribs);
      }
    } else {
      /* The legacy glXCreateContext path is the configuration in which
       * CGLTexImageIOSurface2D interop was verified; prefer it for
       * non-core requests and keep glXCreateNewContext as a fallback. */
      XVisualInfo tmpl;
      int found = 0;
      VisualID vid = 0;
      XWindowAttributes wa;
      if (window_attributes(gdp, win, &wa))
        vid = (x_visual_id_from_visual ? x_visual_id_from_visual(wa.visual)
                                      : XVisualIDFromVisual(wa.visual));
      XVisualInfo *vi = NULL;
      if (vid && x_get_visual_info) {
        tmpl.visualid = vid;
        vi = x_get_visual_info(gdp, VisualIDMask, &tmpl, &found);
      }
      if (vi && found)
        slot->ctx = p_create_context(gdp, vi, NULL, True);
      if (vi)
        (x_free ? x_free : XFree)(vi);
      if (!slot->ctx)
        slot->ctx = p_create_new_context(gdp, config, GLX_RGBA_TYPE, NULL, True);
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[EOM-GLX] legacy ctx=%p pre-sync xerror=%d\n", (void *)slot->ctx,
                probe_sync(gdp));
    }
    if (x_sync)
      x_sync(gdp, False);
    else
      XSync(gdp, False);
    if (x_set_error_handler)
      x_set_error_handler(old);
    else
      XSetErrorHandler(old);
    if (!slot->ctx || g_probe_xerror) {
      set_error("GLX context creation failed (ctx=%p xerror=%d core=%d)", (void *)slot->ctx,
                g_probe_xerror, core_request);
      slot->ctx = NULL;
      pthread_mutex_unlock(&g_glx_lock);
      return 0;
    }
    slot->dpy = gdp;
    slot->win = win;
    slot->core = core_request != 0;
    uint32_t bw = 0, bh = 0;
    {
      XWindowAttributes wa;
      if (window_attributes(gdp, win, &wa)) {
        bw = (uint32_t)wa.width;
        bh = (uint32_t)wa.height;
      }
    }
    slot->width = (int)bw;
    slot->height = (int)bh;
    slot->used = 1;
  }
  /* Prefer the guest drawable. While it has not reached the server (the guest
   * Xlib may still be buffering the window creation), render into an internal
   * window; the swap switches the same context to the guest drawable once it
   * exists, preserving GL state. */
  XWindowAttributes wa;
  GLXDrawable initial = win;
  if (!window_attributes(gdp, win, &wa)) {
    initial = ensure_temp_window(slot, visual_hint);
    if (!initial) {
      set_error("no drawable available for GLX (window not on server yet)");
      pthread_mutex_unlock(&g_glx_lock);
      return 0;
    }
  } else if (!owned) {
    /* Guest window: present through an overlay owned by the GLX connection. */
    Window overlay = overlay_ensure(slot, &wa);
    if (overlay)
      initial = overlay;
  }
  if (slot->drawable != initial && !bind_drawable(slot, initial)) {
    set_error("glXMakeCurrent failed on %s drawable %#lx",
              initial == win ? "guest" : "internal", (unsigned long)initial);
    pthread_mutex_unlock(&g_glx_lock);
    return 0;
  }
  tls_slot = (int)(slot - g_slots);
  capture_strings();
  if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))
    fprintf(stderr, "[EOM-GLX] current win=%#lx core=%d renderer=%s version=%s\n",
            (unsigned long)win, slot->core, g_renderer, g_version);
  pthread_mutex_unlock(&g_glx_lock);
  return 1;
}

void eom_glx_release_current(void) {
  if (tls_slot < 0)
    return;
  pthread_mutex_lock(&g_glx_lock);
  glx_context_slot *slot = &g_slots[tls_slot];
  if (slot->dpy)
    p_make_current(slot->dpy, None, NULL);
  tls_slot = -1;
  pthread_mutex_unlock(&g_glx_lock);
}

static uint64_t monotonic_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t frame_checksum(const unsigned char *pixels, size_t bytes) {
  uint64_t hash = UINT64_C(0xcbf29ce484222325);
  for (size_t i = 0; i < bytes; i++) {
    hash ^= pixels[i];
    hash *= UINT64_C(0x100000001b3);
  }
  return hash;
}

int eom_glx_swap(void) {
  if (tls_slot < 0)
    return 0;
  glx_context_slot *slot = &g_slots[tls_slot];
  if (!slot->dpy || !slot->ctx)
    return 0;
  /* Keep the overlay (guest windows) or the window itself (owned drawables)
   * as the presentation target, tracking parent resizes. */
  Window target = slot->win;
  XWindowAttributes wa;
  if (!slot->win || !window_attributes(slot->dpy, slot->win, &wa))
    return 0; /* guest window gone: skip this frame */
  if (slot->overlay) {
    target = overlay_ensure(slot, &wa);
    if (!target)
      return 0;
  }
  if (slot->drawable != target) {
    if (!bind_drawable(slot, target))
      return 0;
    if (getenv("ELFONMAC_DEBUG") || getenv("EOM_GPU_REPORT"))
      fprintf(stderr, "[EOM-GLX] drawable switched to %#lx (window %#lx)\n",
              (unsigned long)target, (unsigned long)slot->win);
  }
  typedef void (*finish_t)(void);
  finish_t finish = (finish_t)eom_glx_resolve("glFinish");
  uint64_t frame_index = __atomic_load_n(&g_swap_frames, __ATOMIC_RELAXED);
  uint64_t t0 = monotonic_ns();
  if (finish)
    finish();
  uint64_t t1 = monotonic_ns();
  /* Opt-in verification: the X11 backing store does not contain GLX output,
   * so xwd/XGetImage cannot verify this path. Reads the back buffer and
   * reports non-black/colored pixel counts plus a checksum; EOM_PRESENT_DUMP
   * appends raw RGBA frames for offline inspection. */
  uint64_t checksum = 0;
  unsigned long nonblack = 0, colored = 0;
  int verify = getenv("EOM_PRESENT_VERIFY") && (frame_index % 60) == 0;
  int vp_w = 0, vp_h = 0;
  if (verify) {
    typedef void (*read_pixels_t)(int, int, int, int, unsigned, unsigned, void *);
    typedef void (*get_iv_t)(unsigned, int *);
    read_pixels_t read_pixels = (read_pixels_t)eom_glx_resolve("glReadPixels");
    get_iv_t get_iv = (get_iv_t)eom_glx_resolve("glGetIntegerv");
    if (read_pixels && get_iv) {
      int vp[4] = {0, 0, 0, 0};
      get_iv(0x0BA2 /* GL_VIEWPORT */, vp);
      vp_w = vp[2];
      vp_h = vp[3];
      unsigned char *frame = (unsigned char *)malloc((size_t)vp[2] * (size_t)vp[3] * 4u);
      if (frame) {
        read_pixels(0, 0, vp[2], vp[3], 0x1908 /* GL_RGBA */, 0x1401, frame);
        for (size_t i = 0; i < (size_t)vp[2] * (size_t)vp[3]; i++) {
          unsigned char r = frame[i * 4], g = frame[i * 4 + 1], b = frame[i * 4 + 2];
          if (!r && !g && !b)
            continue;
          nonblack++;
          unsigned char mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
          unsigned char mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
          if (mx - mn > 30)
            colored++;
        }
        checksum = frame_checksum(frame, (size_t)vp[2] * (size_t)vp[3] * 4u);
        fprintf(stderr,
                "[EOM-GLX] verify frame=%llu vp=%dx%d nonblack=%lu colored=%lu "
                "checksum=%#llx\n",
                (unsigned long long)frame_index, vp[2], vp[3], nonblack, colored,
                (unsigned long long)checksum);
        const char *dump = getenv("EOM_PRESENT_DUMP");
        if (dump && *dump) {
          FILE *fp = fopen(dump, "ab");
          if (fp) {
            fwrite(frame, 1, (size_t)vp[2] * (size_t)vp[3] * 4u, fp);
            fclose(fp);
          }
        }
        free(frame);
      }
    }
  }
  int swap_xerror = 0;
  if (g_trace_swaps) {
    g_probe_xerror = 0;
    XErrorHandler old = x_set_error_handler ? x_set_error_handler(probe_error_handler)
                                            : XSetErrorHandler(probe_error_handler);
    p_swap_buffers(slot->dpy, slot->drawable);
    if (x_sync)
      x_sync(slot->dpy, False);
    else
      XSync(slot->dpy, False);
    swap_xerror = g_probe_xerror;
    if (x_set_error_handler)
      x_set_error_handler(old);
    else
      XSetErrorHandler(old);
  } else {
    p_swap_buffers(slot->dpy, slot->drawable);
  }
  uint64_t t2 = monotonic_ns();
  if (g_swap_sync && !g_trace_swaps) {
    /* The swap request is asynchronous: without this the next frame can
     * redraw the buffer being copied to the window. */
    if (x_sync)
      x_sync(slot->dpy, False);
    else
      XSync(slot->dpy, False);
  }
  uint64_t t3 = monotonic_ns();
  if (g_trace_swaps) {
    XWindowAttributes child = {0};
    int have_child = slot->overlay && XGetWindowAttributes(slot->dpy, slot->overlay, &child);
    /* Absolute X coordinates: proves the overlay lives in the same
     * coordinate space as the guest window, independent of the macOS
     * display the XQuartz window was placed on. */
    int parent_rx = 0, parent_ry = 0, overlay_rx = 0, overlay_ry = 0;
    Window child_win = 0;
    Window root_win = x_root_window ? x_root_window(slot->dpy) : 0;
    if (x_translate_coordinates && root_win) {
      x_translate_coordinates(slot->dpy, slot->win, root_win, 0, 0, &parent_rx, &parent_ry,
                              &child_win);
      if (slot->overlay)
        x_translate_coordinates(slot->dpy, slot->overlay, root_win, 0, 0, &overlay_rx,
                                &overlay_ry, &child_win);
    }
    XWindowAttributes root_attr = {0};
    if (root_win)
      XGetWindowAttributes(slot->dpy, root_win, &root_attr);
    fprintf(stderr,
            "[EOM-GLX] swap frame=%llu target=%#lx drawable=%#lx overlay=%#lx "
            "geom=%dx%d+%d+%d parent=%dx%d+%d+%d map=%d parent_map=%d "
            "root=%dx%d screen=%d parent_root=%d,%d overlay_root=%d,%d "
            "finish_us=%llu swap_us=%llu sync_us=%llu xerror=%d verify=%d vp=%dx%d "
            "nonblack=%lu colored=%lu checksum=%#llx\n",
            (unsigned long long)frame_index, (unsigned long)target,
            (unsigned long)slot->drawable, (unsigned long)slot->overlay,
            have_child ? child.width : 0, have_child ? child.height : 0,
            have_child ? child.x : 0, have_child ? child.y : 0, wa.width, wa.height,
            wa.x, wa.y, have_child ? child.map_state : -1, wa.map_state,
            root_attr.width, root_attr.height,
            x_default_screen ? x_default_screen(slot->dpy) : 0, parent_rx, parent_ry,
            overlay_rx, overlay_ry, (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000,
            swap_xerror, verify, vp_w, vp_h, nonblack, colored,
            (unsigned long long)checksum);
  }
  __atomic_add_fetch(&g_swap_frames, 1, __ATOMIC_RELAXED);
  uint64_t now = monotonic_ns();
  if (!g_swap_start_ns)
    g_swap_start_ns = now;
  if (getenv("EOM_PRESENT_METRICS") && (frame_index + 1) % 300 == 0) {
    double secs = (double)(now - g_swap_start_ns) / 1e9;
    fprintf(stderr, "[EOM-GLX] frames=%llu fps=%.1f readback=0 x11_pixel_bytes=0\n",
            (unsigned long long)(frame_index + 1),
            secs > 0 ? (double)(frame_index + 1) / secs : 0.0);
  }
  return 1;
}

int eom_glx_is_current(void) { return tls_slot >= 0; }

/* Applies the swap interval to the current drawable. glXSwapIntervalEXT is
 * per-drawable (XQuartz advertises it), MESA/SGI are per-context or global
 * fallbacks. The value is also kept for contexts made current later. */
static int g_swap_interval = -1;
int eom_glx_swap_interval(int interval) {
  if (interval < 0)
    return 0;
  g_swap_interval = interval;
  if (tls_slot < 0)
    return 0;
  glx_context_slot *slot = &g_slots[tls_slot];
  if (!slot->dpy || !slot->ctx)
    return 0;
  unsigned long target = (unsigned long)(slot->overlay ? slot->overlay : slot->win);
  typedef void (*ext_t)(Display *, unsigned long, int);
  typedef int (*mesa_t)(unsigned);
  typedef int (*sgi_t)(int);
  ext_t ext = (ext_t)eom_glx_resolve("glXSwapIntervalEXT");
  if (ext) {
    ext(slot->dpy, target, interval);
    return 1;
  }
  mesa_t mesa = (mesa_t)eom_glx_resolve("glXSwapIntervalMESA");
  if (mesa)
    return mesa((unsigned)interval) == 0;
  sgi_t sgi = (sgi_t)eom_glx_resolve("glXSwapIntervalSGI");
  if (sgi)
    return sgi(interval) == 0;
  return 0;
}

uint64_t eom_glx_swap_count(void) {
  return __atomic_load_n(&g_swap_frames, __ATOMIC_RELAXED);
}

void *eom_glx_resolve(const char *name) {
  if (!g_glx_lib || !name)
    return NULL;
  void *fn = dlsym(g_glx_lib, name);
  if (!fn && p_get_proc_address)
    fn = p_get_proc_address(name);
  return fn;
}

Display *eom_glx_display(void) {
  return g_glx_dpy;
}

/* Creates a plain window on the GLX connection, i.e. a drawable from the same
 * Xlib image as the context. Used by the native GLX regression and by any
 * caller that owns its window creation. */
Window eom_glx_create_window(unsigned width, unsigned height) {
  if (!g_glx_dpy || !x_create_window || !width || !height)
    return 0;
  int screen = x_default_screen ? x_default_screen(g_glx_dpy) : DefaultScreen(g_glx_dpy);
  /* Use the same visual glXChooseVisual hands out so the FBConfig has the
   * depth/alpha the IOSurface import path expects. */
  XVisualInfo *vi = p_choose_visual
                        ? p_choose_visual(g_glx_dpy, screen,
                                          (int[]){GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 8,
                                                  GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8,
                                                  GLX_DEPTH_SIZE, 24, None})
                        : NULL;
  Visual *visual = vi ? vi->visual : CopyFromParent;
  int depth = vi ? vi->depth : CopyFromParent;
  Colormap cmap = 0;
  if (vi && x_create_colormap)
    cmap = x_create_colormap(g_glx_dpy, x_root_window(g_glx_dpy), visual, AllocNone);
  XSetWindowAttributes swa = {0};
  swa.border_pixel = 0;
  swa.colormap = cmap;
  swa.event_mask = ExposureMask | StructureNotifyMask;
  unsigned long mask = CWBackPixel | CWBorderPixel | CWEventMask | (vi ? CWColormap : 0);
  Window win = x_create_window(g_glx_dpy, x_root_window(g_glx_dpy), 0, 0, width, height, 0,
                               depth, InputOutput, visual, mask, &swa);
  if (vi)
    (x_free ? x_free : XFree)(vi);
  if (win && x_map_window) {
    x_map_window(g_glx_dpy, win);
    /* Synchronous so the drawable is usable immediately (the first readback
     * is otherwise racy). quartz-wm maps the window asynchronously, so wait
     * (bounded) for IsViewable instead of trusting the map request. */
    if (x_sync)
      x_sync(g_glx_dpy, False);
    else if (x_flush)
      x_flush(g_glx_dpy);
    for (int attempt = 0; attempt < 500; attempt++) {
      XWindowAttributes attr;
      if (x_get_window_attributes && x_get_window_attributes(g_glx_dpy, win, &attr) &&
          attr.map_state == IsViewable)
        break;
      usleep(1000);
      if (x_sync)
        x_sync(g_glx_dpy, False);
      else
        XSync(g_glx_dpy, False);
    }
  }
  if (win) {
    for (int i = 0; i < EOM_GLX_OWNED_WINDOWS; i++)
      if (!g_owned_windows[i]) {
        g_owned_windows[i] = win;
        break;
      }
  }
  (void)screen;
  return win;
}

void eom_glx_destroy_window(Window win) {
  if (!win || !g_glx_dpy || !x_destroy_window)
    return;
  for (int i = 0; i < EOM_GLX_OWNED_WINDOWS; i++)
    if (g_owned_windows[i] == win)
      g_owned_windows[i] = 0;
  x_destroy_window(g_glx_dpy, win);
  if (x_flush)
    x_flush(g_glx_dpy);
}

void eom_glx_shutdown(void) {
  pthread_mutex_lock(&g_glx_lock);
  if (tls_slot >= 0) {
    glx_context_slot *cur = &g_slots[tls_slot];
    if (cur->dpy)
      p_make_current(cur->dpy, None, NULL);
    tls_slot = -1;
  }
  for (int i = 0; i < EOM_GLX_MAX_CONTEXTS; i++) {
    glx_context_slot *s = &g_slots[i];
    if (s->used && s->ctx) {
      overlay_destroy(s);
      p_destroy_context(s->dpy, s->ctx);
      memset(s, 0, sizeof(*s));
    }
  }
  if (g_glx_dpy && g_glx_dpy != g_app_dpy && x_close_display)
    x_close_display(g_glx_dpy);
  g_glx_dpy = NULL;
  pthread_mutex_unlock(&g_glx_lock);
}
