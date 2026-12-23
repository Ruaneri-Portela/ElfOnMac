/*
 * gpu_interop.m - GPU-side NV12 plane preparation for the VA-API/EGL path.
 *
 * A decoded CVPixelBuffer is imported through CVMetalTextureCache (Y as R8,
 * UV as RG8) and converted by a Metal compute kernel into a BGRA IOSurface
 * that CGLTexImageIOSurface2D can import into OpenGL. The IOSurface is cached
 * and rotated so the GL consumer is not overwritten immediately.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreVideo/CVMetalTextureCache.h>
#import <IOSurface/IOSurface.h>

#include "eom/gpu_interop.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#define EOM_GPU_SLOTS 3
#define EOM_GPU_ENTRIES 4

static pthread_mutex_t gpu_lock = PTHREAD_MUTEX_INITIALIZER;
static id<MTLDevice> gpu_device;
static id<MTLCommandQueue> gpu_queue;
static id<MTLComputePipelineState> gpu_y_pipeline, gpu_uv_pipeline, gpu_copy_pipeline;
static CVMetalTextureCacheRef gpu_texture_cache;

int eom_gpu_metal_available(void) { return MTLCreateSystemDefaultDevice() != nil; }

static const char *gpu_kernel_source =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "kernel void y_to_bgra(texture2d<float, access::read> y [[texture(0)]],\n"
    "                      texture2d<float, access::write> out [[texture(1)]],\n"
    "                      uint2 gid [[thread_position_in_grid]]) {\n"
    "  out.write(float4(y.read(gid).r, 0.0, 0.0, 1.0), gid);\n"
    "}\n"
    "kernel void uv_to_bgra(texture2d<float, access::read> uv [[texture(0)]],\n"
    "                       texture2d<float, access::write> out [[texture(1)]],\n"
    "                       uint2 gid [[thread_position_in_grid]]) {\n"
    "  float2 v = uv.read(gid).rg;\n"
    "  out.write(float4(v.x, v.y, 0.0, 1.0), gid);\n"
    "}\n"
    "kernel void plane_copy(texture2d<float, access::read> in [[texture(0)]],\n"
    "                       texture2d<float, access::write> out [[texture(1)]],\n"
    "                       uint2 gid [[thread_position_in_grid]]) {\n"
    "  out.write(in.read(gid), gid);\n"
    "}\n";

struct gpu_entry {
  unsigned plane, width, height;
  IOSurfaceRef surface[EOM_GPU_SLOTS];
  unsigned next;
};
static struct gpu_entry gpu_entries[EOM_GPU_ENTRIES];
static unsigned gpu_entry_count;

static IOSurfaceRef gpu_make_surface_format(unsigned width, unsigned height, unsigned bpe,
                                           uint32_t format) {
  int w = (int)width, h = (int)height, b = (int)bpe;
  uint32_t pf = format;
  CFNumberRef nw = CFNumberCreate(NULL, kCFNumberIntType, &w);
  CFNumberRef nh = CFNumberCreate(NULL, kCFNumberIntType, &h);
  CFNumberRef nb = CFNumberCreate(NULL, kCFNumberIntType, &b);
  CFNumberRef nf = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf);
  CFTypeRef keys[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                       kIOSurfacePixelFormat};
  CFTypeRef values[4] = {nw, nh, nb, nf};
  CFDictionaryRef dict = CFDictionaryCreate(NULL, (const void **)keys, (const void **)values, 4,
                                            &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
  IOSurfaceRef surface = IOSurfaceCreate(dict);
  CFRelease(dict);
  CFRelease(nw);
  CFRelease(nh);
  CFRelease(nb);
  CFRelease(nf);
  return surface;
}

static IOSurfaceRef gpu_make_surface(unsigned width, unsigned height) {
  return gpu_make_surface_format(width, height, 4, 'BGRA');
}

static IOSurfaceRef gpu_cached_surface(unsigned plane, unsigned width, unsigned height) {
  struct gpu_entry *entry = NULL;
  for (unsigned i = 0; i < gpu_entry_count; i++)
    if (gpu_entries[i].plane == plane && gpu_entries[i].width == width &&
        gpu_entries[i].height == height) {
      entry = &gpu_entries[i];
      break;
    }
  if (!entry) {
    if (gpu_entry_count < EOM_GPU_ENTRIES) {
      entry = &gpu_entries[gpu_entry_count++];
    } else {
      entry = &gpu_entries[0]; /* evict the oldest layout */
      for (unsigned i = 0; i < EOM_GPU_SLOTS; i++) {
        if (entry->surface[i])
          CFRelease(entry->surface[i]);
        entry->surface[i] = NULL;
      }
    }
    entry->plane = plane;
    entry->width = width;
    entry->height = height;
    entry->next = 0;
  }
  unsigned slot = entry->next++ % EOM_GPU_SLOTS;
  if (!entry->surface[slot])
    entry->surface[slot] = gpu_make_surface(width, height);
  return entry->surface[slot];
}

