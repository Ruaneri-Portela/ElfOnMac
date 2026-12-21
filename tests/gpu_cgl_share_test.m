/*
 * gpu_cgl_share_test.m - can a texture imported on the main thread be sampled
 * from a shared CGL context on a secondary pthread?
 *
 * CGLTexImageIOSurface2D is reported to succeed only on the process main
 * thread in the ElfOnMac process, so a GPU import path needs a main-thread
 * importer. This probe separates the two variables (format combination and
 * thread) and verifies the other half of that design: a CGL context created on
 * a secondary pthread with the main-thread context as its share group sees the
 * imported texture object and its IOSurface content.
 *
 * Steps:
 *  1. main thread: scan target/format/type combinations for
 *     CGLTexImageIOSurface2D and pick the first that succeeds.
 *  2. main thread: CGL context A, texture T imported from a magenta IOSurface.
 *  3. pthread: shared context B = CGLCreateContext(pix, A), glIsTexture(T),
 *     glGetTexImage(T) and a fixed-function draw sampling T into an FBO.
 *  4. pthread: CGLTexImageIOSurface2D into a fresh texture (records whether
 *     the main-thread restriction is still present with a shared context).
 *
 * Exits 77 when CGL is unavailable (headless CI without a GPU).
 */
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <IOSurface/IOSurface.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 64
#define H 64

extern void glGenFramebuffersEXT(GLsizei, GLuint *);
extern void glBindFramebufferEXT(GLenum, GLuint);
extern void glFramebufferTexture2DEXT(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum glCheckFramebufferStatusEXT(GLenum);
#define GL_FRAMEBUFFER_EXT 0x8D40
#define GL_COLOR_ATTACHMENT0_EXT 0x8CE0
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5

static IOSurfaceRef make_surface(void) {
  int w = W, h = H, bpe = 4;
  uint32_t pf = 'BGRA';
  CFNumberRef nw = CFNumberCreate(NULL, kCFNumberIntType, &w);
  CFNumberRef nh = CFNumberCreate(NULL, kCFNumberIntType, &h);
  CFNumberRef nb = CFNumberCreate(NULL, kCFNumberIntType, &bpe);
  CFNumberRef np = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf);
  CFTypeRef keys[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                       kIOSurfacePixelFormat};
  CFTypeRef vals[4] = {nw, nh, nb, np};
  CFDictionaryRef dict = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 4,
                                            &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
  IOSurfaceRef s = IOSurfaceCreate(dict);
  CFRelease(dict);
  CFRelease(nw);
  CFRelease(nh);
  CFRelease(nb);
  CFRelease(np);
  return s;
}

static void fill_surface(IOSurfaceRef surf, uint32_t bgra) {
  IOSurfaceLock(surf, 0, NULL);
  uint32_t *base = IOSurfaceGetBaseAddress(surf);
  size_t stride = IOSurfaceGetBytesPerRow(surf);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++)
      *(uint32_t *)((char *)base + (size_t)y * stride + (size_t)x * 4) = bgra;
  IOSurfaceUnlock(surf, 0, NULL);
}

struct format_combo {
  const char *name;
  GLenum target;
  GLenum internal;
  GLenum format;
  GLenum type;
};

static const struct format_combo combos[] = {
    {"2D RGBA8 BGRA UNSIGNED_BYTE", GL_TEXTURE_2D, GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE},
    {"2D RGBA8 BGRA UNSIGNED_INT_8_8_8_8_REV", GL_TEXTURE_2D, GL_RGBA8, GL_BGRA,
     GL_UNSIGNED_INT_8_8_8_8_REV},
    {"RECT RGBA8 BGRA UNSIGNED_INT_8_8_8_8_REV", GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, GL_BGRA,
     GL_UNSIGNED_INT_8_8_8_8_REV},
    {"RECT RGBA8 BGRA UNSIGNED_BYTE", GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, GL_BGRA,
     GL_UNSIGNED_BYTE},
};
#define N_COMBOS ((int)(sizeof(combos) / sizeof(combos[0])))

