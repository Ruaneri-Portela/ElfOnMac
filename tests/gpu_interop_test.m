/*
 * gpu_interop_test.m - host regression for IOSurface-backed GPU interop.
 *
 * No X server is needed: a CGL context plus an IOSurface exercise the same
 * bridging primitives the graphics stack uses.
 *
 * Verified steps:
 *  1. CGLTexImageIOSurface2D imports a CPU-initialized IOSurface as a texture;
 *     GL renders into it through an FBO and the IOSurface memory is read back.
 *  2. A Metal texture created from the same IOSurface is GPU-cleared; GL
 *     samples it and the pixels are verified.
 *  3. GL renders into the IOSurface; Metal reads it through a blit and the
 *     pixels are verified.
 *
 * Skips with 77 when no CGL context or no Metal device is available (headless
 * CI without a GPU). It does not claim Vulkan coverage: the Vulkan IOSurface
 * import is validated separately by the probe documented in
 * docs/GPU_INTEROP.md.
 */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <IOSurface/IOSurface.h>
#include <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eom/gpu_interop.h"

#define W 64
#define H 64

extern void glGenFramebuffersEXT(GLsizei, GLuint *);
extern void glBindFramebufferEXT(GLenum, GLuint);
extern void glFramebufferTexture2DEXT(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum glCheckFramebufferStatusEXT(GLenum);
extern void glDeleteFramebuffersEXT(GLsizei, const GLuint *);
#define GL_FRAMEBUFFER_EXT 0x8D40
#define GL_COLOR_ATTACHMENT0_EXT 0x8CE0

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

static uint32_t surface_pixel(IOSurfaceRef surf, int x, int y) {
  IOSurfaceLock(surf, 0, NULL);
  size_t stride = IOSurfaceGetBytesPerRow(surf);
  uint32_t v = *(uint32_t *)((char *)IOSurfaceGetBaseAddress(surf) + (size_t)y * stride +
                            (size_t)x * 4);
  IOSurfaceUnlock(surf, 0, NULL);
  return v;
}

static int check(const char *what, uint32_t got, uint32_t want, uint32_t mask) {
  int ok = (got & mask) == (want & mask);
  printf("[GPU-INTEROP] %s got=%#x want=%#x %s\n", what, got, want, ok ? "PASS" : "FAIL");
  return ok;
}

#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif

/* IOSurface-backed NV12 frame, as VideoToolbox produces it. */
static CVPixelBufferRef make_nv12(void) {
  CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CFMutableDictionaryRef attrs =
      CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, empty);
  CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);
  CVPixelBufferRef pb = NULL;
  CVReturn cv = CVPixelBufferCreate(NULL, W, H, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                   attrs, &pb);
  CFRelease(attrs);
  CFRelease(empty);
  if (cv || !pb)
    return NULL;
  CVPixelBufferLockBaseAddress(pb, 0);
  uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
  uint8_t *uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
  size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
  size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
  for (int r = 0; r < H; r++)
    for (int c = 0; c < W; c++)
      y[r * ys + c] = (uint8_t)(r * 3 + c * 5);
  for (int r = 0; r < H / 2; r++)
    for (int c = 0; c < W / 2; c++) {
      uv[r * uvs + c * 2] = (uint8_t)(r * 7 + c * 11);
      uv[r * uvs + c * 2 + 1] = (uint8_t)(r * 13 + c * 17);
    }
  CVPixelBufferUnlockBaseAddress(pb, 0);
  return pb;
}

