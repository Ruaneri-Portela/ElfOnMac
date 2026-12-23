/*
 * Focused EGL/GLES3 regression.
 *
 * Checks that the EGL config advertises EGL_OPENGL_ES3_BIT_KHR, that an ES3
 * context can be requested and queried back, and that the ES3 entry points the
 * shim exports behave: #version 300 es shaders compile, VAOs, sampler objects,
 * glTexStorage2D + glTexSubImage2D, glClearBufferfv and texture sampling all
 * produce the expected pixels. Also checks the multisampled EGL configs
 * (0/2/4 samples, selection and fallback rules) and that a 4x default
 * framebuffer really antialiases a triangle edge when resolved. Rendering
 * happens on EGL pbuffers, so no X display is needed.
 */
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>

#include "eom/tests/guest_probe_io.h"

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x0040
#endif
#ifndef EGL_CONTEXT_MINOR_VERSION_KHR
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif

static const char vertex_source[] =
    "#version 300 es\n"
    "in vec4 position;\n"
    "in vec2 texcoord;\n"
    "out vec2 v_texcoord;\n"
    "void main() { v_texcoord = texcoord; gl_Position = position; }\n";

static const char fragment_source[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 v_texcoord;\n"
    "uniform sampler2D tex;\n"
    "out vec4 frag_color;\n"
    "void main() { frag_color = texture(tex, v_texcoord); }\n";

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
  probe_check(status != 0,
              type == GL_VERTEX_SHADER ? "ES3 vertex shader compiles"
                                      : "ES3 fragment shader compiles");
  return shader;
}

/* Solid-color program for the MSAA coverage checks. */
static const char solid_vertex_source[] =
    "#version 300 es\n"
    "in vec4 position;\n"
    "void main() { gl_Position = position; }\n";

static const char solid_fragment_source[] =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "out vec4 frag_color;\n"
    "void main() { frag_color = color; }\n";

/* A green triangle over a red background, then a blue quad on top: the
 * triangle's diagonal edge gets partial coverage only with real MSAA, and the
 * center pixel must be the front (blue) primitive. */
static const GLfloat overlap_triangle[] = {
    -0.6f, -0.6f, 0, 1, 0.6f, -0.6f, 0, 1, 0.6f, 0.6f, 0, 1,
};
static const GLfloat overlap_quad[] = {
    -0.2f, -0.2f, 0, 1, 0.2f, -0.2f, 0, 1, 0.2f, 0.2f, 0, 1,
    -0.2f, -0.2f, 0, 1, 0.2f, 0.2f, 0, 1, -0.2f, 0.2f, 0, 1,
};

static void draw_overlap_scene(GLuint program, GLuint vbo) {
  glUseProgram(program);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, 0);
  glViewport(0, 0, 64, 64);
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  GLint color = glGetUniformLocation(program, "color");
  glUniform4f(color, 0, 1, 0, 1);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(overlap_triangle),
               overlap_triangle, GL_STATIC_DRAW);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glUniform4f(color, 0, 0, 1, 1);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(overlap_quad), overlap_quad,
               GL_STATIC_DRAW);
  glDrawArrays(GL_TRIANGLES, 0, 6);
}

/* Pixels along an edge that are a blend of the red background and the green
 * triangle: 0 on a hard-edged single-sampled buffer, > 0 with real MSAA. */
static int count_edge_blends(const unsigned char *rgba, int w, int h) {
  int n = 0;
  for (int k = 0; k < w * h; k++) {
    unsigned r = rgba[k * 4], g = rgba[k * 4 + 1], b = rgba[k * 4 + 2];
    if (r > 16 && r < 240 && g > 16 && g < 240 && b < 16)
      n++;
  }
  return n;
}

/* Sample count of the currently bound default framebuffer's color
 * attachment (the bridge's multisampled renderbuffer when the EGL config is
 * multisampled). -1 when it is not a renderbuffer. */
static int default_framebuffer_samples(void) {
  GLint type = 0, name = 0, samples = 0, prev_rb = 0;
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
  if (type != GL_RENDERBUFFER || !name)
    return -1;
  glGetIntegerv(GL_RENDERBUFFER_BINDING, &prev_rb);
  glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)name);
  glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &samples);
  glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prev_rb);
  return (int)samples;
}

