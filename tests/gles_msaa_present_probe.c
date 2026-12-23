/*
 * EGL/GLES3 multisampled window present regression.
 *
 * Requests a 4x EGL config for an X11 window surface, renders two overlapping
 * primitives into the multisampled bridge default framebuffer and swaps. The
 * bridge must resolve the multisampled FBO into its single-sampled
 * presentation texture before hw_present, so the window shows the resolved
 * image: the front primitive's exact color in the middle and partially
 * covered (blended) pixels along the triangle edge. Exits 77 without a
 * display.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "eom/tests/guest_probe_io.h"

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif

#define WIN_SIZE 64

static const char vertex_source[] =
    "#version 300 es\n"
    "in vec4 position;\n"
    "void main() { gl_Position = position; }\n";

static const char fragment_source[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "out vec4 frag_color;\n"
    "void main() { frag_color = color; }\n";

static const GLfloat triangle[] = {
    -0.6f, -0.6f, 0, 1, 0.6f, -0.6f, 0, 1, 0.6f, 0.6f, 0, 1,
};
static const GLfloat quad[] = {
    -0.2f, -0.2f, 0, 1, 0.2f, -0.2f, 0, 1, 0.2f, 0.2f, 0, 1,
    -0.2f, -0.2f, 0, 1, 0.2f, 0.2f, 0, 1, -0.2f, 0.2f, 0, 1,
};

static GLuint compile(GLenum type, const char *source) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, 0);
  glCompileShader(shader);
  GLint status = 0;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
  probe_check(status != 0, type == GL_VERTEX_SHADER ? "vertex shader compiles"
                                                   : "fragment shader compiles");
  return shader;
}

static unsigned channel(unsigned long pixel, unsigned long mask) {
  if (!mask)
    return 0;
  unsigned shift = 0;
  while (!((mask >> shift) & 1))
    shift++;
  unsigned long value = (pixel & mask) >> shift;
  unsigned long max = mask >> shift;
  return (unsigned)((value * 255) / max);
}

int main(void) {
  Display *dpy = XOpenDisplay(0);
  if (!dpy) {
    probe_print("SKIP no X display\n");
    probe_exit(77);
  }
  XSetWindowAttributes attrs;
  attrs.override_redirect = True;
  Window win = XCreateWindow(dpy, DefaultRootWindow(dpy), 40, 40, WIN_SIZE, WIN_SIZE, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWOverrideRedirect, &attrs);
  XMapWindow(dpy, win);
  XSync(dpy, False);

  EGLDisplay display = eglGetDisplay((EGLNativeDisplayType)dpy);
  EGLint major = 0, minor = 0;
  probe_check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor),
              "eglInitialize");
  probe_check(eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE, "eglBindAPI");
  const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                                  EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                  EGL_SAMPLES, 4, EGL_SAMPLE_BUFFERS, 1, EGL_NONE};
  EGLConfig config = 0;
  EGLint configs = 0;
  probe_check(eglChooseConfig(display, config_attribs, &config, 1, &configs) &&
                  configs == 1 && config,
              "eglChooseConfig(4x window)");
  EGLint samples = -1;
  eglGetConfigAttrib(display, config, EGL_SAMPLES, &samples);
  probe_check(samples == 4, "window config reports 4 samples");

  const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
  EGLSurface surface = eglCreateWindowSurface(display, config, win, 0);
  probe_check(context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE,
              "eglCreateContext/WindowSurface(4x)");
  probe_check(eglMakeCurrent(display, surface, surface, context) == EGL_TRUE,
              "eglMakeCurrent(4x)");

  GLint gl_samples = 0;
  glGetIntegerv(GL_SAMPLES, &gl_samples);
  probe_print("GL_SAMPLES=");
  probe_print_uint(gl_samples > 0 ? (unsigned)gl_samples : 0);
  probe_print("\n");

  GLuint program = glCreateProgram();
  glAttachShader(program, compile(GL_VERTEX_SHADER, vertex_source));
  glAttachShader(program, compile(GL_FRAGMENT_SHADER, fragment_source));
  glBindAttribLocation(program, 0, "position");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  probe_check(linked != 0, "program links");
  glUseProgram(program);
  GLuint vbo = 0;
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);
  GLint color = glGetUniformLocation(program, "color");

  glViewport(0, 0, WIN_SIZE, WIN_SIZE);
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glUniform4f(color, 0, 1, 0, 1);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(triangle), triangle, GL_STATIC_DRAW);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glUniform4f(color, 0, 0, 1, 1);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(quad), quad, GL_STATIC_DRAW);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  probe_check(glGetError() == GL_NO_ERROR, "4x scene draws cleanly");

  /* Swap goes through hw_present: the bridge must resolve the MSAA FBO into
   * the single-sampled presentation texture before reading it back. The PBO
   * readback can still be in flight after one swap, so a second swap flushes
   * the first frame to the window. */
  probe_check(eglSwapBuffers(display, surface) == EGL_TRUE, "eglSwapBuffers resolves");
  probe_check(eglSwapBuffers(display, surface) == EGL_TRUE, "second eglSwapBuffers presents");
  XSync(dpy, False);

  XImage *img = XGetImage(dpy, win, 0, 0, WIN_SIZE, WIN_SIZE, AllPlanes, ZPixmap);
  probe_check(img != 0, "XGetImage");
  if (img) {
    Visual *visual = DefaultVisual(dpy, 0);
    int blends = 0;
    for (int y = 0; y < WIN_SIZE; y++) {
      for (int x = 0; x < WIN_SIZE; x++) {
        unsigned long px = XGetPixel(img, x, y);
        unsigned r = channel(px, visual->red_mask);
        unsigned g = channel(px, visual->green_mask);
        unsigned b = channel(px, visual->blue_mask);
        if (r > 16 && r < 240 && g > 16 && g < 240 && b < 16)
          blends++;
      }
    }
    unsigned long center = XGetPixel(img, WIN_SIZE / 2, WIN_SIZE / 2);
    unsigned long inside = XGetPixel(img, 48, WIN_SIZE - 1 - 16);
    unsigned long outside = XGetPixel(img, 10, WIN_SIZE - 1 - 50);
    unsigned cr = channel(center, visual->red_mask), cg = channel(center, visual->green_mask),
             cb = channel(center, visual->blue_mask);
    unsigned ir = channel(inside, visual->red_mask), ig = channel(inside, visual->green_mask);
    unsigned orr = channel(outside, visual->red_mask),
             og = channel(outside, visual->green_mask);
    probe_print("window center rgb=");
    probe_print_uint(cr);
    probe_print(",");
    probe_print_uint(cg);
    probe_print(",");
    probe_print_uint(cb);
    probe_print(" edge blends=");
    probe_print_uint((unsigned)blends);
    probe_print("\n");
    probe_check(cr < 8 && cg < 8 && cb > 247, "presented front quad is blue");
    probe_check(ir < 8 && ig > 247, "presented triangle interior is green");
    probe_check(orr > 247 && og < 8, "presented background is red");
    probe_check(blends > 0, "presented image keeps MSAA edge coverage");
    XDestroyImage(img);
  }

  glDeleteBuffers(1, &vbo);
  glDeleteProgram(program);
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(display, surface);
  eglDestroyContext(display, context);
  eglTerminate(display);
  probe_print(probe_failed ? "RESULT: FAIL\n" : "RESULT: PASS\n");
  probe_exit(probe_failed ? 1 : 0);
}
