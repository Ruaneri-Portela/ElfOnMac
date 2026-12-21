/*
 * vulkan_import_test.c - host regression for DRM PRIME -> Vulkan memory import.
 *
 * Runs the real guest Vulkan shim (vulkan_shim.c, with the guest syscall
 * replaced by a direct call to eom_vulkan_dispatch) against the real host
 * bridge and MoltenVK. It proves:
 *   - a valid descriptor is accepted by vkGetMemoryFdPropertiesKHR;
 *   - a native token is retained once and released on vkFreeMemory;
 *   - a native token imports as an IOSurface for single-plane images and the
 *     Vulkan clear is visible through the CVPixelBuffer;
 *   - NV12 (the VA-API layout) imports as per-plane R8 (Y) and RG8 (UV)
 *     images: each plane is GPU-converted into a single-plane IOSurface and
 *     a Vulkan readback matches the CVPixelBuffer planes;
 *   - NV12/BGRA images bound to an NV12 token are rejected with
 *     VK_ERROR_INVALID_EXTERNAL_HANDLE, as are CPU-payload descriptors;
 *   - foreign/malformed fds are rejected, never crash.
 *
 * Exits 77 when no Vulkan ICD is available.
 */
#include "vulkan_guest.h"
#include "vulkan_bridge.h"
#include "guest_drm.h"
#include "gpu_interop.h"

#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurface.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WIDTH 64u
#define HEIGHT 64u
#define TOKEN_BGRA 0x454f4d0000001001ull
#define TOKEN_NV12 0x454f4d0000001002ull

/* ---------- token registry stub (production: video_bridge.c) ---------- */
static CVPixelBufferRef g_bgra_frame;
static CVPixelBufferRef g_nv12_frame;
static int g_retained;
static int g_released;

int eom_video_token_retain_iosurface(uint64_t token, void **frame, void **iosurface,
                                    unsigned *width, unsigned *height) {
  CVPixelBufferRef pb = token == TOKEN_BGRA   ? g_bgra_frame
                        : token == TOKEN_NV12 ? g_nv12_frame
                                             : NULL;
  if (!pb || !frame || !iosurface)
    return -1;
  *frame = CVPixelBufferRetain(pb);
  *iosurface = CVPixelBufferGetIOSurface(pb);
  if (width)
    *width = (unsigned)CVPixelBufferGetWidth(pb);
  if (height)
    *height = (unsigned)CVPixelBufferGetHeight(pb);
  g_retained++;
  return 0;
}

void eom_video_token_release(void *frame) {
  if (frame) {
    g_retained--;
    g_released++;
    CVPixelBufferRelease((CVPixelBufferRef)frame);
  }
}

/* ---------- guest shim -> host dispatcher ---------- */
VkResult eom_vk_test_transport(eom_vulkan_request *request) {
  return (VkResult)eom_vulkan_dispatch((uintptr_t)request);
}

/* x11_present.c is not linked here. */
int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height) {
  (void)window;
  (void)width;
  (void)height;
  return 0;
}
int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width,
                        uint32_t height) {
  (void)window;
  (void)pixels;
  (void)width;
  (void)height;
  return 0;
}
int eom_x11_present_argb32(uint64_t window, const uint8_t *pixels, uint32_t width,
                           uint32_t height) {
  (void)window;
  (void)pixels;
  (void)width;
  (void)height;
  return 0;
}

/* ---------- shim entry points not declared in vulkan_guest.h ---------- */
extern void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device, void *properties);
extern VkResult vkCreateCommandPool(VkDevice device, const void *info, const void *allocator,
                                   void *pool);
extern VkResult vkAllocateCommandBuffers(VkDevice device, const void *info, void *buffers);
extern void vkDestroyCommandPool(VkDevice device, void *pool, const void *allocator);
extern VkResult vkBeginCommandBuffer(void *buffer, const void *info);
extern VkResult vkEndCommandBuffer(void *buffer);
extern void vkCmdPipelineBarrier(void *buffer, unsigned src_stage, unsigned dst_stage,
                                unsigned flags, unsigned memory_count,
                                const void *memory_barriers, unsigned buffer_count,
                                const void *buffer_barriers, unsigned image_count,
                                const void *image_barriers);
extern void vkCmdClearColorImage(void *buffer, void *image, unsigned layout, const void *color,
                                unsigned range_count, const void *ranges);
extern VkResult vkQueueSubmit(void *queue, unsigned count, const void *submits, void *fence);
extern VkResult vkQueueWaitIdle(VkQueue queue);
extern void vkFreeMemory(VkDevice device, void *memory, const void *allocator);
extern void vkDestroyImage(VkDevice device, void *image, const void *allocator);
extern void vkGetImageMemoryRequirements(VkDevice device, void *image, void *requirements);
extern VkResult vkCreateImage(VkDevice device, const void *info, const void *allocator,
                             void *image);
extern VkResult vkAllocateMemory(VkDevice device, const void *info, const void *allocator,
                                void *memory);
extern VkResult vkBindImageMemory(VkDevice device, void *image, void *memory, uint64_t offset);
extern VkResult vkCreateBuffer(VkDevice device, const void *info, const void *allocator,
                              void *buffer);
extern void vkDestroyBuffer(VkDevice device, void *buffer, const void *allocator);
extern void vkGetBufferMemoryRequirements(VkDevice device, void *buffer, void *requirements);
extern VkResult vkBindBufferMemory(VkDevice device, void *buffer, void *memory, uint64_t offset);
extern VkResult vkMapMemory(VkDevice device, void *memory, uint64_t offset, uint64_t size,
                           uint32_t flags, void **data);
extern void vkUnmapMemory(VkDevice device, void *memory);
extern void vkCmdCopyImageToBuffer(void *command_buffer, void *src_image, unsigned layout,
                                  void *dst_buffer, unsigned region_count, const void *regions);
extern void vkInvalidateMappedMemoryRanges(void *device, unsigned count, const void *ranges);
extern VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                                     uint32_t *count, void *properties);
extern VkResult vkGetImageDrmFormatModifierPropertiesEXT(VkDevice device, uint64_t image,
                                                         void *properties);
extern void vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice device, uint32_t format,
                                                 void *properties);
extern VkResult vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice device,
                                                          const void *info, void *properties);
extern VkResult vkCreateImageView(VkDevice device, const void *info, const void *allocator,
                                 void *view);
extern void vkDestroyImageView(VkDevice device, void *view, const void *allocator);

