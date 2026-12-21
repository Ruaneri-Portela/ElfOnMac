/*
 * gpu_vulkan_interop_test.m - host regression for MoltenVK IOSurface import.
 *
 * Enumerates every Vulkan physical device exposed by the loader, reports
 * VK_EXT_metal_objects support, and on the first device that supports it:
 * creates a VkImage backed by an IOSurface (VK_EXT_metal_objects), clears it
 * on the GPU, and verifies the pixels through Metal on the same IOSurface.
 *
 * Skips (77) when no Vulkan ICD is available or none supports
 * VK_EXT_metal_objects (for example KosmicKrisp, which exposes
 * VK_EXT_metal_surface and VK_EXT_external_memory_metal instead).
 */
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_metal.h>
#include <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define W 64
#define H 64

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

static int has_extension(VkPhysicalDevice pd, const char *name,
                        VkExtensionProperties *out_props, uint32_t *out_count) {
  uint32_t n = 0;
  vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
  VkExtensionProperties *ext = calloc(n ? n : 1, sizeof(*ext));
  vkEnumerateDeviceExtensionProperties(pd, NULL, &n, ext);
  int found = 0;
  for (uint32_t i = 0; i < n; i++)
    if (!strcmp(ext[i].extensionName, name))
      found = 1;
  if (out_props) {
    memcpy(out_props, ext, (n < *out_count ? n : *out_count) * sizeof(*ext));
    *out_count = n;
  }
  free(ext);
  return found;
}

static int test_device(VkInstance inst, VkPhysicalDevice pd, int has_portability_subset) {
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  const char *exts[2] = {VK_EXT_METAL_OBJECTS_EXTENSION_NAME,
                        "VK_KHR_portability_subset"};
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = has_portability_subset ? 2 : 1;
  dci.ppEnabledExtensionNames = exts;
  VkDevice dev = VK_NULL_HANDLE;
  VkResult r = vkCreateDevice(pd, &dci, NULL, &dev);
  printf("  vkCreateDevice(metal objects)=%d\n", r);
  if (r != VK_SUCCESS)
    return 0;
  VkQueue q;
  vkGetDeviceQueue(dev, 0, 0, &q);
  IOSurfaceRef surf = make_surface();
  VkImportMetalIOSurfaceInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_METAL_IO_SURFACE_INFO_EXT};
  imp.ioSurface = surf;
  VkImageCreateInfo imgci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  imgci.pNext = &imp;
  imgci.imageType = VK_IMAGE_TYPE_2D;
  imgci.format = VK_FORMAT_B8G8R8A8_UNORM;
  imgci.extent = (VkExtent3D){W, H, 1};
  imgci.mipLevels = 1;
  imgci.arrayLayers = 1;
  imgci.samples = VK_SAMPLE_COUNT_1_BIT;
  imgci.tiling = VK_IMAGE_TILING_OPTIMAL;
  imgci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  imgci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  imgci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage img = VK_NULL_HANDLE;
  r = vkCreateImage(dev, &imgci, NULL, &img);
  printf("  vkCreateImage(import IOSurface)=%d\n", r);
  if (r != VK_SUCCESS) {
    vkDestroyDevice(dev, NULL);
    return 0;
  }
  VkMemoryRequirements mr;
  vkGetImageMemoryRequirements(dev, img, &mr);
  VkDeviceMemory mem = VK_NULL_HANDLE;
  if (mr.size) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    for (uint32_t k = 0; k < mp.memoryTypeCount; k++)
      if (mr.memoryTypeBits & (1u << k)) {
        mai.memoryTypeIndex = k;
        break;
      }
    r = vkAllocateMemory(dev, &mai, NULL, &mem);
    if (r == VK_SUCCESS)
      r = vkBindImageMemory(dev, img, mem, 0);
    printf("  memory bind=%d size=%llu\n", r, (unsigned long long)mr.size);
  }
  VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  VkCommandPool pool;
  vkCreateCommandPool(dev, &cpci, NULL, &pool);
  VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(dev, &cbai, &cb);
  VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  vkBeginCommandBuffer(cb, &bi);
  VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                       NULL, 0, NULL, 1, &b);
  VkClearColorValue color = {{0.0f, 1.0f, 0.0f, 1.0f}};
  VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
  vkEndCommandBuffer(cb);
  VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  vkCreateFence(dev, &fci, NULL, &fence);
  vkQueueSubmit(q, 1, &si, fence);
  vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
  printf("  GPU clear completed\n");

  id<MTLDevice> md = MTLCreateSystemDefaultDevice();
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                               width:W height:H mipmapped:NO];
  id<MTLTexture> mt = [md newTextureWithDescriptor:td iosurface:surf plane:0];
  id<MTLCommandQueue> mq = [md newCommandQueue];
  id<MTLBuffer> rb = [md newBufferWithLength:(NSUInteger)(W * H * 4)
                                     options:MTLResourceStorageModeShared];
  id<MTLCommandBuffer> mcb = [mq commandBuffer];
  id<MTLBlitCommandEncoder> be = [mcb blitCommandEncoder];
  [be copyFromTexture:mt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
          sourceSize:MTLSizeMake(W, H, 1) toBuffer:rb destinationOffset:0
   destinationBytesPerRow:W * 4 destinationBytesPerImage:W * H * 4];
  [be endEncoding];
  [mcb commit];
  [mcb waitUntilCompleted];
  uint32_t *p = (uint32_t *)[rb contents];
  uint32_t center = p[(H / 2) * W + W / 2];
  printf("  Metal readback center BGRA=%#x (expect ff00ff00) %s\n", center,
         center == 0xff00ff00u ? "PASS" : "FAIL");
  vkDeviceWaitIdle(dev);
  vkDestroyFence(dev, fence, NULL);
  vkDestroyCommandPool(dev, pool, NULL);
  vkDestroyImage(dev, img, NULL);
  if (mem)
    vkFreeMemory(dev, mem, NULL);
  vkDestroyDevice(dev, NULL);
  return center == 0xff00ff00u;
}

