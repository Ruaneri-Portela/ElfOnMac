/*
 * Focused EGL/GLES2 regression for the depth chain.
 *
 * The guest EGL config advertises EGL_DEPTH_SIZE=24. This probe checks that
 * the bridge FBO really carries a depth attachment and that GL_DEPTH_TEST
 * occludes a farther primitive drawn after a nearer one (draw order alone
 * would otherwise paint the farther one on top). It also verifies that
 * glClear honors its mask and that the ES2 shader path compiles/links.
 *
 * Rendering happens on an EGL pbuffer surface, so no X display is needed.
 */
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
  if (!status) {
    char log[512];
    GLsizei got = 0;
    glGetShaderInfoLog(shader, (GLsizei)sizeof(log) - 1, &got, log);
    log[got < (GLsizei)sizeof(log) ? got : (GLsizei)sizeof(log) - 1] = 0;
    probe_print("shader log: ");
    probe_print(log);
    probe_print("\n");
  }
  probe_check(status != 0, type == GL_VERTEX_SHADER ? "vertex shader compiles"
                                             : "fragment shader compiles");
  return shader;
}

/* Two full-screen quads: near (green) first, far (red) second. With depth
 * testing the far one must not overwrite the near one. */
static const GLfloat vertices[] = {
    -1, -1, 0.0f, 1, 1, -1, 0.0f, 1, 1, 1, 0.0f, 1,
    -1, -1, 0.0f, 1, 1, 1, 0.0f, 1, -1, 1, 0.0f, 1,
    -1, -1, 0.5f, 1, 1, -1, 0.5f, 1, 1, 1, 0.5f, 1,
    -1, -1, 0.5f, 1, 1, 1, 0.5f, 1, -1, 1, 0.5f, 1,
};

int main(void) {
  EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint major = 0, minor = 0;
  probe_check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor),
        "eglInitialize");
  const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                  EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                  EGL_DEPTH_SIZE, 24, EGL_NONE};
  EGLConfig config = 0;
  EGLint configs = 0;
  probe_check(eglChooseConfig(display, config_attribs, &config, 1, &configs) && configs == 1,
        "eglChooseConfig");
  EGLint depth_size = 0;
  probe_check(eglGetConfigAttrib(display, config, EGL_DEPTH_SIZE, &depth_size) &&
            depth_size >= 24,
        "EGL_DEPTH_SIZE >= 24");
  probe_print("EGL_DEPTH_SIZE=");
  probe_print_uint((unsigned)depth_size);
  probe_print("\n");

  probe_check(eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE, "eglBindAPI");
  const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT,
                                       context_attribs);
  probe_check(context != EGL_NO_CONTEXT, "eglCreateContext");
  const EGLint surface_attribs[] = {EGL_WIDTH, 320, EGL_HEIGHT, 240, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attribs);
  probe_check(surface != EGL_NO_SURFACE, "eglCreatePbufferSurface");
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
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(vertices), vertices,
               GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);

  glViewport(0, 0, 320, 240);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

  GLint color = glGetUniformLocation(program, "color");
  const GLfloat green[4] = {0, 1, 0, 1};
  const GLfloat red[4] = {1, 0, 0, 1};
  unsigned char pixel[4] = {0, 0, 0, 0};

  /* Control: without depth testing the second quad must win, otherwise the
   * occlusion check below could pass for the wrong reason. */
  glDisable(GL_DEPTH_TEST);
  glUniform4fv(color, 1, green);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glUniform4fv(color, 1, red);
  glDrawArrays(GL_TRIANGLES, 6, 6);
  glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_check(pixel[0] > 200 && pixel[1] < 50,
        "control: without depth test the later far quad wins");

  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_LESS);
  glUniform4fv(color, 1, green); /* near, drawn first */
  glDrawArrays(GL_TRIANGLES, 0, 6);
  glUniform4fv(color, 1, red); /* far, drawn second */
  glDrawArrays(GL_TRIANGLES, 6, 6);

  glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_print("center pixel rgba=");
  for (int i = 0; i < 4; i++) {
    probe_print_uint(pixel[i]);
    probe_print(i == 3 ? "\n" : ",");
  }
  probe_check(pixel[1] > 200 && pixel[0] < 50,
        "near (green) quad occludes later far (red) quad");

  /* glClear must honor its mask: a color-only clear keeps the depth buffer,
   * so the far quad stays hidden after it. */
  glClear(GL_COLOR_BUFFER_BIT);
  glUniform4fv(color, 1, red);
  glDrawArrays(GL_TRIANGLES, 6, 6);
  glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_check(pixel[0] < 50, "glClear(COLOR) keeps depth; far quad still occluded");

  /* glDepthMask(FALSE): the far red quad must not write depth, so the second
   * far quad (green, same z, GL_LESS) still passes. If the mask were ignored,
   * green would fail against red's depth and the pixel would stay red. */
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glDepthMask(GL_FALSE);
  glUniform4fv(color, 1, red);
  glDrawArrays(GL_TRIANGLES, 6, 6);
  glUniform4fv(color, 1, green);
  glDrawArrays(GL_TRIANGLES, 6, 6);
  glDepthMask(GL_TRUE);
  glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
  probe_check(pixel[1] > 200 && pixel[0] < 50,
              "glDepthMask(FALSE) suppresses depth writes");

  probe_check(glGetError() == GL_NO_ERROR, "no GL error");

  probe_print(probe_failed ? "GLES depth FAIL\n" : "GLES depth PASS\n");
  probe_exit(probe_failed ? 1 : 0);
  return 0;
}