/* ---------- Vulkan ABI subset (LP64 layouts) ---------- */
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, queueFamilyIndex;
} CommandPoolInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t commandPool;
  uint32_t level, count;
} CommandBufferAllocateInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, pad2;
} CommandBufferBeginInfo;
typedef struct {
  uint64_t size, alignment;
  uint32_t memoryTypeBits, pad;
} MemoryRequirements;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t allocationSize;
  uint32_t memoryTypeIndex, pad2;
} MemoryAllocateInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t image, buffer;
} MemoryDedicatedAllocateInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t handleTypes, pad2;
} ExternalMemoryImageCreateInfo;
typedef struct {
  uint64_t offset, size, rowPitch, arrayPitch, depthPitch;
} SubresourceLayout;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t modifier;
  uint32_t planeCount, pad2;
  const SubresourceLayout *layouts;
} DrmExplicitCreateInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t handleType, pad2;
} ExternalImageFormatInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t modifier;
  uint32_t sharingMode, queueCount;
  const uint32_t *queueIndices;
} DrmFormatModifierInfo;
typedef struct {
  uint32_t width, height, depth;
  uint32_t mipLevels, arrayLayers, sampleCounts;
  uint64_t maxResourceSize;
} ImageFormatProperties;
typedef struct {
  uint32_t sType, pad;
  void *pNext;
  uint32_t features, exported, compatible, pad2;
} ExternalMemoryProperties;
typedef struct {
  uint32_t sType, pad;
  void *pNext;
  ExternalMemoryProperties props;
  uint32_t pad2;
} ExternalImageFormatProperties;
typedef struct {
  uint32_t sType, pad;
  void *pNext;
  ImageFormatProperties props;
} ImageFormatProperties2;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t format, type, tiling, usage, flags, pad2;
} ImageFormatInfo2;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t count, pad2;
  void *properties;
} DrmModifierPropertiesList;
typedef struct {
  uint64_t modifier;
  uint32_t planeCount, tilingFeatures;
} DrmModifierProperties;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t modifier;
} DrmModifierPropertiesOut;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, imageType, format;
  uint32_t width, height, depth;
  uint32_t mipLevels, arrayLayers, samples, tiling, usage, sharingMode;
  uint32_t queueCount, pad2;
  const uint32_t *queueIndices;
  uint32_t initialLayout, pad3;
} ImageCreateInfo;
typedef struct {
  uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount;
} ImageSubresourceRange;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, pad2;
  uint64_t image;
  uint32_t viewType, format;
  int32_t components[4];
  ImageSubresourceRange range;
} ImageViewCreateInfo;
_Static_assert(sizeof(ImageViewCreateInfo) == 80, "VkImageViewCreateInfo is 80 bytes on LP64");
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t srcAccessMask, dstAccessMask;
  uint32_t oldLayout, newLayout;
  uint32_t srcQueueFamily, dstQueueFamily;
  uint64_t image;
  ImageSubresourceRange range;
  uint32_t pad2;
} ImageMemoryBarrier;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t waitCount, pad2;
  const uint64_t *waitSemaphores;
  const uint32_t *waitStages;
  uint32_t commandCount, pad3;
  const uintptr_t *commandBuffers;
  uint32_t signalCount, pad4;
  const uint64_t *signalSemaphores;
} SubmitInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags;
  uint64_t size;
  uint32_t usage, sharingMode, queueCount;
  const uint32_t *queueIndices;
} BufferCreateInfo;
typedef struct {
  uint64_t bufferOffset;
  uint32_t bufferRowLength, bufferImageHeight;
  uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount;
  int32_t imageOffset[3];
  uint32_t imageExtent[3];
} BufferImageCopy;
_Static_assert(sizeof(BufferImageCopy) == 56, "VkBufferImageCopy is 56 bytes on LP64");
typedef struct {
  uint32_t propertyFlags, heapIndex;
} MemoryType;
typedef struct {
  uint64_t size;
  uint32_t flags, pad;
} MemoryHeap;
typedef struct {
  uint32_t memoryTypeCount;
  MemoryType memoryTypes[32];
  uint32_t memoryHeapCount;
  MemoryHeap memoryHeaps[16];
} PhysicalDeviceMemoryProperties;
typedef union {
  float float32[4];
  int32_t int32[4];
  uint32_t uint32[4];
} ClearColorValue;

#define S_TYPE_IMAGE_CREATE_INFO 14u
#define S_TYPE_MEMORY_ALLOCATE_INFO 5u
#define S_TYPE_BUFFER_CREATE_INFO 12u
#define S_TYPE_COMMAND_POOL_CREATE_INFO 39u
#define S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO 40u
#define S_TYPE_COMMAND_BUFFER_BEGIN_INFO 42u
#define S_TYPE_SUBMIT_INFO 4u
#define S_TYPE_IMAGE_MEMORY_BARRIER 45u
#define FORMAT_NV12 1000156003u
#define FORMAT_BGRA8_UNORM 44u
#define FORMAT_R8_UNORM 9u
#define FORMAT_R8G8_UNORM 16u
#define IMAGE_USAGE_TRANSFER_SRC 0x1u
#define IMAGE_USAGE_TRANSFER_DST 0x2u
#define BUFFER_USAGE_TRANSFER_DST 0x2u
#define IMAGE_TILING_OPTIMAL 0u
#define IMAGE_TILING_DRM_FORMAT_MODIFIER 1000158000u
#define HANDLE_TYPE_DMA_BUF 0x200u
#define EXTERNAL_MEMORY_FEATURE_IMPORTABLE 0x4u
#define S_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO 1000072001u
#define S_TYPE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO 1000158004u
#define S_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO 1000071000u
#define S_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES 1000071001u
#define S_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO 1000158002u
#define S_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2 1000059004u
#define S_TYPE_IMAGE_FORMAT_PROPERTIES_2 1000059003u
#define S_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST 1000158000u
#define S_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES 1000158005u
#define IMAGE_LAYOUT_UNDEFINED 0u
#define IMAGE_LAYOUT_GENERAL 1u
#define IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL 6u
#define ASPECT_COLOR 0x1u
#define ASPECT_PLANE_0 0x20u
#define ASPECT_PLANE_1 0x40u
#define S_TYPE_IMAGE_VIEW_CREATE_INFO 15u

static int failures;
static void check(const char *what, int ok) {
  printf("[VK-IMPORT] %-58s %s\n", what, ok ? "PASS" : "FAIL");
  if (!ok)
    failures++;
}

/* ---------- descriptor files ---------- */
static int make_descriptor(const struct eom_drm_descriptor *desc, const void *payload,
                           size_t payload_size) {
  char name[] = "/tmp/eom-vk-import-XXXXXX";
  int fd = mkstemp(name);
  if (fd < 0)
    return -1;
  unlink(name);
  if (pwrite(fd, desc, sizeof(*desc), 0) != (ssize_t)sizeof(*desc) ||
      (payload_size && pwrite(fd, payload, payload_size, sizeof(*desc)) !=
                           (ssize_t)payload_size)) {
    close(fd);
    return -1;
  }
  return fd;
}

static struct eom_drm_descriptor nv12_descriptor(uint32_t flags, uint64_t token) {
  struct eom_drm_descriptor d = {
      .magic = EOM_DRM_MAGIC,
      .abi = EOM_DRM_ABI,
      .kind = EOM_DRM_KIND_SURFACE,
      .pid = (uint32_t)getpid(),
      .surface = 1,
      .fourcc = EOM_DRM_FORMAT_NV12,
      .width = WIDTH,
      .height = HEIGHT,
      .num_objects = 1,
      .num_planes = 2,
      .flags = flags,
      .objects = {token},
      .planes = {{.object = 0, .offset = 0, .pitch = WIDTH, .size = WIDTH * HEIGHT},
                 {.object = 0, .offset = WIDTH * HEIGHT, .pitch = WIDTH,
                  .size = WIDTH * HEIGHT / 2}},
  };
  return d;
}