static int gpu_ready(void) {
  if (gpu_device)
    return gpu_y_pipeline && gpu_uv_pipeline && gpu_copy_pipeline && gpu_texture_cache;
  gpu_device = MTLCreateSystemDefaultDevice();
  if (!gpu_device)
    return 0;
  gpu_queue = [gpu_device newCommandQueue];
  NSError *error = nil;
  NSString *source = [NSString stringWithUTF8String:gpu_kernel_source];
  id<MTLLibrary> library = gpu_device ? [gpu_device newLibraryWithSource:source options:nil
                                                                  error:&error]
                                      : nil;
  if (library) {
    id<MTLFunction> y = [library newFunctionWithName:@"y_to_bgra"];
    id<MTLFunction> uv = [library newFunctionWithName:@"uv_to_bgra"];
    id<MTLFunction> copy = [library newFunctionWithName:@"plane_copy"];
    if (y)
      gpu_y_pipeline = [gpu_device newComputePipelineStateWithFunction:y error:&error];
    if (uv)
      gpu_uv_pipeline = [gpu_device newComputePipelineStateWithFunction:uv error:&error];
    if (copy)
      gpu_copy_pipeline = [gpu_device newComputePipelineStateWithFunction:copy error:&error];
  }
  if (!CVMetalTextureCacheCreate(NULL, NULL, gpu_device, NULL, &gpu_texture_cache))
    return gpu_y_pipeline && gpu_uv_pipeline && gpu_copy_pipeline;
  gpu_texture_cache = NULL;
  return 0;
}

void *eom_gpu_nv12_plane_surface(unsigned plane, unsigned width, unsigned height) {
  if (plane > 1 || !width || !height)
    return NULL;
  pthread_mutex_lock(&gpu_lock);
  IOSurfaceRef surface = gpu_cached_surface(plane, width, height);
  pthread_mutex_unlock(&gpu_lock);
  return surface;
}

int eom_gpu_nv12_plane_convert(void *pixel_buffer, unsigned plane, void *surface) {
  if (!pixel_buffer || plane > 1 || !surface)
    return -1;
  CVPixelBufferRef frame = (CVPixelBufferRef)pixel_buffer;
  unsigned pw = plane ? (unsigned)(CVPixelBufferGetWidth(frame) + 1) / 2
                      : (unsigned)CVPixelBufferGetWidth(frame);
  unsigned ph = plane ? (unsigned)(CVPixelBufferGetHeight(frame) + 1) / 2
                      : (unsigned)CVPixelBufferGetHeight(frame);
  int result = -1;
  pthread_mutex_lock(&gpu_lock);
  if (pw && ph && gpu_ready()) {
    CVMetalTextureRef texture_ref = NULL;
    CVReturn status = CVMetalTextureCacheCreateTextureFromImage(
        NULL, gpu_texture_cache, frame, NULL,
        plane ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm, pw, ph, plane, &texture_ref);
    if (status == kCVReturnSuccess) {
      MTLTextureDescriptor *descriptor =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                             width:pw
                                                            height:ph
                                                         mipmapped:NO];
      descriptor.usage = MTLTextureUsageShaderWrite;
      id<MTLTexture> texture = [gpu_device newTextureWithDescriptor:descriptor
                                                          iosurface:(IOSurfaceRef)surface
                                                              plane:0];
      if (texture) {
        @autoreleasepool {
          id<MTLCommandBuffer> command = [gpu_queue commandBuffer];
          id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
          [encoder setComputePipelineState:plane ? gpu_uv_pipeline : gpu_y_pipeline];
          [encoder setTexture:CVMetalTextureGetTexture(texture_ref) atIndex:0];
          [encoder setTexture:texture atIndex:1];
          [encoder dispatchThreads:MTLSizeMake(pw, ph, 1)
              threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
          [encoder endEncoding];
          [command commit];
          [command waitUntilCompleted];
        }
        [texture release];
        result = 0;
      }
    }
    if (texture_ref)
      CFRelease(texture_ref);
    CVMetalTextureCacheFlush(gpu_texture_cache, 0);
  }
  pthread_mutex_unlock(&gpu_lock);
  return result;
}

