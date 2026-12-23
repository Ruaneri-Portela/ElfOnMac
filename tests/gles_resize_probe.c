/*
 * EGL/GLES2 resize regression.
 *
 * The X11 drawable grows after eglMakeCurrent. The bridge FBO must follow
 * the window bounds so a later glViewport at the new size rasterizes into
 * the whole drawable, while the application's viewport is not silently
 * overridden by the swap. Exits 77 when no X display is available.
 */
#include <X11/Xlib.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include "eom/tests/guest_probe_io.h"


static const char vertex_source[] =
    "attribute vec4 position;\n"
    "void main() { gl_Position = position; }\n";
static const char fragment_source[] =
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "void main() { gl_FragColor = color; }\n";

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

static const GLfloat quad[] = {
    -1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1,
    -1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1,
};

int main(void) {
  Display *dpy = XOpenDisplay(0);
  if (!dpy) {
    probe_print("SKIP no X display\n");
    probe_exit(77);
  }
  /* quartz-wm refuses client-initiated resizes of managed top-level
   * windows; an override-redirect window resizes deterministically. */
  XSetWindowAttributes attrs;
  attrs.override_redirect = True;
  Window win = XCreateWindow(dpy, DefaultRootWindow(dpy), 40, 40, 200, 200, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWOverrideRedirect, &attrs);
  XMapWindow(dpy, win);
  XSync(dpy, False);

  EGLDisplay display = eglGetDisplay((EGLNativeDisplayType)dpy);
  EGLint major = 0, minor = 0;
  probe_check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor),
              "eglInitialize");
  const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                  EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                  EGL_DEPTH_SIZE, 24, EGL_NONE};
  EGLConfig config = 0;
  EGLint configs = 0;
  probe_check(eglChooseConfig(display, config_attribs, &config, 1, &configs) &&
                  configs == 1,
              "eglChooseConfig");
  probe_check(eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE, "eglBindAPI");
  const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT,
                                       context_attribs);
  EGLSurface surface = eglCreateWindowSurface(display, config, win, 0);
  probe_check(context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE,
              "eglCreateContext/WindowSurface");
  probe_check(eglMakeCurrent(display, surface, surface, context) == EGL_TRUE,
              "eglMakeCurrent");

  GLuint vs = compile(GL_VERTEX_SHADER, vertex_source);
  GLuint fs = compile(GL_FRAGMENT_SHADER, fragment_source);
  GLuint program = glCreateProgram();
  glAttachShader(program, vs);
  glAttachShader(program, fs);
  glBindAttribLocation(program, 0, "position");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  probe_check(linked != 0, "program links");
  glUseProgram(program);
  GLuint vbo = 0;
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(quad), quad, GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);
  GLint color = glGetUniformLocation(program, "color");
  const GLfloat red[4] = {1, 0, 0, 1};
  const GLfloat green[4] = {0, 1, 0, 1};
  unsigned char pixel[4] = {0, 0, 0, 0};

  glViewport(0, 0, 200, 200);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glUniform4fv(color, 1, red);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_check(pixel[0] > 200, "initial 200x200 drawable renders");

  XResizeWindow(dpy, win, 400, 300);
  XSync(dpy, False);
  {
    Window root = 0;
    int gx = 0, gy = 0;
    unsigned gw = 0, gh = 0, border = 0, depth = 0;
    XGetGeometry(dpy, win, &root, &gx, &gy, &gw, &gh, &border, &depth);
    probe_print("guest geometry after resize=");
    probe_print_uint(gw);
    probe_print("x");
    probe_print_uint(gh);
    probe_print("\n");
  }
  /* What EGLUT's reshape callback does after a ConfigureNotify. */
  glViewport(0, 0, 400, 300);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glUniform4fv(color, 1, green);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  GLint vp_now[4] = {0, 0, 0, 0};
  glGetIntegerv(GL_VIEWPORT, vp_now);
  probe_print("viewport after resize=");
  probe_print_uint((unsigned)vp_now[2]);
  probe_print("x");
  probe_print_uint((unsigned)vp_now[3]);
  probe_print("\n");
  pixel[0] = pixel[1] = pixel[2] = pixel[3] = 0;
  glReadPixels(350, 250, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_print("pre-swap pixel(350,250) rgba=");
  for (int i = 0; i < 4; i++) {
    probe_print_uint(pixel[i]);
    probe_print(i == 3 ? "\n" : ",");
  }
  probe_check(pixel[1] > 200, "resized frame is drawn before the swap");
  probe_check(eglSwapBuffers(display, surface) == EGL_TRUE, "eglSwapBuffers");

  GLint vp[4] = {0, 0, 0, 0};
  glGetIntegerv(GL_VIEWPORT, vp);
  probe_check(vp[2] == 400 && vp[3] == 300,
              "application viewport survives the swap");

  pixel[0] = pixel[1] = pixel[2] = pixel[3] = 0;
  glReadPixels(350, 250, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_print("pixel(350,250) rgba=");
  for (int i = 0; i < 4; i++) {
    probe_print_uint(pixel[i]);
    probe_print(i == 3 ? "\n" : ",");
  }
  probe_check(pixel[1] > 200,
              "resized 400x300 drawable renders outside the old bounds");
  probe_check(glGetError() == GL_NO_ERROR, "no GL error");

  probe_print(probe_failed ? "GLES resize FAIL\n" : "GLES resize PASS\n");
  probe_exit(probe_failed ? 1 : 0);
  return 0;
}