/* ---------- CVPixelBuffer fixtures ---------- */
static CVPixelBufferRef make_pixel_buffer(uint32_t format) {
  CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  CFMutableDictionaryRef props = CFDictionaryCreateMutable(
      NULL, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFDictionarySetValue(props, kCVPixelBufferIOSurfacePropertiesKey, empty);
  CFDictionarySetValue(props, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);
  CVPixelBufferRef pb = NULL;
  CVPixelBufferCreate(NULL, WIDTH, HEIGHT, format, props, &pb);
  CFRelease(props);
  CFRelease(empty);
  return pb;
}

/* ---------- helpers ---------- */
typedef struct {
  VkDevice device;
  VkQueue queue;
  VkPhysicalDevice physical;
  uint32_t family;
  PhysicalDeviceMemoryProperties memory;
} Context;

static uint32_t host_visible_type(const Context *ctx, uint32_t bits) {
  for (uint32_t i = 0; i < ctx->memory.memoryTypeCount && i < 32; ++i)
    if ((bits & (1u << i)) && (ctx->memory.memoryTypes[i].propertyFlags & 0x6) == 0x6)
      return i;
  for (uint32_t i = 0; i < ctx->memory.memoryTypeCount && i < 32; ++i)
    if (bits & (1u << i))
      return i;
  return UINT32_MAX;
}

static VkResult create_image(Context *ctx, uint32_t format, uint32_t usage, uint32_t width,
                             uint32_t height, void **image) {
  ExternalMemoryImageCreateInfo external_info = {
      .sType = 1000072001u, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
  ImageCreateInfo info = {.sType = S_TYPE_IMAGE_CREATE_INFO,
                          .pNext = &external_info,
                          .imageType = 1,
                          .format = format,
                          .width = width,
                          .height = height,
                          .depth = 1,
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = 1,
                          .tiling = IMAGE_TILING_OPTIMAL,
                          .usage = usage,
                          .sharingMode = 0,
                          .initialLayout = IMAGE_LAYOUT_UNDEFINED};
  return vkCreateImage(ctx->device, &info, NULL, image);
}

/* The image libplacebo/mpv creates for one DRM PRIME plane: DRM tiling,
 * external DMA_BUF memory and an explicit single-plane layout. */
static VkResult create_drm_image(Context *ctx, uint32_t format, uint32_t width, uint32_t height,
                                 uint64_t plane_offset, uint64_t plane_pitch, void **image) {
  SubresourceLayout layout = {.offset = plane_offset,
                              .size = plane_pitch * height,
                              .rowPitch = plane_pitch};
  DrmExplicitCreateInfo drm = {
      .sType = S_TYPE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO,
      .modifier = 0,
      .planeCount = 1,
      .layouts = &layout,
  };
  ExternalMemoryImageCreateInfo external = {
      .sType = S_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
      .pNext = &drm,
      .handleTypes = HANDLE_TYPE_DMA_BUF,
  };
  ImageCreateInfo info = {.sType = S_TYPE_IMAGE_CREATE_INFO,
                          .pNext = &external,
                          .imageType = 1,
                          .format = format,
                          .width = width,
                          .height = height,
                          .depth = 1,
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = 1,
                          .tiling = IMAGE_TILING_DRM_FORMAT_MODIFIER,
                          .usage = IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST,
                          .sharingMode = 0,
                          .initialLayout = IMAGE_LAYOUT_UNDEFINED};
  return vkCreateImage(ctx->device, &info, NULL, image);
}

static VkResult import_image_memory_type(Context *ctx, uint64_t image_token, void *image, int fd,
                                         uint32_t handle_type, uint32_t memory_type_bits,
                                         uint64_t allocation_size, uint32_t memory_type,
                                         void **memory) {
  MemoryRequirements requirements = {0};
  vkGetImageMemoryRequirements(ctx->device, image, &requirements);
  uint32_t type = memory_type;
  if (type == UINT32_MAX)
    type = host_visible_type(ctx, requirements.memoryTypeBits & memory_type_bits);
  if (type == UINT32_MAX)
    type = host_visible_type(ctx, requirements.memoryTypeBits);
  MemoryDedicatedAllocateInfo dedicated = {.sType = 1000127001u, .image = image_token};
  VkImportMemoryFdInfoKHR import = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
      .handleType = handle_type,
      .fd = fd};
  dedicated.pNext = &import;
  MemoryAllocateInfo info = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                             .pNext = &dedicated,
                             .allocationSize = allocation_size ? allocation_size
                                                               : requirements.size,
                             .memoryTypeIndex = type};
  return vkAllocateMemory(ctx->device, &info, NULL, memory);
}

static VkResult import_image_memory(Context *ctx, uint64_t image_token, void *image, int fd,
                                   uint32_t memory_type_bits, void **memory) {
  return import_image_memory_type(ctx, image_token, image, fd,
                                  VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, memory_type_bits, 0,
                                  UINT32_MAX, memory);
}

/* ---------- scenarios ---------- */
static void test_native_bgra_iosurface(Context *ctx) {
  struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_BGRA);
  descriptor.fourcc = EOM_DRM_FORMAT_BGRA;
  descriptor.num_planes = 1;
  descriptor.planes[1] = (struct eom_drm_plane){0};
  int fd = make_descriptor(&descriptor, NULL, 0);
  check("BGRA descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(valid native fd)",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);
  void *image = NULL;
  check("vkCreateImage(BGRA external)",
        create_image(ctx, FORMAT_BGRA8_UNORM,
                     IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST, WIDTH, HEIGHT,
                     &image) == VK_SUCCESS &&
            image);
  if (!image) {
    close(fd);
    return;
  }
  void *memory = NULL;
  VkResult result = import_image_memory(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                        properties.memoryTypeBits, &memory);
  check("vkAllocateMemory(VkImportMemoryFdInfoKHR) accepted", result == VK_SUCCESS && memory);
  check("token retained once", g_retained == 1);
  check("vkBindImageMemory imports the IOSurface",
        memory && vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);
  if (memory) {
    uint64_t pool = 0;
    CommandPoolInfo pool_info = {.sType = S_TYPE_COMMAND_POOL_CREATE_INFO,
                                 .queueFamilyIndex = ctx->family};
    uint64_t cb = 0;
    VkResult commands = vkCreateCommandPool(ctx->device, &pool_info, NULL, &pool);
    if (commands == VK_SUCCESS) {
      CommandBufferAllocateInfo cb_info = {.sType = S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = pool,
                                           .level = 0,
                                           .count = 1};
      commands = vkAllocateCommandBuffers(ctx->device, &cb_info, &cb);
    }
    CommandBufferBeginInfo begin_info = {.sType = S_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = 1};
    if (commands == VK_SUCCESS)
      commands = vkBeginCommandBuffer((void *)(uintptr_t)cb, &begin_info);
    if (commands == VK_SUCCESS) {
      ImageMemoryBarrier barrier = {.sType = S_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = 0x1000,
                                    .oldLayout = IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamily = UINT32_MAX,
                                    .dstQueueFamily = UINT32_MAX,
                                    .image = (uint64_t)(uintptr_t)image,
                                    .range = {ASPECT_COLOR, 0, 1, 0, 1}};
      vkCmdPipelineBarrier((void *)(uintptr_t)cb, 0x10000, 0x1000, 0, 0, NULL, 0, NULL, 1,
                          &barrier);
      ClearColorValue color = {{0.25f, 0.5f, 0.75f, 1.0f}};
      ImageSubresourceRange range = {ASPECT_COLOR, 0, 1, 0, 1};
      vkCmdClearColorImage((void *)(uintptr_t)cb, image, IMAGE_LAYOUT_GENERAL, &color, 1,
                           &range);
      commands = vkEndCommandBuffer((void *)(uintptr_t)cb);
    }
    if (commands == VK_SUCCESS) {
      const uintptr_t command = (uintptr_t)cb;
      SubmitInfo submit = {.sType = S_TYPE_SUBMIT_INFO, .commandCount = 1,
                           .commandBuffers = &command};
      commands = vkQueueSubmit((void *)ctx->queue, 1, &submit, NULL);
      if (commands == VK_SUCCESS)
        commands = vkQueueWaitIdle(ctx->queue);
    }
    check("BGRA clear submit", commands == VK_SUCCESS);
    if (pool)
      vkDestroyCommandPool(ctx->device, (void *)(uintptr_t)pool, NULL);
    CVPixelBufferLockBaseAddress(g_bgra_frame, 0);
    const uint8_t *pixel = CVPixelBufferGetBaseAddress(g_bgra_frame);
    int ok = pixel && pixel[0] >= 189 && pixel[0] <= 193 && pixel[1] >= 125 &&
             pixel[1] <= 129 && pixel[2] >= 61 && pixel[2] <= 65;
    check("Metal readback sees Vulkan clear", ok);
    CVPixelBufferUnlockBaseAddress(g_bgra_frame, 0);
    vkFreeMemory(ctx->device, memory, NULL);
  }
  check("token released on vkFreeMemory", g_retained == 0);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
}

