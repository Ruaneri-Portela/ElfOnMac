/*
 * vulkan_prime_guest.c - real guest consumer of the DRM PRIME -> Vulkan
 * per-plane import.
 *
 * Runs inside ElfOnMac: decodes one H.264 frame through the virtual DRM/VA-API
 * device with FFmpeg's VA-API hwcontext, maps the decoded surface to a DRM
 * PRIME descriptor (the same eom_drm_descriptor fd vaExportSurfaceHandle
 * produces), imports the NV12 Y/UV planes into the guest Vulkan shim as
 * R8/RG8 external memory, reads them back on the GPU and compares them with
 * the CPU NV12 download of the same frame. A multi-planar NV12 image bound to
 * the same descriptor must be rejected.
 *
 * The descriptor has to be mapped before the CPU download: downloading the VA
 * surface hands the CPU copy back and drops the native frame.
 */
#include "eom/vulkan_guest.h"

#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/imgutils.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Guest Vulkan shim entry points not declared in vulkan_guest.h. */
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

/* Vulkan ABI subset (LP64 layouts), same as the host regression. */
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
#define FORMAT_R8_UNORM 9u
#define FORMAT_R8G8_UNORM 16u
#define IMAGE_USAGE_TRANSFER_SRC 0x1u
#define IMAGE_USAGE_TRANSFER_DST 0x2u
#define BUFFER_USAGE_TRANSFER_DST 0x2u
#define IMAGE_TILING_OPTIMAL 0u
#define IMAGE_LAYOUT_UNDEFINED 0u
#define IMAGE_LAYOUT_GENERAL 1u
#define IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL 6u
#define ASPECT_COLOR 0x1u
#define ASPECT_PLANE_0 0x20u
#define ASPECT_PLANE_1 0x40u

static int failures;
static void check(const char *what, int ok) {
  printf("[VK-PRIME-GUEST] %-52s %s\n", what, ok ? "PASS" : "FAIL");
  if (!ok)
    failures++;
}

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

static VkResult create_image(Context *ctx, uint32_t format, uint32_t width, uint32_t height,
                             void **image) {
  ExternalMemoryImageCreateInfo external = {
      .sType = 1000072001u, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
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
                          .tiling = IMAGE_TILING_OPTIMAL,
                          .usage = IMAGE_USAGE_TRANSFER_SRC | IMAGE_USAGE_TRANSFER_DST,
                          .sharingMode = 0,
                          .initialLayout = IMAGE_LAYOUT_UNDEFINED};
  return vkCreateImage(ctx->device, &info, NULL, image);
}

/* Records barrier -> copy image to buffer, submits and returns the mapped
 * buffer (and its memory) to the caller through out parameters. `aspect` is
 * the guest image aspect used by both the barrier and the copy region. */