/* Creates a single-plane IOSurface matching one NV12 plane: R8 (Y) or RG8
 * (interleaved UV). The result is a +1 IOSurface released with
 * eom_gpu_surface_release(); it backs a VkImage imported through
 * VK_EXT_metal_objects. */
void *eom_gpu_nv12_plane_iosurface_create(unsigned plane, unsigned width, unsigned height) {
  if (plane > 1 || !width || !height)
    return NULL;
  return gpu_make_surface_format(width, height, plane ? 2 : 1, plane ? 'RG88' : 'L008');
}

/* GPU-copies one NV12 plane of the CVPixelBuffer into an IOSurface created by
 * eom_gpu_nv12_plane_iosurface_create(). Run it after the VkImage is bound:
 * MoltenVK can re-initialize the IOSurface contents during vkBindImageMemory.
 * Returns 0 on success. */
int eom_gpu_nv12_plane_iosurface_fill(void *surface, void *pixel_buffer, unsigned plane,
                                     unsigned width, unsigned height) {
  int trace = getenv("EOM_VAAPI_DEBUG") != NULL;
  if (!surface || !pixel_buffer || plane > 1 || !width || !height)
    return -1;
  CVPixelBufferRef frame = (CVPixelBufferRef)pixel_buffer;
  unsigned pw = plane ? (unsigned)(CVPixelBufferGetWidth(frame) + 1) / 2
                      : (unsigned)CVPixelBufferGetWidth(frame);
  unsigned ph = plane ? (unsigned)(CVPixelBufferGetHeight(frame) + 1) / 2
                      : (unsigned)CVPixelBufferGetHeight(frame);
  /* The decoded buffer is coded-size padded (e.g. 1080 -> 1088 rows), while
   * the VkImage covers the visible extent: copy the overlapping region. */
  unsigned copy_w = width < pw ? width : pw;
  unsigned copy_h = height < ph ? height : ph;
  if (!copy_w || !copy_h) {
    if (trace)
      fprintf(stderr, "[GPU-NV12] plane=%u size mismatch dst=%ux%u src=%ux%u\n", plane, width,
              height, pw, ph);
    return -1;
  }
  int result = -1;
  pthread_mutex_lock(&gpu_lock);
  if (gpu_ready()) {
    MTLPixelFormat format = plane ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm;
    MTLTextureDescriptor *descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                           width:width
                                                          height:height
                                                       mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderWrite;
    id<MTLTexture> texture =
        [gpu_device newTextureWithDescriptor:descriptor iosurface:(IOSurfaceRef)surface plane:0];
    CVMetalTextureRef source = NULL;
    CVReturn status =
        texture ? CVMetalTextureCacheCreateTextureFromImage(NULL, gpu_texture_cache, frame, NULL,
                                                            format, copy_w, copy_h, plane, &source)
                : kCVReturnInvalidArgument;
    if (trace)
      fprintf(stderr, "[GPU-NV12] plane=%u dst=%ux%u copy=%ux%u texture=%d cv_status=%d\n", plane,
              width, height, copy_w, copy_h, texture != nil, (int)status);
    if (status == kCVReturnSuccess) {
      @autoreleasepool {
        id<MTLCommandBuffer> command = [gpu_queue commandBuffer];
        id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
        [encoder setComputePipelineState:gpu_copy_pipeline];
        [encoder setTexture:CVMetalTextureGetTexture(source) atIndex:0];
        [encoder setTexture:texture atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(copy_w, copy_h, 1)
            threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [encoder endEncoding];
        [command commit];
        [command waitUntilCompleted];
        result = 0;
      }
    }
    if (source)
      CFRelease(source);
    CVMetalTextureCacheFlush(gpu_texture_cache, 0);
    [texture release];
  }
  pthread_mutex_unlock(&gpu_lock);
  return result;
}

int eom_gpu_nv12_plane_iosurface_write(void *surface, const void *source, unsigned plane,
                                      unsigned width, unsigned height, unsigned pitch) {
  if (!surface || !source || plane > 1 || !width || !height)
    return -1;
  IOSurfaceRef io = (IOSurfaceRef)surface;
  if (IOSurfaceLock(io, 0, NULL) != kIOReturnSuccess)
    return -1;
  unsigned char *base = IOSurfaceGetBaseAddress(io);
  size_t dst_pitch = IOSurfaceGetBytesPerRow(io);
  size_t row_bytes = (size_t)width * (plane ? 2 : 1);
  int result = -1;
  if (base && pitch >= row_bytes && dst_pitch >= row_bytes) {
    for (unsigned y = 0; y < height; ++y)
      memcpy(base + (size_t)y * dst_pitch, (const unsigned char *)source + (size_t)y * pitch,
             row_bytes);
    result = 0;
  }
  IOSurfaceUnlock(io, 0, NULL);
  return result;
}

int eom_gpu_nv12_plane_pointer(void *pixel_buffer, unsigned plane, const void **base,
                               unsigned *pitch) {
  if (!pixel_buffer || !base || !pitch || plane > 1)
    return -1;
  CVPixelBufferRef frame = (CVPixelBufferRef)pixel_buffer;
  if (CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
    return -1;
  *base = CVPixelBufferGetBaseAddressOfPlane(frame, plane);
  *pitch = (unsigned)CVPixelBufferGetBytesPerRowOfPlane(frame, plane);
  if (!*base) {
    CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
    return -1;
  }
  return 0;
}

void eom_gpu_nv12_plane_unlock(void *pixel_buffer) {
  if (pixel_buffer)
    CVPixelBufferUnlockBaseAddress((CVPixelBufferRef)pixel_buffer,
                                   kCVPixelBufferLock_ReadOnly);
}

void eom_gpu_surface_release(void *surface) {
  if (surface)
    CFRelease((IOSurfaceRef)surface);
}

/* FBO entry points are not in <OpenGL/gl.h> on every SDK. */
extern void glGenFramebuffersEXT(GLsizei, GLuint *);
extern void glBindFramebufferEXT(GLenum, GLuint);
extern void glFramebufferTexture2DEXT(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum glCheckFramebufferStatusEXT(GLenum);
extern void glDeleteFramebuffersEXT(GLsizei, const GLuint *);

#ifndef GL_FRAMEBUFFER_EXT
#define GL_FRAMEBUFFER_EXT 0x8D40
#endif
#ifndef GL_COLOR_ATTACHMENT0_EXT
#define GL_COLOR_ATTACHMENT0_EXT 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_BINDING_EXT
#define GL_FRAMEBUFFER_BINDING_EXT 0x8CA6
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE_EXT
#define GL_FRAMEBUFFER_COMPLETE_EXT 0x8CD5
#endif
#ifndef GL_TEXTURE_RECTANGLE_ARB
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#endif
#ifndef GL_TEXTURE_BINDING_RECTANGLE_ARB
#define GL_TEXTURE_BINDING_RECTANGLE_ARB 0x84F6
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif

/* The CGL import has to be a rectangle texture: CGLTexImageIOSurface2D
 * documents GL_TEXTURE_RECTANGLE_ARB as the only accepted target, and
 * GL_TEXTURE_2D returns kCGLBadValue on every thread. The BGRA IOSurface is
 * copied into the application texture with glCopyTexSubImage2D, which keeps
 * the destination's R8/RG8 channel layout (red = Y or U, green = V). */
int eom_gpu_nv12_plane_upload(void *pixel_buffer, unsigned plane, void *surface,
                             unsigned width, unsigned height, unsigned target,
                             unsigned texture) {
  if (!pixel_buffer || plane > 1 || !surface || !width || !height || !texture)
    return -1;
  CGLContextObj cgl = CGLGetCurrentContext();
  if (!cgl)
    return -1;
  GLint prev_fbo = 0, prev_rect = 0, prev_dest = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &prev_fbo);
  glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &prev_rect);
  glGetIntegerv(target == GL_TEXTURE_RECTANGLE_ARB ? GL_TEXTURE_BINDING_RECTANGLE_ARB
                                                  : GL_TEXTURE_BINDING_2D,
                &prev_dest);
  GLuint rect = 0, fbo = 0;
  int result = -1;
  glGenTextures(1, &rect);
  glBindTexture(GL_TEXTURE_RECTANGLE_ARB, rect);
  if (CGLTexImageIOSurface2D(cgl, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, (GLsizei)width,
                            (GLsizei)height, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                            (IOSurfaceRef)surface, 0) != kCGLNoError)
    goto done;
  if (eom_gpu_nv12_plane_convert(pixel_buffer, plane, surface) != 0)
    goto done;
  glGenFramebuffersEXT(1, &fbo);
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
  glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                           GL_TEXTURE_RECTANGLE_ARB, rect, 0);
  if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT)
    goto done;
  glBindTexture(target, texture);
  {
    GLint tw = 0, th = 0;
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &tw);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &th);
    if (tw != (GLint)width || th != (GLint)height)
      glTexImage2D(target, 0, plane ? GL_RG8 : GL_R8, (GLsizei)width, (GLsizei)height, 0,
                   plane ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, NULL);
  }
  while (glGetError() != GL_NO_ERROR) { }
  glCopyTexSubImage2D(target, 0, 0, 0, 0, 0, (GLsizei)width, (GLsizei)height);
  result = glGetError() == GL_NO_ERROR ? 0 : -1;