static void fill_nv12_frame(void) {
  CVPixelBufferLockBaseAddress(g_nv12_frame, 0);
  uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 0);
  size_t ys = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 0);
  for (unsigned r = 0; r < HEIGHT; r++)
    for (unsigned c = 0; c < WIDTH; c++)
      y[r * ys + c] = (uint8_t)((r * 3 + c * 5) & 0xff);
  uint8_t *uv = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 1);
  size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 1);
  for (unsigned r = 0; r < HEIGHT / 2; r++)
    for (unsigned c = 0; c < WIDTH / 2; c++) {
      uv[r * uvs + c * 2] = (uint8_t)(64 + c);
      uv[r * uvs + c * 2 + 1] = (uint8_t)(192 - r);
    }
  CVPixelBufferUnlockBaseAddress(g_nv12_frame, 0);
}

/* Copies the imported VkImage back through Vulkan and compares it with the
 * source plane of the CVPixelBuffer. `aspect` is the guest image aspect and
 * `buffer_bytes` overrides the destination size (0 = width*height*bpp). */
static int readback_image_ex(Context *ctx, void *image, unsigned width, unsigned height,
                             unsigned bytes_per_pixel, uint32_t aspect, uint64_t buffer_bytes,
                             uint8_t *output, size_t capacity) {
  uint64_t buffer = 0;
  BufferCreateInfo info = {.sType = S_TYPE_BUFFER_CREATE_INFO,
                           .size = buffer_bytes ? buffer_bytes
                                                : (uint64_t)width * height * bytes_per_pixel,
                           .usage = BUFFER_USAGE_TRANSFER_DST};
  if (vkCreateBuffer(ctx->device, &info, NULL, &buffer) != VK_SUCCESS || !buffer)
    return -1;
  MemoryRequirements requirements = {0};
  vkGetBufferMemoryRequirements(ctx->device, (void *)(uintptr_t)buffer, &requirements);
  uint32_t type = host_visible_type(ctx, requirements.memoryTypeBits);
  MemoryAllocateInfo allocate = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = requirements.size,
                                 .memoryTypeIndex = type};
  void *memory = NULL;
  void *mapped = NULL;
  int result = -1;
  if (type == UINT32_MAX ||
      vkAllocateMemory(ctx->device, &allocate, NULL, &memory) != VK_SUCCESS ||
      vkBindBufferMemory(ctx->device, (void *)(uintptr_t)buffer, memory, 0) != VK_SUCCESS ||
      vkMapMemory(ctx->device, memory, 0, UINT64_MAX, 0, &mapped) != VK_SUCCESS)
    goto done;
  uint64_t pool = 0;
  CommandPoolInfo pool_info = {.sType = S_TYPE_COMMAND_POOL_CREATE_INFO,
                               .queueFamilyIndex = ctx->family};
  uint64_t cb = 0;
  if (vkCreateCommandPool(ctx->device, &pool_info, NULL, &pool) != VK_SUCCESS)
    goto done;
  CommandBufferAllocateInfo cb_info = {.sType = S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = pool, .level = 0, .count = 1};
  if (vkAllocateCommandBuffers(ctx->device, &cb_info, &cb) != VK_SUCCESS)
    goto done_pool;
  CommandBufferBeginInfo begin_info = {.sType = S_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = 1};
  if (vkBeginCommandBuffer((void *)(uintptr_t)cb, &begin_info) != VK_SUCCESS)
    goto done_pool;
  ImageMemoryBarrier barrier = {.sType = S_TYPE_IMAGE_MEMORY_BARRIER,
                                .dstAccessMask = 0x800,
                                .oldLayout = IMAGE_LAYOUT_UNDEFINED,
                                .newLayout = IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                .srcQueueFamily = UINT32_MAX,
                                .dstQueueFamily = UINT32_MAX,
                                .image = (uint64_t)(uintptr_t)image,
                                .range = {aspect, 0, 1, 0, 1}};
  vkCmdPipelineBarrier((void *)(uintptr_t)cb, 0x10000, 0x1000, 0, 0, NULL, 0, NULL, 1, &barrier);
  BufferImageCopy region = {.aspectMask = aspect,
                            .layerCount = 1,
                            .imageExtent = {width, height, 1}};
  vkCmdCopyImageToBuffer((void *)(uintptr_t)cb, image, IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        (void *)(uintptr_t)buffer, 1, &region);
  if (vkEndCommandBuffer((void *)(uintptr_t)cb) != VK_SUCCESS)
    goto done_pool;
  const uintptr_t command = (uintptr_t)cb;
  SubmitInfo submit = {.sType = S_TYPE_SUBMIT_INFO,
                       .commandCount = 1,
                       .commandBuffers = &command};
  if (vkQueueSubmit((void *)ctx->queue, 1, &submit, NULL) != VK_SUCCESS ||
      vkQueueWaitIdle(ctx->queue) != VK_SUCCESS)
    goto done_pool;
  struct {
    uint32_t sType, pad;
    const void *pNext;
    void *memory;
    uint64_t offset, size;
  } mapped_range = {.sType = 6, .memory = memory, .size = UINT64_MAX};
  vkInvalidateMappedMemoryRanges(ctx->device, 1, &mapped_range);
  size_t bytes = buffer_bytes ? (size_t)buffer_bytes
                              : (size_t)width * height * bytes_per_pixel;
  if (bytes <= capacity) {
    memcpy(output, mapped, bytes);
    result = 0;
  }
done_pool:
  if (pool)
    vkDestroyCommandPool(ctx->device, (void *)(uintptr_t)pool, NULL);
done:
  if (mapped)
    vkUnmapMemory(ctx->device, memory);
  if (buffer)
    vkDestroyBuffer(ctx->device, (void *)(uintptr_t)buffer, NULL);
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  return result;
}

static int readback_image(Context *ctx, void *image, unsigned width, unsigned height,
                          unsigned bytes_per_pixel, uint8_t *output, size_t capacity) {
  return readback_image_ex(ctx, image, width, height, bytes_per_pixel, ASPECT_COLOR, 0, output,
                           capacity);
}

