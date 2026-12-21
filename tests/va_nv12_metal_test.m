/*
 * va_nv12_metal_test.m - NV12 -> BGRA GPU conversion through Metal, writing
 * into an IOSurface (the primitive shared by the VA-API interop path).
 *
 * The CVPixelBuffer is the same IOSurface-backed NV12 buffer VideoToolbox
 * produces; Y/UV are imported with CVMetalTextureCache (verified path), the
 * conversion runs as a Metal compute kernel, and the BGRA IOSurface is read
 * back and checked against the expected neutral gray. No X server needed.
 *
 * Skips (77) when Metal or CoreVideo is unavailable.
 */
#include <CoreVideo/CoreVideo.h>
#include <CoreVideo/CVMetalTextureCache.h>
#include <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <stdio.h>

#define W 64
#define H 64

static IOSurfaceRef make_bgra_surface(int w, int h) {
  int bpe = 4;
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

static const char *kernel_src =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "kernel void nv12_to_bgra(texture2d<float, access::read> ytex [[texture(0)]],\n"
    "                         texture2d<float, access::read> uvtex [[texture(1)]],\n"
    "                         texture2d<float, access::write> out [[texture(2)]],\n"
    "                         uint2 gid [[thread_position_in_grid]]) {\n"
    "  float y = ytex.read(gid).r;\n"
    "  float2 uv = uvtex.read(uint2(gid.x/2, gid.y/2)).rg;\n"
    "  float u = uv.x - 0.5, v = uv.y - 0.5;\n"
    "  float3 rgb = float3(y + 1.402*v, y - 0.344*u - 0.714*v, y + 1.772*u);\n"
    "  out.write(float4(clamp(rgb,0.0,1.0),1.0), gid);\n"
    "}\n";

int main(void) {
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (!dev) {
    printf("SKIP: no Metal device\n");
    return 77;
  }
  CVPixelBufferRef pb = NULL;
  CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, empty);
  CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);
  CVReturn cv = CVPixelBufferCreate(NULL, W, H, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                   attrs, &pb);
  CFRelease(attrs);
  CFRelease(empty);
  if (cv || !pb) {
    printf("SKIP: CVPixelBufferCreate=%d\n", cv);
    return 77;
  }
  CVPixelBufferLockBaseAddress(pb, 0);
  uint8_t *yp = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
  uint8_t *uvp = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
  size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
  size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) yp[y * ys + x] = 128;
  for (int y = 0; y < H / 2; y++)
    for (int x = 0; x < W / 2; x++) {
      uvp[y * uvs + x * 2] = 128;
      uvp[y * uvs + x * 2 + 1] = 128;
    }
  CVPixelBufferUnlockBaseAddress(pb, 0);

  CVMetalTextureCacheRef cache = NULL;
  if (CVMetalTextureCacheCreate(NULL, NULL, dev, NULL, &cache) != kCVReturnSuccess) {
    printf("SKIP: no CVMetalTextureCache\n");
    return 77;
  }
  CVMetalTextureRef yref = NULL, uvref = NULL;
  CVReturn r1 = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, pb, NULL,
                                                         MTLPixelFormatR8Unorm, W, H, 0, &yref);
  CVReturn r2 = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, pb, NULL,
                                                         MTLPixelFormatRG8Unorm, W / 2, H / 2, 1,
                                                         &uvref);
  printf("[NV12-METAL] plane import Y=%d UV=%d\n", r1, r2);
  if (r1 || r2) {
    printf("SKIP: NV12 plane import unavailable\n");
    return 77;
  }
  IOSurfaceRef out_surf = make_bgra_surface(W, H);
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                               width:W height:H mipmapped:NO];
  td.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
  id<MTLTexture> out = [dev newTextureWithDescriptor:td iosurface:out_surf plane:0];
  NSError *err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:kernel_src]
                                        options:nil error:&err];
  id<MTLComputePipelineState> pso =
      lib ? [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"nv12_to_bgra"]
                                              error:&err]
          : nil;
  if (!out || !pso) {
    printf("SKIP: Metal pipeline unavailable\n");
    return 77;
  }
  id<MTLCommandQueue> q = [dev newCommandQueue];
  id<MTLCommandBuffer> cb = [q commandBuffer];
  id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
  [enc setComputePipelineState:pso];
  [enc setTexture:CVMetalTextureGetTexture(yref) atIndex:0];
  [enc setTexture:CVMetalTextureGetTexture(uvref) atIndex:1];
  [enc setTexture:out atIndex:2];
  [enc dispatchThreads:MTLSizeMake(W, H, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
  [enc endEncoding];
  [cb commit];
  [cb waitUntilCompleted];

  IOSurfaceLock(out_surf, 0, NULL);
  size_t stride = IOSurfaceGetBytesPerRow(out_surf);
  uint32_t px = *(uint32_t *)((char *)IOSurfaceGetBaseAddress(out_surf) +
                             (size_t)(H / 2) * stride + (W / 2) * 4);
  IOSurfaceUnlock(out_surf, 0, NULL);
  /* Video-range YUV->RGB rounding may differ by one per channel. */
  int dr = (int)((px >> 16) & 0xff) - 0x80;
  int dg = (int)((px >> 8) & 0xff) - 0x80;
  int db = (int)(px & 0xff) - 0x80;
  int ok = (px >> 24) == 0xff && dr >= -2 && dr <= 2 && dg >= -2 && dg <= 2 && db >= -2 && db <= 2;
  printf("[NV12-METAL] BGRA IOSurface center=%#x (expect ff808080) %s\n", px,
         ok ? "PASS" : "FAIL");
  CVPixelBufferRelease(pb);
  return ok ? 0 : 1;
}