static int copy_image_out(Context *ctx, void *image, unsigned width, unsigned height,
                          unsigned components, uint32_t aspect, uint64_t pool,
                          void **buffer_out, void **memory_out, void **mapped_out) {
  BufferCreateInfo buffer_info = {.sType = S_TYPE_BUFFER_CREATE_INFO,
                                  .size = (uint64_t)width * height * components,
                                  .usage = BUFFER_USAGE_TRANSFER_DST};
  uint64_t buffer = 0, memory = 0, command = 0;
  void *mapped = NULL;
  MemoryRequirements requirements = {0};
  uint32_t type = UINT32_MAX;
  if (vkCreateBuffer(ctx->device, &buffer_info, NULL, &buffer) != VK_SUCCESS || !buffer)
    return -1;
  vkGetBufferMemoryRequirements(ctx->device, (void *)(uintptr_t)buffer, &requirements);
  type = host_visible_type(ctx, requirements.memoryTypeBits);
  MemoryAllocateInfo allocate = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                                 .allocationSize = requirements.size,
                                 .memoryTypeIndex = type};
  if (type == UINT32_MAX ||
      vkAllocateMemory(ctx->device, &allocate, NULL, &memory) != VK_SUCCESS ||
      vkBindBufferMemory(ctx->device, (void *)(uintptr_t)buffer, (void *)(uintptr_t)memory, 0) !=
          VK_SUCCESS ||
      vkMapMemory(ctx->device, (void *)(uintptr_t)memory, 0, UINT64_MAX, 0, &mapped) !=
          VK_SUCCESS)
    return -1;
  CommandBufferAllocateInfo cb_info = {.sType = S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = pool,
                                       .level = 0,
                                       .count = 1};
  CommandBufferBeginInfo begin_info = {.sType = S_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = 1};
  if (vkAllocateCommandBuffers(ctx->device, &cb_info, &command) != VK_SUCCESS ||
      vkBeginCommandBuffer((void *)(uintptr_t)command, &begin_info) != VK_SUCCESS)
    return -1;
  ImageMemoryBarrier barrier = {
      .sType = S_TYPE_IMAGE_MEMORY_BARRIER,
      .dstAccessMask = 0x800,
      .oldLayout = IMAGE_LAYOUT_UNDEFINED,
      .newLayout = IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamily = UINT32_MAX,
      .dstQueueFamily = UINT32_MAX,
      .image = (uint64_t)(uintptr_t)image,
      .range = {aspect, 0, 1, 0, 1}};
  vkCmdPipelineBarrier((void *)(uintptr_t)command, 0x10000, 0x1000, 0, 0, NULL, 0, NULL, 1,
                      &barrier);
  BufferImageCopy region = {.aspectMask = aspect,
                            .layerCount = 1,
                            .imageExtent = {width, height, 1}};
  vkCmdCopyImageToBuffer((void *)(uintptr_t)command, image,
                         IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, (void *)(uintptr_t)buffer, 1,
                         &region);
  if (vkEndCommandBuffer((void *)(uintptr_t)command) != VK_SUCCESS)
    return -1;
  uintptr_t commands = (uintptr_t)command;
  SubmitInfo submit = {.sType = S_TYPE_SUBMIT_INFO, .commandCount = 1,
                       .commandBuffers = &commands};
  if (vkQueueSubmit((void *)ctx->queue, 1, &submit, NULL) != VK_SUCCESS ||
      vkQueueWaitIdle(ctx->queue) != VK_SUCCESS)
    return -1;
  struct {
    uint32_t sType, pad;
    const void *pNext;
    void *memory;
    uint64_t offset, size;
  } mapped_range = {.sType = 6, .memory = (void *)(uintptr_t)memory, .size = UINT64_MAX};
  vkInvalidateMappedMemoryRanges((void *)ctx->device, 1, &mapped_range);
  *buffer_out = (void *)(uintptr_t)buffer;
  *memory_out = (void *)(uintptr_t)memory;
  *mapped_out = mapped;
  return 0;
}

/* Imports the descriptor fd, verifies the decoded plane content and then
 * verifies that the imported image is writable by clearing it on the GPU. */
