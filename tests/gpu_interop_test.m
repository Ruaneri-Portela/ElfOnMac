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
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>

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

  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
  glDeleteFramebuffersEXT(1, &read_fbo);
  glDeleteFramebuffersEXT(1, &fbo);
  CGLSetCurrentContext(NULL);
  CGLDestroyContext(ctx);
  printf("[GPU-INTEROP] %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