static void test_nv12_plane_import(Context *ctx, unsigned plane, uint32_t format,
                                  unsigned width, unsigned height) {
  const char *name = plane ? "RG8/UV" : "R8/Y";
  struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_NV12);
  int fd = make_descriptor(&descriptor, NULL, 0);
  check("NV12 descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(NV12 native token)",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);
  void *image = NULL;
  check("vkCreateImage(plane)",
        create_image(ctx, format, IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST, width,
                     height, &image) == VK_SUCCESS &&
            image);
  if (!image) {
    close(fd);
    return;
  }
  int before = g_retained;
  void *memory = NULL;
  VkResult result = import_image_memory(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                        properties.memoryTypeBits, &memory);
  check("plane token memory imported", result == VK_SUCCESS && memory);
  check("plane token retained once", g_retained == before + 1);
  check("plane bind imports GPU-converted IOSurface",
        memory && vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);
  unsigned char pixels[WIDTH * HEIGHT] = {0};
  int readback = memory ? readback_image(ctx, image, width, height, plane ? 2 : 1, pixels,
                                        sizeof(pixels))
                        : -1;
  check("plane readback submitted", readback == 0);
  if (readback == 0) {
    CVPixelBufferLockBaseAddress(g_nv12_frame, 0);
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, plane);
    size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, plane);
    unsigned row_bytes = width * (plane ? 2 : 1);
    int match = source != NULL;
    for (unsigned r = 0; match && r < height; r++)
      match = !memcmp(pixels + r * row_bytes, source + r * pitch, row_bytes);
    if (!match && source)
      printf("[VK-IMPORT] plane %u mismatch: readback %u %u %u %u source %u %u %u %u\n", plane,
             pixels[0], pixels[1], pixels[2], pixels[3], source[0], source[1], source[2],
             source[3]);
    CVPixelBufferUnlockBaseAddress(g_nv12_frame, 0);
    check("plane pixels match CVPixelBuffer", match);
  }
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  check("plane token released on vkFreeMemory", g_retained == before);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
  printf("[VK-IMPORT] plane %s done\n", name);
}

static void test_nv12_unmappable_formats(Context *ctx) {
  static const struct {
    uint32_t format, width, height;
    const char *label;
  } cases[] = {
      {FORMAT_BGRA8_UNORM, WIDTH, HEIGHT, "BGRA bind rejected for NV12 token"},
      {FORMAT_R8_UNORM, WIDTH / 2, HEIGHT / 2, "R8 with UV extent rejected"},
  };
  for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
    struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_NV12);
    int fd = make_descriptor(&descriptor, NULL, 0);
    check("NV12 descriptor fd created", fd >= 0);
    if (fd < 0)
      continue;
    VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    check("vkGetMemoryFdPropertiesKHR(NV12 native token)",
          vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                    &properties) == VK_SUCCESS);
    void *image = NULL;
    check("vkCreateImage(external)",
          create_image(ctx, cases[k].format,
                       IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST, cases[k].width,
                       cases[k].height, &image) == VK_SUCCESS &&
              image);
    if (!image) {
      close(fd);
      continue;
    }
    int before = g_retained;
    void *memory = NULL;
    VkResult result = import_image_memory(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                          properties.memoryTypeBits, &memory);
    check("token memory imported", result == VK_SUCCESS && memory);
    check("token retained once", g_retained == before + 1);
    check(cases[k].label,
          memory && vkBindImageMemory(ctx->device, image, memory, 0) ==
                        VK_ERROR_INVALID_EXTERNAL_HANDLE);
    if (memory)
      vkFreeMemory(ctx->device, memory, NULL);
    check("token released on vkFreeMemory", g_retained == before);
    vkDestroyImage(ctx->device, image, NULL);
    close(fd);
  }
}

static void test_cpu_payload_import(Context *ctx) {
  uint8_t payload[WIDTH * HEIGHT * 3 / 2];
  memset(payload, 0x42, sizeof(payload));
  struct eom_drm_descriptor descriptor = nv12_descriptor(EOM_DRM_FLAG_CPU_PIXELS, 0);
  int fd = make_descriptor(&descriptor, payload, sizeof(payload));
  check("CPU descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("CPU NV12 fd accepted for memory import",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);
  void *image = NULL;
  check("vkCreateImage(R8 for CPU payload)",
        create_image(ctx, FORMAT_R8_UNORM,
                     IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST, WIDTH, HEIGHT,
                     &image) == VK_SUCCESS &&
            image);
  if (!image) {
    close(fd);
    return;
  }
  void *memory = NULL;
  VkResult result = import_image_memory(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                        properties.memoryTypeBits, &memory);
  check("CPU payload memory imported", result == VK_SUCCESS && memory);
  check("CPU payload bound",
        memory && vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);
  uint8_t pixels[WIDTH * HEIGHT] = {0};
  int readback = memory ? readback_image(ctx, image, WIDTH, HEIGHT, 1, pixels, sizeof(pixels))
                        : -1;
  check("CPU payload readback", readback == 0);
  int match = readback == 0;
  for (size_t i = 0; match && i < sizeof(pixels); ++i)
    match = pixels[i] == 0x42;
  check("CPU payload pixels match", match);
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
}

/* The DRM-modifier path libplacebo uses: external DMA_BUF image with linear
 * tiling and an explicit plane layout, bound to a descriptor-backed memory. */
static void test_drm_plane_import(Context *ctx, unsigned plane, uint32_t format,
                                 unsigned width, unsigned height) {
  const char *name = plane ? "RG8/UV" : "R8/Y";
  struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_NV12);
  int fd = make_descriptor(&descriptor, NULL, 0);
  check("DRM descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  uint64_t offset = plane ? (uint64_t)WIDTH * HEIGHT : 0;
  uint64_t pitch = WIDTH;
  void *image = NULL;
  check("vkCreateImage(DRM modifier)",
        create_drm_image(ctx, format, width, height, offset, pitch, &image) == VK_SUCCESS &&
            image);
  if (!image) {
    close(fd);
    return;
  }
  DrmModifierPropertiesOut modifier = {.sType = S_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES};
  check("vkGetImageDrmFormatModifierPropertiesEXT(LINEAR)",
        vkGetImageDrmFormatModifierPropertiesEXT(ctx->device, (uint64_t)(uintptr_t)image,
                                                &modifier) == VK_SUCCESS &&
            modifier.modifier == 0);
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(DMA_BUF descriptor)",
        vkGetMemoryFdPropertiesKHR(ctx->device, HANDLE_TYPE_DMA_BUF, fd, &properties) ==
                VK_SUCCESS &&
            properties.memoryTypeBits);
  void *memory = NULL;
  VkResult result = import_image_memory_type(
      ctx, (uint64_t)(uintptr_t)image, image, fd, HANDLE_TYPE_DMA_BUF,
      properties.memoryTypeBits, (uint64_t)WIDTH * HEIGHT * 3 / 2, UINT32_MAX, &memory);
  check("DMA_BUF descriptor memory imported", result == VK_SUCCESS && memory);
  check("DMA_BUF descriptor bound",
        memory && vkBindImageMemory(ctx->device, image, memory, offset) == VK_SUCCESS);
  uint8_t pixels[WIDTH * HEIGHT] = {0};
  int readback = memory ? readback_image(ctx, image, width, height, plane ? 2 : 1, pixels,
                                        sizeof(pixels))
                        : -1;
  check("DRM plane readback", readback == 0);
  if (readback == 0) {
    CVPixelBufferLockBaseAddress(g_nv12_frame, 0);
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, plane);
    size_t source_pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, plane);
    unsigned row_bytes = width * (plane ? 2 : 1);
    int match = source != NULL;
    for (unsigned r = 0; match && r < height; r++)
      match = !memcmp(pixels + (size_t)r * row_bytes, source + (size_t)r * source_pitch,
                      row_bytes);
    CVPixelBufferUnlockBaseAddress(g_nv12_frame, 0);
    check("DRM plane pixels match CVPixelBuffer", match);
  }
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
  printf("[VK-IMPORT] DRM plane %s done\n", name);
}