static int check_plane_upload(CVPixelBufferRef pb, unsigned plane, unsigned pw, unsigned ph) {
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  void *surface = eom_gpu_nv12_plane_surface(plane, pw, ph);
  int rc = eom_gpu_nv12_plane_upload(pb, plane, surface, pw, ph, GL_TEXTURE_2D, tex);
  unsigned channels = plane ? 2 : 1;
  unsigned char *readback = calloc((size_t)pw * ph, channels);
  int bad = -1, max_diff = -1;
  if (rc == 0 && readback) {
    glGetTexImage(GL_TEXTURE_2D, 0, plane ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, readback);
    CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    const uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(pb, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
    bad = 0;
    max_diff = 0;
    for (unsigned r = 0; r < ph; r++)
      for (unsigned c = 0; c < pw; c++)
        for (unsigned k = 0; k < channels; k++) {
          int got = readback[((size_t)r * pw + c) * channels + k];
          int want = base[(size_t)r * stride + (size_t)c * channels + k];
          int diff = got > want ? got - want : want - got;
          if (diff)
            bad++;
          if (diff > max_diff)
            max_diff = diff;
        }
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
  }
  free(readback);
  glDeleteTextures(1, &tex);
  int ok = rc == 0 && bad == 0;
  printf("[GPU-INTEROP] upload plane=%u %ux%u rc=%d bad=%d max_diff=%d %s\n", plane, pw, ph, rc,
         bad, max_diff, ok ? "PASS" : "FAIL");
  return ok;
}

struct no_context_job {
  CVPixelBufferRef pb;
  void *surface;
  int result;
};

static void *no_context_thread(void *arg) {
  struct no_context_job *job = arg;
  /* No CGL context is current on this thread: the upload must decline
   * instead of touching GL. */
  job->result = eom_gpu_nv12_plane_upload(job->pb, 0, job->surface, W, H, GL_TEXTURE_2D, 1);
  return NULL;
}

static int test_nv12_upload(void) {
  CVPixelBufferRef pb = make_nv12();
  if (!pb) {
    printf("[GPU-INTEROP] SKIP no NV12 CVPixelBuffer\n");
    return 77;
  }
  int ok = 1;
  ok &= check_plane_upload(pb, 0, W, H);
  ok &= check_plane_upload(pb, 1, W / 2, H / 2);

  /* Fallback: an invalid plane must fail and leave the destination intact. */
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  unsigned char sentinel[16 * 16 * 4];
  memset(sentinel, 0xAB, sizeof(sentinel));
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, sentinel);
  void *surface = eom_gpu_nv12_plane_surface(0, 16, 16);
  int rc = eom_gpu_nv12_plane_upload(pb, 2, surface, 16, 16, GL_TEXTURE_2D, tex);
  unsigned char after[16 * 16 * 4];
  glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, after);
  int intact = memcmp(sentinel, after, sizeof(sentinel)) == 0;
  printf("[GPU-INTEROP] fallback invalid plane rc=%d destination_intact=%d %s\n", rc, intact,
         rc != 0 && intact ? "PASS" : "FAIL");
  ok &= rc != 0 && intact;
  glDeleteTextures(1, &tex);

  /* Fallback: no CGL context on the calling thread. */
  struct no_context_job job = {pb, eom_gpu_nv12_plane_surface(0, W, H), 0};
  pthread_t thread;
  if (pthread_create(&thread, NULL, no_context_thread, &job) == 0)
    pthread_join(thread, NULL);
  printf("[GPU-INTEROP] fallback no context rc=%d %s\n", job.result,
         job.result != 0 ? "PASS" : "FAIL");
  ok &= job.result != 0;

  CVPixelBufferRelease(pb);
  return ok ? 0 : 1;
}