static CGLError try_import(CGLContextObj ctx, IOSurfaceRef surf, const struct format_combo *c,
                          GLuint *texture) {
  glGenTextures(1, texture);
  glBindTexture(c->target, *texture);
  glTexParameteri(c->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(c->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  return CGLTexImageIOSurface2D(ctx, c->target, c->internal, W, H, c->format, c->type, surf, 0);
}

struct share_job {
  CGLContextObj shared;
  CGLPixelFormatObj pix;
  GLuint imported;
  GLenum target;
  int is_texture;
  int shared_import[N_COMBOS];
  int get_image_ok;
  uint32_t get_image_center;
  int draw_ok;
  uint32_t draw_center;
};

static uint32_t read_center(void) {
  unsigned char px[4] = {0};
  glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  return ((uint32_t)px[0] << 16) | ((uint32_t)px[1] << 8) | (uint32_t)px[2];
}

static void *share_thread(void *arg) {
  struct share_job *job = arg;
  CGLContextObj ctx = NULL;
  job->is_texture = 0;
  for (int i = 0; i < N_COMBOS; i++)
    job->shared_import[i] = -1;
  job->get_image_ok = 0;
  job->get_image_center = 0;
  job->draw_ok = 0;
  job->draw_center = 0;
  if (CGLCreateContext(job->pix, job->shared, &ctx) != kCGLNoError || !ctx)
    return NULL;
  CGLSetCurrentContext(ctx);
  job->is_texture = glIsTexture(job->imported) ? 1 : 0;

  /* Read the imported texture directly. */
  glBindTexture(job->target, job->imported);
  while (glGetError() != GL_NO_ERROR) { }
  unsigned char *pixels = calloc((size_t)W * H, 4);
  if (pixels) {
    glGetTexImage(job->target, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    job->get_image_ok = glGetError() == GL_NO_ERROR;
    uint32_t *p = (uint32_t *)(pixels + ((size_t)(H / 2) * W + W / 2) * 4);
    job->get_image_center = *p & 0xffffffu;
    free(pixels);
  }

  /* Sample it through the fixed-function pipeline into an FBO. */
  GLuint target = 0, fbo = 0;
  glGenTextures(1, &target);
  glBindTexture(GL_TEXTURE_2D, target);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glGenFramebuffersEXT(1, &fbo);
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
  glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, target, 0);
  if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT) {
    int rect = job->target == GL_TEXTURE_RECTANGLE_ARB;
    float s = rect ? (float)W : 1.0f, t = rect ? (float)H : 1.0f;
    glViewport(0, 0, W, H);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(job->target);
    glBindTexture(job->target, job->imported);
    glTexParameteri(job->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(job->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 1, 0, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);
    glVertex2f(0, 0);
    glTexCoord2f(s, 0);
    glVertex2f(1, 0);
    glTexCoord2f(s, t);
    glVertex2f(1, 1);
    glTexCoord2f(0, t);
    glVertex2f(0, 1);
    glEnd();
    glFinish();
    job->draw_center = read_center();
    job->draw_ok = 1;
  }

  /* Does the main-thread restriction depend on the format combination? Scan
   * the same combinations in this shared context. */
  IOSurfaceRef surface = make_surface();
  fill_surface(surface, 0xff00ff00u);
  for (int i = 0; i < N_COMBOS; i++) {
    GLuint fresh = 0;
    job->shared_import[i] = (int)try_import(ctx, surface, &combos[i], &fresh);
  }
  CFRelease(surface);

  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
  CGLSetCurrentContext(NULL);
  CGLDestroyContext(ctx);
  return NULL;
}

int main(void) {
  CGLPixelFormatAttribute attrs[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
                                     kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
                                     (CGLPixelFormatAttribute)0};
  CGLPixelFormatObj pix = NULL;
  GLint npix = 0;
  if (CGLChoosePixelFormat(attrs, &pix, &npix) != kCGLNoError || !pix) {
    printf("[CGL-SHARE] SKIP no CGL pixel format\n");
    return 77;
  }
  CGLContextObj main_ctx = NULL;
  if (CGLCreateContext(pix, NULL, &main_ctx) != kCGLNoError || !main_ctx) {
    printf("[CGL-SHARE] SKIP no CGL context\n");
    CGLDestroyPixelFormat(pix);
    return 77;
  }
  CGLSetCurrentContext(main_ctx);
  printf("[CGL-SHARE] main renderer=%s\n", glGetString(GL_RENDERER));

  IOSurfaceRef surf = make_surface();
  if (!surf) {
    printf("[CGL-SHARE] SKIP no IOSurface\n");
    return 77;
  }
  fill_surface(surf, 0xffff00ffu); /* magenta BGRA */

  GLuint tex = 0;
  const struct format_combo *chosen = NULL;
  for (size_t i = 0; i < sizeof(combos) / sizeof(combos[0]); i++) {
    GLuint candidate = 0;
    CGLError err = try_import(main_ctx, surf, &combos[i], &candidate);
    printf("[CGL-SHARE] main import %-45s = %d (%s)\n", combos[i].name, (int)err,
           CGLErrorString(err));
    if (err == kCGLNoError) {
      if (!chosen) {
        chosen = &combos[i];
        tex = candidate;
      }
    }
  }
  if (!chosen) {
    printf("[CGL-SHARE] STOP no main-thread import combination accepted\n");
    return 1;
  }
  printf("[CGL-SHARE] using %s texture=%u\n", chosen->name, tex);
  glFinish();

  struct share_job job;
  memset(&job, 0, sizeof(job));
  job.shared = main_ctx;
  job.pix = pix;
  job.imported = tex;
  job.target = chosen->target;
  for (int i = 0; i < N_COMBOS; i++)
    job.shared_import[i] = -1;
  pthread_t thread;
  if (pthread_create(&thread, NULL, share_thread, &job)) {
    printf("[CGL-SHARE] STOP could not create pthread\n");
    return 1;
  }
  pthread_join(thread, NULL);

  printf("[CGL-SHARE] shared glIsTexture(T)=%d\n", job.is_texture);
  printf("[CGL-SHARE] shared glGetTexImage ok=%d center=%#06x\n", job.get_image_ok,
         job.get_image_center);
  printf("[CGL-SHARE] shared draw ok=%d center=%#06x\n", job.draw_ok, job.draw_center);
  for (int i = 0; i < N_COMBOS; i++)
    printf("[CGL-SHARE] shared import %-45s = %d (%s)\n", combos[i].name,
           job.shared_import[i],
           job.shared_import[i] >= 0 ? CGLErrorString((CGLError)job.shared_import[i]) : "n/a");

  int visible = job.is_texture && job.draw_ok;
  int sampled = job.draw_ok && job.draw_center == 0xff00ffu;
  int any_thread_import = 0;
  for (int i = 0; i < N_COMBOS; i++)
    any_thread_import |= job.shared_import[i] == kCGLNoError;
  printf("[CGL-SHARE] visibility %s, sampling %s, pthread import %s\n",
         visible ? "PASS" : "FAIL", sampled ? "PASS" : "FAIL",
         any_thread_import ? "PASS" : "FAIL");

  CGLSetCurrentContext(NULL);
  CGLDestroyContext(main_ctx);
  CGLDestroyPixelFormat(pix);
  CFRelease(surf);
  return visible && sampled ? 0 : 1;
}