static void probe_multisampling(EGLDisplay display, EGLConfig default_config,
                                EGLSurface default_surface, EGLContext default_context,
                                const EGLint *context_attribs,
                                const EGLint *surface_attribs) {
  EGLint samples = -1, sample_buffers = -1;
  probe_check(eglGetConfigAttrib(display, default_config, EGL_SAMPLES, &samples) &&
                  eglGetConfigAttrib(display, default_config, EGL_SAMPLE_BUFFERS,
                                     &sample_buffers) &&
                  samples == 0 && sample_buffers == 0,
              "default config is single-sampled");

  EGLConfig configs[8];
  EGLint count = 0;
  probe_check(eglGetConfigs(display, configs, 8, &count) && count >= 3,
              "EGL advertises single-sampled, 2x and 4x configs");
  probe_print("EGL configs=");
  probe_print_uint((unsigned)count);
  probe_print("\n");
  int seen[3] = {0, 0, 0};
  for (EGLint k = 0; k < count && k < 8; k++) {
    EGLint cs = -1, cb = -1;
    eglGetConfigAttrib(display, configs[k], EGL_SAMPLES, &cs);
    eglGetConfigAttrib(display, configs[k], EGL_SAMPLE_BUFFERS, &cb);
    if (cs == 0 && cb == 0)
      seen[0]++;
    else if (cs == 2 && cb == 1)
      seen[1]++;
    else if (cs == 4 && cb == 1)
      seen[2]++;
  }
  probe_check(seen[0] == 1 && seen[1] == 1 && seen[2] == 1,
              "configs report 0/2/4 samples consistently");

  /* Configs are sorted per EGL 1.5 and the size limit is respected. */
  EGLConfig limited[4] = {0, 0, 0, 0};
  EGLint limited_count = -1;
  eglChooseConfig(display, 0, limited, 2, &limited_count);
  EGLint s0 = -1, s1 = -1;
  if (limited[0])
    eglGetConfigAttrib(display, limited[0], EGL_SAMPLES, &s0);
  if (limited[1])
    eglGetConfigAttrib(display, limited[1], EGL_SAMPLES, &s1);
  probe_check(limited_count == 2 && s0 == 0 && s1 == 4 && !limited[2],
              "configs are sorted single, 4x, 2x and size-limited");
  EGLint total = -1;
  eglChooseConfig(display, 0, 0, 0, &total);
  probe_check(total == 3, "count-only query reports all 3 configs");

  /* A 0-sample request must still be answered with the single-sampled
   * config, not with a multisampled one just because it is "better". */
  const EGLint zero_attribs[] = {EGL_SAMPLES, 0, EGL_SAMPLE_BUFFERS, 0, EGL_NONE};
  EGLConfig zero_config = 0;
  EGLint zero_count = -1;
  probe_check(eglChooseConfig(display, zero_attribs, &zero_config, 1, &zero_count) &&
                  zero_count == 1 && zero_config,
              "0-sample request returns a config");
  samples = -1;
  if (zero_config)
    eglGetConfigAttrib(display, zero_config, EGL_SAMPLES, &samples);
  probe_check(samples == 0, "0-sample request gets the single-sampled config");

  const EGLint ms4_attribs[] = {EGL_SAMPLES, 4, EGL_SAMPLE_BUFFERS, 1, EGL_NONE};
  EGLConfig ms4_config = 0;
  EGLint ms4_count = -1;
  probe_check(eglChooseConfig(display, ms4_attribs, &ms4_config, 1, &ms4_count) &&
                  ms4_count == 1 && ms4_config,
              "eglChooseConfig(EGL_SAMPLES=4)");
  samples = sample_buffers = -1;
  EGLint ms4_id = 0;
  if (ms4_config) {
    eglGetConfigAttrib(display, ms4_config, EGL_SAMPLES, &samples);
    eglGetConfigAttrib(display, ms4_config, EGL_SAMPLE_BUFFERS, &sample_buffers);
    eglGetConfigAttrib(display, ms4_config, EGL_CONFIG_ID, &ms4_id);
  }
  probe_print("4x config EGL_SAMPLES=");
  probe_print_uint(samples > 0 ? (unsigned)samples : 0);
  probe_print(" EGL_SAMPLE_BUFFERS=");
  probe_print_uint(sample_buffers > 0 ? (unsigned)sample_buffers : 0);
  probe_print("\n");
  probe_check(samples == 4 && sample_buffers == 1,
              "4x request reports EGL_SAMPLES=4/EGL_SAMPLE_BUFFERS=1");

  /* 3x: matched by the 4x config (attributes are minimums) and sorted first. */
  const EGLint ms3_attribs[] = {EGL_SAMPLES, 3, EGL_NONE};
  EGLConfig ms3_config = 0;
  EGLint ms3_count = -1;
  samples = -1;
  eglChooseConfig(display, ms3_attribs, &ms3_config, 1, &ms3_count);
  if (ms3_config)
    eglGetConfigAttrib(display, ms3_config, EGL_SAMPLES, &samples);
  probe_check(ms3_count == 1 && samples == 4, "3x request is served by the 4x config");

  /* Above the host's GL_MAX_SAMPLES nothing matches; an app then falls back
   * to the largest advertised count. */
  GLint max_samples = 0;
  glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
  probe_print("GL_MAX_SAMPLES=");
  probe_print_uint(max_samples > 0 ? (unsigned)max_samples : 0);
  probe_print("\n");
  const EGLint too_many_attribs[] = {EGL_SAMPLES, max_samples + 4,
                                    EGL_SAMPLE_BUFFERS, 1, EGL_NONE};
  EGLint too_many_count = -1;
  eglChooseConfig(display, too_many_attribs, 0, 0, &too_many_count);
  probe_check(too_many_count == 0, "above GL_MAX_SAMPLES matches no config");
  const EGLint fallback_attribs[] = {EGL_SAMPLES, max_samples,
                                    EGL_SAMPLE_BUFFERS, 1, EGL_NONE};
  EGLConfig fallback_config = 0;
  EGLint fallback_count = -1;
  samples = -1;
  eglChooseConfig(display, fallback_attribs, &fallback_config, 1, &fallback_count);
  if (fallback_config)
    eglGetConfigAttrib(display, fallback_config, EGL_SAMPLES, &samples);
  probe_check(fallback_count == 1 && samples == max_samples,
              "fallback to GL_MAX_SAMPLES gets the matching config");

  /* App-level multisample FBO: the app can allocate its own MSAA target even
   * on the single-sampled config, and resolve it with a blit. */
  if (max_samples >= 2) {
    GLuint ms_fbo = 0, ms_rb = 0, resolve_fbo = 0, resolve_tex = 0;
    glGenFramebuffers(1, &ms_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glGenRenderbuffers(1, &ms_rb);
    glBindRenderbuffer(GL_RENDERBUFFER, ms_rb);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 2, GL_RGBA8, 64, 64);
    probe_check(glGetError() == GL_NO_ERROR, "glRenderbufferStorageMultisample(2)");
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_rb);
    probe_check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "2x multisample FBO complete");
    glViewport(0, 0, 64, 64);
    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glGenTextures(1, &resolve_tex);
    glBindTexture(GL_TEXTURE_2D, resolve_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glGenFramebuffers(1, &resolve_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, resolve_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, resolve_tex, 0);
    probe_check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "resolve FBO complete");
    glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo);
    glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    probe_check(glGetError() == GL_NO_ERROR, "multisample resolve blit");
    glBindFramebuffer(GL_READ_FRAMEBUFFER, resolve_fbo);
    unsigned char pixel[4] = {0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    probe_check(pixel[0] >= 62 && pixel[0] <= 66 && pixel[1] >= 126 && pixel[1] <= 130 &&
                    pixel[2] >= 189 && pixel[2] <= 193,
                "resolved multisample clear color");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &resolve_fbo);
    glDeleteTextures(1, &resolve_tex);
    glDeleteRenderbuffers(1, &ms_rb);
    glDeleteFramebuffers(1, &ms_fbo);
  } else {
    probe_print("app-level multisample FBO: SKIP (host max samples < 2)\n");
  }

  /* Solid-color program shared by the control and the MSAA scene. */
  GLuint program = glCreateProgram();
  glAttachShader(program, compile(GL_VERTEX_SHADER, solid_vertex_source));
  glAttachShader(program, compile(GL_FRAGMENT_SHADER, solid_fragment_source));
  glBindAttribLocation(program, 0, "position");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  probe_check(linked != 0, "solid-color program links");
  GLuint vbo = 0;
  glGenBuffers(1, &vbo);

  /* Control: the single-sampled default framebuffer has hard edges. */
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  draw_overlap_scene(program, vbo);
  static unsigned char image[64 * 64 * 4];
  glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, image);
  int control_blends = count_edge_blends(image, 64, 64);
  probe_print("single-sampled edge blends=");
  probe_print_uint((unsigned)control_blends);
  probe_print("\n");
  probe_check(control_blends == 0, "single-sampled edges are hard");

  /* Real 4x config: the bridge default framebuffer must be multisampled. */
  /* Share the default context: the scene program/VBO are created there and
   * are only valid here through a real share group. */
  EGLContext ms_context = eglCreateContext(display, ms4_config, default_context,
                                           context_attribs);
  EGLSurface ms_surface = eglCreatePbufferSurface(display, ms4_config,
                                                 surface_attribs);
  probe_check(ms_context != EGL_NO_CONTEXT && ms_surface != EGL_NO_SURFACE,
              "create 4x context/pbuffer surface");
  probe_check(eglMakeCurrent(display, ms_surface, ms_surface, ms_context) == EGL_TRUE,
              "make 4x context current");
  EGLint q_samples = -1, q_id = -1;
  eglQuerySurface(display, ms_surface, EGL_SAMPLES, &q_samples);
  eglQuerySurface(display, ms_surface, EGL_CONFIG_ID, &q_id);
  probe_check(q_samples == 4 && q_id == ms4_id,
              "eglQuerySurface reports the 4x config");

  GLint gl_samples = -1;
  glGetIntegerv(GL_SAMPLES, &gl_samples);
  int rb_samples = default_framebuffer_samples();
  probe_print("default framebuffer GL_SAMPLES=");
  probe_print_uint(gl_samples > 0 ? (unsigned)gl_samples : 0);
  probe_print(" renderbuffer samples=");
  probe_print_uint(rb_samples > 0 ? (unsigned)rb_samples : 0);
  probe_print("\n");
  probe_check(rb_samples == 4, "default framebuffer color is a 4x renderbuffer");

  draw_overlap_scene(program, vbo);
  probe_check(glGetError() == GL_NO_ERROR, "4x MSAA scene draws cleanly");
  GLuint resolve_tex = 0, resolve_fbo = 0;
  glGenTextures(1, &resolve_tex);
  glBindTexture(GL_TEXTURE_2D, resolve_tex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
  glGenFramebuffers(1, &resolve_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, resolve_fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         resolve_tex, 0);
  probe_check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
              "MSAA resolve FBO complete");
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo);
  glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  probe_check(glGetError() == GL_NO_ERROR, "bridge MSAA resolve blit");
  glBindFramebuffer(GL_READ_FRAMEBUFFER, resolve_fbo);
  probe_check(glGetError() == GL_NO_ERROR, "bind resolve FBO as read target");
  glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, image);
  probe_check(glGetError() == GL_NO_ERROR, "resolved image readback is clean");
  static const struct {
    int x, y;
    unsigned r, g, b;
    const char *what;
  } ms_points[] = {
      {48, 16, 0, 255, 0, "triangle interior is green"},
      {10, 50, 255, 0, 0, "background is red"},
      {32, 32, 0, 0, 255, "front quad is blue"},
  };
  for (unsigned k = 0; k < sizeof(ms_points) / sizeof(ms_points[0]); k++) {
    const unsigned char *p =
        image + (((unsigned long)ms_points[k].y * 64 + (unsigned long)ms_points[k].x) * 4);
    probe_print(ms_points[k].what);
    probe_print(": rgba=");
    for (int c = 0; c < 4; c++) {
      probe_print_uint(p[c]);
      probe_print(c == 3 ? "\n" : ",");
    }
    probe_check(p[0] == ms_points[k].r && p[1] == ms_points[k].g &&
                    p[2] == ms_points[k].b,
                ms_points[k].what);
  }
  int msaa_blends = count_edge_blends(image, 64, 64);
  probe_print("4x MSAA edge blends=");
  probe_print_uint((unsigned)msaa_blends);
  probe_print("\n");
  probe_check(msaa_blends > 0, "4x MSAA produces partial edge coverage");

  /* Direct readback from the multisampled default framebuffer resolves
   * implicitly (an app-visible EGL default framebuffer allows this). */
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  unsigned char direct[4] = {0, 0, 0, 0};
  glReadPixels(48, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, direct);
  probe_check(glGetError() == GL_NO_ERROR && direct[1] > 247 && direct[0] < 8,
              "default framebuffer readback resolves implicitly");

  glDeleteFramebuffers(1, &resolve_fbo);
  glDeleteTextures(1, &resolve_tex);
  glDeleteBuffers(1, &vbo);
  glDeleteProgram(program);
  eglDestroySurface(display, ms_surface);
  eglDestroyContext(display, ms_context);
  probe_check(eglMakeCurrent(display, default_surface, default_surface,
                             default_context) == EGL_TRUE,
              "restore the default context");
  GLint restored = -1;
  glGetIntegerv(GL_SAMPLES, &restored);
  probe_check(restored == 0, "single-sampled config is current again");
  unsigned char after[4] = {0, 0, 0, 0};
  glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, after);
  probe_check(glGetError() == GL_NO_ERROR, "readback works after restore");
}