/* One guest VkImage of VK_FORMAT_G8_B8R8_2PLANE_420_UNORM backed by the two
 * host plane images. The bridge translates the bind, plane views, barriers
 * and copies; a combined multi-planar view stays unsupported. */
static void test_virtual_nv12(Context *ctx) {
  struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_NV12);
  int fd = make_descriptor(&descriptor, NULL, 0);
  check("NV12 virtual descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(NV12 virtual token)",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);
  void *image = NULL;
  check("vkCreateImage(NV12 multi-planar virtual)",
        create_image(ctx, FORMAT_NV12, IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST,
                     WIDTH, HEIGHT, &image) == VK_SUCCESS &&
            image);
  if (!image) {
    close(fd);
    return;
  }
  MemoryRequirements requirements = {0};
  vkGetImageMemoryRequirements(ctx->device, image, &requirements);
  check("NV12 virtual memory requirements",
        requirements.size && requirements.memoryTypeBits && requirements.alignment);
  int before = g_retained;
  void *memory = NULL;
  VkResult result = import_image_memory(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                        properties.memoryTypeBits, &memory);
  check("NV12 virtual memory imported", result == VK_SUCCESS && memory);
  check("NV12 virtual token retained once", g_retained == before + 1);
  check("NV12 virtual bind succeeds",
        memory && vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);

  uint64_t view0 = 0, view1 = 0, view_bad = 0;
  ImageViewCreateInfo view = {.sType = S_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = (uint64_t)(uintptr_t)image,
                              .viewType = 1,
                              .format = FORMAT_R8_UNORM,
                              .range = {ASPECT_PLANE_0, 0, 1, 0, 1}};
  check("NV12 plane 0 view created",
        vkCreateImageView(ctx->device, &view, NULL, &view0) == VK_SUCCESS && view0);
  view.format = FORMAT_R8G8_UNORM;
  view.range.aspectMask = ASPECT_PLANE_1;
  check("NV12 plane 1 view created",
        vkCreateImageView(ctx->device, &view, NULL, &view1) == VK_SUCCESS && view1);
  view.format = FORMAT_NV12;
  view.range.aspectMask = ASPECT_COLOR;
  VkResult combined = vkCreateImageView(ctx->device, &view, NULL, &view_bad);
  check("NV12 combined view rejected", combined == -11 /* VK_ERROR_FORMAT_NOT_SUPPORTED */);

  uint8_t pixels[WIDTH * HEIGHT * 3 / 2] = {0};
  CVPixelBufferLockBaseAddress(g_nv12_frame, 0);
  int y_ok = 0, uv_ok = 0, packed_ok = 0;
  if (readback_image_ex(ctx, image, WIDTH, HEIGHT, 1, ASPECT_PLANE_0, 0, pixels,
                        WIDTH * HEIGHT) == 0) {
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 0);
    size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 0);
    y_ok = source != NULL;
    for (unsigned r = 0; y_ok && r < HEIGHT; r++)
      y_ok = !memcmp(pixels + (size_t)r * WIDTH, source + (size_t)r * pitch, WIDTH);
  }
  check("NV12 plane 0 readback matches", y_ok);
  if (readback_image_ex(ctx, image, WIDTH / 2, HEIGHT / 2, 2, ASPECT_PLANE_1, 0, pixels,
                        sizeof(pixels)) == 0) {
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 1);
    size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 1);
    uv_ok = source != NULL;
    for (unsigned r = 0; uv_ok && r < HEIGHT / 2; r++)
      uv_ok = !memcmp(pixels + (size_t)r * WIDTH, source + (size_t)r * pitch, WIDTH);
  }
  check("NV12 plane 1 readback matches", uv_ok);
  /* COLOR aspect: the Y plane is written first, then the UV plane tightly
   * packed after it. */
  if (readback_image_ex(ctx, image, WIDTH, HEIGHT, 1, ASPECT_COLOR, WIDTH * HEIGHT * 3 / 2,
                        pixels, sizeof(pixels)) == 0) {
    const uint8_t *source_y = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 0);
    const uint8_t *source_uv = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 1);
    size_t pitch_y = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 0);
    size_t pitch_uv = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 1);
    packed_ok = source_y && source_uv;
    for (unsigned r = 0; packed_ok && r < HEIGHT; r++)
      packed_ok = !memcmp(pixels + (size_t)r * WIDTH, source_y + (size_t)r * pitch_y, WIDTH);
    for (unsigned r = 0; packed_ok && r < HEIGHT / 2; r++)
      packed_ok = !memcmp(pixels + (size_t)WIDTH * HEIGHT + (size_t)r * WIDTH,
                          source_uv + (size_t)r * pitch_uv, WIDTH);
  }
  check("NV12 COLOR copy packs Y then UV", packed_ok);
  CVPixelBufferUnlockBaseAddress(g_nv12_frame, 0);
  if (view0)
    vkDestroyImageView(ctx->device, (void *)(uintptr_t)view0, NULL);
  if (view1)
    vkDestroyImageView(ctx->device, (void *)(uintptr_t)view1, NULL);
  if (view_bad)
    vkDestroyImageView(ctx->device, (void *)(uintptr_t)view_bad, NULL);
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  check("NV12 virtual token released on vkFreeMemory", g_retained == before);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
}

/* The libplacebo-style DRM modifier image: NV12 with two explicit plane
 * layouts and the linear modifier. */
static void test_virtual_nv12_drm(Context *ctx) {
  struct eom_drm_descriptor descriptor = nv12_descriptor(0, TOKEN_NV12);
  int fd = make_descriptor(&descriptor, NULL, 0);
  check("NV12 DRM virtual descriptor fd created", fd >= 0);
  if (fd < 0)
    return;
  SubresourceLayout layouts[2] = {
      {.offset = 0, .size = WIDTH * HEIGHT, .rowPitch = WIDTH},
      {.offset = WIDTH * HEIGHT, .size = WIDTH * HEIGHT / 2, .rowPitch = WIDTH}};
  DrmExplicitCreateInfo drm = {.sType = S_TYPE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO,
                               .modifier = 0,
                               .planeCount = 2,
                               .layouts = layouts};
  ExternalMemoryImageCreateInfo external = {.sType = S_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                                            .pNext = &drm,
                                            .handleTypes = HANDLE_TYPE_DMA_BUF};
  ImageCreateInfo info = {.sType = S_TYPE_IMAGE_CREATE_INFO,
                          .pNext = &external,
                          .imageType = 1,
                          .format = FORMAT_NV12,
                          .width = WIDTH,
                          .height = HEIGHT,
                          .depth = 1,
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = 1,
                          .tiling = IMAGE_TILING_DRM_FORMAT_MODIFIER,
                          .usage = IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST,
                          .sharingMode = 0,
                          .initialLayout = IMAGE_LAYOUT_UNDEFINED};
  void *image = NULL;
  check("vkCreateImage(NV12 DRM virtual)",
        vkCreateImage(ctx->device, &info, NULL, &image) == VK_SUCCESS && image);
  if (!image) {
    close(fd);
    return;
  }
  DrmModifierPropertiesOut modifier = {.sType = S_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES};
  check("vkGetImageDrmFormatModifierPropertiesEXT(NV12 LINEAR)",
        vkGetImageDrmFormatModifierPropertiesEXT(ctx->device, (uint64_t)(uintptr_t)image,
                                                &modifier) == VK_SUCCESS &&
            modifier.modifier == 0);
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(NV12 DRM virtual)",
        vkGetMemoryFdPropertiesKHR(ctx->device, HANDLE_TYPE_DMA_BUF, fd, &properties) ==
                VK_SUCCESS &&
            properties.memoryTypeBits);
  int before = g_retained;
  void *memory = NULL;
  VkResult result = import_image_memory_type(ctx, (uint64_t)(uintptr_t)image, image, fd,
                                             HANDLE_TYPE_DMA_BUF, properties.memoryTypeBits, 0,
                                             UINT32_MAX, &memory);
  check("NV12 DRM virtual memory imported", result == VK_SUCCESS && memory);
  check("NV12 DRM virtual bind succeeds",
        memory && vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);
  uint8_t pixels[WIDTH * HEIGHT] = {0};
  CVPixelBufferLockBaseAddress(g_nv12_frame, 0);
  int y_ok = 0, uv_ok = 0;
  if (readback_image_ex(ctx, image, WIDTH, HEIGHT, 1, ASPECT_PLANE_0, 0, pixels,
                        sizeof(pixels)) == 0) {
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 0);
    size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 0);
    y_ok = source != NULL;
    for (unsigned r = 0; y_ok && r < HEIGHT; r++)
      y_ok = !memcmp(pixels + (size_t)r * WIDTH, source + (size_t)r * pitch, WIDTH);
  }
  check("NV12 DRM virtual plane 0 readback matches", y_ok);
  if (readback_image_ex(ctx, image, WIDTH / 2, HEIGHT / 2, 2, ASPECT_PLANE_1, 0, pixels,
                        sizeof(pixels)) == 0) {
    const uint8_t *source = CVPixelBufferGetBaseAddressOfPlane(g_nv12_frame, 1);
    size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(g_nv12_frame, 1);
    uv_ok = source != NULL;
    for (unsigned r = 0; uv_ok && r < HEIGHT / 2; r++)
      uv_ok = !memcmp(pixels + (size_t)r * WIDTH, source + (size_t)r * pitch, WIDTH);
  }
  check("NV12 DRM virtual plane 1 readback matches", uv_ok);
  CVPixelBufferUnlockBaseAddress(g_nv12_frame, 0);
  if (memory)
    vkFreeMemory(ctx->device, memory, NULL);
  check("NV12 DRM virtual token released on vkFreeMemory", g_retained == before);
  vkDestroyImage(ctx->device, image, NULL);
  close(fd);
}