int main(void) {
  /* QuartzCore is a dependency of some Vulkan-on-Metal ICDs but its classes
   * are referenced through the flat namespace; the loader opens ICDs with
   * RTLD_LOCAL, so preload it globally. */
  if (getenv("EOM_PRELOAD_QUARTZCORE"))
    dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
           RTLD_NOW | RTLD_GLOBAL);
  VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  ai.apiVersion = VK_API_VERSION_1_2;
  const char *iext[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &ai;
  ici.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
  ici.enabledExtensionCount = 1;
  ici.ppEnabledExtensionNames = iext;
  VkInstance inst;
  VkResult r = vkCreateInstance(&ici, NULL, &inst);
  printf("vkCreateInstance=%d\n", r);
  if (r != VK_SUCCESS) {
    printf("SKIP: no Vulkan driver\n");
    return 77;
  }
  uint32_t n = 0;
  vkEnumeratePhysicalDevices(inst, &n, NULL);
  VkPhysicalDevice *pds = calloc(n ? n : 1, sizeof(*pds));
  vkEnumeratePhysicalDevices(inst, &n, pds);
  printf("physical devices=%u\n", n);
  VkPhysicalDevice target = VK_NULL_HANDLE;
  int target_portability = 0;
  for (uint32_t i = 0; i < n; i++) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pds[i], &props);
    VkPhysicalDeviceDriverProperties drv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &drv;
    vkGetPhysicalDeviceProperties2(pds[i], &p2);
    int metal = has_extension(pds[i], VK_EXT_METAL_OBJECTS_EXTENSION_NAME, NULL, NULL);
    int port = has_extension(pds[i], "VK_KHR_portability_subset", NULL, NULL);
    printf("  [%u] %s api=%u.%u.%u driver=%s (%#x) metal_objects=%d portability_subset=%d\n", i,
           props.deviceName, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
           VK_VERSION_PATCH(props.apiVersion), drv.driverName, drv.driverID, metal, port);
    if (!target && metal) {
      target = pds[i];
      target_portability = port;
    }
  }
  int ok = 0;
  if (target)
    ok = test_device(inst, target, target_portability);
  vkDestroyInstance(inst, NULL);
  free(pds);
  if (!target) {
    printf("SKIP: no Vulkan device with VK_EXT_metal_objects\n");
    return 77;
  }
  printf("RESULT %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