/* ES 3.1 is not offered: the bridge is GL 4.1 (no compute/SSBO/image
 * load-store) and exports only the ES 3.0 entry-point set. The request is
 * clamped and the missing entry points stay absent instead of being stubs. */
static void probe_es31(EGLDisplay display, EGLConfig config) {
  const EGLint attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 1,
                           EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attribs);
  probe_check(context != EGL_NO_CONTEXT, "eglCreateContext(ES3.1 request)");
  EGLint major = -1, minor = -1;
  eglQueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &major);
  eglQueryContext(display, context, EGL_CONTEXT_MINOR_VERSION_KHR, &minor);
  probe_print("requested ES 3.1, context reports ES ");
  probe_print_uint((unsigned)major);
  probe_print(".");
  probe_print_uint((unsigned)minor);
  probe_print("\n");
  probe_check(major == 3 && minor == 0, "ES 3.1 request is clamped to ES 3.0");
  static const char *const es31_only[] = {"glDispatchCompute", "glMemoryBarrier",
                                         "glShaderStorageBlockBinding",
                                         "glTexStorage2DMultisample", "glBindVertexBuffer"};
  int absent = 0;
  for (unsigned i = 0; i < sizeof(es31_only) / sizeof(es31_only[0]); i++)
    absent += dlsym(RTLD_DEFAULT, es31_only[i]) == 0;
  probe_print("ES 3.1 entry points absent=");
  probe_print_uint((unsigned)absent);
  probe_print("\n");
  probe_check(absent == (int)(sizeof(es31_only) / sizeof(es31_only[0])),
              "no ES 3.1 entry point is exported");
  probe_check(dlsym(RTLD_DEFAULT, "glTexStorage2D") != 0,
              "ES 3.0 entry point control resolves");
  eglDestroyContext(display, context);
}

