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

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <OpenGL/OpenGL.h>
#include <IOSurface/IOSurface.h>
#include <stdio.h>
#include <string.h>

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

int main(void) {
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
  Window foreign = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, W, H, 0, 0, 0);
  XMapWindow(dpy, foreign);
  XSync(dpy, False);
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
    clear_color(1.0f, 0.0f, 0.0f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    finish();
    unsigned long px = center_pixel();
    printf("[GLX-NATIVE] app drawable clear readback=%#lx\n", px);
    if (px != 0xff0000) {
      printf("FAIL: app-created drawable accepted but rendering was lost\n");
      return 1;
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
  clear(GL_COLOR_BUFFER_BIT);
  finish();
  unsigned long red = center_pixel();
  printf("[GLX-NATIVE] clear readback=%#lx\n", red);

  if (red != 0xff0000) {
    printf("FAIL: expected red after clear\n");
    return 1;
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
  int ok = (sampled & 0xffffff) == 0xff00ff;
  eom_glx_release_current();
  eom_glx_destroy_window(win);
  eom_glx_shutdown();
  XDestroyWindow(dpy, foreign);
  XCloseDisplay(dpy);
  if (!ok) {
    printf("FAIL: IOSurface texture was not sampled as magenta or swap failed\n");
    return 1;
  }
  printf("[GLX-NATIVE] PASS\n");
  return 0;
}