static void test_rejections(Context *ctx) {
  char name[] = "/tmp/eom-vk-bad-XXXXXX";
  int fd = mkstemp(name);
  unlink(name);
  uint8_t junk[256];
  memset(junk, 0x5a, sizeof(junk));
  pwrite(fd, junk, sizeof(junk), 0);
  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("ordinary fd rejected",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(fd);

  /* The DMA_BUF handle type is accepted for ElfOnMac descriptors (that is the
   * handle type libplacebo asks for), but a foreign fd stays invalid. */
  struct eom_drm_descriptor valid = nv12_descriptor(0, TOKEN_NV12);
  int valid_fd = make_descriptor(&valid, NULL, 0);
  check("DMA_BUF handle type accepted for ElfOnMac descriptor",
        vkGetMemoryFdPropertiesKHR(ctx->device, HANDLE_TYPE_DMA_BUF, valid_fd, &properties) ==
                VK_SUCCESS &&
            properties.memoryTypeBits);
  VkImportMemoryFdInfoKHR import = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
      .handleType = HANDLE_TYPE_DMA_BUF,
      .fd = valid_fd};
  MemoryAllocateInfo allocate = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &import,
                                 .allocationSize = 4096,
                                 .memoryTypeIndex = 0};
  uint64_t memory = 0;
  check("DMA_BUF import node accepted by vkAllocateMemory",
        vkAllocateMemory(ctx->device, &allocate, NULL, &memory) == VK_SUCCESS && memory);
  if (memory)
    vkFreeMemory(ctx->device, (void *)(uintptr_t)memory, NULL);
  close(valid_fd);

  char foreign_name[] = "/tmp/eom-vk-foreign-XXXXXX";
  int foreign_fd = mkstemp(foreign_name);
  unlink(foreign_name);
  uint8_t foreign[256];
  memset(foreign, 0x5a, sizeof(foreign));
  pwrite(foreign_fd, foreign, sizeof(foreign), 0);
  check("foreign fd rejected under DMA_BUF handle type",
        vkGetMemoryFdPropertiesKHR(ctx->device, HANDLE_TYPE_DMA_BUF, foreign_fd, &properties) ==
            VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(foreign_fd);

  struct eom_drm_descriptor bad = nv12_descriptor(0, TOKEN_BGRA);
  bad.magic = 0x12345678;
  int bad_fd = make_descriptor(&bad, NULL, 0);
  check("bad magic rejected",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                  bad_fd, &properties) == VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(bad_fd);

  bad = nv12_descriptor(0, TOKEN_BGRA);
  bad.kind = EOM_DRM_KIND_DEVICE;
  bad_fd = make_descriptor(&bad, NULL, 0);
  check("device-kind fd rejected",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                  bad_fd, &properties) == VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(bad_fd);

  bad = nv12_descriptor(0, TOKEN_BGRA);
  bad.pid = (uint32_t)getpid() + 1;
  bad_fd = make_descriptor(&bad, NULL, 0);
  check("foreign-process fd rejected",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                  bad_fd, &properties) == VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(bad_fd);

  bad = nv12_descriptor(0, 0xdeadbeefull);
  bad_fd = make_descriptor(&bad, NULL, 0);
  check("unknown token rejected",
        vkGetMemoryFdPropertiesKHR(ctx->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                  bad_fd, &properties) == VK_ERROR_INVALID_EXTERNAL_HANDLE);
  close(bad_fd);
}

/* The guest extension list is an allowlist of what the bridge actually
 * implements: WSI plus the DRM PRIME descriptor import set. Generic
 * external-memory extensions (host memory, Win32, Metal objects) stay out. */
static void test_advertised_extensions(Context *ctx) {
  struct {
    char name[256];
    uint32_t version;
  } extensions[64];
  uint32_t count = 64;
  VkResult result =
      vkEnumerateDeviceExtensionProperties(ctx->physical, NULL, &count, extensions);
  int swapchain = 0, image_format_list = 0, external_memory = 0, external_memory_fd = 0;
  int dma_buf = 0, drm_modifier = 0, unexpected = 0;
  for (uint32_t i = 0; result == VK_SUCCESS && i < count; i++) {
    const char *name = extensions[i].name;
    if (!strcmp(name, "VK_KHR_swapchain"))
      swapchain = 1;
    else if (!strcmp(name, "VK_KHR_image_format_list"))
      image_format_list = 1;
    else if (!strcmp(name, "VK_KHR_external_memory"))
      external_memory = 1;
    else if (!strcmp(name, "VK_KHR_external_memory_fd"))
      external_memory_fd = 1;
    else if (!strcmp(name, "VK_EXT_external_memory_dma_buf"))
      dma_buf = 1;
    else if (!strcmp(name, "VK_EXT_image_drm_format_modifier"))
      drm_modifier = 1;
    else if (strstr(name, "external_memory") || strstr(name, "drm_format_modifier") ||
             strstr(name, "dma_buf"))
      unexpected = 1;
  }
  check("device extensions are the implemented WSI + DRM set",
        result == VK_SUCCESS && count == 6 && swapchain && image_format_list &&
            external_memory && external_memory_fd && dma_buf && drm_modifier);
  check("no unimplemented external-memory extension advertised", !unexpected);
}