int main(void) {
  EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint major = 0, minor = 0;
  probe_check(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor),
              "eglInitialize");
  const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                                  EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
  EGLConfig config = 0;
  EGLint configs = 0;
  probe_check(eglChooseConfig(display, config_attribs, &config, 1, &configs) &&
                  configs == 1,
              "eglChooseConfig(ES3)");
  EGLint renderable = 0;
  probe_check(eglGetConfigAttrib(display, config, EGL_RENDERABLE_TYPE, &renderable) &&
                  (renderable & EGL_OPENGL_ES3_BIT_KHR),
              "EGL_RENDERABLE_TYPE has ES3 bit");
  EGLint samples = -1;
  eglGetConfigAttrib(display, config, EGL_SAMPLES, &samples);
  probe_print("EGL_SAMPLES=");
  probe_print_uint((unsigned)samples);
  probe_print("\n");
  probe_check(samples == 0, "single config is not multisampled");

  probe_check(eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE, "eglBindAPI");
  const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLContext context =
      eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
  probe_check(context != EGL_NO_CONTEXT, "eglCreateContext(ES3)");
  const EGLint surface_attribs[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attribs);
  probe_check(surface != EGL_NO_SURFACE, "eglCreatePbufferSurface");
  probe_check(eglMakeCurrent(display, surface, surface, context) == EGL_TRUE,
              "eglMakeCurrent");
  EGLint queried = 0;
  probe_check(eglQueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &queried) &&
                  queried == 3,
              "eglQueryContext reports ES3");
  probe_print("GL_VERSION=");
  probe_print((const char *)glGetString(GL_VERSION));
  probe_print("\n");

  GLint num_ext = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &num_ext);
  probe_check(num_ext > 0, "glGetStringi extension list is non-empty");
  const char *first_ext = (const char *)glGetStringi(GL_EXTENSIONS, 0);
  probe_check(first_ext != 0 && first_ext[0] != 0, "glGetStringi(0) returns a name");

  GLuint vao = 0, vbo = 0;
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  probe_check(glIsVertexArray(vao), "VAO is a vertex array");
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  /* position.xy, texcoord.xy */
  static const GLfloat vertices[] = {
      -1, -1, 0, 0, 1, -1, 1, 0, 1, 1, 1, 1,
      -1, -1, 0, 0, 1, 1, 1, 1, -1, 1, 0, 1,
  };
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(vertices), vertices,
               GL_STATIC_DRAW);

  GLuint program = glCreateProgram();
  glAttachShader(program, compile(GL_VERTEX_SHADER, vertex_source));
  glAttachShader(program, compile(GL_FRAGMENT_SHADER, fragment_source));
  glBindAttribLocation(program, 0, "position");
  glBindAttribLocation(program, 1, "texcoord");
  glLinkProgram(program);
  GLint linked = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  probe_check(linked != 0, "ES3 program links");
  glUseProgram(program);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), 0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                        (const void *)(2 * sizeof(GLfloat)));

  GLuint texture = 0;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2);
  probe_check(glGetError() == GL_NO_ERROR, "glTexStorage2D");
  static const GLubyte texels[4 * 4] = {
      255, 0,   0,   255, /* (0,0) red   */
      0,   255, 0,   255, /* (1,0) green */
      0,   0,   255, 255, /* (0,1) blue  */
      255, 255, 255, 255, /* (1,1) white */
  };
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, texels);
  probe_check(glGetError() == GL_NO_ERROR, "glTexSubImage2D");
  GLuint sampler = 0;
  glGenSamplers(1, &sampler);
  glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glBindSampler(0, sampler);
  probe_check(glIsSampler(sampler), "sampler object created");
  glUniform1i(glGetUniformLocation(program, "tex"), 0);

  const GLfloat clear[4] = {0, 0, 0, 1};
  glClearBufferfv(GL_COLOR, 0, clear);
  glViewport(0, 0, 64, 64);
  glDrawArrays(GL_TRIANGLES, 0, 6);
  probe_check(glGetError() == GL_NO_ERROR, "ES3 draw");

  static const struct {
    int x, y;
    unsigned r, g, b;
    const char *what;
  } points[] = {
      {16, 16, 255, 0, 0, "bottom-left texel is red"},
      {48, 16, 0, 255, 0, "bottom-right texel is green"},
      {16, 48, 0, 0, 255, "top-left texel is blue"},
      {48, 48, 255, 255, 255, "top-right texel is white"},
  };
  for (unsigned k = 0; k < sizeof(points) / sizeof(points[0]); k++) {
    unsigned char pixel[4] = {0, 0, 0, 0};
    glReadPixels(points[k].x, points[k].y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    probe_check(pixel[0] == points[k].r && pixel[1] == points[k].g &&
                    pixel[2] == points[k].b,
                points[k].what);
  }

  probe_multisampling(display, config, surface, context, context_attribs,
                      surface_attribs);
  probe_es31(display, config);

  glDeleteSamplers(1, &sampler);
  glDeleteTextures(1, &texture);
  glDeleteBuffers(1, &vbo);
  glDeleteVertexArrays(1, &vao);
  glDeleteProgram(program);
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglTerminate(display);
  probe_print(probe_failed ? "RESULT: FAIL\n" : "RESULT: PASS\n");
  probe_exit(probe_failed ? 1 : 0);
}
