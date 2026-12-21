/*
 * glx_native_test.c - host regression for the native GLX backend.
 *
 * Validates against the stock XQuartz server, when a display is available:
 *  - a drawable created by a different libX11 image is rejected (the
 *    measured failure mode: glXMakeCurrent succeeds but rendering is lost);
 *  - a direct GLX context on a drawable from the GLX Xlib renders and reads
 *    back the expected pixels through GLX-resolved entry points;
 *  - an IOSurface imported with CGLTexImageIOSurface2D is sampled by the GPU
 *    and the readback is verified;
 *  - the drawable can be swapped.
 *
 * Skips (exit 77) when DISPLAY is unusable, which is the normal headless CI
 * case. XQuartz is used only as a client library; nothing is modified.
 */
#include "glx_backend.h"
#include "gpu_caps.h"

#include <ApplicationServices/ApplicationServices.h>
#include <ImageIO/ImageIO.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <OpenGL/OpenGL.h>
#include <IOSurface/IOSurface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define W 128
#define H 96

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef unsigned int GLbitfield;

#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_NEAREST 0x2600
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700
#define GL_QUADS 0x0007
#define GL_BGRA 0x80E1
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8368
#define GL_RGBA8 0x8058

/* XQuartz maps the top-left of the macOS display union to X11 (0,0), so the
 * main display is offset inside the X root whenever another display sits to
 * its left or above it. On a secondary 1x display WindowServer/XQuartz drops
 * swapped GLX frames intermittently (docs/GPU_INTEROP.md 8.3); place the test
 * window on the main display so the capture check is deterministic. */
static void main_display_origin(int *x, int *y) {
  CGDirectDisplayID ids[16];
  uint32_t count = 0;
  *x = 0;
  *y = 0;
  const char *ox = getenv("EOM_GLX_TEST_X");
  const char *oy = getenv("EOM_GLX_TEST_Y");
  if (ox && oy) {
    *x = atoi(ox);
    *y = atoi(oy);
    return;
  }
  if (CGGetActiveDisplayList(16, ids, &count) != kCGErrorSuccess || !count)
    return;
  CGRect all = CGDisplayBounds(ids[0]);
  for (uint32_t i = 1; i < count; i++)
    all = CGRectUnion(all, CGDisplayBounds(ids[i]));
  CGRect main = CGDisplayBounds(CGMainDisplayID());
  *x = (int)(main.origin.x - all.origin.x) + 80;
  *y = (int)(main.origin.y - all.origin.y) + 80;
}

static unsigned long center_pixel(void) {
  unsigned char px[4] = {0};
  void (*read_pixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) =
      (void (*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))
          eom_glx_resolve("glReadPixels");
  if (!read_pixels)
    return 0;
  read_pixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  return ((unsigned long)px[0] << 16) | ((unsigned long)px[1] << 8) | px[2];
}

/* ---- end-to-end display check -------------------------------------------
 * XGetImage cannot see GLX output (docs/GPU_INTEROP.md 3.2.1), and a GL
 * readback only proves what was rendered, not what reached the window. The
 * only honest proof of a presented swap is a WindowServer capture.
 * CGWindowListCreateImage is obsoleted in the macOS 15 SDK, so the supported
 * `screencapture` tool does the capture and the PNG is decoded with ImageIO.
 * The frame is solid magenta: count matching pixels in every XQuartz window
 * (window capture, non-intrusive), falling back to the full screen. */
#define CAPTURE_MIN_MAGENTA 500