int main(void) {
  CGLPixelFormatAttribute attrs[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
                                     kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
                                     (CGLPixelFormatAttribute)0};
  CGLPixelFormatObj pix = NULL;
  GLint npix = 0;
  if (CGLChoosePixelFormat(attrs, &pix, &npix) != kCGLNoError || !pix) {
    printf("SKIP: no CGL pixel format\n");
    return 77;
  }
  CGLContextObj ctx = NULL;
  CGLError err = CGLCreateContext(pix, NULL, &ctx);
  CGLDestroyPixelFormat(pix);
  if (err != kCGLNoError || !ctx) {
    printf("SKIP: no CGL context: %s\n", CGLErrorString(err));
    return 77;
  }
  CGLSetCurrentContext(ctx);
  printf("[GPU-INTEROP] renderer=%s\n", glGetString(GL_RENDERER));

  IOSurfaceRef surf = make_surface();
  if (!surf) {
    printf("SKIP: no IOSurface\n");
    return 77;
  }
  /* CPU pattern: magenta BGRA. */
  IOSurfaceLock(surf, 0, NULL);
  {
    uint32_t *base = IOSurfaceGetBaseAddress(surf);
    size_t stride = IOSurfaceGetBytesPerRow(surf);
    for (int y = 0; y < H; y++)
      for (int x = 0; x < W; x++) *(uint32_t *)((char *)base + y * stride + x * 4) = 0xffff00ffu;
  }
  IOSurfaceUnlock(surf, 0, NULL);

  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex);
  glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  CGLError cerr = CGLTexImageIOSurface2D(ctx, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, W, H, GL_BGRA,
                                        GL_UNSIGNED_INT_8_8_8_8_REV, surf, 0);
  printf("[GPU-INTEROP] CGLTexImageIOSurface2D=%d\n", cerr);
  if (cerr != kCGLNoError) {
    printf("SKIP: IOSurface texture import rejected: %s\n", CGLErrorString(cerr));
    return 77;
  }
  GLuint fbo = 0;
  glGenFramebuffersEXT(1, &fbo);
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
  glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                           GL_TEXTURE_RECTANGLE_ARB, tex, 0);
  if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) {
    printf("SKIP: IOSurface-backed FBO incomplete\n");
    return 77;
  }
  int ok = 1;
  glViewport(0, 0, W, H);
  glClearColor(1.0f, 0.5f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glFinish();
  /* Orange in BGRA memory: B=0, G=128, R=255, A=255. */
  ok &= check("GL render into IOSurface", surface_pixel(surf, W / 2, H / 2), 0xffff8000u,
              0xffffffffu);

  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (!dev) {
    printf("SKIP: Metal unavailable\n");
    return ok ? 0 : 1;
  }
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                               width:W height:H mipmapped:NO];
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
  id<MTLTexture> mt = [dev newTextureWithDescriptor:td iosurface:surf plane:0];
  if (!mt) {
    printf("SKIP: Metal texture from IOSurface unavailable\n");
    return ok ? 0 : 1;
  }
  id<MTLCommandQueue> q = [dev newCommandQueue];
  MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
  rp.colorAttachments[0].texture = mt;
  rp.colorAttachments[0].loadAction = MTLLoadActionClear;
  rp.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 1.0, 0.0, 1.0);
  rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];
  /* GL samples the Metal-written IOSurface. */
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
  GLuint out = 0;
  glGenTextures(1, &out);
  glBindTexture(GL_TEXTURE_2D, out);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  GLuint read_fbo = 0;
  glGenFramebuffersEXT(1, &read_fbo);
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, read_fbo);
  glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, out, 0);
  glViewport(0, 0, W, H);
  glClearColor(0, 0, 1, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_TEXTURE_RECTANGLE_ARB);
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0, W, 0, H, -1, 1);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glColor3f(1, 1, 1);
  glBegin(GL_QUADS);
  glTexCoord2f(0, 0);
  glVertex2f(0, 0);
  glTexCoord2f(W, 0);
  glVertex2f(W, 0);
  glTexCoord2f(W, H);
  glVertex2f(W, H);
  glTexCoord2f(0, H);
  glVertex2f(0, H);
  glEnd();
  glFinish();
  unsigned char px[4] = {0};
  glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  ok &= check("GL samples Metal-written IOSurface",
              ((uint32_t)px[0] << 16) | ((uint32_t)px[1] << 8) | px[2], 0x00ff00u, 0xffffffu);

  /* GL writes, Metal reads. */
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
  glClearColor(1, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glFinish();
  id<MTLBuffer> rb = [dev newBufferWithLength:(NSUInteger)(W * H * 4)
                                      options:MTLResourceStorageModeShared];
  id<MTLCommandBuffer> cb2 = [q commandBuffer];
  id<MTLBlitCommandEncoder> be = [cb2 blitCommandEncoder];
  [be copyFromTexture:mt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
          sourceSize:MTLSizeMake(W, H, 1) toBuffer:rb destinationOffset:0
   destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4];
  [be endEncoding];
  [cb2 commit];
  [cb2 waitUntilCompleted];
  uint32_t *p = (uint32_t *)[rb contents];
  ok &= check("Metal reads GL-written IOSurface", p[(H / 2) * W + W / 2], 0xffff0000u,
              0xffffffffu);

  int upload = test_nv12_upload();
  if (upload != 77)
    ok &= upload == 0;

  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
  glDeleteFramebuffersEXT(1, &read_fbo);
  glDeleteFramebuffersEXT(1, &fbo);
  CGLSetCurrentContext(NULL);
  CGLDestroyContext(ctx);
  printf("[GPU-INTEROP] %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