/* The queries libplacebo performs before it accepts PL_HANDLE_DMA_BUF. */
static void test_drm_format_queries(Context *ctx) {
  ExternalImageFormatInfo ext = {
      .sType = S_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
      .handleType = HANDLE_TYPE_DMA_BUF,
  };
  DrmFormatModifierInfo modifier = {
      .sType = S_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO,
      .modifier = 0,
  };
  ext.pNext = &modifier;
  ImageFormatInfo2 info = {
      .sType = S_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .pNext = &ext,
      .format = FORMAT_R8_UNORM,
      .type = 1,
      .tiling = IMAGE_TILING_DRM_FORMAT_MODIFIER,
      .usage = IMAGE_USAGE_TRANSFER_DST,
  };
  ExternalImageFormatProperties ext_props = {
      .sType = S_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
  ImageFormatProperties2 props = {.sType = S_TYPE_IMAGE_FORMAT_PROPERTIES_2,
                                  .pNext = &ext_props};
  check("IFP2(DRM DMA_BUF R8) succeeds",
        vkGetPhysicalDeviceImageFormatProperties2(ctx->physical, &info, &props) == VK_SUCCESS);
  /* Read the driver-written fields through a volatile view: the fields are
   * reached through the pNext pointer stored in the query struct, which the
   * optimizer does not always treat as escaping. */
  volatile uint32_t *ext_raw = (volatile uint32_t *)(void *)&ext_props;
  check("IFP2 reports DMA_BUF importable",
        (ext_raw[4] & EXTERNAL_MEMORY_FEATURE_IMPORTABLE) &&
            (ext_raw[6] & HANDLE_TYPE_DMA_BUF));
  modifier.modifier = 0x123456789ull;
  check("IFP2 unsupported modifier rejected",
        vkGetPhysicalDeviceImageFormatProperties2(ctx->physical, &info, &props) == -11);
  modifier.modifier = 0;
  info.format = 1000156003u; /* NV12 virtual multi-planar import */
  check("IFP2 NV12 virtual plane format accepted",
        vkGetPhysicalDeviceImageFormatProperties2(ctx->physical, &info, &props) == VK_SUCCESS);

  /* Format modifier list, first for a count query and then the real entry. */
  DrmModifierPropertiesList list = {
      .sType = S_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST};
  struct {
    uint32_t sType, pad;
    const void *pNext;
    uint32_t linear, optimal, buffer, pad2;
  } format_props = {1000059001u, 0, &list, 0, 0, 0, 0};
  vkGetPhysicalDeviceFormatProperties2(ctx->physical, FORMAT_R8_UNORM, &format_props);
  check("DRM modifier list count query reports LINEAR",
        list.count == 1 && format_props.optimal);
  DrmModifierProperties entry = {0};
  list.count = 1;
  list.properties = &entry;
  vkGetPhysicalDeviceFormatProperties2(ctx->physical, FORMAT_R8_UNORM, &format_props);
  check("DRM modifier list entry is plane 1 LINEAR",
        list.count == 1 && entry.modifier == 0 && entry.planeCount == 1 &&
            entry.tilingFeatures == format_props.optimal);
  entry = (DrmModifierProperties){0};
  list.count = 1;
  list.properties = &entry;
  vkGetPhysicalDeviceFormatProperties2(ctx->physical, FORMAT_NV12, &format_props);
  check("DRM modifier list reports two planes for NV12",
        list.count == 1 && entry.modifier == 0 && entry.planeCount == 2);
  list.count = 0;
  list.properties = NULL;
  vkGetPhysicalDeviceFormatProperties2(ctx->physical, FORMAT_BGRA8_UNORM, &format_props);
  check("DRM modifier list empty for non-plane format", list.count == 0);
}

int main(void) {
  g_bgra_frame = make_pixel_buffer(kCVPixelFormatType_32BGRA);
  g_nv12_frame = make_pixel_buffer(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
  if (!g_bgra_frame || !g_nv12_frame) {
    printf("[VK-IMPORT] SKIP: cannot create CVPixelBuffer fixtures\n");
    return 77;
  }
  fill_nv12_frame();
  if (!eom_gpu_metal_available()) {
    printf("[VK-IMPORT] SKIP: no Metal device\n");
    CVPixelBufferRelease(g_bgra_frame);
    CVPixelBufferRelease(g_nv12_frame);
    return 77;
  }

  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .apiVersion = (1u << 22) | (2u << 12)};
  VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                 .pApplicationInfo = &app};
  VkInstance instance = 0;
  VkResult result = vkCreateInstance(&create, NULL, &instance);
  if (result != VK_SUCCESS) {
    printf("[VK-IMPORT] SKIP: vkCreateInstance=%d (no Vulkan ICD)\n", result);
    return 77;
  }
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance, &count, NULL);
  VkPhysicalDevice devices[8] = {0};
  if (count > 8)
    count = 8;
  result = vkEnumeratePhysicalDevices(instance, &count, devices);
  if (result != VK_SUCCESS || !count || !devices[0]) {
    printf("[VK-IMPORT] SKIP: no physical device\n");
    vkDestroyInstance(instance, NULL);
    return 77;
  }
  Context ctx = {.physical = devices[0]};
  uint32_t family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical, &family_count, NULL);
  VkQueueFamilyProperties families[16];
  if (family_count > 16)
    family_count = 16;
  vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical, &family_count, families);
  ctx.family = UINT32_MAX;
  for (uint32_t i = 0; i < family_count; ++i)
    if ((families[i].queueFlags & 0x1) && families[i].queueCount) {
      ctx.family = i;
      break;
    }
  if (ctx.family == UINT32_MAX) {
    printf("[VK-IMPORT] SKIP: no graphics queue family\n");
    vkDestroyInstance(instance, NULL);
    return 77;
  }
  float priority = 1.0f;
  VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                        .queueFamilyIndex = ctx.family,
                                        .queueCount = 1,
                                        .pQueuePriorities = &priority};
  VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                    .queueCreateInfoCount = 1,
                                    .pQueueCreateInfos = &queue_info};
  result = vkCreateDevice(ctx.physical, &device_info, NULL, &ctx.device);
  if (result != VK_SUCCESS) {
    printf("[VK-IMPORT] SKIP: vkCreateDevice=%d\n", result);
    vkDestroyInstance(instance, NULL);
    return 77;
  }
  vkGetDeviceQueue(ctx.device, ctx.family, 0, &ctx.queue);
  vkGetPhysicalDeviceMemoryProperties(ctx.physical, &ctx.memory);

  test_native_bgra_iosurface(&ctx);
  test_nv12_plane_import(&ctx, 0, FORMAT_R8_UNORM, WIDTH, HEIGHT);
  test_nv12_plane_import(&ctx, 1, FORMAT_R8G8_UNORM, WIDTH / 2, HEIGHT / 2);
  test_virtual_nv12(&ctx);
  test_virtual_nv12_drm(&ctx);
  test_nv12_unmappable_formats(&ctx);
  test_cpu_payload_import(&ctx);
  test_drm_plane_import(&ctx, 0, FORMAT_R8_UNORM, WIDTH, HEIGHT);
  test_drm_plane_import(&ctx, 1, FORMAT_R8G8_UNORM, WIDTH / 2, HEIGHT / 2);
  test_drm_format_queries(&ctx);
  test_rejections(&ctx);
  test_advertised_extensions(&ctx);

  vkDestroyDevice(ctx.device, NULL);
  vkDestroyInstance(instance, NULL);
  CVPixelBufferRelease(g_bgra_frame);
  CVPixelBufferRelease(g_nv12_frame);
  printf("[VK-IMPORT] %s (%d failure%s)\n", failures ? "FAIL" : "PASS", failures,
         failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}