static void import_and_verify(Context *ctx, int fd, uint32_t format, unsigned width,
                              unsigned height, const uint8_t *reference,
                              unsigned reference_pitch, const float color[4]) {
  char label[96];
  snprintf(label, sizeof(label), "%s %ux%u", format == FORMAT_R8_UNORM ? "R8" : "RG8", width,
           height);
  void *image = NULL;
  if (create_image(ctx, format, width, height, &image) != VK_SUCCESS || !image) {
    printf("[VK-PRIME-GUEST] %s vkCreateImage FAIL\n", label);
    failures++;
    return;
  }
  MemoryRequirements requirements = {0};
  vkGetImageMemoryRequirements(ctx->device, image, &requirements);
  MemoryDedicatedAllocateInfo dedicated = {.sType = 1000127001u,
                                          .image = (uint64_t)(uintptr_t)image};
  /* The importer owns the fd it hands to vkAllocateMemory (libplacebo dups
   * the descriptor fd too); use a dup so the caller keeps its own. */
  VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                   .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                   .fd = dup(fd)};
  dedicated.pNext = &import;
  MemoryAllocateInfo allocate = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                                 .pNext = &dedicated,
                                 .allocationSize = requirements.size,
                                 .memoryTypeIndex = host_visible_type(
                                     ctx, requirements.memoryTypeBits)};
  void *memory = NULL;
  VkResult result = vkAllocateMemory(ctx->device, &allocate, NULL, &memory);
  check("imported memory allocated", result == VK_SUCCESS && memory);
  if (result != VK_SUCCESS) {
    close(import.fd);
    vkDestroyImage(ctx->device, image, NULL);
    return;
  }
  check("imported memory bound", vkBindImageMemory(ctx->device, image, memory, 0) == VK_SUCCESS);

  uint64_t pool = 0;
  CommandPoolInfo pool_info = {.sType = S_TYPE_COMMAND_POOL_CREATE_INFO,
                               .queueFamilyIndex = ctx->family};
  if (vkCreateCommandPool(ctx->device, &pool_info, NULL, &pool) == VK_SUCCESS) {
    void *buffer = NULL, *buffer_memory = NULL, *mapped = NULL;
    int copied = copy_image_out(ctx, image, width, height, format == FORMAT_R8_UNORM ? 1 : 2,
                               ASPECT_COLOR, pool, &buffer, &buffer_memory, &mapped);
    check("plane copy submitted", copied == 0);
    if (copied == 0) {
      unsigned components = format == FORMAT_R8_UNORM ? 1 : 2;
      const uint8_t *pixels = mapped;
      int match = reference != NULL;
      for (unsigned row = 0; match && row < height; row++)
        match = !memcmp(pixels + (size_t)row * width * components,
                        reference + (size_t)row * reference_pitch,
                        (size_t)width * components);
      if (!match && reference)
        printf("[VK-PRIME-GUEST] %s decoded mismatch: readback %u,%u reference %u,%u\n", label,
               pixels[0], pixels[1], reference[0], reference[1]);
      check("plane content matches decoded frame", match);
      vkUnmapMemory(ctx->device, buffer_memory);
      vkFreeMemory(ctx->device, buffer_memory, NULL);
      vkDestroyBuffer(ctx->device, buffer, NULL);

      /* Second command buffer: clear the imported image on the GPU. */
      uint64_t command = 0;
      CommandBufferAllocateInfo cb_info = {.sType = S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = pool,
                                           .level = 0,
                                           .count = 1};
      CommandBufferBeginInfo begin_info = {.sType = S_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                           .flags = 1};
      int ready = vkAllocateCommandBuffers(ctx->device, &cb_info, &command) == VK_SUCCESS &&
                  vkBeginCommandBuffer((void *)(uintptr_t)command, &begin_info) == VK_SUCCESS;
      ImageMemoryBarrier barrier = {
          .sType = S_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = 0x800,
          .dstAccessMask = 0x1000,
          .oldLayout = IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          .newLayout = IMAGE_LAYOUT_GENERAL,
          .srcQueueFamily = UINT32_MAX,
          .dstQueueFamily = UINT32_MAX,
          .image = (uint64_t)(uintptr_t)image,
          .range = {ASPECT_COLOR, 0, 1, 0, 1}};
      if (ready)
        vkCmdPipelineBarrier((void *)(uintptr_t)command, 0x1000, 0x1000, 0, 0, NULL, 0, NULL,
                            1, &barrier);
      ClearColorValue clear = {{color[0], color[1], color[2], color[3]}};
      ImageSubresourceRange range = {ASPECT_COLOR, 0, 1, 0, 1};
      if (ready)
        vkCmdClearColorImage((void *)(uintptr_t)command, image, IMAGE_LAYOUT_GENERAL, &clear,
                             1, &range);
      ready = ready && vkEndCommandBuffer((void *)(uintptr_t)command) == VK_SUCCESS;
      uintptr_t commands = (uintptr_t)command;
      SubmitInfo submit = {.sType = S_TYPE_SUBMIT_INFO, .commandCount = 1,
                           .commandBuffers = &commands};
      int submitted = ready &&
                      vkQueueSubmit((void *)ctx->queue, 1, &submit, NULL) == VK_SUCCESS &&
                      vkQueueWaitIdle(ctx->queue) == VK_SUCCESS;
      check("clear submitted", submitted);
      if (submitted) {
        void *clear_buffer = NULL, *clear_memory = NULL, *clear_mapped = NULL;
        if (copy_image_out(ctx, image, width, height, components, ASPECT_COLOR, pool, &clear_buffer,
                           &clear_memory, &clear_mapped) == 0) {
          const uint8_t *pixels = clear_mapped;
          int expected[4] = {(int)(color[0] * 255.0f + 0.5f), (int)(color[1] * 255.0f + 0.5f),
                             (int)(color[2] * 255.0f + 0.5f), (int)(color[3] * 255.0f + 0.5f)};
          int ok = 1;
          for (unsigned row = 0; ok && row < height; row += 8)
            for (unsigned col = 0; ok && col < width; col += 8)
              for (unsigned c = 0; c < components; c++) {
                int got = pixels[((size_t)row * width + col) * components + c];
                if (got < expected[c] - 2 || got > expected[c] + 2)
                  ok = 0;
              }
          if (!ok)
            printf("[VK-PRIME-GUEST] %s clear texel %u,%u expected %d,%d\n", label, pixels[0],
                   pixels[1], expected[0], expected[1]);
          check("clear readback matches", ok);
          vkUnmapMemory(ctx->device, clear_memory);
          vkFreeMemory(ctx->device, clear_memory, NULL);
          vkDestroyBuffer(ctx->device, clear_buffer, NULL);
        } else {
          check("clear readback submitted", 0);
        }
      }
    } else if (buffer_memory) {
      vkFreeMemory(ctx->device, buffer_memory, NULL);
      vkDestroyBuffer(ctx->device, buffer, NULL);
    }
  }
  if (pool)
    vkDestroyCommandPool(ctx->device, (void *)(uintptr_t)pool, NULL);
  vkFreeMemory(ctx->device, memory, NULL);
  vkDestroyImage(ctx->device, image, NULL);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <h264-elementary-stream>\n", argv[0]);
    return 2;
  }
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *decoder = codec ? avcodec_alloc_context3(codec) : NULL;
  AVBufferRef *device = NULL;
  int status = decoder ? av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI,
                                              "/dev/dri/renderD128", NULL, 0)
                       : AVERROR(ENODEV);
  check("VA-API hw device opened", status == 0);
  if (status) {
    printf("[VK-PRIME-GUEST] SKIP: no VA-API device\n");
    return 77;
  }
  decoder->hw_device_ctx = av_buffer_ref(device);
  check("H.264 decoder opened", avcodec_open2(decoder, codec, NULL) == 0);

  FILE *input = fopen(argv[1], "rb");
  check("H.264 stream opened", input != NULL);
  if (!input)
    return 1;
  fseek(input, 0, SEEK_END);
  long size = ftell(input);
  fseek(input, 0, SEEK_SET);
  AVPacket *packet = av_packet_alloc();
  av_new_packet(packet, (int)size);
  check("H.264 stream read", fread(packet->data, 1, (size_t)size, input) == (size_t)size);
  fclose(input);
  check("H.264 packet sent", avcodec_send_packet(decoder, packet) == 0);
  AVFrame *frame = av_frame_alloc();
  status = avcodec_receive_frame(decoder, frame);
  check("H.264 frame decoded on VA-API", status == 0 && frame->format == AV_PIX_FMT_VAAPI);
  if (status)
    return 1;
  printf("[VK-PRIME-GUEST] decoded %dx%d on VA-API\n", frame->width, frame->height);

  /* Map the DRM PRIME descriptor before downloading the surface: the
   * download hands the CPU copy back and drops the native frame. */
  AVFrame *drm = av_frame_alloc();
  drm->format = AV_PIX_FMT_DRM_PRIME;
  status = av_hwframe_map(drm, frame, AV_HWFRAME_MAP_READ);
  check("DRM PRIME descriptor mapped", status == 0);
  AVFrame *software = av_frame_alloc();
  check("CPU NV12 reference", av_hwframe_transfer_data(software, frame, 0) == 0);
  if (status)
    return 1;
  AVDRMFrameDescriptor *descriptor = (AVDRMFrameDescriptor *)drm->data[0];
  printf("[VK-PRIME-GUEST] drm objects=%d layers=%d layer0=%#x planes=%d\n",
         descriptor->nb_objects, descriptor->nb_layers, descriptor->layers[0].format,
         descriptor->layers[0].nb_planes);
  int fd = descriptor->nb_objects ? descriptor->objects[0].fd : -1;
  check("descriptor fd valid", fd >= 0);
  uint32_t header[12] = {0};
  if (fd >= 0 && pread(fd, header, sizeof(header), 0) == (ssize_t)sizeof(header))
    printf("[VK-PRIME-GUEST] header magic=%#x abi=%u kind=%u pid=%u fourcc=%#x %ux%u "
           "objects=%u planes=%u flags=%#x\n",
           header[0], header[1], header[2], header[3], header[5], header[6], header[7],
           header[8], header[9], header[10]);
  check("descriptor is a native surface export",
        header[0] == 0x454f4d44 && header[2] == 2 && header[10] == 0);

  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .apiVersion = (1u << 22) | (1u << 12)};
  VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                 .pApplicationInfo = &app};
  VkInstance instance = 0;
  VkResult result = vkCreateInstance(&create, NULL, &instance);
  check("vkCreateInstance", result == VK_SUCCESS);
  if (result != VK_SUCCESS) {
    printf("[VK-PRIME-GUEST] SKIP: no Vulkan ICD\n");
    return 77;
  }
  uint32_t device_count = 0;
  vkEnumeratePhysicalDevices(instance, &device_count, NULL);
  VkPhysicalDevice devices[8] = {0};
  if (device_count > 8)
    device_count = 8;
  vkEnumeratePhysicalDevices(instance, &device_count, devices);
  check("Vulkan physical device", device_count >= 1 && devices[0]);

  /* The guest extension list must stay the filtered WSI set: the per-plane
   * import is an ElfOnMac descriptor contract, not generic DMA-BUF. */
  struct {
    char name[256];
    uint32_t version;
  } extensions[16];
  uint32_t extension_count = 16;
  vkEnumerateDeviceExtensionProperties(devices[0], NULL, &extension_count, extensions);
  int advertised_swapchain = 0;
  int advertised_fd = 0, advertised_dma_buf = 0, advertised_modifier = 0;
  int advertised_base = 0;
  int unexpected_external = 0;
  for (uint32_t i = 0; i < extension_count; i++) {
    const char *name = extensions[i].name;
    if (!strcmp(name, "VK_KHR_swapchain"))
      advertised_swapchain = 1;
    else if (!strcmp(name, "VK_KHR_external_memory_fd"))
      advertised_fd = 1;
    else if (!strcmp(name, "VK_EXT_external_memory_dma_buf"))
      advertised_dma_buf = 1;
    else if (!strcmp(name, "VK_EXT_image_drm_format_modifier"))
      advertised_modifier = 1;
    else if (!strcmp(name, "VK_KHR_external_memory"))
      advertised_base = 1;
    else if (strstr(name, "external_memory") || strstr(name, "drm_format_modifier") ||
             strstr(name, "dma_buf"))
      unexpected_external = 1;
  }
  check("VK_KHR_swapchain advertised", advertised_swapchain);
  check("DESCRIPTOR import extensions advertised",
        advertised_base && advertised_fd && advertised_dma_buf && advertised_modifier);
  check("no unimplemented external-memory extension advertised", !unexpected_external);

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
  check("graphics queue family", ctx.family != UINT32_MAX);
  float priority = 1.0f;
  VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                        .queueFamilyIndex = ctx.family,
                                        .queueCount = 1,
                                        .pQueuePriorities = &priority};
  VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                    .queueCreateInfoCount = 1,
                                    .pQueueCreateInfos = &queue_info};
  check("vkCreateDevice",
        vkCreateDevice(ctx.physical, &device_info, NULL, &ctx.device) == VK_SUCCESS);
  vkGetDeviceQueue(ctx.device, ctx.family, 0, &ctx.queue);
  vkGetPhysicalDeviceMemoryProperties(ctx.physical, &ctx.memory);

  VkMemoryFdPropertiesKHR properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  check("vkGetMemoryFdPropertiesKHR(OPAQUE_FD descriptor)",
        vkGetMemoryFdPropertiesKHR(ctx.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd,
                                  &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);
  properties.memoryTypeBits = 0;
  check("vkGetMemoryFdPropertiesKHR(DMA_BUF handle) accepted",
        vkGetMemoryFdPropertiesKHR(ctx.device, 0x200, fd, &properties) == VK_SUCCESS &&
            properties.memoryTypeBits);

  const float y_color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  const float uv_color[4] = {0.5f, 0.75f, 0.25f, 1.0f};
  import_and_verify(&ctx, fd, FORMAT_R8_UNORM, (unsigned)frame->width,
                    (unsigned)frame->height, software->data[0], (unsigned)software->linesize[0],
                    y_color);
  import_and_verify(&ctx, fd, FORMAT_R8G8_UNORM, (unsigned)frame->width / 2,
                    (unsigned)frame->height / 2, software->data[1],
                    (unsigned)software->linesize[1], uv_color);

  /* Multi-planar NV12 image: one guest VkImage, two host plane images. */
  void *nv12_image = NULL;
  if (create_image(&ctx, FORMAT_NV12, (unsigned)frame->width, (unsigned)frame->height,
                   &nv12_image) == VK_SUCCESS) {
    MemoryRequirements requirements = {0};
    vkGetImageMemoryRequirements(ctx.device, nv12_image, &requirements);
    check("multi-planar NV12 memory requirements",
          requirements.size && requirements.memoryTypeBits);
    VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                     .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
                                     .fd = dup(fd)};
    MemoryAllocateInfo allocate = {.sType = S_TYPE_MEMORY_ALLOCATE_INFO,
                                   .pNext = &import,
                                   .allocationSize = requirements.size,
                                   .memoryTypeIndex = host_visible_type(
                                       &ctx, requirements.memoryTypeBits)};
    void *memory = NULL;
    VkResult allocated = vkAllocateMemory(ctx.device, &allocate, NULL, &memory);
    check("multi-planar NV12 memory imported", allocated == VK_SUCCESS);
    if (allocated != VK_SUCCESS)
      close(import.fd);
    if (allocated == VK_SUCCESS) {
      VkResult bound = vkBindImageMemory(ctx.device, nv12_image, memory, 0);
      check("multi-planar NV12 bind succeeds", bound == VK_SUCCESS);
      uint64_t pool = 0;
      CommandPoolInfo pool_info = {.sType = S_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .queueFamilyIndex = ctx.family};
      if (bound == VK_SUCCESS &&
          vkCreateCommandPool(ctx.device, &pool_info, NULL, &pool) == VK_SUCCESS) {
        static const struct {
          unsigned plane, components;
          uint32_t aspect;
          const char *label;
        } planes[] = {
            {0, 1, ASPECT_PLANE_0, "multi-planar NV12 plane 0 matches"},
            {1, 2, ASPECT_PLANE_1, "multi-planar NV12 plane 1 matches"},
        };
        for (size_t k = 0; k < sizeof(planes) / sizeof(planes[0]); k++) {
          unsigned width = planes[k].plane ? (unsigned)frame->width / 2 : (unsigned)frame->width;
          unsigned height = planes[k].plane ? (unsigned)frame->height / 2 : (unsigned)frame->height;
          void *buffer = NULL, *buffer_memory = NULL, *mapped = NULL;
          int copied = copy_image_out(&ctx, nv12_image, width, height, planes[k].components,
                                      planes[k].aspect, pool, &buffer, &buffer_memory, &mapped);
          check("multi-planar NV12 plane copy submitted", copied == 0);
          if (copied == 0) {
            const uint8_t *reference = software->data[planes[k].plane];
            unsigned pitch = (unsigned)software->linesize[planes[k].plane];
            int match = 1;
            for (unsigned row = 0; row < height; row++)
              match = match && !memcmp((uint8_t *)mapped + (size_t)row * width * planes[k].components,
                                       reference + (size_t)row * pitch,
                                       (size_t)width * planes[k].components);
            check(planes[k].label, match);
            vkUnmapMemory(ctx.device, buffer_memory);
            vkFreeMemory(ctx.device, buffer_memory, NULL);
            vkDestroyBuffer(ctx.device, buffer, NULL);
          }
        }
      }
      if (pool)
        vkDestroyCommandPool(ctx.device, (void *)(uintptr_t)pool, NULL);
      vkFreeMemory(ctx.device, memory, NULL);
    }
    vkDestroyImage(ctx.device, nv12_image, NULL);
  }

  vkDestroyDevice(ctx.device, NULL);
  vkDestroyInstance(instance, NULL);
  av_frame_free(&drm);
  av_frame_free(&software);
  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&decoder);
  av_buffer_unref(&device);
  printf("[VK-PRIME-GUEST] %s (%d failure%s)\n", failures ? "FAIL" : "PASS", failures,
         failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}