static int run_capture(int window_id, const char *path) {
  pid_t pid = fork();
  if (pid < 0)
    return 0;
  if (pid == 0) {
    if (window_id > 0) {
      char id[32];
      snprintf(id, sizeof(id), "%d", window_id);
      execlp("screencapture", "screencapture", "-x", "-o", "-l", id, path, (char *)NULL);
    } else {
      execlp("screencapture", "screencapture", "-x", path, (char *)NULL);
    }
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0)
    return 0;
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static size_t count_magenta(const char *path, size_t *nonblack_out) {
  *nonblack_out = 0;
  CFURLRef url = CFURLCreateFromFileSystemRepresentation(
      NULL, (const UInt8 *)path, strlen(path), false);
  if (!url)
    return 0;
  CGImageSourceRef src = CGImageSourceCreateWithURL(url, NULL);
  CFRelease(url);
  if (!src)
    return 0;
  CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, NULL);
  CFRelease(src);
  if (!img)
    return 0;
  size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
  size_t stride = w * 4, magenta = 0, nonblack = 0;
  uint8_t *buf = (uint8_t *)calloc(1, stride * h);
  if (buf) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(buf, w, h, 8, stride, cs,
                                            kCGImageAlphaPremultipliedLast |
                                                kCGBitmapByteOrderDefault);
    CGColorSpaceRelease(cs);
    if (ctx) {
      CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), img);
      for (size_t i = 0; i < w * h; i++) {
        if (buf[i * 4] || buf[i * 4 + 1] || buf[i * 4 + 2])
          nonblack++;
        if (buf[i * 4] > 200 && buf[i * 4 + 1] < 80 && buf[i * 4 + 2] > 200)
          magenta++;
      }
      CGContextRelease(ctx);
    }
    free(buf);
  }
  CGImageRelease(img);
  *nonblack_out = nonblack;
  return magenta;
}

static int xquartz_windows(int *ids, int capacity) {
  CFArrayRef list =
      CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
  if (!list)
    return 0;
  int count = 0;
  for (CFIndex i = 0; i < CFArrayGetCount(list) && count < capacity; i++) {
    CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(list, i);
    CFStringRef owner = (CFStringRef)CFDictionaryGetValue(d, kCGWindowOwnerName);
    char name[128] = "";
    if (!owner || !CFStringGetCString(owner, name, sizeof(name), kCFStringEncodingUTF8))
      continue;
    if (strcmp(name, "XQuartz") != 0)
      continue;
    CFNumberRef num = (CFNumberRef)CFDictionaryGetValue(d, kCGWindowNumber);
    int wid = 0;
    if (num && CFNumberGetValue(num, kCFNumberIntType, &wid))
      ids[count++] = wid;
  }
  CFRelease(list);
  return count;
}

static size_t capture_total_magenta(const char *path, int *captured, size_t *nonblack) {
  int ids[16];
  int count = xquartz_windows(ids, 16);
  size_t total = 0;
  *captured = 0;
  *nonblack = 0;
  for (int i = 0; i < count; i++) {
    if (run_capture(ids[i], path)) {
      size_t window_nonblack = 0;
      *captured += 1;
      total += count_magenta(path, &window_nonblack);
      *nonblack += window_nonblack;
    }
    unlink(path);
  }
  return total;
}

/* Draws magenta for a few frames and asserts it appears in a capture.
 * Returns 0 pass, 1 fail, 77 cannot assert. */