done:
  glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)prev_fbo);
  glBindTexture(target, (GLuint)prev_dest);
  glBindTexture(GL_TEXTURE_RECTANGLE_ARB, (GLuint)prev_rect);
  if (fbo)
    glDeleteFramebuffersEXT(1, &fbo);
  if (rect)
    glDeleteTextures(1, &rect);
  return result;
}

/* Diagnostic: CGL IOSurface import from a plain host pthread. */
struct gpu_probe_job {
  IOSurfaceRef surface;
  unsigned width, height;
  int result;
};

static void *gpu_probe_thread(void *arg) {
  struct gpu_probe_job *job = arg;
  CGLPixelFormatAttribute attrs[] = {kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
                                     kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
                                     (CGLPixelFormatAttribute)0};
  CGLPixelFormatObj format = NULL;
  CGLContextObj context = NULL;
  GLint count = 0;
  job->result = -1;
  if (CGLChoosePixelFormat(attrs, &format, &count) == kCGLNoError && format &&
      CGLCreateContext(format, NULL, &context) == kCGLNoError && context) {
    CGLSetCurrentContext(context);
    if (!job->surface)
      job->surface = gpu_make_surface(job->width, job->height);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, texture);
    job->result = (int)CGLTexImageIOSurface2D(context, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8,
                                             (GLsizei)job->width, (GLsizei)job->height,
                                             GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV,
                                             job->surface, 0);
    glDeleteTextures(1, &texture);
    CGLSetCurrentContext(NULL);
  }
  if (context)
    CGLDestroyContext(context);
  if (format)
    CGLDestroyPixelFormat(format);
  return NULL;
}

int eom_gpu_probe_thread(void *surface, unsigned width, unsigned height) {
  struct gpu_probe_job job = {surface, width, height, -1};
  pthread_t thread;
  if (pthread_create(&thread, NULL, gpu_probe_thread, &job))
    return -1;
  pthread_join(thread, NULL);
  return job.result;
}