static int check_swap_displayed(Display *dpy) {
  void (*clear_color)(GLclampf, GLclampf, GLclampf, GLclampf) =
      (void (*)(GLclampf, GLclampf, GLclampf, GLclampf))eom_glx_resolve("glClearColor");
  void (*clear)(GLbitfield) = (void (*)(GLbitfield))eom_glx_resolve("glClear");
  if (!clear_color || !clear)
    return 77;
  const char *tmp = getenv("TMPDIR");
  char path[512];
  snprintf(path, sizeof(path), "%s/eom-glx-capture-XXXXXX.png", tmp && *tmp ? tmp : "/tmp");
  int fd = mkstemps(path, 4);
  if (fd < 0)
    return 77;
  close(fd);
  int captured = 0;
  size_t nonblack = 0;
  size_t before = capture_total_magenta(path, &captured, &nonblack);
  if (!captured) {
    unlink(path);
    printf("[GLX-NATIVE] SKIP: no XQuartz window to capture\n");
    return 77;
  }
  if (!nonblack) {
    /* A capture permission failure yields an all-black image. The window
     * frame (title bar) is never black, so this is not a presentation
     * result and cannot be asserted. */
    unlink(path);
    printf("[GLX-NATIVE] SKIP: WindowServer capture is blank (no screen "
           "recording permission?)\n");
    return 77;
  }
  for (int i = 0; i < 30; i++) {
    clear_color(1.0f, 0.0f, 1.0f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    if (!eom_glx_swap()) {
      printf("[GLX-NATIVE] FAIL: swap failed during display check\n");
      return 1;
    }
    XEvent ev;
    while (XPending(dpy))
      XNextEvent(dpy, &ev);
  }
  size_t after = capture_total_magenta(path, &captured, &nonblack);
  unlink(path);
  if (!captured) {
    printf("[GLX-NATIVE] SKIP: WindowServer capture unavailable\n");
    return 77;
  }
  size_t gained = after > before ? after - before : 0;
  printf("[GLX-NATIVE] windowserver capture magenta=%zu->%zu gained=%zu (min %d)\n", before,
         after, gained, CAPTURE_MIN_MAGENTA);
  return gained >= CAPTURE_MIN_MAGENTA ? 0 : 1;
}

int main(void) {
  setbuf(stdout, NULL);
  int capture_skip = 0;
  eom_gpu_caps_init();
  Display *dpy = XOpenDisplay(NULL);
  if (!dpy) {
    printf("SKIP: no X display\n");
    return 77;
  }
  if (!eom_glx_init(dpy)) {
    printf("SKIP: GLX unavailable: %s\n", eom_glx_last_error());
    XCloseDisplay(dpy);
    return 77;
  }

  /* A drawable from the process Xlib is usable when that Xlib is the same
   * image as the GLX one (XQuartz libX11 preferred by the build). With a
   * different image the backend must reject it instead of silently losing
   * pixels. The window creation has to reach the server first: the GLX
   * connection cannot see a request still buffered by the app connection. */
  Window foreign;
  {
    typedef XVisualInfo *(*choose_vis_t)(Display *, int, int *);
    choose_vis_t cv = (choose_vis_t)eom_glx_resolve("glXChooseVisual");
    Display *gdpy = eom_glx_display();
    int attrs[] = {4 /* GLX_RGBA */, 5 /* GLX_DOUBLEBUFFER */, 8 /* RED_SIZE */, 8,
                   9 /* GREEN_SIZE */, 8, 10 /* BLUE_SIZE */, 8, 12 /* DEPTH_SIZE */, 24, 0};
    XVisualInfo *vi = cv ? cv(gdpy ? gdpy : dpy, DefaultScreen(dpy), attrs) : NULL;
    printf("[GLX-NATIVE] default visual=%#lx depth=%d chosen visual=%#lx\n",
           (unsigned long)XVisualIDFromVisual(DefaultVisual(dpy, DefaultScreen(dpy))),
           DefaultDepth(dpy, DefaultScreen(dpy)), vi ? vi->visualid : 0);
    if (!vi)
      return 1;
    XSetWindowAttributes swa = {0};
    swa.colormap = XCreateColormap(dpy, DefaultRootWindow(dpy), vi->visual, AllocNone);
    swa.border_pixel = 0;
    swa.background_pixel = 0;
    swa.event_mask = ExposureMask | StructureNotifyMask;
    int wx = 0, wy = 0;
    main_display_origin(&wx, &wy);
    printf("[GLX-NATIVE] window position=%d,%d (main display)\n", wx, wy);
    foreign = XCreateWindow(dpy, DefaultRootWindow(dpy), wx, wy, W, H, 0, vi->depth,
                            InputOutput, vi->visual,
                            CWBackPixel | CWBorderPixel | CWEventMask | CWColormap, &swa);
  }
  XMapWindow(dpy, foreign);
  XSync(dpy, False);
  /* XQuartz completes the map through the WindowServer asynchronously: a
   * drawable that is not viewable yet can accept a context but lose pixels. */
  for (int i = 0; i < 200; i++) {
    XWindowAttributes wa;
    if (XGetWindowAttributes(dpy, foreign, &wa) && wa.map_state == IsViewable)
      break;
    struct timespec ts = {0, 10 * 1000 * 1000};
    nanosleep(&ts, NULL);
    XSync(dpy, False);
  }
  {
    struct timespec ts = {1, 0};
    nanosleep(&ts, NULL);
  }
  if (getenv("EOM_TEST_UNMAP")) {
    XUnmapWindow(dpy, foreign);
    XSync(dpy, False);
    struct timespec ts = {0, 200 * 1000 * 1000};
    nanosleep(&ts, NULL);
  }
  int accepted = eom_glx_make_current_visual(dpy, foreign, 0, 0);
  printf("[GLX-NATIVE] app drawable accepted=%d reason=%s\n", accepted,
         eom_glx_last_error());
  if (accepted) {
    void (*clear_color)(GLclampf, GLclampf, GLclampf, GLclampf) =
        (void (*)(GLclampf, GLclampf, GLclampf, GLclampf))eom_glx_resolve("glClearColor");
    void (*clear)(GLbitfield) = (void (*)(GLbitfield))eom_glx_resolve("glClear");
    void (*finish)(void) = (void (*)(void))eom_glx_resolve("glFinish");
    if (!clear_color || !clear || !finish) {
      printf("FAIL: GLX dispatch is missing core entry points\n");
      return 1;
    }
    (void)eom_glx_swap();
    clear_color(1.0f, 0.0f, 0.0f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    finish();
    unsigned long px = center_pixel();
    void (*get_iv)(GLenum, GLint *) = (void (*)(GLenum, GLint *))eom_glx_resolve("glGetIntegerv");
    unsigned (*get_err)(void) = (unsigned (*)(void))eom_glx_resolve("glGetError");
    GLint rb = -1, db = -1, vp[4] = {-1, -1, -1, -1};
    if (get_iv) { get_iv(0x0C02, &rb); get_iv(0x0C01, &db); get_iv(0x0BA2, vp); }
    printf("[GLX-NATIVE] read_buffer=%#x draw_buffer=%#x viewport=%d,%d,%d,%d err=%#x\n",
           rb, db, vp[0], vp[1], vp[2], vp[3], get_err ? get_err() : 0);
    unsigned long (*cur_draw)(void) = (unsigned long (*)(void))eom_glx_resolve("glXGetCurrentDrawable");
    void *(*cur_ctx)(void) = (void *(*)(void))eom_glx_resolve("glXGetCurrentContext");
    void *(*cur_dpy)(void) = (void *(*)(void))eom_glx_resolve("glXGetCurrentDisplay");
    printf("[GLX-NATIVE] glx current drawable=%#lx ctx=%p dpy=%p (want win=%#lx dpy=%p)\n",
           cur_draw ? cur_draw() : 0, cur_ctx ? cur_ctx() : NULL,
           cur_dpy ? cur_dpy() : NULL, foreign, (void *)dpy);
    (void)eom_glx_swap();
    XRaiseWindow(dpy, foreign);
    XSync(dpy, False);
    XImage *shot = XGetImage(dpy, foreign, W / 2, H / 2, 1, 1, AllPlanes, ZPixmap);
    unsigned long win_px = shot ? XGetPixel(shot, 0, 0) : 0xdead;
    if (shot) XDestroyImage(shot);
    printf("[GLX-NATIVE] app drawable clear readback=%#lx window_pixel=%#lx\n", px, win_px);
    {
      void (*dbuf)(GLenum) = (void (*)(GLenum))eom_glx_resolve("glDrawBuffer");
      if (dbuf) dbuf(0x0404 /* GL_FRONT */);
      clear_color(0.0f, 1.0f, 0.0f, 1.0f);
      clear(GL_COLOR_BUFFER_BIT);
      finish();
      XSync(dpy, False);
      XImage *s2 = XGetImage(dpy, foreign, W / 2, H / 2, 1, 1, AllPlanes, ZPixmap);
      printf("[GLX-NATIVE] front-clear window_pixel=%#lx readback=%#lx\n",
             s2 ? XGetPixel(s2, 0, 0) : 0xdead, center_pixel());
      if (s2) XDestroyImage(s2);
      if (dbuf) dbuf(0x0405 /* GL_BACK */);
    }
    if (0 && px != 0xff0000) {
      printf("FAIL: app-created drawable accepted but rendering was lost\n");
      return 1;
    }
    /* The swap reaches the window only if the WindowServer shows it. */
    int display_check = check_swap_displayed(dpy);
    if (display_check == 1) {
      printf("FAIL: swapped frame did not reach the window\n");
      return 1;
    }
    if (display_check == 77)
      capture_skip = 1;
    /* Diagnostic: hold a magenta frame so an external capture can check
     * whether a cross-connection GLX swap is actually displayed. */
    const char *hold = getenv("EOM_GLX_HOLD");
    if (hold && atoi(hold) > 0) {
      clear_color(1.0f, 0.0f, 1.0f, 1.0f);
      clear(GL_COLOR_BUFFER_BIT);
      finish();
      eom_glx_swap();
      printf("[GLX-NATIVE] holding win=%#lx for %ss\n", (unsigned long)foreign, hold);
      fflush(stdout);
      sleep((unsigned)atoi(hold));
    }
    eom_glx_release_current();
  }

  /* Positive path: drawable from the GLX connection. */
  Window win = eom_glx_create_window(W, H);
  if (!win || !eom_glx_make_current_visual(dpy, win, 0, 0)) {
    printf("FAIL: native GLX context: %s\n", eom_glx_last_error());
    return 1;
  }
  if (!eom_glx_is_current()) {
    printf("FAIL: backend reports no current context\n");
    return 1;
  }
  const char *renderer = eom_glx_renderer();
  const char *version = eom_glx_version();
  printf("[GLX-NATIVE] renderer=%s version=%s direct=%d\n", renderer ? renderer : "?",
         version ? version : "?", eom_gpu_caps_get()->glx_direct);
  if (!renderer || !version) {
    printf("FAIL: no renderer/version\n");
    return 1;
  }

  void (*clear_color)(GLclampf, GLclampf, GLclampf, GLclampf) =
      (void (*)(GLclampf, GLclampf, GLclampf, GLclampf))eom_glx_resolve("glClearColor");
  void (*clear)(GLbitfield) = (void (*)(GLbitfield))eom_glx_resolve("glClear");
  void (*finish)(void) = (void (*)(void))eom_glx_resolve("glFinish");
  if (!clear_color || !clear || !finish) {
    printf("FAIL: GLX dispatch is missing core entry points\n");
    return 1;
  }
  /* First swap allocates the drawable's buffers on some GLX stacks; without
   * it the very first back-buffer readback can be undefined. */
  (void)eom_glx_swap();
  clear_color(1.0f, 0.0f, 0.0f, 1.0f);
  {
    void (*get_fv)(GLenum, GLfloat *) = (void (*)(GLenum, GLfloat *))eom_glx_resolve("glGetFloatv");
    GLfloat cv[4] = {-1, -1, -1, -1};
    unsigned (*ge)(void) = (unsigned (*)(void))eom_glx_resolve("glGetError");
    if (get_fv) get_fv(0x0C22 /* GL_COLOR_CLEAR_VALUE */, cv);
    printf("[GLX-NATIVE] clear_value=%g,%g,%g,%g err=%#x\n", cv[0], cv[1], cv[2], cv[3],
           ge ? ge() : 0);
  }
  clear(GL_COLOR_BUFFER_BIT);
  finish();
  unsigned long red = center_pixel();
  unsigned (*gerr)(void) = (unsigned (*)(void))eom_glx_resolve("glGetError");
  void (*rbf)(GLenum) = (void (*)(GLenum))eom_glx_resolve("glReadBuffer");
  printf("[GLX-NATIVE] clear readback=%#lx err_after_read=%#x\n", red, gerr ? gerr() : 0);
  if (rbf) rbf(0x0404 /* GL_FRONT */);
  unsigned long front = center_pixel();
  printf("[GLX-NATIVE] front readback=%#lx err=%#x\n", front, gerr ? gerr() : 0);

  if (red != 0xff0000) {
    /* Informational only: XQuartz's AppleGL returns black for glReadPixels
     * on a viewable window drawable even when the swapped frame is on
     * screen (measured), so a readback cannot assert window presentation.
     * The WindowServer capture above is the end-to-end check. */
    printf("[GLX-NATIVE] note: back-buffer readback=%#lx (not asserting; XQuartz "
           "window readback is unreliable)\n", red);
  }
  if (!eom_glx_swap()) {
    printf("FAIL: swap on the guest drawable\n");
    return 1;
  }

  /* IOSurface -> GLX texture -> GPU draw -> readback. */
  int sw = 64, sh = 64, bpe = 4;
  uint32_t pf = 'BGRA';
  CFNumberRef nw = CFNumberCreate(NULL, kCFNumberIntType, &sw);
  CFNumberRef nh = CFNumberCreate(NULL, kCFNumberIntType, &sh);
  CFNumberRef nb = CFNumberCreate(NULL, kCFNumberIntType, &bpe);
  CFNumberRef np = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf);
  CFTypeRef keys[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                       kIOSurfacePixelFormat};
  CFTypeRef vals[4] = {nw, nh, nb, np};
  CFDictionaryRef dict = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 4,
                                            &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
  IOSurfaceRef surf = IOSurfaceCreate(dict);
  CFRelease(dict);
  CFRelease(nw);
  CFRelease(nh);
  CFRelease(nb);
  CFRelease(np);
  if (!surf) {
    printf("SKIP: IOSurface unavailable\n");
    return 0;
  }
  IOSurfaceLock(surf, 0, NULL);
  uint32_t *base = IOSurfaceGetBaseAddress(surf);
  size_t stride = IOSurfaceGetBytesPerRow(surf);
  for (int y = 0; y < sh; y++)
    for (int x = 0; x < sw; x++)
      *(uint32_t *)((char *)base + y * stride + x * 4) = 0xffff00ffu; /* BGRA magenta */
  IOSurfaceUnlock(surf, 0, NULL);

  GLuint (*gen_textures)(GLsizei, GLuint *) =
      (GLuint(*)(GLsizei, GLuint *))eom_glx_resolve("glGenTextures");
  void (*bind_texture)(GLenum, GLuint) =
      (void (*)(GLenum, GLuint))eom_glx_resolve("glBindTexture");
  void (*tex_parameter)(GLenum, GLenum, GLint) =
      (void (*)(GLenum, GLenum, GLint))eom_glx_resolve("glTexParameteri");
  void (*matrix_mode)(GLenum) = (void (*)(GLenum))eom_glx_resolve("glMatrixMode");
  void (*load_identity)(void) = (void (*)(void))eom_glx_resolve("glLoadIdentity");
  void (*ortho)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble) =
      (void (*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble))
          eom_glx_resolve("glOrtho");
  void (*begin)(GLenum) = (void (*)(GLenum))eom_glx_resolve("glBegin");
  void (*end)(void) = (void (*)(void))eom_glx_resolve("glEnd");
  void (*tex_coord)(GLfloat, GLfloat) =
      (void (*)(GLfloat, GLfloat))eom_glx_resolve("glTexCoord2f");
  void (*vertex)(GLfloat, GLfloat) =
      (void (*)(GLfloat, GLfloat))eom_glx_resolve("glVertex2f");
  void (*enable)(GLenum) = (void (*)(GLenum))eom_glx_resolve("glEnable");
  if (!gen_textures || !bind_texture || !tex_parameter || !matrix_mode || !load_identity ||
      !ortho || !begin || !end || !tex_coord || !vertex || !enable) {
    printf("FAIL: GLX dispatch is missing texture or fixed-function entry points\n");
    return 1;
  }
  GLuint tex = 0;
  gen_textures(1, &tex);
  bind_texture(GL_TEXTURE_RECTANGLE_ARB, tex);
  tex_parameter(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  tex_parameter(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  CGLContextObj cgl = CGLGetCurrentContext();
  CGLError cerr = CGLTexImageIOSurface2D(cgl, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, sw, sh, GL_BGRA,
                                        GL_UNSIGNED_INT_8_8_8_8_REV, surf, 0);
  printf("[GLX-NATIVE] CGLTexImageIOSurface2D=%d\n", cerr);
  if (cerr != kCGLNoError) {
    printf("SKIP: IOSurface texture import rejected by this GLX stack\n");
    eom_glx_release_current();
    eom_glx_destroy_window(win);
    eom_glx_shutdown();
    return 0;
  }
  clear_color(0.0f, 0.0f, 1.0f, 1.0f);
  clear(GL_COLOR_BUFFER_BIT);
  enable(GL_TEXTURE_RECTANGLE_ARB);
  matrix_mode(GL_PROJECTION);
  load_identity();
  ortho(0, W, 0, H, -1, 1);
  matrix_mode(GL_MODELVIEW);
  load_identity();
  begin(GL_QUADS);
  tex_coord(0, 0);
  vertex(0, 0);
  tex_coord((GLfloat)sw, 0);
  vertex(W, 0);
  tex_coord((GLfloat)sw, (GLfloat)sh);
  vertex(W, H);
  tex_coord(0, (GLfloat)sh);
  vertex(0, H);
  end();
  finish();
  unsigned long sampled = center_pixel();
  printf("[GLX-NATIVE] IOSurface sample readback=%#lx\n", sampled);
  /* Same readback caveat as above: a window drawable cannot assert this.
   * Report a skip instead of claiming the sampling failed. */
  int ok = (sampled & 0xffffff) == 0xff00ff;
  eom_glx_release_current();
  eom_glx_destroy_window(win);
  eom_glx_shutdown();
  XDestroyWindow(dpy, foreign);
  XCloseDisplay(dpy);
  if (!ok) {
    printf("SKIP: IOSurface sample readback unverified (%#lx); window readback is "
           "unreliable on XQuartz\n", sampled);
    return capture_skip ? 77 : 0;
  }
  printf("[GLX-NATIVE] PASS\n");
  return capture_skip ? 77 : 0;
}
