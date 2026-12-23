#include "eom/vulkan_bridge.h"
#include "eom/vulkan_guest.h"
#include "eom/bind/graphics/opencl_memory.h"
#include "eom/macos_window.h"
#include "eom/x11_window.h"
#include "eom/guest_drm.h"
#include "eom/video_bridge.h"
#include "eom/gpu_interop.h"


#include <dlfcn.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* A browser compositor can keep hundreds of descriptor sets and images live. */
#define EOM_VK_HANDLE_CAPACITY 131072
#define EOM_VK_MAX_DEVICES 128
#define EOM_VK_MAX_NAME 4096
#define EOM_VK_MAX_SURFACE_ITEMS 128
#define EOM_VK_TOKEN_TAG UINT64_C(0xe04d000000000000)
#define EOM_VK_TOKEN_MASK UINT64_C(0xffff000000000000)
#define EOM_VK_PORTABILITY_ENUMERATION_EXTENSION "VK_KHR_portability_enumeration"
#define EOM_VK_XLIB_SURFACE_EXTENSION "VK_KHR_xlib_surface"
#define EOM_VK_HEADLESS_SURFACE_EXTENSION "VK_EXT_headless_surface"
#define EOM_VK_METAL_SURFACE_EXTENSION "VK_EXT_metal_surface"
#define EOM_VK_PORTABILITY_ENUMERATION_BIT UINT32_C(0x00000001)
#define EOM_VK_HEADLESS_SURFACE_S_TYPE UINT32_C(1000256000)
#define EOM_VK_METAL_SURFACE_S_TYPE UINT32_C(1000217000)
#define EOM_VK_VARIABLE_POINTERS_FEATURES_S_TYPE UINT32_C(1000120000)
#define EOM_VK_IMAGE_FORMAT_LIST_S_TYPE UINT32_C(1000147000)
#define EOM_VK_PRESENT_TIMES_INFO_GOOGLE_S_TYPE UINT32_C(1000092000)
#define EOM_VK_PRESENT_ID_KHR_S_TYPE UINT32_C(1000294000)
#define EOM_VK_SWAPCHAIN_PRESENT_MODE_INFO_EXT_S_TYPE UINT32_C(1000275003)
#define EOM_VK_SWAPCHAIN_PRESENT_FENCE_INFO_EXT_S_TYPE UINT32_C(1000275001)
#define EOM_VK_PRESENT_MODE_SHARED_DEMAND_REFRESH UINT32_C(1000111000)
#define EOM_VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH UINT32_C(1000111001)
#define EOM_VK_PRESENT_WAIT_FEATURES_S_TYPE UINT32_C(1000248000)
#define EOM_VK_PRESENT_ID_FEATURES_S_TYPE UINT32_C(1000294001)
#define EOM_VK_PRESENT_ID_2_FEATURES_S_TYPE UINT32_C(1000479002)
#define EOM_VK_PRESENT_WAIT_2_FEATURES_S_TYPE UINT32_C(1000480001)
#define EOM_VK_MAX_PRESENT_SWAPCHAINS 4
#define EOM_VK_MAX_PRESENT_WAITS 8
#define EOM_VK_MAX_QUEUE_INFOS 8
#define EOM_VK_DEVICE_QUEUE_S_TYPE UINT32_C(2)
#define EOM_VK_DEVICE_CREATE_S_TYPE UINT32_C(3)
#define EOM_VK_SWAPCHAIN_CREATE_S_TYPE UINT32_C(1000001000)
#define EOM_VK_TEST_CLEAR_R 0.91f
#define EOM_VK_TEST_CLEAR_G 0.13f
#define EOM_VK_TEST_CLEAR_B 0.67f
#define EOM_VK_ERROR_FORMAT_NOT_SUPPORTED (-11)
#define EOM_VK_ERROR_OUT_OF_POOL_MEMORY (-1000069000)
#define EOM_VK_ERROR_TOO_MANY_OBJECTS (-10)
#define EOM_VK_ERROR_OUT_OF_DATE_KHR (-1000001004)
#define EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE (-1000072003)
#define EOM_VK_FORMAT_R8_UNORM UINT32_C(9)
#define EOM_VK_FORMAT_R8G8_UNORM UINT32_C(16)
#define EOM_VK_FORMAT_B8G8R8A8_UNORM UINT32_C(44)
#define EOM_VK_FORMAT_G8_B8R8_2PLANE_420_UNORM UINT32_C(1000156003)
#define EOM_VK_IMAGE_ASPECT_COLOR UINT32_C(0x1)
#define EOM_VK_IMAGE_ASPECT_PLANE_0 UINT32_C(0x20)
#define EOM_VK_IMAGE_ASPECT_PLANE_1 UINT32_C(0x40)
#define EOM_VK_IMAGE_CREATE_DISJOINT_BIT UINT32_C(0x200)
/* Alignment between the Y and UV plane allocations of a virtual NV12 image.
 * It matches the page size the host drivers use for plane allocations. */
#define EOM_VK_NV12_PLANE_ALIGN UINT64_C(65536)
#define EOM_VK_IMPORT_MEMORY_FD_INFO_S_TYPE UINT32_C(1000074000)
#define EOM_VK_MEMORY_FD_PROPERTIES_S_TYPE UINT32_C(1000074001)
#define EOM_VK_MEMORY_GET_FD_INFO_S_TYPE UINT32_C(1000074002)
#define EOM_VK_EXTERNAL_MEMORY_IMAGE_CREATE_S_TYPE UINT32_C(1000072001)
#define EOM_VK_MEMORY_DEDICATED_ALLOCATE_S_TYPE UINT32_C(1000127001)
#define EOM_VK_IMPORT_METAL_IOSURFACE_S_TYPE UINT32_C(1000311009)
#define EOM_VK_METAL_OBJECTS_EXTENSION "VK_EXT_metal_objects"
#define EOM_VK_MAX_IMPORTS 32
#define EOM_VK_MAX_IMAGE_STATES 128
/* External-memory import contract: only ElfOnMac DRM PRIME descriptors are
 * accepted under these handle types, never a foreign Linux dma-buf. */
#define EOM_VK_HANDLE_TYPE_DMA_BUF UINT32_C(0x200)
#define EOM_VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE UINT32_C(0x4)
#define EOM_VK_IMAGE_TILING_DRM_FORMAT_MODIFIER UINT32_C(1000158000)
#define EOM_VK_DRM_FORMAT_MOD_LINEAR UINT64_C(0)
#define EOM_VK_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO_S_TYPE UINT32_C(1000071000)
#define EOM_VK_EXTERNAL_IMAGE_FORMAT_PROPERTIES_S_TYPE UINT32_C(1000071001)
#define EOM_VK_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_S_TYPE UINT32_C(1000158000)
#define EOM_VK_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_S_TYPE UINT32_C(1000158002)
#define EOM_VK_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_S_TYPE UINT32_C(1000158004)
#define EOM_VK_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_S_TYPE UINT32_C(1000158005)
#define EOM_VK_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_2_S_TYPE UINT32_C(1000158006)

typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t flags;
  uint32_t queue_family_index;
} eom_vk_command_pool_info;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uintptr_t command_pool;
  uint32_t level;
  uint32_t command_buffer_count;
} eom_vk_command_buffer_allocate_info;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t flags;
  const void *inheritance;
} eom_vk_command_buffer_begin_info;
typedef struct {
  uint32_t aspect_mask, base_mip_level, level_count, base_array_layer, layer_count;
} eom_vk_image_subresource_range;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t src_access_mask, dst_access_mask;
  uint32_t old_layout, new_layout;
  uint32_t src_queue_family_index, dst_queue_family_index;
  uint64_t image;
  eom_vk_image_subresource_range subresource_range;
} eom_vk_image_memory_barrier;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t flags;
  uint64_t size;
  uint32_t usage, sharing_mode, queue_family_index_count;
  const uint32_t *queue_family_indices;
} eom_vk_buffer_create_info;
typedef struct {
  uint64_t size, alignment;
  uint32_t memory_type_bits;
} eom_vk_memory_requirements;
typedef struct {
  uint32_t property_flags, heap_index;
} eom_vk_memory_type;
typedef struct {
  uint64_t size;
  uint32_t flags;
} eom_vk_memory_heap;
typedef struct {
  uint32_t memory_type_count;
  eom_vk_memory_type memory_types[32];
  uint32_t memory_heap_count;
  eom_vk_memory_heap memory_heaps[16];
} eom_vk_memory_properties;
_Static_assert(sizeof(eom_vk_memory_properties) == 520, "Vulkan LP64 memory properties ABI");
typedef struct {
  VkBool32 features[55];
} eom_vk_physical_device_features;
_Static_assert(sizeof(eom_vk_physical_device_features) == 220, "Vulkan LP64 features ABI");
typedef struct {
  uint32_t s_type;
  const void *p_next;
  eom_vk_physical_device_features features;
} eom_vk_physical_device_features2;
_Static_assert(sizeof(eom_vk_physical_device_features2) == 240, "Vulkan LP64 features2 ABI");
typedef struct {
  uint32_t s_type, pad;
  const void *p_next;
  uint32_t flags, pad2;
  uint64_t buffer;
  uint32_t format, pad3;
  uint64_t offset, range;
} eom_vk_buffer_view_info;
_Static_assert(sizeof(eom_vk_buffer_view_info) == 56, "Vulkan LP64 buffer view ABI");
typedef struct {
  uint32_t s_type;
  const void *p_next;
  VkBool32 storage_buffer;
  VkBool32 variable_pointers;
} eom_vk_variable_pointers_features;
typedef struct {
  char name[256];
  uint32_t spec_version;
} eom_vk_extension_properties;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t view_format_count;
  const uint32_t *view_formats;
} eom_vk_image_format_list;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t flags, image_type, format;
  VkExtent3D extent;
  uint32_t mip_levels, array_layers, samples, tiling, usage, sharing_mode, queue_count;
  const uint32_t *queue_indices;
  uint32_t initial_layout;
} eom_vk_image_info;
_Static_assert(sizeof(eom_vk_image_info) == 88, "Vulkan LP64 image create ABI");
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint64_t allocation_size;
  uint32_t memory_type_index;
} eom_vk_memory_allocate_info;
/* VkImportMemoryFdInfoKHR: 4+4+8+4+4 = 24 bytes on LP64. */
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t handle_type;
  int fd;
} eom_vk_import_memory_fd_info;
_Static_assert(sizeof(eom_vk_import_memory_fd_info) == 24, "Vulkan import fd ABI");
/* VkMemoryFdPropertiesKHR: 4+4+8+4(+4) = 24 bytes on LP64. */
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  void *p_next;
  uint32_t memory_type_bits;
  uint32_t pad2;
} eom_vk_memory_fd_properties;
_Static_assert(sizeof(eom_vk_memory_fd_properties) == 24, "Vulkan fd properties ABI");
/* VkImportMetalIOSurfaceInfoEXT: 4+4+8+8 = 24 bytes on LP64. */
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  void *io_surface;
} eom_vk_import_metal_iosurface;
_Static_assert(sizeof(eom_vk_import_metal_iosurface) == 24, "Vulkan Metal IOSurface ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint64_t image;
  uint64_t buffer;
} eom_vk_memory_dedicated_allocate_info;
_Static_assert(sizeof(eom_vk_memory_dedicated_allocate_info) == 32, "Vulkan dedicated ABI");
/* DRM PRIME import pNext structures (VK_KHR_external_memory,
 * VK_EXT_image_drm_format_modifier). Sizes are the LP64 Vulkan ABI. */
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t handle_type;
  uint32_t pad2;
} eom_vk_external_image_format_info;
_Static_assert(sizeof(eom_vk_external_image_format_info) == 24, "Vulkan external image ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint64_t drm_format_modifier;
  uint32_t sharing_mode;
  uint32_t queue_family_count;
  const uint32_t *queue_family_indices;
} eom_vk_image_drm_format_modifier_info;
_Static_assert(sizeof(eom_vk_image_drm_format_modifier_info) == 40, "Vulkan DRM info ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t external_memory_features;
  uint32_t export_from_imported;
  uint32_t compatible_handle_types;
  uint32_t pad2;
} eom_vk_external_image_format_properties;
_Static_assert(sizeof(eom_vk_external_image_format_properties) == 32,
               "Vulkan external image properties ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint64_t drm_format_modifier;
  uint32_t plane_count;
  uint32_t pad2;
  const void *plane_layouts;
} eom_vk_image_drm_format_modifier_explicit;
_Static_assert(sizeof(eom_vk_image_drm_format_modifier_explicit) == 40,
               "Vulkan DRM explicit create ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t handle_types;
  uint32_t pad2;
} eom_vk_external_memory_image_create;
_Static_assert(sizeof(eom_vk_external_memory_image_create) == 24,
               "Vulkan external memory image ABI");
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t count;
  uint32_t pad2;
  void *properties;
} eom_vk_drm_format_modifier_list;
_Static_assert(sizeof(eom_vk_drm_format_modifier_list) == 32, "Vulkan DRM list ABI");
typedef struct {
  uint64_t modifier;
  uint32_t plane_count;
  uint32_t tiling_features;
} eom_vk_drm_format_modifier_properties;
_Static_assert(sizeof(eom_vk_drm_format_modifier_properties) == 16, "Vulkan DRM props ABI");
typedef struct {
  uint64_t modifier;
  uint32_t plane_count;
  uint32_t pad;
  uint64_t tiling_features;
} eom_vk_drm_format_modifier_properties2;
_Static_assert(sizeof(eom_vk_drm_format_modifier_properties2) == 24, "Vulkan DRM props2 ABI");
typedef struct {
  uint64_t offset;
  uint64_t size;
  uint64_t row_pitch;
  uint64_t array_pitch;
  uint64_t depth_pitch;
} eom_vk_subresource_layout;
_Static_assert(sizeof(eom_vk_subresource_layout) == 40, "Vulkan subresource layout ABI");
typedef struct {
  uint64_t buffer_offset;
  uint32_t buffer_row_length, buffer_image_height;
  uint32_t aspect_mask, mip_level, base_array_layer, layer_count;
  int32_t image_offset[3];
  uint32_t image_extent[3];
} eom_vk_buffer_image_copy;
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t wait_semaphore_count;
  const uint64_t *wait_semaphores;
  const uint32_t *wait_dst_stage_masks;
  uint32_t command_buffer_count;
  const uintptr_t *command_buffers;
  uint32_t signal_semaphore_count;
  const uint64_t *signal_semaphores;
} eom_vk_submit_info;
typedef union {
  float float32[4];
  int32_t int32[4];
  uint32_t uint32[4];
} eom_vk_clear_color_value;

typedef VkResult (*eom_vk_create_command_pool_fn)(uintptr_t, const eom_vk_command_pool_info *,
                                                  const void *, uintptr_t *);
typedef void (*eom_vk_destroy_command_pool_fn)(uintptr_t, uintptr_t, const void *);
typedef VkResult (*eom_vk_allocate_command_buffers_fn)(uintptr_t,
                                                       const eom_vk_command_buffer_allocate_info *,
                                                       uintptr_t *);
typedef void (*eom_vk_free_command_buffers_fn)(uintptr_t, uintptr_t, uint32_t, const uintptr_t *);
typedef VkResult (*eom_vk_begin_command_buffer_fn)(uintptr_t,
                                                   const eom_vk_command_buffer_begin_info *);
typedef VkResult (*eom_vk_end_command_buffer_fn)(uintptr_t);
typedef void (*eom_vk_cmd_pipeline_barrier_fn)(uintptr_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                               const void *, uint32_t, const void *, uint32_t,
                                               const eom_vk_image_memory_barrier *);
typedef void (*eom_vk_cmd_clear_color_image_fn)(uintptr_t, uint64_t, uint32_t,
                                                const eom_vk_clear_color_value *, uint32_t,
                                                const eom_vk_image_subresource_range *);
typedef VkResult (*eom_vk_create_buffer_fn)(uintptr_t, const eom_vk_buffer_create_info *,
                                            const void *, uint64_t *);
typedef void (*eom_vk_destroy_buffer_fn)(uintptr_t, uint64_t, const void *);
typedef void (*eom_vk_get_buffer_memory_requirements_fn)(uintptr_t, uint64_t,
                                                         eom_vk_memory_requirements *);
typedef VkResult (*eom_vk_allocate_memory_fn)(uintptr_t, const eom_vk_memory_allocate_info *,
                                              const void *, uint64_t *);
typedef void (*eom_vk_free_memory_fn)(uintptr_t, uint64_t, const void *);
typedef VkResult (*eom_vk_bind_buffer_memory_fn)(uintptr_t, uint64_t, uint64_t, uint64_t);
typedef VkResult (*eom_vk_map_memory_fn)(uintptr_t, uint64_t, uint64_t, uint64_t, uint32_t,
                                         void **);
typedef void (*eom_vk_unmap_memory_fn)(uintptr_t, uint64_t);
typedef void (*eom_vk_cmd_copy_image_to_buffer_fn)(uintptr_t, uint64_t, uint32_t, uint64_t,
                                                   uint32_t, const eom_vk_buffer_image_copy *);
typedef VkResult (*eom_vk_queue_submit_fn)(uintptr_t, uint32_t, const eom_vk_submit_info *,
                                           uint64_t);
typedef VkResult (*eom_vk_queue_wait_idle_fn)(uintptr_t);
typedef VkResult (*eom_vk_create_fence_fn)(uintptr_t, const void *, const void *, uint64_t *);
typedef VkResult (*eom_vk_wait_for_fences_fn)(uintptr_t, uint32_t, const uint64_t *, uint32_t,
                                              uint64_t);
typedef VkResult (*eom_vk_reset_fences_fn)(uintptr_t, uint32_t, const uint64_t *);
typedef void (*eom_vk_destroy_fence_fn)(uintptr_t, uint64_t, const void *);
typedef VkResult (*eom_vk_reset_command_buffer_fn)(uintptr_t, uint32_t);
typedef void (*eom_vk_get_physical_device_memory_properties_fn)(uintptr_t,
                                                                eom_vk_memory_properties *);

enum {
  EOM_VK_HANDLE_INSTANCE = 1,
  EOM_VK_HANDLE_PHYSICAL_DEVICE = 2,
  EOM_VK_HANDLE_SURFACE = 3,
  EOM_VK_HANDLE_QUEUE = 4,
  EOM_VK_HANDLE_SWAPCHAIN = 5,
  EOM_VK_HANDLE_LOGICAL_DEVICE = 6,
  EOM_VK_HANDLE_SEMAPHORE = 7,
  EOM_VK_HANDLE_IMAGE = 8,
  EOM_VK_HANDLE_COMMAND_POOL = 9,
  EOM_VK_HANDLE_COMMAND_BUFFER = 10,
  EOM_VK_HANDLE_DESCRIPTOR_SET_LAYOUT = 11,
  EOM_VK_HANDLE_DESCRIPTOR_POOL = 12,
  EOM_VK_HANDLE_DESCRIPTOR_SET = 13,
  EOM_VK_HANDLE_DEVICE_MEMORY = 14,
  EOM_VK_HANDLE_BUFFER = 15,
  EOM_VK_HANDLE_RENDER_PASS = 16,
  EOM_VK_HANDLE_FRAMEBUFFER = 17,
  EOM_VK_HANDLE_PIPELINE_LAYOUT = 18,
  EOM_VK_HANDLE_PIPELINE = 19,
  EOM_VK_HANDLE_FENCE = 20,
  EOM_VK_HANDLE_IMAGE_VIEW = 21,
  EOM_VK_HANDLE_SHADER_MODULE = 22,
  EOM_VK_HANDLE_SAMPLER = 23,
  EOM_VK_HANDLE_BUFFER_VIEW = 24
};

typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t flags;
} eom_vk_headless_surface_create_info;

typedef struct {
  uintptr_t token;
  uintptr_t native;
  uintptr_t parent;
  uintptr_t auxiliary;
  uint64_t x11_window;
  uint64_t metadata;
  uint32_t width;
  uint32_t height;
  uint32_t format;
  unsigned type;
} eom_vk_handle;

typedef VkResult (*vk_create_instance_fn)(const VkInstanceCreateInfo *,
                                          const VkAllocationCallbacks *, VkInstance *);
typedef void (*vk_destroy_instance_fn)(VkInstance, const VkAllocationCallbacks *);
typedef VkResult (*vk_enumerate_devices_fn)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef void (*vk_get_device_properties_fn)(VkPhysicalDevice, void *);
typedef void *(*vk_get_instance_proc_addr_fn)(uintptr_t, const char *);
typedef VkResult (*vk_create_headless_surface_fn)(uintptr_t,
                                                  const eom_vk_headless_surface_create_info *,
                                                  const void *, VkSurfaceKHR *);
typedef VkResult (*vk_create_metal_surface_fn)(uintptr_t, const void *, const void *,
                                               VkSurfaceKHR *);
typedef void (*vk_destroy_surface_fn)(uintptr_t, VkSurfaceKHR, const void *);
typedef void (*vk_get_queue_family_properties_fn)(VkPhysicalDevice, uint32_t *,
                                                  VkQueueFamilyProperties *);
typedef VkResult (*vk_surface_support_fn)(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32 *);
typedef VkResult (*vk_surface_capabilities_fn)(VkPhysicalDevice, VkSurfaceKHR,
                                               VkSurfaceCapabilitiesKHR *);
typedef VkResult (*vk_surface_formats_fn)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *,
                                          VkSurfaceFormatKHR *);
typedef VkResult (*vk_surface_present_modes_fn)(VkPhysicalDevice, VkSurfaceKHR, uint32_t *,
                                                uint32_t *);
typedef VkResult (*vk_create_device_fn)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *,
                                        VkDevice *);
typedef void (*vk_destroy_device_fn)(VkDevice, const void *);
typedef void (*vk_get_device_queue_fn)(VkDevice, uint32_t, uint32_t, VkQueue *);
typedef void *(*vk_get_device_proc_addr_fn)(VkDevice, const char *);
typedef VkResult (*vk_create_swapchain_fn)(VkDevice, const VkSwapchainCreateInfoKHR *, const void *,
                                           VkSwapchainKHR *);
typedef VkResult (*vk_get_swapchain_images_fn)(VkDevice, VkSwapchainKHR, uint32_t *, uint64_t *);
typedef void (*vk_destroy_swapchain_fn)(VkDevice, VkSwapchainKHR, const void *);
typedef VkResult (*vk_queue_present_fn)(VkQueue, const VkPresentInfoKHR *);
typedef VkResult (*vk_create_semaphore_fn)(VkDevice, const VkSemaphoreCreateInfo *, const void *,
                                           uint64_t *);
typedef void (*vk_destroy_semaphore_fn)(VkDevice, uint64_t, const void *);
typedef VkResult (*vk_acquire_next_image_fn)(VkDevice, VkSwapchainKHR, uint64_t, uint64_t, uint64_t,
                                             uint32_t *);

_Static_assert(sizeof(VkPhysicalDeviceProperties) == 824,
               "unexpected Vulkan VkPhysicalDeviceProperties ABI size");
_Static_assert(sizeof(eom_vk_headless_surface_create_info) == 24,
               "unexpected Vulkan VkHeadlessSurfaceCreateInfoEXT ABI size");
_Static_assert(sizeof(VkMetalSurfaceCreateInfoEXT) == 32,
               "unexpected Vulkan VkMetalSurfaceCreateInfoEXT ABI size");
_Static_assert(sizeof(VkXlibSurfaceCreateInfoKHR) == 40,
               "unexpected Vulkan VkXlibSurfaceCreateInfoKHR ABI size");
_Static_assert(sizeof(VkSurfaceCapabilitiesKHR) == 52,
               "unexpected Vulkan VkSurfaceCapabilitiesKHR ABI size");
_Static_assert(sizeof(VkQueueFamilyProperties) == 24,
               "unexpected Vulkan VkQueueFamilyProperties ABI size");
_Static_assert(sizeof(VkDeviceQueueCreateInfo) == 40,
               "unexpected Vulkan VkDeviceQueueCreateInfo ABI size");
_Static_assert(sizeof(VkDeviceCreateInfo) == 72, "unexpected Vulkan VkDeviceCreateInfo ABI size");
_Static_assert(sizeof(VkSwapchainCreateInfoKHR) == 104,
               "unexpected Vulkan VkSwapchainCreateInfoKHR ABI size");
_Static_assert(sizeof(VkPresentInfoKHR) == 64, "unexpected Vulkan VkPresentInfoKHR ABI size");

static eom_vk_handle handles[EOM_VK_HANDLE_CAPACITY];
static uint64_t next_token = 1;

/* MoltenVK has been observed returning VK_SUCCESS from
 * vkAllocateDescriptorSets without writing the set, while a pool created
 * moments later from identical parameters works. Keep a small per-pool
 * backup so the guest never receives a NULL descriptor set. Backup sets
 * live until process exit: the shim does not route vkFreeDescriptorSets
 * or vkResetDescriptorPool to them. */
#define EOM_VK_MAX_POOL_BACKUPS 16
#define EOM_VK_MAX_BACKUP_POOLS 4
typedef struct {
  uint64_t token;
  uint32_t max_sets;
  uint32_t size_count;
  uint64_t sizes[16];
  uintptr_t pools[EOM_VK_MAX_BACKUP_POOLS];
  uint32_t used[EOM_VK_MAX_BACKUP_POOLS];
  uint32_t pool_count;
} eom_vk_pool_backup;
static eom_vk_pool_backup pool_backups[EOM_VK_MAX_POOL_BACKUPS];
static unsigned pool_backup_count;
typedef struct {
  uint64_t token;
  uint32_t count;
  uint32_t types[8], counts[8];
} eom_vk_layout_record;
static eom_vk_layout_record layout_records[64];
static unsigned layout_record_count;
static eom_vk_layout_record *layout_record_find(uint64_t token) {
  for (unsigned i = 0; i < layout_record_count; ++i)
    if (layout_records[i].token == token)
      return &layout_records[i];
  return NULL;
}

static eom_vk_pool_backup *pool_backup_find(uint64_t token) {
  for (unsigned i = 0; i < pool_backup_count; ++i)
    if (pool_backups[i].token == token)
      return &pool_backups[i];
  return NULL;
}
static pthread_mutex_t dispatch_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t loader_once = PTHREAD_ONCE_INIT;
static void *vulkan_library;
static int direct_moltenvk;
/* Loaded through the ICD entry points (KosmicKrisp and other ICD-only dylibs):
 * loader-level extensions such as VK_KHR_portability_enumeration do not
 * belong in the instance. */
static int vulkan_icd;
/* X11 guest surfaces are backed by an offscreen CAMetalLayer when the host
 * lacks VK_EXT_headless_surface (KosmicKrisp). */
static int x11_surface_uses_metal;
static vk_create_instance_fn host_create_instance;
static vk_destroy_instance_fn host_destroy_instance;
static vk_enumerate_devices_fn host_enumerate_devices;
static vk_get_device_properties_fn host_get_device_properties;
static vk_get_instance_proc_addr_fn host_get_instance_proc_addr;
static vk_create_device_fn host_create_device;
/* Transports enabled on the native device for DRM PRIME imports. */
static int host_has_metal_objects;
static int host_has_external_memory_host;

/* Extrai library_path de um manifesto ICD (JSON minimo, sem escapes). */
const char *eom_vulkan_icd_library(const char *manifest, char *out, size_t cap) {
  if (!manifest || !out || cap < 2)
    return NULL;
  const char *key = strstr(manifest, "\"library_path\"");
  if (!key)
    return NULL;
  const char *colon = strchr(key + 13, ':');
  const char *quote = colon ? strchr(colon, '"') : NULL;
  const char *end = quote ? strchr(quote + 1, '"') : NULL;
  if (!quote || !end || end == quote + 1)
    return NULL;
  size_t n = (size_t)(end - quote - 1);
  if (n >= cap)
    return NULL;
  memcpy(out, quote + 1, n);
  out[n] = 0;
  return out;
}

static void try_icd_manifest(const char *path) {
  if (vulkan_library || !path || !*path)
    return;
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    return;
  char json[8192];
  ssize_t n = read(fd, json, sizeof(json) - 1);
  close(fd);
  if (n <= 0)
    return;
  json[n] = 0;
  char library[1024], resolved[1024];
  if (!eom_vulkan_icd_library(json, library, sizeof(library)))
    return;
  const char *use = library;
  if (library[0] != '/') {
    const char *slash = strrchr(path, '/');
    if (slash) {
      size_t dir = (size_t)(slash - path);
      if (dir + 1 + strlen(library) < sizeof(resolved)) {
        memcpy(resolved, path, dir);
        resolved[dir] = '/';
        strcpy(resolved + dir + 1, library);
        use = resolved;
      }
    }
  }
  vulkan_library = dlopen(use, RTLD_NOW | RTLD_LOCAL);
  if (vulkan_library)
    direct_moltenvk = strstr(use, "MoltenVK") != NULL;
}

static void try_icd_dir(const char *dir) {
  if (vulkan_library || !dir || !*dir)
    return;
  DIR *listing = opendir(dir);
  if (!listing)
    return;
  struct dirent *entry;
  while (!vulkan_library && (entry = readdir(listing))) {
    size_t len = strlen(entry->d_name);
    if (len < 6 || strcmp(entry->d_name + len - 5, ".json"))
      continue;
    char path[1024];
    if (snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name) <
        (int)sizeof(path))
      try_icd_manifest(path);
  }
  closedir(listing);
}

static void load_vulkan(void) {
  int trace = getenv("EOM_VULKAN_TRACE") != NULL;
  const char *override = getenv("ELFONMAC_VULKAN_LIBRARY");
  if (override && *override) {
    vulkan_library = dlopen(override, RTLD_NOW | RTLD_LOCAL);
    if (!vulkan_library) {
      if (trace)
        fprintf(stderr, "[VULKAN] dlopen override failed: %s\n", dlerror());
      return;
    }
    direct_moltenvk = strstr(override, "MoltenVK") != NULL;
    if (trace)
      fprintf(stderr, "[VULKAN] override loaded %s direct=%d\n", override, direct_moltenvk);
  }
  /* Manifestos ICD padrao (Vulkan loader): VK_ICD_FILENAMES/VK_DRIVER_FILES
   * e os diretorios convencionais, antes dos caminhos fixos. */
  if (!vulkan_library) {
    const char *icd_env = getenv("VK_ICD_FILENAMES");
    if (!icd_env || !*icd_env)
      icd_env = getenv("VK_DRIVER_FILES");
    if (icd_env && *icd_env) {
      char list[4096];
      snprintf(list, sizeof(list), "%s", icd_env);
      char *save = NULL;
      for (char *item = strtok_r(list, ":", &save); item && !vulkan_library;
           item = strtok_r(NULL, ":", &save))
        try_icd_manifest(item);
    }
  }
  if (!vulkan_library) {
    static const char *const dirs[] = {
        "/usr/local/share/vulkan/icd.d", "/opt/homebrew/share/vulkan/icd.d",
        "/opt/local/share/vulkan/icd.d", "/etc/vulkan/icd.d",
        "/opt/homebrew/etc/vulkan/icd.d", "/usr/local/etc/vulkan/icd.d",
        "/opt/local/etc/vulkan/icd.d"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]) && !vulkan_library; i++)
      try_icd_dir(dirs[i]);
  }
  if (!vulkan_library) {
    const char *home = getenv("HOME");
    if (home && *home) {
      /* LunarG Vulkan SDK: ~/VulkanSDK/<version>/share/vulkan/icd.d holds the
       * MoltenVK and KosmicKrisp ICD manifests. */
      char sdk[1024];
      if (snprintf(sdk, sizeof(sdk), "%s/VulkanSDK", home) < (int)sizeof(sdk)) {
        DIR *listing = opendir(sdk);
        if (listing) {
          struct dirent *entry;
          while (!vulkan_library && (entry = readdir(listing))) {
            if (entry->d_name[0] == '.')
              continue;
            char dir[1024];
            if (snprintf(dir, sizeof(dir), "%s/%s/share/vulkan/icd.d", sdk,
                         entry->d_name) < (int)sizeof(dir))
              try_icd_dir(dir);
          }
          closedir(listing);
        }
      }
    }
  }
  if (!vulkan_library) {
    const char *home = getenv("HOME");
    if (home && *home) {
      char dir[1024];
      if (snprintf(dir, sizeof(dir), "%s/.local/share/vulkan/icd.d", home) <
          (int)sizeof(dir))
        try_icd_dir(dir);
    }
  }
  static const char *const candidates[] = {
      "/opt/homebrew/lib/libvulkan.1.dylib",
      "/opt/homebrew/lib/libvulkan.dylib",
      "/opt/local/lib/libvulkan.1.dylib",
      "/opt/local/lib/libvulkan.dylib",
      "/usr/local/lib/libvulkan.1.dylib",
      "/usr/local/lib/libvulkan.dylib",
      "libvulkan.1.dylib",
      "libMoltenVK.dylib",
  };
  if (!vulkan_library)
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
      vulkan_library = dlopen(candidates[i], RTLD_NOW | RTLD_LOCAL);
      if (vulkan_library)
        break;
    }
  if (!vulkan_library)
    return;
  host_create_instance = (vk_create_instance_fn)dlsym(vulkan_library, "vkCreateInstance");
  host_destroy_instance = (vk_destroy_instance_fn)dlsym(vulkan_library, "vkDestroyInstance");
  host_enumerate_devices =
      (vk_enumerate_devices_fn)dlsym(vulkan_library, "vkEnumeratePhysicalDevices");
  host_get_device_properties =
      (vk_get_device_properties_fn)dlsym(vulkan_library, "vkGetPhysicalDeviceProperties");
  host_get_instance_proc_addr =
      (vk_get_instance_proc_addr_fn)dlsym(vulkan_library, "vkGetInstanceProcAddr");
  host_create_device = (vk_create_device_fn)dlsym(vulkan_library, "vkCreateDevice");
  if (!host_create_instance) {
    /* ICD padrao: a biblioteca so exporta vk_icdGetInstanceProcAddr. O
     * loader negocia a versao da interface antes de pedir os entry points;
     * ICDs como o KosmicKrisp recusam a chamada sem essa negociacao. */
    typedef int32_t (*icd_negotiate_fn)(uint32_t *);
    icd_negotiate_fn negotiate =
        (icd_negotiate_fn)dlsym(vulkan_library, "vk_icdNegotiateLoaderICDInterfaceVersion");
    if (negotiate) {
      uint32_t version = 5;
      negotiate(&version);
      if (trace)
        fprintf(stderr, "[VULKAN] ICD interface version %u\n", version);
    }
    if (trace)
      fprintf(stderr, "[VULKAN] using ICD entry points\n");
    typedef void *(*icd_proc_fn)(void *, const char *);
    icd_proc_fn icd_get =
        (icd_proc_fn)dlsym(vulkan_library, "vk_icdGetInstanceProcAddr");
    if (icd_get) {
      vulkan_icd = 1;
      host_create_instance = (vk_create_instance_fn)icd_get(NULL, "vkCreateInstance");
      host_destroy_instance = (vk_destroy_instance_fn)icd_get(NULL, "vkDestroyInstance");
      host_enumerate_devices =
          (vk_enumerate_devices_fn)icd_get(NULL, "vkEnumeratePhysicalDevices");
      host_get_device_properties =
          (vk_get_device_properties_fn)icd_get(NULL, "vkGetPhysicalDeviceProperties");
      host_get_instance_proc_addr =
          (vk_get_instance_proc_addr_fn)icd_get(NULL, "vkGetInstanceProcAddr");
      host_create_device = (vk_create_device_fn)icd_get(NULL, "vkCreateDevice");
    }
  }
  if (!host_create_instance || !host_get_instance_proc_addr ||
      (!vulkan_icd && (!host_destroy_instance || !host_enumerate_devices ||
                       !host_get_device_properties || !host_create_device))) {
    if (trace)
      fprintf(stderr, "[VULKAN] ICD incomplete create=%d destroy=%d enum=%d props=%d proc=%d dev=%d\n",
              !!host_create_instance, !!host_destroy_instance, !!host_enumerate_devices,
              !!host_get_device_properties, !!host_get_instance_proc_addr,
              !!host_create_device);
    dlclose(vulkan_library);
    vulkan_library = NULL;
  }
}

static uintptr_t handle_lookup(uint64_t token, unsigned type) {
  if (((uintptr_t)token & EOM_VK_TOKEN_MASK) != EOM_VK_TOKEN_TAG)
    return 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == (uintptr_t)token && handles[i].type == type)
      return handles[i].native;
  return 0;
}

static uintptr_t handle_lookup_child(uint64_t token, unsigned type, uintptr_t parent) {
  if (((uintptr_t)token & EOM_VK_TOKEN_MASK) != EOM_VK_TOKEN_TAG)
    return 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == (uintptr_t)token && handles[i].type == type &&
        handles[i].parent == parent)
      return handles[i].native;
  return 0;
}

static uintptr_t handle_parent(uint64_t token, unsigned type) {
  if (((uintptr_t)token & EOM_VK_TOKEN_MASK) != EOM_VK_TOKEN_TAG)
    return 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == (uintptr_t)token && handles[i].type == type)
      return handles[i].parent;
  return 0;
}

static uintptr_t handle_insert(uintptr_t native, unsigned type, uintptr_t parent) {
  if (!native || next_token >= (UINT64_C(1) << 40))
    return 0;
  size_t slot = EOM_VK_HANDLE_CAPACITY;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].native == native && handles[i].type == type && handles[i].parent == parent)
      return handles[i].token;
    else if (!handles[i].token && slot == EOM_VK_HANDLE_CAPACITY)
      slot = i;
  if (slot == EOM_VK_HANDLE_CAPACITY) {
    if (getenv("EOM_VULKAN_TRACE")) {
      unsigned counts[24] = {0};
      unsigned total = 0;
      for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
        if (handles[i].token) {
          total++;
          if (handles[i].type < 24)
            counts[handles[i].type]++;
        }
      fprintf(stderr, "[VULKAN] handle table full total=%u", total);
      for (unsigned t = 0; t < 24; ++t)
        if (counts[t])
          fprintf(stderr, " t%u=%u", t, counts[t]);
      fprintf(stderr, "\n");
    }
    return 0;
  }
  uintptr_t token = (uintptr_t)(EOM_VK_TOKEN_TAG | (next_token++ << 8) | type);
  handles[slot] = (eom_vk_handle){.token = token, .native = native, .parent = parent, .type = type};
  return token;
}

static void handle_set_x11_window(uintptr_t token, uint64_t window) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token) {
      handles[i].x11_window = window;
      return;
    }
}

static void handle_set_extent(uintptr_t token, uint32_t width, uint32_t height) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token) {
      handles[i].width = width;
      handles[i].height = height;
      return;
    }
}

static void handle_set_format(uintptr_t token, uint32_t format) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token) {
      handles[i].format = format;
      return;
    }
}

static uint32_t handle_format(uintptr_t token) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == EOM_VK_HANDLE_SWAPCHAIN)
      return handles[i].format;
  return 0;
}

static int handle_x11_extent(uintptr_t token, uint64_t *window, uint32_t *width, uint32_t *height) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == EOM_VK_HANDLE_SWAPCHAIN &&
        handles[i].x11_window && handles[i].width && handles[i].height) {
      *window = handles[i].x11_window;
      *width = handles[i].width;
      *height = handles[i].height;
      return 1;
    }
  return 0;
}

/* Extent of any swapchain, with or without an X11 window (Wayland surfaces
 * only need the size for the guest readback). */
static int handle_swapchain_extent(uintptr_t token, uint64_t *window, uint32_t *width,
                                   uint32_t *height) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == EOM_VK_HANDLE_SWAPCHAIN &&
        handles[i].width && handles[i].height) {
      if (window)
        *window = handles[i].x11_window;
      *width = handles[i].width;
      *height = handles[i].height;
      return 1;
    }
  return 0;
}

static uint64_t handle_x11_window(uintptr_t token) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == EOM_VK_HANDLE_SURFACE)
      return handles[i].x11_window;
  return 0;
}

static void handle_set_auxiliary(uintptr_t token, unsigned type, uintptr_t auxiliary) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == type) {
      handles[i].auxiliary = auxiliary;
      return;
    }
}

static uintptr_t handle_auxiliary(uintptr_t token, unsigned type) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == type)
      return handles[i].auxiliary;
  return 0;
}

static void handle_set_metadata(uintptr_t token, unsigned type, uint64_t metadata) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == type) {
      handles[i].metadata = metadata;
      return;
    }
}

static uint64_t handle_metadata(uintptr_t token, unsigned type) {
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].token == token && handles[i].type == type)
      return handles[i].metadata;
  return 0;
}

/* ---- DRM PRIME import bookkeeping ------------------------------------
 * The guest only ever holds opaque VkDeviceMemory/VkImage tokens. This table
 * keeps the retained CVPixelBuffer (native frames) alive until the guest
 * destroys the memory object. */
typedef struct {
  uint64_t device_token;
  uint64_t memory_token;
  uint64_t image_token;
  uint64_t frame;     /* retained CVPixelBufferRef, opaque */
  uint64_t token;     /* opaque host token from the descriptor */
  uint64_t iosurface; /* borrowed IOSurface of the retained frame */
  uint64_t plane_surface; /* owned single-plane IOSurface for NV12 imports */
  uint64_t allocation_size;
  uint32_t memory_type_index;
  uint32_t flags, fourcc, width, height;
  /* CPU-payload descriptors (no native frame): the payload is copied out of
   * the fd at allocation time because the fd may be closed before bind. */
  void *cpu_payload;
  uint64_t cpu_size;
  uint32_t plane_pitch[2];
  uint64_t plane_offset[2];
  /* Import fd as handed to vkAllocateMemory. libplacebo documents fd
   * ownership as transferred to the driver at that point, so the bridge
   * closes it when the VkDeviceMemory dies (see import_release). The dev/ino
   * pair guards against closing a recycled descriptor number. */
  int import_fd;
  uint64_t import_dev, import_ino;
  /* Token minted when this memory is exported back to the guest. It is a
   * fresh registry entry (not the imported one) so its validity is tied to
   * this VkDeviceMemory: import_release unregisters it. */
  uint64_t export_token;
} eom_vk_import_record;
static eom_vk_import_record import_records[EOM_VK_MAX_IMPORTS];

typedef struct {
  uint64_t device_token;
  uint64_t token;
  eom_vk_image_info info;
  int external;
  /* DRM PRIME import (VK_EXT_image_drm_format_modifier): the guest image is
   * created with DRM tiling and bound to an eom descriptor; the native image
   * is replaced at bind time with a single-plane IOSurface view. */
  int drm_import;
  uint32_t drm_plane;
  uint64_t drm_offset;
  uint64_t drm_row_pitch;
  uint64_t plane_surface; /* owned single-plane IOSurface, released with the image */
  /* Host-pointer import (ICDs without VK_EXT_metal_objects): the native image
   * is bound to an internal VkDeviceMemory aliasing the CVPixelBuffer plane. */
  uint64_t aux_memory;
  uint64_t aux_frame;
  uint64_t memory_token;
  int aux_locked;
  /* Virtual multi-planar NV12 image: the guest token names one image, but the
   * host has no NV12 IOSurface import, so it is backed by two single-plane
   * host images (plane 0 R8 = Y, plane 1 R8G8 = interleaved UV). Views,
   * barriers, clears and buffer copies are translated per plane. */
  int virtual_nv12;
  eom_vk_image_info plane_info[2];
  uint64_t plane_native[2];
  uint64_t plane_size[2];
  uint64_t plane_offset[2];
  uint64_t plane_surfaces[2]; /* owned single-plane IOSurfaces */
  uint64_t plane_aux_memory[2];
  uint64_t plane_aux_frame[2];
  int plane_aux_locked[2];
  /* Layout of the imported descriptor, kept for the DRM create path. */
  uint64_t layout_offset[2];
  uint64_t layout_pitch[2];
} eom_vk_image_state;
static eom_vk_image_state image_states[EOM_VK_MAX_IMAGE_STATES];

static eom_vk_import_record *import_find(uint64_t memory_token) {
  if (!memory_token)
    return NULL;
  for (size_t i = 0; i < EOM_VK_MAX_IMPORTS; ++i)
    if (import_records[i].memory_token == memory_token)
      return &import_records[i];
  return NULL;
}

static eom_vk_import_record *import_alloc(uint64_t device_token, uint64_t memory_token) {
  for (size_t i = 0; i < EOM_VK_MAX_IMPORTS; ++i)
    if (!import_records[i].memory_token) {
      import_records[i] = (eom_vk_import_record){
          .device_token = device_token, .memory_token = memory_token, .import_fd = -1};
      return &import_records[i];
    }
  return NULL;
}

static void import_release(uint64_t memory_token) {
  eom_vk_import_record *record = import_find(memory_token);
  if (!record)
    return;
  /* Images bound to this memory may outlive it (the import test frees the
   * memory before destroying the image). Drop their hold on the frame now:
   * the memory contract releases the token at vkFreeMemory. */
  for (size_t i = 0; i < EOM_VK_MAX_IMAGE_STATES; ++i) {
    if (!image_states[i].token || image_states[i].memory_token != memory_token)
      continue;
    for (unsigned p = 0; p < 2; ++p) {
      uint64_t *frame = image_states[i].virtual_nv12 ? &image_states[i].plane_aux_frame[p]
                                                    : &image_states[i].aux_frame;
      int *locked = image_states[i].virtual_nv12 ? &image_states[i].plane_aux_locked[p]
                                                 : &image_states[i].aux_locked;
      if (!*frame)
        continue;
      if (*locked)
        eom_gpu_nv12_plane_unlock((void *)(uintptr_t)*frame);
      eom_video_token_release((void *)(uintptr_t)*frame);
      *frame = 0;
      *locked = 0;
    }
  }
  if (record->plane_surface)
    eom_gpu_surface_release((void *)(uintptr_t)record->plane_surface);
  if (record->frame)
    eom_video_token_release((void *)(uintptr_t)record->frame);
  free(record->cpu_payload);
  if (record->import_fd >= 0) {
    /* Close the consumed import fd unless another live import still owns the
     * same descriptor number or the number now names a different file. */
    struct stat st;
    int shared = 0;
    for (size_t i = 0; i < EOM_VK_MAX_IMPORTS; ++i)
      if (&import_records[i] != record && import_records[i].memory_token &&
          import_records[i].import_fd == record->import_fd)
        shared = 1;
    if (!shared && !fstat(record->import_fd, &st) && st.st_dev == record->import_dev &&
        st.st_ino == record->import_ino) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr, "[VULKAN] reclaim import fd %d\n", record->import_fd);
      close(record->import_fd);
    }
  }
  if (record->export_token)
    eom_video_token_unregister(record->export_token);
  *record = (eom_vk_import_record){0};
  record->import_fd = -1;
}

static void imports_clear_device(uint64_t device_token) {
  for (size_t i = 0; i < EOM_VK_MAX_IMPORTS; ++i)
    if (import_records[i].memory_token && import_records[i].device_token == device_token)
      import_release(import_records[i].memory_token);
}

static eom_vk_image_state *image_state_find(uint64_t token) {
  if (!token)
    return NULL;
  for (size_t i = 0; i < EOM_VK_MAX_IMAGE_STATES; ++i)
    if (image_states[i].token == token)
      return &image_states[i];
  return NULL;
}

static eom_vk_image_state *image_state_alloc(uint64_t device_token, uint64_t token) {
  for (size_t i = 0; i < EOM_VK_MAX_IMAGE_STATES; ++i)
    if (!image_states[i].token) {
      image_states[i] = (eom_vk_image_state){.device_token = device_token, .token = token};
      return &image_states[i];
    }
  return NULL;
}

static void image_state_remove(uint64_t token) {
  eom_vk_image_state *state = image_state_find(token);
  if (state)
    *state = (eom_vk_image_state){0};
}

static void image_states_clear_device(uint64_t device_token) {
  for (size_t i = 0; i < EOM_VK_MAX_IMAGE_STATES; ++i)
    if (image_states[i].token && image_states[i].device_token == device_token)
      image_states[i] = (eom_vk_image_state){0};
}

/* Reads an eom_drm_descriptor from a guest-visible fd. The descriptor must
 * have been produced by this process: objects[] are local tokens. */
static int read_drm_descriptor(int fd, struct eom_drm_descriptor *out) {
  if (fd < 0 || !out)
    return -1;
  struct stat st;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode))
    return -1;
  struct eom_drm_descriptor d;
  if (pread(fd, &d, sizeof(d), 0) != (ssize_t)sizeof(d) || !eom_drm_descriptor_valid(&d))
    return -1;
  if (d.kind != EOM_DRM_KIND_SURFACE || d.pid != (uint32_t)getpid())
    return -1;
  if (!d.num_objects || !d.num_planes || d.width == 0 || d.height == 0 ||
      d.width > 16384 || d.height > 16384)
    return -1;
  for (unsigned p = 0; p < d.num_planes; p++)
    if (d.planes[p].object >= d.num_objects || !d.planes[p].pitch)
      return -1;
  /* The fd must actually carry every plane it describes (CPU payload) or a
   * resolvable token (native frame). */
  if (d.flags & EOM_DRM_FLAG_CPU_PIXELS) {
    uint64_t available = (uint64_t)st.st_size - sizeof(d);
    for (unsigned p = 0; p < d.num_planes; p++)
      if (d.planes[p].offset > available ||
          d.planes[p].size > available - d.planes[p].offset)
        return -1;
  } else if (!d.objects[0]) {
    return -1;
  }
  *out = d;
  return 0;
}


static int guest_string(uintptr_t address) {
  size_t length = 0;
  return !address || eom_opencl_guest_string(address, EOM_VK_MAX_NAME, &length);
}

/* Validate every struct of a guest pNext chain by its sType/pNext header. */
static int guest_struct_chain_ok(uintptr_t head) {
  for (int depth = 0; head && depth < 64; depth++) {
    if (!eom_opencl_guest_range(head, 16, 0))
      return 0;
    uint64_t next = 0;
    memcpy(&next, (const void *)(head + 8), sizeof(next));
    head = (uintptr_t)next;
  }
  return head == 0;
}

/* pNext value of a guest structure (not the address of its pNext field). */
static uintptr_t struct_pnext(uintptr_t address) {
  uintptr_t next = 0;
  if (address && eom_opencl_guest_range(address, 16, 0))
    memcpy(&next, (const void *)(address + 8), sizeof(next));
  return next;
}

/* Finds one structure in a bounded guest pNext chain. The returned address
 * is only valid after checking it with eom_opencl_guest_range for its full
 * size (the caller does that before reading). */
static uintptr_t chain_find(uintptr_t head, uint32_t type) {
  for (int depth = 0; head && depth < 64; depth++) {
    if (!eom_opencl_guest_range(head, 16, 0))
      return 0;
    uint64_t header[2];
    memcpy(header, (const void *)head, sizeof(header));
    if ((uint32_t)header[0] == type)
      return head;
    head = (uintptr_t)header[1];
  }
  return 0;
}

/* NV12 plane index for the single-plane formats libplacebo wraps a DRM
 * layer as. Any other format is not importable. */
static int drm_plane_format(uint32_t format) {
  switch (format) {
  case EOM_VK_FORMAT_R8_UNORM:
    return 0;
  case EOM_VK_FORMAT_R8G8_UNORM:
    return 1;
  default:
    return -1;
  }
}

/* VK_FORMAT_G8_B8R8_2PLANE_420_UNORM: one multi-planar NV12 image. */
static int nv12_format(uint32_t format) {
  return format == EOM_VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
}

/* Formats the DRM PRIME descriptor contract can expose: the R8/R8G8 plane
 * views and the virtual multi-planar NV12 image. */
static int drm_import_format(uint32_t format) {
  return drm_plane_format(format) >= 0 || nv12_format(format);
}

/* Plane extent of a 2-plane 4:2:0 image (chroma rounded up). */
static void nv12_plane_extent(uint32_t width, uint32_t height, unsigned plane,
                             uint32_t *plane_width, uint32_t *plane_height) {
  *plane_width = plane ? (width + 1) / 2 : width;
  *plane_height = plane ? (height + 1) / 2 : height;
}

/* Halve the offsets and extent of a serialized VkImageCopy for the UV plane.
 * VkImageCopy is 68 bytes: srcOffset x/y at 16/20, dstOffset x/y at 44/48,
 * extent width/height at 56/60. */
static void nv12_halve_region(uint8_t *region) {
  int32_t v;
  for (size_t off = 16; off <= 48; off += 4) {
    memcpy(&v, region + off, 4);
    v /= 2;
    memcpy(region + off, &v, 4);
  }
  uint32_t u;
  memcpy(&u, region + 56, 4);
  u = (u + 1) / 2;
  memcpy(region + 56, &u, 4);
  memcpy(&u, region + 60, 4);
  u = (u + 1) / 2;
  memcpy(region + 60, &u, 4);
}

/* Selects the host plane for a guest aspect mask / image format. Returns the
 * plane index, -1 for a COLOR operation that applies to both planes, and -2
 * when the combination cannot be represented by the two single-plane host
 * images. */
static int nv12_plane_for(uint32_t aspect, uint32_t format) {
  if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_0)
    return 0;
  if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_1)
    return 1;
  if (!(aspect & EOM_VK_IMAGE_ASPECT_COLOR))
    return -2;
  if (format == EOM_VK_FORMAT_R8_UNORM)
    return 0;
  if (format == EOM_VK_FORMAT_R8G8_UNORM)
    return 1;
  if (format == EOM_VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
    return -1;
  return -2;
}

static int copy_image_format_list(const void *source, eom_vk_image_format_list *list,
                                  uint32_t formats[32]) {
  /* pNext chain entries are shorter than the format list in general: read the
   * sType first and only copy the full struct when it is the list we model. */
  uint32_t s_type;
  if (!eom_opencl_guest_range((uintptr_t)source, sizeof(s_type), 0))
    return 0;
  memcpy(&s_type, source, sizeof(s_type));
  if (s_type != EOM_VK_IMAGE_FORMAT_LIST_S_TYPE)
    return 0;
  if (!eom_opencl_guest_range((uintptr_t)source, sizeof(*list), 0))
    return 0;
  memcpy(list, source, sizeof(*list));
  if (list->p_next || list->view_format_count > 32 ||
      !eom_opencl_guest_range((uintptr_t)list->view_formats,
                              list->view_format_count * sizeof(*formats), 0))
    return 0;
  if (list->view_format_count)
    memcpy(formats, list->view_formats, list->view_format_count * sizeof(*formats));
  list->view_formats = list->view_format_count ? formats : NULL;
  return 1;
}

/* Extensions the bridge must never advertise: the guest shim exposes neither
 * vkGetSwapchainStatusKHR nor vkWaitForPresentKHR, the presentation engine
 * cannot keep an image shared, and present timing is not tracked. They stay
 * filtered even when EOM_VULKAN_EXTRA_EXTENSIONS names them. */
static int extension_unimplemented(const char *name) {
  return !strcmp(name, "VK_KHR_shared_presentable_image") ||
         !strcmp(name, "VK_KHR_present_wait") || !strcmp(name, "VK_KHR_present_id") ||
         !strcmp(name, "VK_KHR_present_wait2") || !strcmp(name, "VK_KHR_present_id2");
}

/* Header shared by the VkPresentInfoKHR pNext hints the bridge recognizes.
 * Each models a swapchainCount followed by an array of that many items. */
typedef struct {
  uint32_t s_type;
  const void *p_next;
  uint32_t swapchain_count;
  const void *items;
} eom_vk_present_hint;

static size_t present_hint_item_size(uint32_t s_type) {
  switch (s_type) {
  case EOM_VK_PRESENT_TIMES_INFO_GOOGLE_S_TYPE:
    return 16; /* VkPresentTimeGOOGLE: presentID + desiredPresentTime */
  case EOM_VK_PRESENT_ID_KHR_S_TYPE:
    return 8; /* uint64_t present id */
  case EOM_VK_SWAPCHAIN_PRESENT_MODE_INFO_EXT_S_TYPE:
    return 4; /* VkPresentModeKHR */
  case EOM_VK_SWAPCHAIN_PRESENT_FENCE_INFO_EXT_S_TYPE:
    return 8; /* VkFence */
  default:
    return 0;
  }
}

/* Present pNext chains carry optional hints. Walk the chain bounded and
 * validate every nested array before dropping it: an unreadable chain is
 * rejected, while a well-formed hint whose extension is not advertised is
 * ignored (it is never forwarded to the host driver, which did not enable
 * the extension either). */
static int present_pnext_validate(const void *chain, uint32_t swapchain_count) {
  const void *node = chain;
  for (int depth = 0; node && depth < 64; ++depth) {
    /* Only the sType/pNext header is common to every struct. */
    struct {
      uint32_t s_type;
      uint32_t pad;
      const void *p_next;
    } header;
    if (!eom_opencl_guest_range((uintptr_t)node, sizeof(header), 0))
      return 0;
    memcpy(&header, node, sizeof(header));
    size_t item_size = present_hint_item_size(header.s_type);
    if (item_size) {
      eom_vk_present_hint hint;
      if (!eom_opencl_guest_range((uintptr_t)node, sizeof(hint), 0))
        return 0;
      memcpy(&hint, node, sizeof(hint));
      if (hint.swapchain_count > 64 ||
          (hint.swapchain_count &&
           (!hint.items || !eom_opencl_guest_range((uintptr_t)hint.items,
                                                   (uint64_t)hint.swapchain_count * item_size,
                                                   0))))
        return 0;
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr,
                "[VK-PRES] hint type=%u swapchains=%u present=%u (not advertised, ignored)\n",
                hint.s_type, hint.swapchain_count, swapchain_count);
    }
    node = header.p_next;
  }
  return node == NULL;
}

static uintptr_t handle_image(uintptr_t swapchain_token, uint32_t index) {
  uint32_t found = 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].type == EOM_VK_HANDLE_IMAGE && handles[i].parent == swapchain_token) {
      if (found++ == index)
        return handles[i].native;
    }
  return 0;
}

/* Current layout of a swapchain image, tracked across bridge operations.
 * Swapchain images start owned by the presentation engine (PRESENT_SRC). */
static uint32_t handle_image_layout(uintptr_t swapchain_token, uint32_t index, int set,
                                    uint32_t layout) {
  uint32_t found = 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].type == EOM_VK_HANDLE_IMAGE && handles[i].parent == swapchain_token) {
      if (found++ == index) {
        if (set)
          handles[i].auxiliary = layout;
        return (uint32_t)handles[i].auxiliary;
      }
    }
  return 0;
}

static VkResult test_clear_readback_xlib(uintptr_t device_token, uintptr_t queue_token,
                                         uintptr_t swapchain_token, uint32_t image_index,
                                         uintptr_t acquire_semaphore_token,
                                         uintptr_t present_semaphore_token) {
  uintptr_t device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t queue = handle_lookup_child(queue_token, EOM_VK_HANDLE_QUEUE, device_token);
  uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
  uintptr_t swapchain = handle_lookup_child(swapchain_token, EOM_VK_HANDLE_SWAPCHAIN, device_token);
  uintptr_t acquire_semaphore =
      handle_lookup_child(acquire_semaphore_token, EOM_VK_HANDLE_SEMAPHORE, device_token);
  uintptr_t present_semaphore =
      handle_lookup_child(present_semaphore_token, EOM_VK_HANDLE_SEMAPHORE, device_token);
  uint64_t x11_window = 0;
  uint32_t width = 0, height = 0;
  uintptr_t image = handle_image(swapchain_token, image_index);
  int have_extent = handle_x11_extent(swapchain_token, &x11_window, &width, &height);
  if (!device || !queue || !instance || !swapchain || !acquire_semaphore || !present_semaphore ||
      !image || !have_extent || !width || !height || width > 4096 || height > 4096) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,
              "[VULKAN-READBACK] invalid handles dev=%d queue=%d instance=%d swap=%d acquire=%d "
              "signal=%d image=%d extent=%d %ux%u win=%#llx idx=%u\n",
              !!device, !!queue, !!instance, !!swapchain, !!acquire_semaphore, !!present_semaphore,
              !!image, have_extent, width, height, (unsigned long long)x11_window, image_index);
    return VK_ERROR_INITIALIZATION_FAILED;
  }

  uintptr_t physical = 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].type == EOM_VK_HANDLE_PHYSICAL_DEVICE && handles[i].parent == instance_token) {
      physical = handles[i].native;
      break;
    }
  if (!physical)
    return VK_ERROR_INITIALIZATION_FAILED;

  vk_get_device_proc_addr_fn get_proc =
      (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
  if (!get_proc)
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#define EOM_GET_DEVICE_PROC(type, name) ((type)get_proc((VkDevice)device, (name)))
  eom_vk_create_command_pool_fn create_pool =
      EOM_GET_DEVICE_PROC(eom_vk_create_command_pool_fn, "vkCreateCommandPool");
  eom_vk_destroy_command_pool_fn destroy_pool =
      EOM_GET_DEVICE_PROC(eom_vk_destroy_command_pool_fn, "vkDestroyCommandPool");
  eom_vk_allocate_command_buffers_fn allocate_commands =
      EOM_GET_DEVICE_PROC(eom_vk_allocate_command_buffers_fn, "vkAllocateCommandBuffers");
  eom_vk_free_command_buffers_fn free_commands =
      EOM_GET_DEVICE_PROC(eom_vk_free_command_buffers_fn, "vkFreeCommandBuffers");
  eom_vk_begin_command_buffer_fn begin_command =
      EOM_GET_DEVICE_PROC(eom_vk_begin_command_buffer_fn, "vkBeginCommandBuffer");
  eom_vk_end_command_buffer_fn end_command =
      EOM_GET_DEVICE_PROC(eom_vk_end_command_buffer_fn, "vkEndCommandBuffer");
  eom_vk_cmd_pipeline_barrier_fn pipeline_barrier =
      EOM_GET_DEVICE_PROC(eom_vk_cmd_pipeline_barrier_fn, "vkCmdPipelineBarrier");
  eom_vk_cmd_clear_color_image_fn clear_image =
      EOM_GET_DEVICE_PROC(eom_vk_cmd_clear_color_image_fn, "vkCmdClearColorImage");
  eom_vk_create_buffer_fn create_buffer =
      EOM_GET_DEVICE_PROC(eom_vk_create_buffer_fn, "vkCreateBuffer");
  eom_vk_destroy_buffer_fn destroy_buffer =
      EOM_GET_DEVICE_PROC(eom_vk_destroy_buffer_fn, "vkDestroyBuffer");
  eom_vk_get_buffer_memory_requirements_fn get_requirements = EOM_GET_DEVICE_PROC(
      eom_vk_get_buffer_memory_requirements_fn, "vkGetBufferMemoryRequirements");
  eom_vk_allocate_memory_fn allocate_memory =
      EOM_GET_DEVICE_PROC(eom_vk_allocate_memory_fn, "vkAllocateMemory");
  eom_vk_free_memory_fn free_memory = EOM_GET_DEVICE_PROC(eom_vk_free_memory_fn, "vkFreeMemory");
  eom_vk_bind_buffer_memory_fn bind_memory =
      EOM_GET_DEVICE_PROC(eom_vk_bind_buffer_memory_fn, "vkBindBufferMemory");
  eom_vk_map_memory_fn map_memory = EOM_GET_DEVICE_PROC(eom_vk_map_memory_fn, "vkMapMemory");
  eom_vk_unmap_memory_fn unmap_memory =
      EOM_GET_DEVICE_PROC(eom_vk_unmap_memory_fn, "vkUnmapMemory");
  eom_vk_cmd_copy_image_to_buffer_fn copy_image =
      EOM_GET_DEVICE_PROC(eom_vk_cmd_copy_image_to_buffer_fn, "vkCmdCopyImageToBuffer");
  eom_vk_queue_submit_fn queue_submit =
      EOM_GET_DEVICE_PROC(eom_vk_queue_submit_fn, "vkQueueSubmit");
  eom_vk_queue_wait_idle_fn queue_wait_idle =
      EOM_GET_DEVICE_PROC(eom_vk_queue_wait_idle_fn, "vkQueueWaitIdle");
  eom_vk_get_physical_device_memory_properties_fn get_memory_properties =
      (eom_vk_get_physical_device_memory_properties_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceMemoryProperties");
  if (!create_pool || !destroy_pool || !allocate_commands || !free_commands || !begin_command ||
      !end_command || !pipeline_barrier || !clear_image || !create_buffer || !destroy_buffer ||
      !get_requirements || !allocate_memory || !free_memory || !bind_memory || !map_memory ||
      !unmap_memory || !copy_image || !queue_submit || !queue_wait_idle || !get_memory_properties) {
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  }

  VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  unsigned stage = 0;
  uintptr_t command_pool = 0, command_buffer = 0;
  uint64_t readback_buffer = 0, readback_memory = 0;
  void *mapped = NULL;
  const uint32_t queue_family = (uint32_t)handle_auxiliary(queue_token, EOM_VK_HANDLE_QUEUE);
  eom_vk_command_pool_info pool_info = {
      .s_type = 39, .flags = 2, .queue_family_index = queue_family};
  stage = 1;
  if (create_pool(device, &pool_info, NULL, &command_pool) != VK_SUCCESS)
    goto cleanup;
  eom_vk_command_buffer_allocate_info command_info = {
      .s_type = 40, .command_pool = command_pool, .level = 0, .command_buffer_count = 1};
  stage = 2;
  if (allocate_commands(device, &command_info, &command_buffer) != VK_SUCCESS)
    goto cleanup;

  const uint64_t buffer_size = (uint64_t)width * height * 4;
  eom_vk_buffer_create_info buffer_info = {
      .s_type = 12, .size = buffer_size, .usage = 2, .sharing_mode = VK_SHARING_MODE_EXCLUSIVE};
  stage = 3;
  if (create_buffer(device, &buffer_info, NULL, &readback_buffer) != VK_SUCCESS)
    goto cleanup;
  stage = 4;
  eom_vk_memory_requirements requirements = {0};
  get_requirements(device, readback_buffer, &requirements);
  eom_vk_memory_properties memory_properties = {0};
  get_memory_properties((uintptr_t)physical, &memory_properties);
  uint32_t memory_type = UINT32_MAX;
  for (uint32_t i = 0; i < memory_properties.memory_type_count && i < 32; ++i)
    if ((requirements.memory_type_bits & (1u << i)) &&
        (memory_properties.memory_types[i].property_flags & 0x6) == 0x6) {
      memory_type = i;
      break;
    }
  if (memory_type == UINT32_MAX)
    goto cleanup;
  eom_vk_memory_allocate_info memory_info = {
      .s_type = 5, .allocation_size = requirements.size, .memory_type_index = memory_type};
  stage = 5;
  if (allocate_memory(device, &memory_info, NULL, &readback_memory) != VK_SUCCESS)
    goto cleanup;
  stage = 6;
  if (bind_memory(device, readback_buffer, readback_memory, 0) != VK_SUCCESS)
    goto cleanup;
  stage = 7;
  if (map_memory(device, readback_memory, 0, buffer_size, 0, &mapped) != VK_SUCCESS || !mapped)
    goto cleanup;

  eom_vk_command_buffer_begin_info begin_info = {.s_type = 42, .flags = 1};
  stage = 8;
  if (begin_command(command_buffer, &begin_info) != VK_SUCCESS)
    goto cleanup;
  const eom_vk_image_subresource_range range = {
      .aspect_mask = 1, .level_count = 1, .layer_count = 1};
  uint32_t old_layout = handle_image_layout(swapchain_token, image_index, 0, 0);
  eom_vk_image_memory_barrier to_dst = {.s_type = 45,
                                        .dst_access_mask = 0x1000,
                                        .old_layout = old_layout ? old_layout : 1000001002,
                                        .new_layout = 7,
                                        .src_queue_family_index = UINT32_MAX,
                                        .dst_queue_family_index = UINT32_MAX,
                                        .image = image,
                                        .subresource_range = range};
  pipeline_barrier(command_buffer, 1, 0x1000, 0, 0, NULL, 0, NULL, 1, &to_dst);
  eom_vk_clear_color_value color = {
      .float32 = {EOM_VK_TEST_CLEAR_R, EOM_VK_TEST_CLEAR_G, EOM_VK_TEST_CLEAR_B, 1.0f}};
  clear_image(command_buffer, image, 7, &color, 1, &range);
  eom_vk_image_memory_barrier to_src = to_dst;
  to_src.src_access_mask = 0x1000;
  to_src.dst_access_mask = 0x800;
  to_src.old_layout = 7;
  to_src.new_layout = 6;
  pipeline_barrier(command_buffer, 0x1000, 0x1000, 0, 0, NULL, 0, NULL, 1, &to_src);
  eom_vk_buffer_image_copy copy = {
      .aspect_mask = 1, .layer_count = 1, .image_extent = {width, height, 1}};
  copy_image(command_buffer, image, 6, readback_buffer, 1, &copy);
  eom_vk_image_memory_barrier to_present = to_src;
  to_present.src_access_mask = 0x800;
  to_present.dst_access_mask = 0;
  to_present.old_layout = 6;
  to_present.new_layout = 1000001002;
  pipeline_barrier(command_buffer, 0x1000, 0x2000, 0, 0, NULL, 0, NULL, 1, &to_present);
  stage = 9;
  if (end_command(command_buffer) != VK_SUCCESS)
    goto cleanup;
  const uint64_t wait_semaphores[] = {acquire_semaphore};
  const uint32_t wait_stages[] = {0x1000};
  const uintptr_t command_buffers[] = {command_buffer};
  const uint64_t signal_semaphores[] = {present_semaphore};
  const eom_vk_submit_info submit = {.s_type = 4,
                                     .wait_semaphore_count = 1,
                                     .wait_semaphores = wait_semaphores,
                                     .wait_dst_stage_masks = wait_stages,
                                     .command_buffer_count = 1,
                                     .command_buffers = command_buffers,
                                     .signal_semaphore_count = 1,
                                     .signal_semaphores = signal_semaphores};
  stage = 10;
  if (queue_submit((uintptr_t)queue, 1, &submit, 0) != VK_SUCCESS ||
      queue_wait_idle(queue) != VK_SUCCESS)
    goto cleanup;
  uint32_t format = handle_format(swapchain_token);
  uint8_t *rgba = malloc((size_t)buffer_size);
  if (!rgba) {
    result = VK_ERROR_OUT_OF_HOST_MEMORY;
    goto cleanup;
  }
  if (format == 44 || format == 50) {
    const uint8_t *bgra = mapped;
    for (size_t i = 0; i < (size_t)buffer_size; i += 4) {
      rgba[i] = bgra[i + 2];
      rgba[i + 1] = bgra[i + 1];
      rgba[i + 2] = bgra[i];
      rgba[i + 3] = bgra[i + 3];
    }
  } else if (format == 37 || format == 43) {
    memcpy(rgba, mapped, (size_t)buffer_size);
  } else {
    free(rgba);
    result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
    goto cleanup;
  }
  size_t center = ((size_t)(height / 2) * width + width / 2) * 4;
  const uint8_t expected_rgb[] = {232, 33, 171};
  for (size_t c = 0; c < 3; ++c) {
    int delta = (int)rgba[center + c] - expected_rgb[c];
    if (delta < -1 || delta > 1) {
      free(rgba);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto cleanup;
    }
  }
  result = eom_x11_present_rgba(x11_window, rgba, width, height) ? VK_SUCCESS
                                                                 : VK_ERROR_INITIALIZATION_FAILED;
  free(rgba);
  if (result == VK_SUCCESS)
    (void)handle_image_layout(swapchain_token, image_index, 1, 1000001002);

cleanup:
  if (result != VK_SUCCESS && getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN-READBACK] test clear failed at stage=%u result=%d\n", stage, result);
  if (mapped)
    unmap_memory(device, readback_memory);
  if (readback_memory)
    free_memory(device, readback_memory, NULL);
  if (readback_buffer)
    destroy_buffer(device, readback_buffer, NULL);
  if (command_buffer)
    free_commands(device, command_pool, 1, &command_buffer);
  if (command_pool)
    destroy_pool(device, command_pool, NULL);
#undef EOM_GET_DEVICE_PROC
  return result;
}

/* ---- cached presentation staging ring --------------------------------
 * The X11 present path used to create a command pool, command buffer,
 * host-visible buffer, memory object and fence for every frame and then
 * call vkQueueWaitIdle. The ring keeps two slots per swapchain: a slot is
 * only reused after its fence signals, so the whole queue is never idled.
 * Everything here runs under dispatch_lock. */
#define VK_STAGE_SLOTS 2
#define VK_STAGE_RINGS 8

typedef struct {
  uint64_t command_pool, command_buffer, buffer, memory, fence;
  void *mapped;
  int in_flight;
} vk_stage_slot;

typedef struct {
  uintptr_t device, swapchain;
  uint32_t width, height;
  uint64_t buffer_size;
  vk_stage_slot slot[VK_STAGE_SLOTS];
  int next;
  int used;
} vk_stage_ring;

static vk_stage_ring g_stage_rings[VK_STAGE_RINGS];

/* Present-path metrics (EOM_PRESENT_METRICS=1): averages printed with the
 * ring teardown and every 300 frames. */
static struct {
  unsigned long frames, ring_hits, ring_misses, folded_waits, consume_submits;
  uint64_t copy_wait_ns, present_ns, x11_ns, total_ns, pixel_bytes;
} g_present_stats;

static uint64_t present_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int present_metrics_on(void) {
  static int on = -1;
  if (on < 0)
    on = getenv("EOM_PRESENT_METRICS") != NULL;
  return on;
}

static void present_metrics_report(const char *why) {
  if (!present_metrics_on() || !g_present_stats.frames)
    return;
  unsigned long n = g_present_stats.frames;
  fprintf(stderr,
          "[VULKAN-PRESENT] %s frames=%lu ring=%lu/%lu fold_waits=%lu consume_waits=%lu "
          "copy_wait_ms=%.2f present_ms=%.2f x11_ms=%.2f total_ms=%.2f pixel_mb=%.1f\n",
          why, n, g_present_stats.ring_hits, g_present_stats.ring_hits + g_present_stats.ring_misses,
          g_present_stats.folded_waits, g_present_stats.consume_submits,
          (double)g_present_stats.copy_wait_ns / 1e6 / (double)n,
          (double)g_present_stats.present_ns / 1e6 / (double)n,
          (double)g_present_stats.x11_ns / 1e6 / (double)n,
          (double)g_present_stats.total_ns / 1e6 / (double)n,
          (double)g_present_stats.pixel_bytes / (1024.0 * 1024.0));
}

/* Device entry points resolved for the current present call. */
static struct {
  uintptr_t device, physical;
  eom_vk_create_command_pool_fn create_pool;
  eom_vk_destroy_command_pool_fn destroy_pool;
  eom_vk_allocate_command_buffers_fn allocate_commands;
  eom_vk_reset_command_buffer_fn reset_command;
  eom_vk_create_buffer_fn create_buffer;
  eom_vk_destroy_buffer_fn destroy_buffer;
  eom_vk_get_buffer_memory_requirements_fn get_requirements;
  eom_vk_allocate_memory_fn allocate_memory;
  eom_vk_free_memory_fn free_memory;
  eom_vk_bind_buffer_memory_fn bind_memory;
  eom_vk_map_memory_fn map_memory;
  eom_vk_create_fence_fn create_fence;
  eom_vk_wait_for_fences_fn wait_fences;
  eom_vk_reset_fences_fn reset_fences;
  eom_vk_destroy_fence_fn destroy_fence;
  eom_vk_get_physical_device_memory_properties_fn get_memory_properties;
} g_stage;

static void stage_slot_destroy(vk_stage_slot *s) {
  if (s->fence && g_stage.destroy_fence)
    g_stage.destroy_fence(g_stage.device, s->fence, NULL);
  if (s->buffer && g_stage.destroy_buffer)
    g_stage.destroy_buffer(g_stage.device, s->buffer, NULL);
  if (s->memory && g_stage.free_memory)
    g_stage.free_memory(g_stage.device, s->memory, NULL);
  /* The pool owns its command buffer. */
  if (s->command_pool && g_stage.destroy_pool)
    g_stage.destroy_pool(g_stage.device, s->command_pool, NULL);
  memset(s, 0, sizeof(*s));
}

/* Waits every in-flight slot and releases it. swapchain == 0 matches every
 * swapchain of the device (device destruction). */
static void stage_rings_destroy(uintptr_t device, uintptr_t swapchain) {
  for (int i = 0; i < VK_STAGE_RINGS; i++) {
    vk_stage_ring *r = &g_stage_rings[i];
    if (!r->used || r->device != device || (swapchain && r->swapchain != swapchain))
      continue;
    g_stage.device = device;
    for (int k = 0; k < VK_STAGE_SLOTS; k++) {
      vk_stage_slot *s = &r->slot[k];
      if (s->in_flight && g_stage.wait_fences && s->fence)
        g_stage.wait_fences(device, 1, &s->fence, 1, ~0ull);
      stage_slot_destroy(s);
    }
    memset(r, 0, sizeof(*r));
  }
  /* One summary at device teardown; per-swapchain calls stay quiet. */
  if (!swapchain)
    present_metrics_report("teardown");
}

/* Resolves the entry points needed to destroy cached rings later (swapchain
 * or device teardown happens outside a present call). */
static void stage_bind_teardown(uintptr_t device, vk_get_device_proc_addr_fn get_proc) {
  if (!get_proc)
    return;
  g_stage.device = device;
  g_stage.destroy_fence =
      (eom_vk_destroy_fence_fn)get_proc((VkDevice)device, "vkDestroyFence");
  g_stage.destroy_buffer =
      (eom_vk_destroy_buffer_fn)get_proc((VkDevice)device, "vkDestroyBuffer");
  g_stage.free_memory = (eom_vk_free_memory_fn)get_proc((VkDevice)device, "vkFreeMemory");
  g_stage.destroy_pool =
      (eom_vk_destroy_command_pool_fn)get_proc((VkDevice)device, "vkDestroyCommandPool");
  g_stage.wait_fences =
      (eom_vk_wait_for_fences_fn)get_proc((VkDevice)device, "vkWaitForFences");
}

static vk_stage_ring *stage_ring_get(uintptr_t device, uintptr_t swapchain, uint32_t w,
                                    uint32_t h) {
  vk_stage_ring *free_ring = NULL;
  for (int i = 0; i < VK_STAGE_RINGS; i++) {
    vk_stage_ring *r = &g_stage_rings[i];
    if (r->used && r->device == device && r->swapchain == swapchain && r->width == w &&
        r->height == h)
      return r;
    if (!r->used && !free_ring)
      free_ring = r;
  }
  if (!free_ring)
    return NULL;
  memset(free_ring, 0, sizeof(*free_ring));
  free_ring->device = device;
  free_ring->swapchain = swapchain;
  free_ring->width = w;
  free_ring->height = h;
  free_ring->buffer_size = (uint64_t)w * h * 4;
  free_ring->used = 1;
  return free_ring;
}

static int stage_slot_create(vk_stage_slot *s, uint64_t size, uint32_t queue_family) {
  eom_vk_command_pool_info pool_info = {
      .s_type = 39, .flags = 2, .queue_family_index = queue_family};
  if (g_stage.create_pool(g_stage.device, &pool_info, NULL, &s->command_pool) != VK_SUCCESS)
    return 0;
  eom_vk_command_buffer_allocate_info command_info = {
      .s_type = 40, .command_pool = s->command_pool, .level = 0, .command_buffer_count = 1};
  if (g_stage.allocate_commands(g_stage.device, &command_info, &s->command_buffer) != VK_SUCCESS)
    return 0;
  eom_vk_buffer_create_info buffer_info = {
      .s_type = 12, .size = size, .usage = 2, .sharing_mode = VK_SHARING_MODE_EXCLUSIVE};
  if (g_stage.create_buffer(g_stage.device, &buffer_info, NULL, &s->buffer) != VK_SUCCESS)
    return 0;
  eom_vk_memory_requirements requirements = {0};
  g_stage.get_requirements(g_stage.device, s->buffer, &requirements);
  eom_vk_memory_properties properties = {0};
  g_stage.get_memory_properties(g_stage.physical, &properties);
  uint32_t memory_type = UINT32_MAX;
  for (uint32_t i = 0; i < properties.memory_type_count && i < 32; ++i)
    if ((requirements.memory_type_bits & (1u << i)) &&
        (properties.memory_types[i].property_flags & 0x6) == 0x6) {
      memory_type = i;
      break;
    }
  if (memory_type == UINT32_MAX)
    return 0;
  eom_vk_memory_allocate_info memory_info = {
      .s_type = 5, .allocation_size = requirements.size, .memory_type_index = memory_type};
  if (g_stage.allocate_memory(g_stage.device, &memory_info, NULL, &s->memory) != VK_SUCCESS ||
      g_stage.bind_memory(g_stage.device, s->buffer, s->memory, 0) != VK_SUCCESS ||
      g_stage.map_memory(g_stage.device, s->memory, 0, size, 0, &s->mapped) != VK_SUCCESS ||
      !s->mapped)
    return 0;
  struct {
    uint32_t s_type;
    const void *next;
    uint32_t flags;
  } fence_info = {.s_type = 8 /* VK_STRUCTURE_TYPE_FENCE_CREATE_INFO */, .flags = 0};
  if (g_stage.create_fence(g_stage.device, &fence_info, NULL, &s->fence) != VK_SUCCESS)
    return 0;
  return 1;
}

static VkResult present_consume_waits(uintptr_t device, uintptr_t queue,
                                     vk_get_device_proc_addr_fn get_proc,
                                     const uint64_t *semaphores, uint32_t count);

/* Resize policy. The virtual WSI owns the X11 window and can keep presenting
 * the existing swapchain images scaled into it, so an extent change does not
 * invalidate the images. EOM_VK_WSI_STRICT=1 restores spec-style
 * VK_ERROR_OUT_OF_DATE_KHR for apps (and tests) that recreate the swapchain. */
static int wsi_strict_resize(void) {
  const char *value = getenv("EOM_VK_WSI_STRICT");
  return value && *value && strcmp(value, "0");
}

/* Nearest-neighbour scale to the window extent for the presenters that take
 * an image-sized buffer. The 4-byte pixel layout passes through unchanged
 * (RGBA or ARGB32). */
static int present_scaled(uint64_t window, const uint8_t *pixels, uint32_t width,
                          uint32_t height, uint32_t window_width, uint32_t window_height,
                          int argb32) {
  if (!pixels || !window_width || !window_height)
    return 0;
  if (width == window_width && height == window_height)
    return argb32 ? eom_x11_present_argb32(window, pixels, width, height)
                  : eom_x11_present_rgba(window, pixels, width, height);
  size_t bytes = (size_t)window_width * window_height * 4;
  uint8_t *scaled = malloc(bytes);
  if (!scaled)
    return 0;
  for (uint32_t y = 0; y < window_height; ++y) {
    uint32_t sy = (uint32_t)((uint64_t)y * height / window_height);
    const uint8_t *src_row = pixels + (size_t)sy * width * 4;
    uint8_t *dst_row = scaled + (size_t)y * window_width * 4;
    if (width == window_width) {
      memcpy(dst_row, src_row, (size_t)width * 4);
      continue;
    }
    for (uint32_t x = 0; x < window_width; ++x) {
      uint32_t sx = (uint32_t)((uint64_t)x * width / window_width);
      memcpy(dst_row + (size_t)x * 4, src_row + (size_t)sx * 4, 4);
    }
  }
  int result = argb32 ? eom_x11_present_argb32(window, scaled, window_width, window_height)
                      : eom_x11_present_rgba(window, scaled, window_width, window_height);
  free(scaled);
  return result;
}

/* Copy the acquired image into host-visible memory and push the pixels to the
 * guest XQuartz window. wait_semaphores are attached to the copy submission
 * when the caller could not consume them any other way; the function always
 * consumes them exactly once (an empty submission is used when it fails
 * before the copy is queued). */
static VkResult present_swapchain_xlib(uintptr_t device_token, uintptr_t queue_token,
                                       uintptr_t swapchain_token, uint32_t image_index,
                                       const uint64_t *wait_semaphores, uint32_t wait_count,
                                       unsigned char *guest_dst, uint64_t guest_cap) {
  uint64_t t_start = present_now_ns();
  uintptr_t device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t queue = handle_lookup_child(queue_token, EOM_VK_HANDLE_QUEUE, device_token);
  uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
  uintptr_t swapchain = handle_lookup_child(swapchain_token, EOM_VK_HANDLE_SWAPCHAIN, device_token);
  uint64_t x11_window = 0;
  uint32_t width = 0, height = 0;
  uintptr_t image = handle_image(swapchain_token, image_index);
  int wayland_target = guest_dst != 0;
  if (!device || !queue || !instance || !swapchain || !image ||
      !handle_swapchain_extent(swapchain_token, &x11_window, &width, &height) || !width ||
      !height || width > 4096 || height > 4096)
    return VK_ERROR_INITIALIZATION_FAILED;
  /* The X11 window is the real surface. In strict mode a window that no
   * longer fits the swapchain reports OUT_OF_DATE so the app recreates it;
   * by default the image is presented scaled into the window instead (the
   * image itself stays valid, see present_scaled). */
  uint32_t window_width = 0, window_height = 0;
  if (!wayland_target) {
    int have_bounds = eom_x11_window_bounds(x11_window, &window_width, &window_height);
    if (!x11_window || !have_bounds || !window_width || !window_height ||
        (wsi_strict_resize() && (window_width < width || window_height < height))) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[VULKAN-PRESENT] out of date win=%#llx swapchain=%ux%u window=%ux%u\n",
                (unsigned long long)x11_window, width, height, window_width, window_height);
      return EOM_VK_ERROR_OUT_OF_DATE_KHR;
    }
  }

  uintptr_t physical = 0;
  for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
    if (handles[i].type == EOM_VK_HANDLE_PHYSICAL_DEVICE && handles[i].parent == instance_token) {
      physical = handles[i].native;
      break;
    }
  if (!physical)
    return VK_ERROR_INITIALIZATION_FAILED;

  vk_get_device_proc_addr_fn get_proc =
      (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
  if (!get_proc)
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#define EOM_GET_DEVICE_PROC(type, name) ((type)get_proc((VkDevice)device, (name)))
  vk_queue_present_fn present = EOM_GET_DEVICE_PROC(vk_queue_present_fn, "vkQueuePresentKHR");
  eom_vk_create_command_pool_fn create_pool =
      EOM_GET_DEVICE_PROC(eom_vk_create_command_pool_fn, "vkCreateCommandPool");
  eom_vk_destroy_command_pool_fn destroy_pool =
      EOM_GET_DEVICE_PROC(eom_vk_destroy_command_pool_fn, "vkDestroyCommandPool");
  eom_vk_allocate_command_buffers_fn allocate_commands =
      EOM_GET_DEVICE_PROC(eom_vk_allocate_command_buffers_fn, "vkAllocateCommandBuffers");
  eom_vk_free_command_buffers_fn free_commands =
      EOM_GET_DEVICE_PROC(eom_vk_free_command_buffers_fn, "vkFreeCommandBuffers");
  eom_vk_begin_command_buffer_fn begin_command =
      EOM_GET_DEVICE_PROC(eom_vk_begin_command_buffer_fn, "vkBeginCommandBuffer");
  eom_vk_end_command_buffer_fn end_command =
      EOM_GET_DEVICE_PROC(eom_vk_end_command_buffer_fn, "vkEndCommandBuffer");
  eom_vk_cmd_pipeline_barrier_fn pipeline_barrier =
      EOM_GET_DEVICE_PROC(eom_vk_cmd_pipeline_barrier_fn, "vkCmdPipelineBarrier");
  eom_vk_create_buffer_fn create_buffer =
      EOM_GET_DEVICE_PROC(eom_vk_create_buffer_fn, "vkCreateBuffer");
  eom_vk_destroy_buffer_fn destroy_buffer =
      EOM_GET_DEVICE_PROC(eom_vk_destroy_buffer_fn, "vkDestroyBuffer");
  eom_vk_get_buffer_memory_requirements_fn get_requirements = EOM_GET_DEVICE_PROC(
      eom_vk_get_buffer_memory_requirements_fn, "vkGetBufferMemoryRequirements");
  eom_vk_allocate_memory_fn allocate_memory =
      EOM_GET_DEVICE_PROC(eom_vk_allocate_memory_fn, "vkAllocateMemory");
  eom_vk_free_memory_fn free_memory = EOM_GET_DEVICE_PROC(eom_vk_free_memory_fn, "vkFreeMemory");
  eom_vk_bind_buffer_memory_fn bind_memory =
      EOM_GET_DEVICE_PROC(eom_vk_bind_buffer_memory_fn, "vkBindBufferMemory");
  eom_vk_map_memory_fn map_memory = EOM_GET_DEVICE_PROC(eom_vk_map_memory_fn, "vkMapMemory");
  eom_vk_unmap_memory_fn unmap_memory =
      EOM_GET_DEVICE_PROC(eom_vk_unmap_memory_fn, "vkUnmapMemory");
  eom_vk_cmd_copy_image_to_buffer_fn copy_image =
      EOM_GET_DEVICE_PROC(eom_vk_cmd_copy_image_to_buffer_fn, "vkCmdCopyImageToBuffer");
  eom_vk_queue_submit_fn queue_submit =
      EOM_GET_DEVICE_PROC(eom_vk_queue_submit_fn, "vkQueueSubmit");
  eom_vk_queue_wait_idle_fn queue_wait_idle =
      EOM_GET_DEVICE_PROC(eom_vk_queue_wait_idle_fn, "vkQueueWaitIdle");
  eom_vk_get_physical_device_memory_properties_fn get_memory_properties =
      (eom_vk_get_physical_device_memory_properties_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceMemoryProperties");
  if (!present || !create_pool || !destroy_pool ||
      !allocate_commands || !free_commands || !begin_command || !end_command || !pipeline_barrier ||
      !create_buffer || !destroy_buffer || !get_requirements || !allocate_memory || !free_memory ||
      !bind_memory || !map_memory || !unmap_memory || !copy_image || !queue_submit ||
      !queue_wait_idle || !get_memory_properties) {
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  }

  VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  int step = 1;
  uintptr_t command_pool = 0, command_buffer = 0;
  uint64_t readback_buffer = 0, readback_memory = 0, readback_fence = 0;
  void *mapped = NULL;
  int from_ring = 0;
  int waits_consumed = 0;
  vk_stage_ring *ring = NULL;
  vk_stage_slot *slot = NULL;
  const uint64_t buffer_size = (uint64_t)width * height * 4;
  const uint32_t queue_family = (uint32_t)handle_auxiliary(queue_token, EOM_VK_HANDLE_QUEUE);
  eom_vk_create_fence_fn create_fence =
      EOM_GET_DEVICE_PROC(eom_vk_create_fence_fn, "vkCreateFence");
  eom_vk_wait_for_fences_fn wait_fences =
      EOM_GET_DEVICE_PROC(eom_vk_wait_for_fences_fn, "vkWaitForFences");
  eom_vk_reset_fences_fn reset_fences =
      EOM_GET_DEVICE_PROC(eom_vk_reset_fences_fn, "vkResetFences");
  eom_vk_destroy_fence_fn destroy_fence =
      EOM_GET_DEVICE_PROC(eom_vk_destroy_fence_fn, "vkDestroyFence");
  eom_vk_reset_command_buffer_fn reset_command =
      EOM_GET_DEVICE_PROC(eom_vk_reset_command_buffer_fn, "vkResetCommandBuffer");
  g_stage.device = device;
  g_stage.physical = physical;
  g_stage.create_pool = create_pool;
  g_stage.destroy_pool = destroy_pool;
  g_stage.allocate_commands = allocate_commands;
  g_stage.reset_command = reset_command;
  g_stage.create_buffer = create_buffer;
  g_stage.destroy_buffer = destroy_buffer;
  g_stage.get_requirements = get_requirements;
  g_stage.allocate_memory = allocate_memory;
  g_stage.free_memory = free_memory;
  g_stage.bind_memory = bind_memory;
  g_stage.map_memory = map_memory;
  g_stage.create_fence = create_fence;
  g_stage.wait_fences = wait_fences;
  g_stage.reset_fences = reset_fences;
  g_stage.destroy_fence = destroy_fence;
  g_stage.get_memory_properties = get_memory_properties;
  /* Reuse a cached staging slot when the device supports fences. */
  if (create_fence && wait_fences && reset_fences && destroy_fence && reset_command) {
    ring = stage_ring_get(device, swapchain, width, height);
    if (ring) {
      slot = &ring->slot[ring->next];
      if (slot->in_flight) {
        (void)wait_fences(device, 1, &slot->fence, 1, ~0ull);
        slot->in_flight = 0;
      }
      if (slot->fence)
        (void)reset_fences(device, 1, &slot->fence);
      if (!slot->buffer && !stage_slot_create(slot, buffer_size, queue_family)) {
        stage_slot_destroy(slot);
        ring = NULL;
        slot = NULL;
      } else if (slot->buffer) {
        (void)reset_command(slot->command_buffer, 0);
      }
    }
  }
  if (slot) {
    from_ring = 1;
    command_buffer = slot->command_buffer;
    readback_buffer = slot->buffer;
    readback_memory = slot->memory;
    readback_fence = slot->fence;
    mapped = slot->mapped;
  } else {
  eom_vk_command_pool_info pool_info = {
      .s_type = 39, .flags = 2, .queue_family_index = queue_family};
  step = 2;
  if (create_pool(device, &pool_info, NULL, &command_pool) != VK_SUCCESS)
    goto cleanup;
  eom_vk_command_buffer_allocate_info command_info = {
      .s_type = 40, .command_pool = command_pool, .level = 0, .command_buffer_count = 1};
  step = 3;
  if (allocate_commands(device, &command_info, &command_buffer) != VK_SUCCESS)
    goto cleanup;
  eom_vk_buffer_create_info buffer_info = {
      .s_type = 12, .size = buffer_size, .usage = 2, .sharing_mode = VK_SHARING_MODE_EXCLUSIVE};
  step = 4;
  if (create_buffer(device, &buffer_info, NULL, &readback_buffer) != VK_SUCCESS)
    goto cleanup;
  eom_vk_memory_requirements requirements = {0};
  get_requirements(device, readback_buffer, &requirements);
  eom_vk_memory_properties memory_properties = {0};
  get_memory_properties((uintptr_t)physical, &memory_properties);
  uint32_t memory_type = UINT32_MAX;
  for (uint32_t i = 0; i < memory_properties.memory_type_count && i < 32; ++i)
    if ((requirements.memory_type_bits & (1u << i)) &&
        (memory_properties.memory_types[i].property_flags & 0x6) == 0x6) {
      memory_type = i;
      break;
    }
  step = 5;
  if (memory_type == UINT32_MAX)
    goto cleanup;
  eom_vk_memory_allocate_info memory_info = {
      .s_type = 5, .allocation_size = requirements.size, .memory_type_index = memory_type};
  step = 6;
  if (allocate_memory(device, &memory_info, NULL, &readback_memory) != VK_SUCCESS ||
      bind_memory(device, readback_buffer, readback_memory, 0) != VK_SUCCESS ||
      map_memory(device, readback_memory, 0, buffer_size, 0, &mapped) != VK_SUCCESS || !mapped)
    goto cleanup;
  }

  eom_vk_command_buffer_begin_info begin_info = {.s_type = 42, .flags = 1};
  step = 7;
  if (begin_command(command_buffer, &begin_info) != VK_SUCCESS)
    goto cleanup;
  const eom_vk_image_subresource_range range = {
      .aspect_mask = 1, .level_count = 1, .layer_count = 1};
  uint32_t old_layout = handle_image_layout(swapchain_token, image_index, 0, 0);
  eom_vk_image_memory_barrier to_src = {.s_type = 45,
                                        .dst_access_mask = 0x800,
                                        .old_layout = old_layout ? old_layout : 1000001002,
                                        .new_layout = 6,
                                        .src_queue_family_index = UINT32_MAX,
                                        .dst_queue_family_index = UINT32_MAX,
                                        .image = image,
                                        .subresource_range = range};
  pipeline_barrier(command_buffer, 1, 0, 0x1000, 0, NULL, 0, NULL, 1, &to_src);
  eom_vk_buffer_image_copy copy = {
      .aspect_mask = 1, .layer_count = 1, .image_extent = {width, height, 1}};
  copy_image(command_buffer, image, 6, readback_buffer, 1, &copy);
  eom_vk_image_memory_barrier to_present = to_src;
  to_present.src_access_mask = 0x800;
  to_present.dst_access_mask = 0;
  to_present.old_layout = 6;
  to_present.new_layout = 1000001002;
  pipeline_barrier(command_buffer, 0x1000, 0x2000, 0, 0, NULL, 0, NULL, 1, &to_present);
  step = 8;
  if (end_command(command_buffer) != VK_SUCCESS)
    goto cleanup;

  const uintptr_t command_buffers[] = {command_buffer};
  /* Wait semaphores are attached to the copy when the caller could not consume
   * them earlier (single X11 swapchain). Otherwise the batch already waited on
   * each one exactly once; native present can run once the synchronous copy is
   * complete. */
  uint32_t wait_stages[EOM_VK_MAX_PRESENT_WAITS];
  for (uint32_t i = 0; i < wait_count; ++i)
    wait_stages[i] = 0x10000; /* VK_PIPELINE_STAGE_ALL_COMMANDS_BIT */
  const eom_vk_submit_info submit = {.s_type = 4,
                                     .wait_semaphore_count = wait_count,
                                     .wait_semaphores = wait_count ? wait_semaphores : NULL,
                                     .wait_dst_stage_masks = wait_count ? wait_stages : NULL,
                                     .command_buffer_count = 1,
                                     .command_buffers = command_buffers};
  step = 10;
  uint64_t t_submit = present_now_ns();
  if (queue_submit(queue, 1, &submit, readback_fence) != VK_SUCCESS)
    goto cleanup;
  waits_consumed = wait_count != 0;
  if (from_ring) {
    slot->in_flight = 1;
    ring->next = (ring->next + 1) % VK_STAGE_SLOTS;
    /* Wait only on this submission, never on the whole queue. */
    if (wait_fences(device, 1, &slot->fence, 1, ~0ull) != VK_SUCCESS)
      goto cleanup;
  } else if (queue_wait_idle(queue) != VK_SUCCESS) {
    goto cleanup;
  }
  uint64_t t_copied = present_now_ns();

  VkSwapchainKHR native_swapchains[1] = {(VkSwapchainKHR)swapchain};
  uint32_t image_indices[1] = {image_index};
  VkResult per_swapchain_result = VK_SUCCESS;
  VkPresentInfoKHR present_info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                    .swapchainCount = 1,
                                   .pSwapchains = native_swapchains,
                                   .pImageIndices = image_indices,
                                   .pResults = &per_swapchain_result};
  step = 11;
  result = present((VkQueue)queue, &present_info);
  eom_macos_window_pump();
  if (result == VK_SUBOPTIMAL_KHR)
    result = VK_SUCCESS;
  if (per_swapchain_result == VK_SUBOPTIMAL_KHR)
    per_swapchain_result = VK_SUCCESS;
  if (result == VK_SUCCESS)
    result = per_swapchain_result;
  if (result != VK_SUCCESS)
    goto cleanup;
  uint64_t t_presented = present_now_ns();

  step = 12;
  uint32_t format = handle_format(swapchain_token);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN-PRESENT] swapchain format=%u\n", format);
  int presented;
  if (wayland_target) {
    /* Guest-owned Wayland surface: hand the pixels back in BGRA order for a
     * wl_shm XRGB8888 buffer instead of drawing into an X11 window. */
    if (guest_cap < buffer_size) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto cleanup;
    }
    int bgra = format == 44 || format == 50;
    int rgba = format == 37 || format == 43;
    if (!bgra && !rgba) {
      result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
      goto cleanup;
    }
    const uint8_t *src = (const uint8_t *)mapped;
    uint8_t *dst = guest_dst;
    size_t pixels = (size_t)width * height;
    if (bgra) {
      /* Same 4-byte layout: no conversion, just the handoff copy. */
      memcpy(dst, src, pixels * 4);
    } else {
      for (size_t i = 0; i < pixels; i++) {
        dst[i * 4 + 0] = src[i * 4 + 2];
        dst[i * 4 + 1] = src[i * 4 + 1];
        dst[i * 4 + 2] = src[i * 4 + 0];
        dst[i * 4 + 3] = 255;
      }
    }
    presented = 1;
    if (getenv("EOM_VK_PRES_DEBUG")) {
      const uint8_t *center = dst + ((size_t)(height / 2) * width + width / 2) * 4;
      fprintf(stderr, "[VULKAN-PRESENT] Wayland %ux%u center=(%u,%u,%u) present=PASS\n",
              width, height, center[0], center[1], center[2]);
    }
  } else if (format == 44 || format == 50) {
    /* BGRA staging memory is already 0xAARRGGBB: hand it to the presenter as
     * ARGB32 and skip the full-frame RGBA conversion and allocation. */
    presented = present_scaled(x11_window, (const uint8_t *)mapped, width, height,
                               window_width, window_height, 1);
  } else if (format == 37 || format == 43) {
    presented = present_scaled(x11_window, (const uint8_t *)mapped, width, height,
                               window_width, window_height, 0);
  } else {
    result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
    goto cleanup;
  }
  uint64_t t_x11 = present_now_ns();
  if (getenv("EOM_VK_PRES_DEBUG") && !wayland_target) {
    const uint8_t *center = (const uint8_t *)mapped + ((size_t)(height / 2) * width + width / 2) * 4;
    fprintf(stderr, "[VULKAN-PRESENT] X11 win=%#llx %ux%u center=(%u,%u,%u) present=%s\n",
            (unsigned long long)x11_window, width, height, center[0], center[1], center[2],
            presented ? "PASS" : "FAIL");
  }
  g_present_stats.frames++;
  g_present_stats.copy_wait_ns += t_copied - t_submit;
  g_present_stats.present_ns += t_presented - t_copied;
  g_present_stats.x11_ns += t_x11 - t_presented;
  g_present_stats.total_ns += t_x11 - t_start;
  g_present_stats.pixel_bytes += buffer_size;
  if (from_ring)
    g_present_stats.ring_hits++;
  else
    g_present_stats.ring_misses++;
  if (wait_count)
    g_present_stats.folded_waits++;
  if (present_metrics_on() && g_present_stats.frames % 300 == 0)
    present_metrics_report("live");
  if (!presented) {
    uint32_t w = 0, h = 0;
    result = (!eom_x11_window_bounds(x11_window, &w, &h) || w < width || h < height)
                 ? EOM_VK_ERROR_OUT_OF_DATE_KHR
                 : VK_ERROR_INITIALIZATION_FAILED;
  } else {
    (void)handle_image_layout(swapchain_token, image_index, 1, 1000001002);
  }

cleanup:
  if (getenv("EOM_VK_PRES_DEBUG"))
    fprintf(stderr, "[VK-PRESENT] exit step=%d result=%d\n", step, result);
  if (result != VK_SUCCESS && getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN-PRESENT] failed result=%d\n", result);
  /* The wait semaphores must be consumed exactly once even when the copy was
   * never queued (invalid window, out of date, allocation failure). */
  if (wait_count && !waits_consumed) {
    g_present_stats.consume_submits++;
    (void)present_consume_waits(device, queue, get_proc, wait_semaphores, wait_count);
  }
  if (mapped && !from_ring)
    unmap_memory(device, readback_memory);
  if (readback_memory && !from_ring)
    free_memory(device, readback_memory, NULL);
  if (readback_buffer && !from_ring)
    destroy_buffer(device, readback_buffer, NULL);
  if (command_buffer && !from_ring)
    free_commands(device, command_pool, 1, &command_buffer);
  if (command_pool)
    destroy_pool(device, command_pool, NULL);
#undef EOM_GET_DEVICE_PROC
  return result;
}

/* Vulkan result precedence for a present batch: the first error wins,
 * otherwise any VK_SUBOPTIMAL_KHR, otherwise VK_SUCCESS. */
static VkResult present_aggregate(VkResult aggregate, VkResult one) {
  if (one == VK_SUCCESS)
    return aggregate;
  if (aggregate == VK_SUCCESS)
    return one;
  if (aggregate < 0)
    return aggregate;
  if (one < 0)
    return one;
  return aggregate;
}

/* Waits on every semaphore of a present batch exactly once. Binary semaphores
 * cannot be waited twice, so a batch that shares one semaphore between several
 * swapchains (or that mixes X11 readback with native presents) consumes them in
 * this single empty submission before any per-swapchain work starts. */
static VkResult present_consume_waits(uintptr_t device, uintptr_t queue,
                                     vk_get_device_proc_addr_fn get_proc,
                                     const uint64_t *semaphores, uint32_t count) {
  if (!count)
    return VK_SUCCESS;
  eom_vk_queue_submit_fn submit = (eom_vk_queue_submit_fn)get_proc((VkDevice)device,
                                                                   "vkQueueSubmit");
  eom_vk_create_fence_fn create_fence =
      (eom_vk_create_fence_fn)get_proc((VkDevice)device, "vkCreateFence");
  eom_vk_wait_for_fences_fn wait_fences =
      (eom_vk_wait_for_fences_fn)get_proc((VkDevice)device, "vkWaitForFences");
  eom_vk_destroy_fence_fn destroy_fence =
      (eom_vk_destroy_fence_fn)get_proc((VkDevice)device, "vkDestroyFence");
  if (!submit || !create_fence || !wait_fences || !destroy_fence)
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  struct {
    uint32_t s_type;
    const void *p_next;
    uint32_t flags;
  } fence_info = {8 /* VK_STRUCTURE_TYPE_FENCE_CREATE_INFO */, NULL, 0};
  uint64_t fence = 0;
  if (create_fence(device, &fence_info, NULL, &fence) != VK_SUCCESS)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  uint32_t stages[EOM_VK_MAX_PRESENT_WAITS];
  for (uint32_t i = 0; i < count; ++i)
    stages[i] = 0x10000; /* VK_PIPELINE_STAGE_ALL_COMMANDS_BIT */
  const eom_vk_submit_info info = {.s_type = 4,
                                   .wait_semaphore_count = count,
                                   .wait_semaphores = semaphores,
                                   .wait_dst_stage_masks = stages};
  VkResult result = submit(queue, 1, &info, fence);
  if (result == VK_SUCCESS)
    result = wait_fences(device, 1, &fence, 1, ~0ull);
  destroy_fence(device, fence, NULL);
  return result;
}

/* ---- dynamic rendering emulation ------------------------------------
 * Zink records vkCmdBeginRendering/vkCmdEndRendering. The bridge recreates
 * the equivalent render pass/framebuffer from the attachment info and
 * forwards a classic begin/end render pass to the host driver. */
typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t flags;
  int32_t area_x;
  int32_t area_y;
  uint32_t area_width;
  uint32_t area_height;
  uint32_t layer_count;
  uint32_t view_mask;
  uint32_t color_count;
  const void *color_attachments;
  const void *depth_attachment;
  const void *stencil_attachment;
} eom_vk_rendering_info;
_Static_assert(sizeof(eom_vk_rendering_info) == 72, "VkRenderingInfo ABI");

typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint64_t image_view;
  uint32_t image_layout;
  uint32_t resolve_mode;
  uint64_t resolve_image_view;
  uint32_t resolve_image_layout;
  uint32_t load_op;
  uint32_t store_op;
  uint32_t clear_value[4];
} eom_vk_rendering_attachment;
_Static_assert(sizeof(eom_vk_rendering_attachment) == 72, "VkRenderingAttachmentInfo ABI");

typedef struct {
  uint32_t attachment;
  uint32_t layout;
} eom_vk_dyn_attachment_reference;

typedef struct {
  uint32_t flags;
  uint32_t format;
  uint32_t samples;
  uint32_t load_op;
  uint32_t store_op;
  uint32_t stencil_load_op;
  uint32_t stencil_store_op;
  uint32_t initial_layout;
  uint32_t final_layout;
} eom_vk_dyn_attachment;

typedef struct {
  uint32_t flags;
  uint32_t pipeline_bind_point;
  uint32_t input_count;
  uint32_t pad0;
  const eom_vk_dyn_attachment_reference *inputs;
  uint32_t color_count;
  uint32_t pad1;
  const eom_vk_dyn_attachment_reference *colors;
  const eom_vk_dyn_attachment_reference *resolves;
  const eom_vk_dyn_attachment_reference *depth_stencil;
  uint32_t preserve_count;
  uint32_t pad2;
  const uint32_t *preserves;
} eom_vk_dyn_subpass;

typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t flags;
  uint32_t attachment_count;
  const eom_vk_dyn_attachment *attachments;
  uint32_t subpass_count;
  uint32_t pad2;
  const eom_vk_dyn_subpass *subpasses;
  uint32_t dependency_count;
  uint32_t pad3;
  const void *dependencies;
} eom_vk_dyn_render_pass_create_info;
_Static_assert(sizeof(eom_vk_dyn_render_pass_create_info) == 64,
               "VkRenderPassCreateInfo ABI");

typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint32_t flags;
  uint32_t pad2;
  uint64_t render_pass;
  uint32_t attachment_count;
  uint32_t pad3;
  const uint64_t *attachments;
  uint32_t width;
  uint32_t height;
  uint32_t layers;
} eom_vk_dyn_framebuffer_create_info;
_Static_assert(sizeof(eom_vk_dyn_framebuffer_create_info) == 64,
               "VkFramebufferCreateInfo ABI");

typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *p_next;
  uint64_t render_pass;
  uint64_t framebuffer;
  int32_t area_x;
  int32_t area_y;
  uint32_t area_width;
  uint32_t area_height;
  uint32_t clear_count;
  uint32_t pad2;
  const void *clear_values;
} eom_vk_dyn_render_pass_begin_info;
_Static_assert(sizeof(eom_vk_dyn_render_pass_begin_info) == 64, "VkRenderPassBeginInfo ABI");

typedef struct {
  uint64_t device;
  uint64_t pass_key;
  uint64_t fb_key;
  uint64_t render_pass;
  uint64_t framebuffer;
} eom_vk_dynamic_pass;
#define EOM_VK_DYNAMIC_PASS_CAPACITY 128
static eom_vk_dynamic_pass dynamic_passes[EOM_VK_DYNAMIC_PASS_CAPACITY];
static unsigned dynamic_pass_count;

static uint64_t dyn_hash(uint64_t h, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) {
    h ^= (value >> (i * 8)) & 0xffu;
    h *= UINT64_C(1099511628211);
  }
  return h;
}

static uint32_t dyn_load_op(uint32_t op) { return op <= 2 ? op : 2; }
static uint32_t dyn_store_op(uint32_t op) { return op <= 1 ? op : 1; }

static eom_vk_dynamic_pass *dyn_pass_find(uint64_t device, uint64_t pass_key,
                                          uint64_t fb_key) {
  for (unsigned i = 0; i < dynamic_pass_count; ++i)
    if (dynamic_passes[i].device == device && dynamic_passes[i].pass_key == pass_key &&
        dynamic_passes[i].fb_key == fb_key)
      return &dynamic_passes[i];
  return NULL;
}

int64_t eom_vulkan_dispatch(uint64_t request_address) {
  if (!eom_opencl_guest_range((uintptr_t)request_address, sizeof(eom_vulkan_request), 0))
    return VK_ERROR_INITIALIZATION_FAILED;
  eom_vulkan_request request;
  memcpy(&request, (const void *)(uintptr_t)request_address, sizeof(request));
  const uint64_t *a = request.argument;
  pthread_mutex_lock(&dispatch_lock);
  pthread_once(&loader_once, load_vulkan);
  VkResult result = VK_ERROR_INCOMPATIBLE_DRIVER;

  switch (request.operation) {
  case EOM_VK_CREATE_INSTANCE: {
    int trace = getenv("EOM_VULKAN_TRACE") != NULL;
    x11_surface_uses_metal = 0;
    if (a[2] || !a[0] || !a[1] ||
        !eom_opencl_guest_range((uintptr_t)a[0], sizeof(VkInstanceCreateInfo), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(uint64_t), 1)) {
      if (trace)
        fprintf(stderr, "[VULKAN] instance arguments rejected\n");
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (!host_create_instance)
      break;
    VkInstanceCreateInfo guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[0], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO ||
        guest_info.enabledLayerCount ||
        guest_info.enabledExtensionCount > 32 ||
        (guest_info.enabledExtensionCount &&
         (!guest_info.ppEnabledExtensionNames ||
          !eom_opencl_guest_range((uintptr_t)guest_info.ppEnabledExtensionNames,
                                  guest_info.enabledExtensionCount * sizeof(char *), 0)))) {
      if (trace)
        fprintf(stderr, "[VULKAN] instance rejected: type=%u next=%p layers=%u extensions=%u\n",
                guest_info.sType, guest_info.pNext, guest_info.enabledLayerCount,
                guest_info.enabledExtensionCount);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkApplicationInfo app;
    VkApplicationInfo *app_ptr = NULL;
    if (guest_info.pApplicationInfo) {
      if (!eom_opencl_guest_range((uintptr_t)guest_info.pApplicationInfo, sizeof(app), 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memcpy(&app, guest_info.pApplicationInfo, sizeof(app));
      if (app.sType != VK_STRUCTURE_TYPE_APPLICATION_INFO ||
          !guest_string((uintptr_t)app.pApplicationName) ||
          !guest_string((uintptr_t)app.pEngineName)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      app.pNext = NULL;
      app_ptr = &app;
    }
    const char *extension_names[32];
    const char *const *guest_extensions = guest_info.ppEnabledExtensionNames;
    uint32_t host_extension_count = 0;
    int xlib_surface_requested = 0;
    int wayland_surface_requested = 0;
    int headless_surface_requested = 0;
    for (uint32_t i = 0; i < guest_info.enabledExtensionCount; ++i) {
      uintptr_t slot = (uintptr_t)&guest_extensions[i];
      if (!eom_opencl_guest_range(slot, sizeof(const char *), 0) ||
          !guest_string((uintptr_t)guest_extensions[i])) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      if ((direct_moltenvk || vulkan_icd) &&
          !strcmp(guest_extensions[i], EOM_VK_PORTABILITY_ENUMERATION_EXTENSION))
        continue; /* This is a Vulkan-loader extension, not an ICD extension. */
      if (!strcmp(guest_extensions[i], EOM_VK_XLIB_SURFACE_EXTENSION)) {
        xlib_surface_requested = 1;
        continue;
      }
      if (!strcmp(guest_extensions[i], VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME)) {
        wayland_surface_requested = 1;
        continue;
      }
      if (!strcmp(guest_extensions[i], EOM_VK_HEADLESS_SURFACE_EXTENSION))
        headless_surface_requested = 1;
      extension_names[host_extension_count++] = guest_extensions[i];
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED)
      break;
    int headless_slot = -1;
    if ((xlib_surface_requested || wayland_surface_requested) && !headless_surface_requested) {
      if (host_extension_count >= sizeof(extension_names) / sizeof(extension_names[0])) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      headless_slot = (int)host_extension_count;
      extension_names[host_extension_count++] = EOM_VK_HEADLESS_SURFACE_EXTENSION;
    }
    /* The Vulkan loader on macOS treats MoltenVK as a portability ICD and
     * refuses instance creation without this extension/flag. */
    if (!direct_moltenvk && !vulkan_icd) {
      int have_portability = 0;
      for (uint32_t i = 0; i < host_extension_count; ++i)
        if (!strcmp(extension_names[i], EOM_VK_PORTABILITY_ENUMERATION_EXTENSION))
          have_portability = 1;
      if (!have_portability &&
          host_extension_count < sizeof(extension_names) / sizeof(extension_names[0]))
        extension_names[host_extension_count++] = EOM_VK_PORTABILITY_ENUMERATION_EXTENSION;
      guest_info.flags |= EOM_VK_PORTABILITY_ENUMERATION_BIT;
    }
    guest_info.pApplicationInfo = app_ptr;
    guest_info.pNext = NULL; /* debug/validation chains are host-only */
    guest_info.ppEnabledLayerNames = NULL;
    guest_info.ppEnabledExtensionNames = extension_names;
    guest_info.enabledExtensionCount = host_extension_count;
    if (direct_moltenvk || vulkan_icd)
      guest_info.flags &= ~EOM_VK_PORTABILITY_ENUMERATION_BIT;
    VkInstance native = NULL;
    if (trace) {
      fprintf(stderr, "[VULKAN] requested instance extensions:");
      for (uint32_t i = 0; i < host_extension_count; ++i)
        fprintf(stderr, " %s", extension_names[i]);
      fprintf(stderr, "\n");
      typedef VkResult (*enum_ext_fn)(const char *, uint32_t *, void *);
      enum_ext_fn enum_ext = (enum_ext_fn)host_get_instance_proc_addr(
          0, "vkEnumerateInstanceExtensionProperties");
      if (enum_ext) {
        uint32_t count = 0;
        if (enum_ext(NULL, &count, NULL) == VK_SUCCESS && count < 64) {
          struct {
            char name[256];
            uint32_t version;
          } props[64];
          if (enum_ext(NULL, &count, props) == VK_SUCCESS) {
            fprintf(stderr, "[VULKAN] ICD instance extensions:");
            for (uint32_t i = 0; i < count; ++i)
              fprintf(stderr, " %s", props[i].name);
            fprintf(stderr, "\n");
          }
        }
      }
    }
    result = host_create_instance(&guest_info, NULL, &native);
    if (result != VK_SUCCESS && headless_slot >= 0) {
      /* Host without VK_EXT_headless_surface (e.g. KosmicKrisp): render into
       * an offscreen CAMetalLayer and keep presenting through XQuartz. */
      extension_names[headless_slot] = EOM_VK_METAL_SURFACE_EXTENSION;
      native = NULL;
      result = host_create_instance(&guest_info, NULL, &native);
      if (result == VK_SUCCESS)
        x11_surface_uses_metal = 1;
    }
    if (trace)
      fprintf(stderr, "[VULKAN] host vkCreateInstance=%d (X11=%d metal=%d)\n", result,
              xlib_surface_requested, x11_surface_uses_metal);
    if (result == VK_SUCCESS) {
      /* ICD entry points for instance-level functions only resolve once the
       * instance exists (the global vk_icdGetInstanceProcAddr(NULL, ...)
       * returns just the global commands). */
      if (!host_enumerate_devices)
        host_enumerate_devices = (vk_enumerate_devices_fn)host_get_instance_proc_addr(
            (uintptr_t)native, "vkEnumeratePhysicalDevices");
      if (!host_get_device_properties)
        host_get_device_properties = (vk_get_device_properties_fn)host_get_instance_proc_addr(
            (uintptr_t)native, "vkGetPhysicalDeviceProperties");
      if (!host_create_device)
        host_create_device = (vk_create_device_fn)host_get_instance_proc_addr(
            (uintptr_t)native, "vkCreateDevice");
      if (!host_destroy_instance)
        host_destroy_instance = (vk_destroy_instance_fn)host_get_instance_proc_addr(
            (uintptr_t)native, "vkDestroyInstance");
      uintptr_t token = handle_insert((uintptr_t)native, EOM_VK_HANDLE_INSTANCE, 0);
      if (!token) {
        host_destroy_instance(native, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        memcpy((void *)(uintptr_t)a[1], &token, sizeof(token));
      }
    }
    break;
  }
  case EOM_VK_DESTROY_INSTANCE: {
    uintptr_t native = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (!native) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_destroy_surface_fn destroy_surface =
        (vk_destroy_surface_fn)host_get_instance_proc_addr(native, "vkDestroySurfaceKHR");
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i) {
      if (handles[i].parent != (uintptr_t)a[0] || handles[i].type != EOM_VK_HANDLE_SURFACE)
        continue;
      if (destroy_surface)
        destroy_surface(native, (VkSurfaceKHR)handles[i].native, NULL);
      if (handles[i].auxiliary)
        eom_macos_window_destroy_metal_view((void *)handles[i].auxiliary);
    }
    host_destroy_instance((VkInstance)native, NULL);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].type == EOM_VK_HANDLE_LOGICAL_DEVICE && handles[i].parent == (uintptr_t)a[0]) {
        imports_clear_device(handles[i].token);
        image_states_clear_device(handles[i].token);
      }
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[0] || handles[i].parent == (uintptr_t)a[0])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_ENUMERATE_PHYSICAL_DEVICES: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr,
              "[VULKAN] enumerate raw inst=%#llx native=%p host_fn=%p count=%#llx devices=%#llx\n",
              (unsigned long long)a[0], (void *)instance, (void *)host_enumerate_devices,
              (unsigned long long)a[1], (unsigned long long)a[2]);
    if (!host_enumerate_devices || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    int count_ok = a[1] && eom_opencl_guest_range((uintptr_t)a[1], sizeof(uint32_t), 1);
    if (!count_ok) {
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[VULKAN] enumerate count pointer rejected\n");
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* With pPhysicalDevices == NULL the input count is undefined per the
     * Vulkan spec (vkcubepp passes it uninitialized), so it is ignored. */
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[1], sizeof(capacity));
    if (capacity > EOM_VK_MAX_DEVICES)
      capacity = EOM_VK_MAX_DEVICES;
    if (a[2] && !eom_opencl_guest_range((uintptr_t)a[2], capacity * sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkPhysicalDevice native[EOM_VK_MAX_DEVICES];
    uint32_t count = a[2] ? capacity : 0;
    result = host_enumerate_devices((VkInstance)instance, &count, a[2] ? native : NULL);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
      break;
    if (a[2]) {
      uint32_t translated = count < capacity ? count : capacity;
      for (uint32_t i = 0; i < translated; ++i) {
        uintptr_t token =
            handle_insert((uintptr_t)native[i], EOM_VK_HANDLE_PHYSICAL_DEVICE, (uintptr_t)a[0]);
        if (!token) {
          result = VK_ERROR_OUT_OF_HOST_MEMORY;
          break;
        }
        memcpy((void *)(uintptr_t)a[2] + i * sizeof(uint64_t), &token, sizeof(uint64_t));
      }
      count = translated;
    }
    memcpy((void *)(uintptr_t)a[1], &count, sizeof(count));
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[VULKAN] enumerate devices capacity=%u count=%u result=%d tok0=%#llx\n",
              capacity, count, result,
              capacity && a[2]
                  ? (unsigned long long)*(const uint64_t *)(uintptr_t)a[2]
                  : 0ULL);
    break;
  }
  case EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES: {
    if (!a[1] || !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkPhysicalDeviceProperties), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    memset((void *)(uintptr_t)a[1], 0, sizeof(VkPhysicalDeviceProperties));
    uintptr_t device = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    if (!device || !host_get_device_properties) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t native_properties[sizeof(VkPhysicalDeviceProperties) / sizeof(uint64_t)];
    memset(native_properties, 0, sizeof(native_properties));
    host_get_device_properties((VkPhysicalDevice)device, native_properties);
    memcpy((void *)(uintptr_t)a[1], native_properties, sizeof(VkPhysicalDeviceProperties));
    /* The bridge implements a Vulkan 1.2 subset of the entry points. A newer
     * ICD (KosmicKrisp is 1.4) would make libplacebo call core-1.3/1.4
     * functions such as vkQueueSubmit2 and vkCmdPipelineBarrier2 that the
     * shim does not provide; report the implemented version instead. */
    {
      uint32_t api = 0;
      memcpy(&api, (const void *)(uintptr_t)a[1], sizeof(api));
      uint32_t supported = (1u << 22) | (2u << 12);
      if (api > supported) {
        api = supported;
        memcpy((void *)(uintptr_t)a[1], &api, sizeof(api));
      }
    }
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_ENUMERATE_DEVICE_EXTENSIONS: {
    uintptr_t device = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    if (!device || !instance || !eom_opencl_guest_range((uintptr_t)a[2], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (a[1]) {
      result = -6; /* VK_ERROR_LAYER_NOT_PRESENT */
      break;
    }
    typedef VkResult (*enumerate_fn)(VkPhysicalDevice, const char *, uint32_t *,
                                    eom_vk_extension_properties *);
    enumerate_fn enumerate = (enumerate_fn)host_get_instance_proc_addr(
        instance, "vkEnumerateDeviceExtensionProperties");
    if (!enumerate) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_extension_properties native[256];
    uint32_t count = sizeof(native) / sizeof(native[0]);
    result = enumerate((VkPhysicalDevice)device, NULL, &count, native);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
      break;
    if (getenv("EOM_VULKAN_TRACE"))
      for (uint32_t i = 0; i < count; ++i)
        fprintf(stderr, "[VULKAN] host extension: %s\n", native[i].name);
    /* Allowlist, not the host list: only extensions whose semantics the
     * bridge implements are forwarded. The external-memory names are backed
     * by the ElfOnMac DRM PRIME descriptor contract (opaque token fd,
     * per-plane R8/R8G8 IOSurface import), not by generic Linux DMA-BUF.
     * They are only advertised when the host can import an IOSurface at all
     * (VK_EXT_metal_objects), otherwise an import would have no transport. */
    int have_metal_objects = 0, have_external_memory_host = 0;
    for (uint32_t i = 0; i < count; ++i) {
      if (!strcmp(native[i].name, EOM_VK_METAL_OBJECTS_EXTENSION))
        have_metal_objects = 1;
      if (!strcmp(native[i].name, "VK_EXT_external_memory_host"))
        have_external_memory_host = 1;
    }
    /* Either transport can back the descriptor import: IOSurface through
     * VK_EXT_metal_objects, or the decoded plane aliased as host memory. */
    int have_import = have_metal_objects || have_external_memory_host;
    eom_vk_extension_properties supported[32];
    uint32_t total = 0;
    /* Debug/testing hook: forward additional host extensions by name so
     * experimental guest drivers (Zink) can negotiate beyond the fixed
     * bridge set. Comma-separated, no spaces. */
    const char *extra = getenv("EOM_VULKAN_EXTRA_EXTENSIONS");
    for (uint32_t i = 0; i < count && total < 32; ++i) {
      const char *name = native[i].name;
      if (!strcmp(name, "VK_KHR_swapchain") || !strcmp(name, "VK_KHR_image_format_list") ||
          !strcmp(name, "VK_EXT_vertex_attribute_divisor")) {
        supported[total++] = native[i];
        continue;
      }
      if (extension_unimplemented(name)) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] not advertising unimplemented %s\n", name);
        continue;
      }
      for (const char *p = extra; p && *p;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (strlen(name) == len && !strncmp(name, p, len)) {
          supported[total++] = native[i];
          break;
        }
        p = comma ? comma + 1 : NULL;
      }
    }
    /* These four are virtualized by the bridge (external memory import of
     * ElfOnMac descriptors), so the host ICD does not have to enumerate
     * them. They are only meaningful when IOSurface import is available. */
    static const struct {
      const char *name;
      uint32_t version;
    } virtual_extensions[] = {
        {"VK_KHR_external_memory", 1},
        {"VK_KHR_external_memory_fd", 1},
        {"VK_EXT_external_memory_dma_buf", 1},
        {"VK_EXT_image_drm_format_modifier", 1},
    };
    if (have_import) {
      for (size_t v = 0; v < sizeof(virtual_extensions) / sizeof(virtual_extensions[0]) &&
                         total < 32;
           ++v) {
        eom_vk_extension_properties *entry = &supported[total++];
        memset(entry, 0, sizeof(*entry));
        const char *name = virtual_extensions[v].name;
        for (unsigned c = 0; name[c] && c < sizeof(entry->name) - 1; ++c)
          entry->name[c] = name[c];
        entry->spec_version = virtual_extensions[v].version;
      }
    }
    uint32_t *guest_count = (uint32_t *)(uintptr_t)a[2];
    uint32_t written = a[3] && *guest_count < total ? *guest_count : total;
    if (a[3] && written) {
      if (!eom_opencl_guest_range((uintptr_t)a[3], written * sizeof(supported[0]), 1)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memcpy((void *)(uintptr_t)a[3], supported, written * sizeof(supported[0]));
    }
    *guest_count = written;
    result = written < total ? VK_INCOMPLETE : VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_FORMAT_PROPERTIES: {
    uintptr_t device = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    VkFlags formats[3] = {0};
    if (!device || !instance || !eom_opencl_guest_range((uintptr_t)a[2], sizeof(formats), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    typedef void (*get_format_fn)(VkPhysicalDevice, uint32_t, VkFlags *);
    get_format_fn get_format =
        (get_format_fn)host_get_instance_proc_addr(instance, "vkGetPhysicalDeviceFormatProperties");
    if (!get_format) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    get_format((VkPhysicalDevice)device, (uint32_t)a[1], formats);
    memcpy((void *)(uintptr_t)a[2], formats, sizeof(formats));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CREATE_HEADLESS_SURFACE: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (!instance || a[3] || !a[1] || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(eom_vk_headless_surface_create_info), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkSurfaceKHR), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    eom_vk_headless_surface_create_info guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != EOM_VK_HEADLESS_SURFACE_S_TYPE || guest_info.pNext ||
        guest_info.flags) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_create_headless_surface_fn create_surface =
        (vk_create_headless_surface_fn)host_get_instance_proc_addr(instance,
                                                                   "vkCreateHeadlessSurfaceEXT");
    if (!create_surface) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkSurfaceKHR native_surface = 0;
    result = create_surface(instance, &guest_info, NULL, &native_surface);
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_surface, EOM_VK_HANDLE_SURFACE, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_surface_fn destroy_surface =
            (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
        if (destroy_surface)
          destroy_surface(instance, native_surface, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        memcpy((void *)(uintptr_t)a[2], &token, sizeof(VkSurfaceKHR));
      }
    }
    break;
  }
  case EOM_VK_CREATE_MACOS_SURFACE: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (!instance || a[3] || !a[1] || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkMetalSurfaceCreateInfoEXT), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkSurfaceKHR), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkMetalSurfaceCreateInfoEXT guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != EOM_VK_METAL_SURFACE_S_TYPE || guest_info.pNext || guest_info.flags ||
        guest_info.pLayer) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_create_metal_surface_fn create_surface =
        (vk_create_metal_surface_fn)host_get_instance_proc_addr(instance,
                                                                "vkCreateMetalSurfaceEXT");
    if (!create_surface) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *view = eom_macos_window_create_metal_view();
    if (!view) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkMetalSurfaceCreateInfoEXT host_info = guest_info;
    host_info.pLayer = eom_macos_window_metal_layer(view);
    if (!host_info.pLayer) {
      eom_macos_window_destroy_metal_view(view);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkSurfaceKHR native_surface = 0;
    result = create_surface(instance, &host_info, NULL, &native_surface);
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_surface, EOM_VK_HANDLE_SURFACE, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_surface_fn destroy_surface =
            (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
        if (destroy_surface)
          destroy_surface(instance, native_surface, NULL);
        eom_macos_window_destroy_metal_view(view);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        handle_set_auxiliary(token, EOM_VK_HANDLE_SURFACE, (uintptr_t)view);
        memcpy((void *)(uintptr_t)a[2], &token, sizeof(VkSurfaceKHR));
      }
    } else {
      eom_macos_window_destroy_metal_view(view);
    }
    break;
  }
  case EOM_VK_CREATE_XLIB_SURFACE: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (!instance || a[3] || !a[1] || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkXlibSurfaceCreateInfoKHR), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkSurfaceKHR), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkXlibSurfaceCreateInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR || guest_info.pNext ||
        guest_info.flags || !guest_info.dpy || !guest_info.window ||
        !eom_opencl_guest_range((uintptr_t)guest_info.dpy, 1, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t width = 0, height = 0;
    if (!eom_x11_window_bounds((uint64_t)guest_info.window, &width, &height)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_create_headless_surface_fn create_surface =
        (vk_create_headless_surface_fn)host_get_instance_proc_addr(instance,
                                                                   "vkCreateHeadlessSurfaceEXT");
    vk_create_metal_surface_fn create_metal =
        (vk_create_metal_surface_fn)host_get_instance_proc_addr(instance,
                                                                "vkCreateMetalSurfaceEXT");
    VkSurfaceKHR native_surface = 0;
    void *offscreen_layer = NULL;
    if (x11_surface_uses_metal && create_metal) {
      offscreen_layer = eom_macos_offscreen_metal_layer_create(width, height);
      if (!offscreen_layer) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      VkMetalSurfaceCreateInfoEXT host_info = {
          .sType = EOM_VK_METAL_SURFACE_S_TYPE,
          .pLayer = offscreen_layer,
      };
      result = create_metal(instance, &host_info, NULL, &native_surface);
    } else if (create_surface) {
      eom_vk_headless_surface_create_info host_info = {
          .sType = EOM_VK_HEADLESS_SURFACE_S_TYPE,
      };
      result = create_surface(instance, &host_info, NULL, &native_surface);
    } else {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_surface, EOM_VK_HANDLE_SURFACE, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_surface_fn destroy_surface =
            (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
        if (destroy_surface)
          destroy_surface(instance, native_surface, NULL);
        if (offscreen_layer)
          eom_macos_window_destroy_metal_view(offscreen_layer);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        handle_set_x11_window(token, (uint64_t)guest_info.window);
        if (offscreen_layer)
          handle_set_auxiliary(token, EOM_VK_HANDLE_SURFACE, (uintptr_t)offscreen_layer);
        memcpy((void *)(uintptr_t)a[2], &token, sizeof(VkSurfaceKHR));
      }
    } else if (offscreen_layer) {
      eom_macos_window_destroy_metal_view(offscreen_layer);
    }
    break;
  }
  case EOM_VK_CREATE_WAYLAND_SURFACE: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    if (!instance || a[3] || !a[1] || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkWaylandSurfaceCreateInfoKHR), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkSurfaceKHR), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkWaylandSurfaceCreateInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR ||
        guest_info.pNext || guest_info.flags || !guest_info.display || !guest_info.surface) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_create_headless_surface_fn create_surface =
        (vk_create_headless_surface_fn)host_get_instance_proc_addr(
            instance, "vkCreateHeadlessSurfaceEXT");
    vk_create_metal_surface_fn create_metal =
        (vk_create_metal_surface_fn)host_get_instance_proc_addr(instance,
                                                                "vkCreateMetalSurfaceEXT");
    VkSurfaceKHR native_surface = 0;
    void *offscreen_layer = NULL;
    if (create_surface) {
      eom_vk_headless_surface_create_info host_info = {.sType = EOM_VK_HEADLESS_SURFACE_S_TYPE};
      result = create_surface(instance, &host_info, NULL, &native_surface);
    } else {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (result != VK_SUCCESS && create_metal) {
      /* Metal-only ICDs (KosmicKrisp) have no headless surface: render into
       * an offscreen CAMetalLayer, like the X11 fallback. */
      offscreen_layer = eom_macos_offscreen_metal_layer_create(800, 600);
      if (offscreen_layer) {
        VkMetalSurfaceCreateInfoEXT host_info = {
            .sType = EOM_VK_METAL_SURFACE_S_TYPE, .pLayer = offscreen_layer};
        result = create_metal(instance, &host_info, NULL, &native_surface);
      }
    }
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_surface, EOM_VK_HANDLE_SURFACE, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_surface_fn destroy_surface =
            (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
        if (destroy_surface)
          destroy_surface(instance, native_surface, NULL);
        if (offscreen_layer)
          eom_macos_window_destroy_metal_view(offscreen_layer);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        /* Mark the surface as guest-presented; the swapchain inherits it. */
        handle_set_metadata(token, EOM_VK_HANDLE_SURFACE, 1);
        if (offscreen_layer)
          handle_set_auxiliary(token, EOM_VK_HANDLE_SURFACE, (uintptr_t)offscreen_layer);
        memcpy((void *)(uintptr_t)a[2], &token, sizeof(VkSurfaceKHR));
      }
    } else if (offscreen_layer) {
      eom_macos_window_destroy_metal_view(offscreen_layer);
    }
    break;
  }
  case EOM_VK_DESTROY_SURFACE: {
    uintptr_t instance = handle_lookup(a[0], EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_surface = handle_lookup_child(a[1], EOM_VK_HANDLE_SURFACE, (uintptr_t)a[0]);
    if (!instance || !native_surface || a[2]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_destroy_surface_fn destroy_surface =
        (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
    if (!destroy_surface) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    uintptr_t view = handle_auxiliary((uintptr_t)a[1], EOM_VK_HANDLE_SURFACE);
    destroy_surface(instance, (VkSurfaceKHR)native_surface, NULL);
    if (view)
      eom_macos_window_destroy_metal_view((void *)view);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[1])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_QUEUE_FAMILY_PROPERTIES: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!physical || !instance || !a[1] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* The input count is undefined when pProperties is NULL. */
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[1], sizeof(capacity));
    if (capacity > EOM_VK_MAX_DEVICES)
      capacity = EOM_VK_MAX_DEVICES;
    /* Some callers pass an oversized count for a smaller buffer: shrink to
     * what is actually mapped instead of failing the whole query. */
    if (a[2])
      while (capacity &&
             !eom_opencl_guest_range((uintptr_t)a[2],
                                      capacity * sizeof(VkQueueFamilyProperties), 1))
        capacity--;
    vk_get_queue_family_properties_fn get_properties =
        (vk_get_queue_family_properties_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    if (!get_properties) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkQueueFamilyProperties native[EOM_VK_MAX_DEVICES];
    uint32_t count = a[2] ? capacity : 0;
    get_properties((VkPhysicalDevice)physical, &count, a[2] ? native : NULL);
    if (a[2]) {
      uint32_t copied = count < capacity ? count : capacity;
      memcpy((void *)(uintptr_t)a[2], native, copied * sizeof(native[0]));
      count = copied;
    }
    memcpy((void *)(uintptr_t)a[1], &count, sizeof(count));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_XCB_PRESENTATION_SUPPORT: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    if (!physical || !instance || !a[2] || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[2], 1, 0) ||
        !eom_opencl_guest_range((uintptr_t)a[4], sizeof(VkBool32), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_create_headless_surface_fn create_surface =
        (vk_create_headless_surface_fn)host_get_instance_proc_addr(instance,
                                                                   "vkCreateHeadlessSurfaceEXT");
    vk_create_metal_surface_fn create_metal =
        (vk_create_metal_surface_fn)host_get_instance_proc_addr(instance,
                                                                "vkCreateMetalSurfaceEXT");
    vk_destroy_surface_fn destroy_surface =
        (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
    vk_surface_support_fn get_support = (vk_surface_support_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    if ((!create_surface && !create_metal) || !destroy_surface || !get_support) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkSurfaceKHR surface = 0;
    void *offscreen_layer = NULL;
    if (create_surface) {
      eom_vk_headless_surface_create_info info = {.sType = EOM_VK_HEADLESS_SURFACE_S_TYPE};
      result = create_surface(instance, &info, NULL, &surface);
    } else {
      offscreen_layer = eom_macos_offscreen_metal_layer_create(64, 64);
      if (!offscreen_layer) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      VkMetalSurfaceCreateInfoEXT info = {
          .sType = EOM_VK_METAL_SURFACE_S_TYPE,
          .pLayer = offscreen_layer,
      };
      result = create_metal(instance, &info, NULL, &surface);
    }
    if (result == VK_SUCCESS) {
      VkBool32 supported = 0;
      result = get_support((VkPhysicalDevice)physical, (uint32_t)a[1], surface, &supported);
      destroy_surface(instance, surface, NULL);
      if (result == VK_SUCCESS)
        memcpy((void *)(uintptr_t)a[4], &supported, sizeof(supported));
    }
    if (offscreen_layer)
      eom_macos_window_destroy_metal_view(offscreen_layer);
    break;
  }
  case EOM_VK_GET_SURFACE_SUPPORT: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t surface = handle_lookup_child(a[2], EOM_VK_HANDLE_SURFACE, instance_token);
    if (!physical || !instance || !surface || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(VkBool32), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_surface_support_fn get_support = (vk_surface_support_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    if (!get_support) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkBool32 supported = 0;
    result =
        get_support((VkPhysicalDevice)physical, (uint32_t)a[1], (VkSurfaceKHR)surface, &supported);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[VULKAN] surface support family=%u supported=%u result=%d\n",
              (unsigned)a[1], (unsigned)supported, (int)result);
    memcpy((void *)(uintptr_t)a[3], &supported, sizeof(supported));
    break;
  }
  case EOM_VK_GET_SURFACE_CAPABILITIES: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t surface = handle_lookup_child(a[1], EOM_VK_HANDLE_SURFACE, instance_token);
    if (!physical || !instance || !surface || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkSurfaceCapabilitiesKHR), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_surface_capabilities_fn get_capabilities =
        (vk_surface_capabilities_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (!get_capabilities) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkSurfaceCapabilitiesKHR capabilities;
    result = get_capabilities((VkPhysicalDevice)physical, (VkSurfaceKHR)surface, &capabilities);
    uint64_t x11_window = handle_x11_window((uintptr_t)a[1]);
    if (result == VK_SUCCESS && x11_window) {
      uint32_t width = 0, height = 0;
      if (!eom_x11_window_bounds(x11_window, &width, &height)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      capabilities.currentExtent = (VkExtent2D){width, height};
      if (capabilities.minImageExtent.width > width)
        capabilities.minImageExtent.width = width;
      if (capabilities.minImageExtent.height > height)
        capabilities.minImageExtent.height = height;
      if (capabilities.maxImageExtent.width < width)
        capabilities.maxImageExtent.width = width;
      if (capabilities.maxImageExtent.height < height)
        capabilities.maxImageExtent.height = height;
    }
    if (result == VK_SUCCESS)
      memcpy((void *)(uintptr_t)a[2], &capabilities, sizeof(capabilities));
    break;
  }
  case EOM_VK_GET_SURFACE_FORMATS:
  case EOM_VK_GET_SURFACE_PRESENT_MODES: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t surface = handle_lookup_child(a[1], EOM_VK_HANDLE_SURFACE, instance_token);
    if (!physical || !instance || !surface || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* The input count is undefined when pFormats/pModes is NULL. */
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[2], sizeof(capacity));
    size_t item_size = request.operation == EOM_VK_GET_SURFACE_FORMATS ? sizeof(VkSurfaceFormatKHR)
                                                                       : sizeof(uint32_t);
    if (capacity > EOM_VK_MAX_SURFACE_ITEMS)
      capacity = EOM_VK_MAX_SURFACE_ITEMS;
    if (a[3] && !eom_opencl_guest_range((uintptr_t)a[3], capacity * item_size, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (request.operation == EOM_VK_GET_SURFACE_FORMATS) {
      vk_surface_formats_fn enumerate = (vk_surface_formats_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
      if (!enumerate) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      VkSurfaceFormatKHR values[EOM_VK_MAX_SURFACE_ITEMS];
      uint32_t count = a[3] ? capacity : 0;
      result = enumerate((VkPhysicalDevice)physical, (VkSurfaceKHR)surface, &count,
                         a[3] ? values : NULL);
      if (a[3] && (result == VK_SUCCESS || result == VK_INCOMPLETE)) {
        /* The bridge can only present these formats (readback path), so do
         * not advertise formats it would have to reject later. */
        uint32_t kept = 0;
        for (uint32_t k = 0; k < count && k < capacity; k++)
          if (values[k].format == 44 || values[k].format == 50 ||
              values[k].format == 37 || values[k].format == 43)
            values[kept++] = values[k];
        if (kept)
          count = kept;
      }
      if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
        uint32_t copied = a[3] ? (count < capacity ? count : capacity) : count;
        if (a[3])
          memcpy((void *)(uintptr_t)a[3], values, copied * sizeof(values[0]));
        if (a[3] && count > capacity)
          result = VK_INCOMPLETE;
        count = copied;
        memcpy((void *)(uintptr_t)a[2], &count, sizeof(count));
      }
    } else {
      vk_surface_present_modes_fn enumerate =
          (vk_surface_present_modes_fn)host_get_instance_proc_addr(
              instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");
      if (!enumerate) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      uint32_t values[EOM_VK_MAX_SURFACE_ITEMS];
      uint32_t count = EOM_VK_MAX_SURFACE_ITEMS;
      result = enumerate((VkPhysicalDevice)physical, (VkSurfaceKHR)surface, &count, values);
      if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
        /* Shared-presentable-image modes need vkGetSwapchainStatusKHR and a
         * presentation engine that keeps the image shared; the bridge has
         * neither, so never advertise them (VK_KHR_shared_presentable_image
         * is not in the guest extension allowlist either). */
        uint32_t kept = 0;
        for (uint32_t k = 0; k < count; ++k)
          if (values[k] != EOM_VK_PRESENT_MODE_SHARED_DEMAND_REFRESH &&
              values[k] != EOM_VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH)
            values[kept++] = values[k];
        count = kept;
        uint32_t copied = a[3] ? (count < capacity ? count : capacity) : count;
        if (a[3])
          memcpy((void *)(uintptr_t)a[3], values, copied * sizeof(values[0]));
        if (a[3] && count > capacity)
          result = VK_INCOMPLETE;
        count = copied;
        memcpy((void *)(uintptr_t)a[2], &count, sizeof(count));
      }
    }
    break;
  }
  case EOM_VK_CREATE_DEVICE: {
    uintptr_t physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    if (!physical || !instance_token || a[2] || !a[1] || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkDeviceCreateInfo), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkDeviceCreateInfo guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (getenv("EOM_VULKAN_TRACE")) {
      fprintf(stderr,
              "[VULKAN] device request type=%u flags=%u queues=%u layers=%u extensions=%u "
              "legacy-features=%p\n",
              guest_info.sType, guest_info.flags, guest_info.queueCreateInfoCount,
              guest_info.enabledLayerCount, guest_info.enabledExtensionCount,
              guest_info.pEnabledFeatures);
      struct {
        uint32_t type;
        const void *next;
      } header;
      const void *next = guest_info.pNext;
      for (unsigned i = 0; next && i < 12; ++i) {
        if (!eom_opencl_guest_range((uintptr_t)next, sizeof(header), 0))
          break;
        memcpy(&header, next, sizeof(header));
        fprintf(stderr, "[VULKAN] device pNext type=%u\n", header.type);
        next = header.next;
      }
    }
    if (guest_info.sType != EOM_VK_DEVICE_CREATE_S_TYPE || guest_info.flags ||
        !guest_info.queueCreateInfoCount ||
        guest_info.queueCreateInfoCount > EOM_VK_MAX_QUEUE_INFOS ||
        !guest_info.pQueueCreateInfos ||
        guest_info.enabledLayerCount || guest_info.enabledExtensionCount > 16 ||
        (guest_info.enabledExtensionCount &&
         (!guest_info.ppEnabledExtensionNames ||
          !eom_opencl_guest_range((uintptr_t)guest_info.ppEnabledExtensionNames,
                                  guest_info.enabledExtensionCount * sizeof(char *), 0))) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pQueueCreateInfos,
                                (uint64_t)guest_info.queueCreateInfoCount *
                                    sizeof(VkDeviceQueueCreateInfo),
                                0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* Pass the feature chain through: every struct is a standard Vulkan
     * structure the host driver understands, and guest memory is host
     * memory. Validate each header before letting the driver walk it. */
    if (guest_info.pNext && !guest_struct_chain_ok((uintptr_t)guest_info.pNext)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkBool32 features[55];
    if (guest_info.pEnabledFeatures) {
      if (!eom_opencl_guest_range((uintptr_t)guest_info.pEnabledFeatures, sizeof(features), 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memcpy(features, guest_info.pEnabledFeatures, sizeof(features));
      guest_info.pEnabledFeatures = features;
    }
    VkDeviceQueueCreateInfo queue_infos[EOM_VK_MAX_QUEUE_INFOS];
    memcpy(queue_infos, guest_info.pQueueCreateInfos,
           (size_t)guest_info.queueCreateInfoCount * sizeof(queue_infos[0]));
    for (uint32_t q = 0; q < guest_info.queueCreateInfoCount; ++q) {
      VkDeviceQueueCreateInfo *qi = &queue_infos[q];
      if (qi->sType != EOM_VK_DEVICE_QUEUE_S_TYPE || qi->pNext || qi->flags ||
          !qi->queueCount || qi->queueCount > 16 || !qi->pQueuePriorities ||
          !eom_opencl_guest_range((uintptr_t)qi->pQueuePriorities,
                                  qi->queueCount * sizeof(float), 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED)
      break;
    const char *extension_names[16];
    const char *const *guest_extensions = guest_info.ppEnabledExtensionNames;
    for (uint32_t i = 0; i < guest_info.enabledExtensionCount; ++i) {
      if (!eom_opencl_guest_range((uintptr_t)&guest_extensions[i], sizeof(char *), 0) ||
          !guest_string((uintptr_t)guest_extensions[i])) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      extension_names[i] = guest_extensions[i];
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED)
      break;
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!instance || !host_create_device) {
      result = VK_ERROR_INCOMPATIBLE_DRIVER;
      break;
    }
    /* The bridge resolves DRM PRIME fds through MoltenVK's
     * VK_EXT_metal_objects; enable it internally when the driver has it so
     * guest applications do not need to know about the transport. Guest
     * extensions the host ICD does not implement are dropped here: the guest
     * shim implements their entry points itself (external memory import). */
    uint32_t extension_count = guest_info.enabledExtensionCount;
    /* Shared-presentable-image and present-wait extensions are dropped even
     * when the guest asks for them: the bridge has no entry points for them
     * and cannot back their semantics. */
    {
      uint32_t kept = 0;
      for (uint32_t i = 0; i < extension_count; ++i) {
        if (extension_unimplemented(extension_names[i])) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr, "[VULKAN] dropping unimplemented %s\n", extension_names[i]);
          continue;
        }
        extension_names[kept++] = extension_names[i];
      }
      extension_count = kept;
    }
    if (extension_count < 16) {
      typedef VkResult (*enumerate_ext_fn)(uintptr_t, const char *, uint32_t *,
                                           eom_vk_extension_properties *);
      enumerate_ext_fn enumerate_ext = (enumerate_ext_fn)host_get_instance_proc_addr(
          instance, "vkEnumerateDeviceExtensionProperties");
      eom_vk_extension_properties host_extensions[256];
      uint32_t host_count = 256;
      int have_host_list = 0;
      if (enumerate_ext) {
        VkResult enumerated = enumerate_ext((uintptr_t)physical, NULL, &host_count,
                                            host_extensions);
        have_host_list = enumerated == VK_SUCCESS || enumerated == VK_INCOMPLETE ||
                         host_count != 256;
      }
      int have_metal_objects = 0, have_external_memory_host = 0;
      for (uint32_t i = 0; i < extension_count; ++i) {
        if (!strcmp(extension_names[i], EOM_VK_METAL_OBJECTS_EXTENSION))
          have_metal_objects = 1;
        if (!strcmp(extension_names[i], "VK_EXT_external_memory_host"))
          have_external_memory_host = 1;
      }
      if (have_host_list) {
        for (uint32_t i = 0; i < host_count && i < 256; ++i) {
          if (!have_metal_objects && !strcmp(host_extensions[i].name,
                                             EOM_VK_METAL_OBJECTS_EXTENSION)) {
            if (extension_count < 16)
              extension_names[extension_count++] = EOM_VK_METAL_OBJECTS_EXTENSION;
            have_metal_objects = 1;
            if (getenv("EOM_VULKAN_TRACE"))
              fprintf(stderr, "[VULKAN] enabling %s internally\n",
                      EOM_VK_METAL_OBJECTS_EXTENSION);
          }
          if (!have_external_memory_host &&
              !strcmp(host_extensions[i].name, "VK_EXT_external_memory_host")) {
            if (extension_count < 16)
              extension_names[extension_count++] = "VK_EXT_external_memory_host";
            have_external_memory_host = 1;
            if (getenv("EOM_VULKAN_TRACE"))
              fprintf(stderr, "[VULKAN] enabling VK_EXT_external_memory_host internally\n");
          }
        }
      }
      host_has_metal_objects = have_metal_objects;
      host_has_external_memory_host = have_external_memory_host;
      if (have_host_list) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < extension_count; ++i) {
          int present = 0;
          for (uint32_t j = 0; j < host_count && j < 256; ++j)
            if (!strcmp(extension_names[i], host_extensions[j].name)) {
              present = 1;
              break;
            }
          if (present) {
            extension_names[kept++] = extension_names[i];
          } else if (getenv("EOM_VULKAN_TRACE")) {
            fprintf(stderr, "[VULKAN] guest extension %s is virtualized (host lacks it)\n",
                    extension_names[i]);
          }
        }
        extension_count = kept;
      }
    }
    guest_info.pQueueCreateInfos = queue_infos;
    guest_info.ppEnabledLayerNames = NULL;
    guest_info.ppEnabledExtensionNames =
        extension_count ? extension_names : NULL;
    guest_info.enabledExtensionCount = extension_count;
    VkDevice native_device = NULL;
    result = host_create_device((VkPhysicalDevice)physical, &guest_info, NULL, &native_device);
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_device, EOM_VK_HANDLE_LOGICAL_DEVICE, instance_token);
      if (!token) {
        vk_destroy_device_fn destroy_device =
            (vk_destroy_device_fn)host_get_instance_proc_addr(instance, "vkDestroyDevice");
        if (destroy_device)
          destroy_device(native_device, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        memcpy((void *)(uintptr_t)a[3], &token, sizeof(token));
      }
    }
    break;
  }
  case EOM_VK_DESTROY_DEVICE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || a[1]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_destroy_device_fn destroy_device =
        (vk_destroy_device_fn)host_get_instance_proc_addr(instance, "vkDestroyDevice");
    if (!destroy_device) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance,
                                                                "vkGetDeviceProcAddr");
    {
      typedef void (*destroy_obj_fn)(void *, void *, const void *);
      destroy_obj_fn destroy_fb =
          get_device_proc
              ? (destroy_obj_fn)get_device_proc((VkDevice)native_device, "vkDestroyFramebuffer")
              : NULL;
      destroy_obj_fn destroy_pass =
          get_device_proc
              ? (destroy_obj_fn)get_device_proc((VkDevice)native_device, "vkDestroyRenderPass")
              : NULL;
      unsigned keep = 0;
      for (unsigned i = 0; i < dynamic_pass_count; ++i) {
        if (dynamic_passes[i].device == native_device) {
          if (destroy_fb)
            destroy_fb((void *)native_device, (void *)dynamic_passes[i].framebuffer, NULL);
          if (destroy_pass)
            destroy_pass((void *)native_device, (void *)dynamic_passes[i].render_pass, NULL);
        } else {
          dynamic_passes[keep++] = dynamic_passes[i];
        }
      }
      dynamic_pass_count = keep;
    }
    stage_bind_teardown((uintptr_t)native_device, get_device_proc);
    stage_rings_destroy((uintptr_t)native_device, 0);
    destroy_device((VkDevice)native_device, NULL);
    imports_clear_device((uintptr_t)a[0]);
    image_states_clear_device((uintptr_t)a[0]);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[0] || handles[i].parent == (uintptr_t)a[0])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_DEVICE_QUEUE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_queue_fn get_queue =
        (vk_get_device_queue_fn)host_get_instance_proc_addr(instance, "vkGetDeviceQueue");
    if (!get_queue) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkQueue native_queue = NULL;
    get_queue((VkDevice)native_device, (uint32_t)a[1], (uint32_t)a[2], &native_queue);
    uintptr_t token =
        native_queue ? handle_insert((uintptr_t)native_queue, EOM_VK_HANDLE_QUEUE, (uintptr_t)a[0])
                     : 0;
    if (native_queue && !token) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
    }
    if (token)
      handle_set_auxiliary(token, EOM_VK_HANDLE_QUEUE, (uintptr_t)a[1]);
    memcpy((void *)(uintptr_t)a[3], &token, sizeof(uint64_t));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CREATE_SWAPCHAIN: {
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-SWAP] enter dev=%#llx info=%#llx alloc=%#llx out=%#llx\n",
              (unsigned long long)a[0], (unsigned long long)a[1],
              (unsigned long long)a[2], (unsigned long long)a[3]);
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || a[2] || !a[1] || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkSwapchainCreateInfoKHR), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(uint64_t), 1)) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr,
                "[VK-SWAP] early-reject dev=%d inst=%d alloc=%#llx info=%#llx out=%#llx\n",
                native_device != 0, instance != 0, (unsigned long long)a[2],
                (unsigned long long)a[1], (unsigned long long)a[3]);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkSwapchainCreateInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    uintptr_t surface_token = (uintptr_t)guest_info.surface;
    uintptr_t native_surface =
        handle_lookup_child(surface_token, EOM_VK_HANDLE_SURFACE, instance_token);
    if (guest_info.sType != EOM_VK_SWAPCHAIN_CREATE_S_TYPE ||
        guest_info.flags || !native_surface || !guest_info.minImageCount ||
        guest_info.minImageCount > EOM_VK_MAX_SURFACE_ITEMS || !guest_info.imageExtent.width ||
        !guest_info.imageExtent.height || !guest_info.imageArrayLayers ||
        guest_info.imageArrayLayers > 1 || !guest_info.imageUsage ||
        guest_info.imageSharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        guest_info.presentMode == EOM_VK_PRESENT_MODE_SHARED_DEMAND_REFRESH ||
        guest_info.presentMode == EOM_VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr,
                "[VK-SWAP] reject type=%u flags=%u surface=%d min=%u extent=%ux%u layers=%u "
                "usage=%#x sharing=%u\n",
                guest_info.sType, guest_info.flags, native_surface != 0,
                guest_info.minImageCount, guest_info.imageExtent.width,
                guest_info.imageExtent.height, guest_info.imageArrayLayers,
                guest_info.imageUsage, guest_info.imageSharingMode);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* Exclusive sharing ignores the queue-family list, and an old swapchain
     * is only a driver hint: drop both rather than rejecting the app. */
    guest_info.queueFamilyIndexCount = 0;
    guest_info.pQueueFamilyIndices = NULL;
    /* Keep oldSwapchain: the headless surface allows a single swapchain at a
     * time, and dropping it makes recreation fail with
     * VK_ERROR_NATIVE_WINDOW_IN_USE_KHR after a resize. */
    guest_info.oldSwapchain =
        guest_info.oldSwapchain
            ? (VkSwapchainKHR)handle_lookup_child((uint64_t)guest_info.oldSwapchain,
                                                  EOM_VK_HANDLE_SWAPCHAIN, (uintptr_t)a[0])
            : 0;
    if (eom_macos_offscreen_metal_layer_resize(
            (void *)handle_auxiliary(surface_token, EOM_VK_HANDLE_SURFACE),
            guest_info.imageExtent.width, guest_info.imageExtent.height)) {
      /* CAMetalLayer accepts at most three drawables. */
      if (guest_info.minImageCount > 3)
        guest_info.minImageCount = 3;
    }
    eom_vk_image_format_list format_list;
    uint32_t formats[32];
    if (guest_info.pNext) {
      /* The image-format list is a hint; drop any chain the bridge does not
       * model instead of failing swapchain creation. */
      if (copy_image_format_list(guest_info.pNext, &format_list, formats))
        guest_info.pNext = &format_list;
      else
        guest_info.pNext = NULL;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_create_swapchain_fn create_swapchain =
        get_device_proc ? (vk_create_swapchain_fn)get_device_proc((VkDevice)native_device,
                                                                  "vkCreateSwapchainKHR")
                        : NULL;
    if (!create_swapchain) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    guest_info.surface = (VkSurfaceKHR)native_surface;
    if (getenv("ELFONMAC_DEBUG")) {
      fprintf(stderr,
              "[VK-SWAP] want minImages=%u format=%u colorspace=%u extent=%ux%u layers=%u "
              "usage=%#x sharing=%u preTransform=%#x compositeAlpha=%#x presentMode=%u "
              "clipped=%u\n",
              guest_info.minImageCount, guest_info.imageFormat, guest_info.imageColorSpace,
              guest_info.imageExtent.width, guest_info.imageExtent.height,
              guest_info.imageArrayLayers, guest_info.imageUsage, guest_info.imageSharingMode,
              guest_info.preTransform, guest_info.compositeAlpha, guest_info.presentMode,
              guest_info.clipped);
      uintptr_t phys = 0;
      for (size_t h = 0; h < EOM_VK_HANDLE_CAPACITY; h++)
        if (handles[h].token && handles[h].type == EOM_VK_HANDLE_PHYSICAL_DEVICE &&
            handles[h].parent == instance_token) {
          phys = handle_lookup(handles[h].token, EOM_VK_HANDLE_PHYSICAL_DEVICE);
          break;
        }
      if (phys) {
        uint32_t caps[64] = {0};
        typedef int32_t (*caps_fn)(void *, void *, void *);
        caps_fn get_caps = (caps_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        typedef int32_t (*fmt_fn)(void *, void *, uint32_t *, void *);
        fmt_fn get_fmts = (fmt_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
        fmt_fn get_modes = (fmt_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");
        if (get_caps)
          get_caps((void *)phys, (void *)native_surface, caps);
        uint32_t nfmt = 0;
        if (get_fmts)
          get_fmts((void *)phys, (void *)native_surface, &nfmt, NULL);
        uint32_t fmts[8][2] = {{0}};
        if (nfmt > 8)
          nfmt = 8;
        if (get_fmts && nfmt)
          get_fmts((void *)phys, (void *)native_surface, &nfmt, fmts);
        uint32_t nmodes = 0;
        if (get_modes)
          get_modes((void *)phys, (void *)native_surface, &nmodes, NULL);
        uint32_t modes[8] = {0};
        if (nmodes > 8)
          nmodes = 8;
        if (get_modes && nmodes)
          get_modes((void *)phys, (void *)native_surface, &nmodes, modes);
        /* VkSurfaceCapabilitiesKHR order: minImageCount, maxImageCount,
         * currentExtent, minImageExtent, maxImageExtent, maxImageArrayLayers,
         * supportedTransforms, currentTransform, supportedCompositeAlpha,
         * supportedUsageFlags. */
        fprintf(stderr,
                "[VK-SWAP] caps min=%u max=%u current=%ux%u minExt=%ux%u maxExt=%ux%u "
                "layers=%u transform=%u alpha=%#x usage=%#x formats=%u first=(%u,%u) modes=%u "
                "first=%u\n",
                caps[0], caps[1], caps[2], caps[3], caps[4], caps[5], caps[6], caps[7], caps[8],
                caps[10], caps[11], caps[12], nfmt, fmts[0][0], fmts[0][1], nmodes, modes[0]);
        fprintf(stderr, "[VK-SWAP] modes:");
        for (uint32_t q = 0; q < nmodes; q++)
          fprintf(stderr, " %u", modes[q]);
        fprintf(stderr, " transforms=%#x\n", caps[9]);
      }
    }
    VkSwapchainKHR native_swapchain = 0;
    result = create_swapchain((VkDevice)native_device, &guest_info, NULL, &native_swapchain);
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_swapchain, EOM_VK_HANDLE_SWAPCHAIN, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_swapchain_fn destroy_swapchain = (vk_destroy_swapchain_fn)get_device_proc(
            (VkDevice)native_device, "vkDestroySwapchainKHR");
        if (destroy_swapchain)
          destroy_swapchain((VkDevice)native_device, native_swapchain, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        uint64_t x11_window = handle_x11_window(surface_token);
        handle_set_x11_window(token, x11_window);
        if (handle_metadata(surface_token, EOM_VK_HANDLE_SURFACE))
          handle_set_metadata(token, EOM_VK_HANDLE_SWAPCHAIN, 1);
        handle_set_extent(token, guest_info.imageExtent.width, guest_info.imageExtent.height);
        handle_set_format(token, guest_info.imageFormat);
        memcpy((void *)(uintptr_t)a[3], &token, sizeof(token));
      }
    }
    break;
  }
  case EOM_VK_GET_SWAPCHAIN_IMAGES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_swapchain =
        handle_lookup_child(a[1], EOM_VK_HANDLE_SWAPCHAIN, (uintptr_t)a[0]);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !native_swapchain || !instance || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[2], sizeof(capacity));
    if (a[3] &&
        (!capacity || capacity > 64 ||
         !eom_opencl_guest_range((uintptr_t)a[3], (size_t)capacity * sizeof(uint64_t), 1))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_get_swapchain_images_fn get_images =
        get_device_proc ? (vk_get_swapchain_images_fn)get_device_proc((VkDevice)native_device,
                                                                      "vkGetSwapchainImagesKHR")
                        : NULL;
    if (!get_images) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    if (!a[3]) {
      result =
          get_images((VkDevice)native_device, (VkSwapchainKHR)native_swapchain, &capacity, NULL);
      if (result == VK_SUCCESS || result == VK_INCOMPLETE)
        memcpy((void *)(uintptr_t)a[2], &capacity, sizeof(capacity));
      break;
    }
    uint64_t native_images[64] = {0};
    uint32_t image_count = capacity;
    result = get_images((VkDevice)native_device, (VkSwapchainKHR)native_swapchain, &image_count,
                        native_images);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
      break;
    uint64_t guest_images[64] = {0};
    for (uint32_t i = 0; i < image_count; ++i) {
      guest_images[i] =
          handle_insert((uintptr_t)native_images[i], EOM_VK_HANDLE_IMAGE, (uintptr_t)a[1]);
      if (!guest_images[i]) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        break;
      }
      /* Presentation engine ownership until a bridge operation moves it. */
      (void)handle_image_layout((uintptr_t)a[1], i, 1, 1000001002);
    }
    memcpy((void *)(uintptr_t)a[2], &image_count, sizeof(image_count));
    memcpy((void *)(uintptr_t)a[3], guest_images, (size_t)image_count * sizeof(uint64_t));
    break;
  }
  case EOM_VK_TEST_CLEAR_READBACK_XLIB: {
    if (a[3] > UINT32_MAX) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    result = test_clear_readback_xlib((uintptr_t)a[0], (uintptr_t)a[1], (uintptr_t)a[2],
                                      (uint32_t)a[3], (uintptr_t)a[4], (uintptr_t)a[5]);
    break;
  }
  case EOM_VK_DESTROY_SWAPCHAIN: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_swapchain =
        handle_lookup_child(a[1], EOM_VK_HANDLE_SWAPCHAIN, (uintptr_t)a[0]);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !native_swapchain || !instance || a[2]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_destroy_swapchain_fn destroy_swapchain =
        get_device_proc ? (vk_destroy_swapchain_fn)get_device_proc((VkDevice)native_device,
                                                                   "vkDestroySwapchainKHR")
                        : NULL;
    if (!destroy_swapchain) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    stage_bind_teardown((uintptr_t)native_device, get_device_proc);
    stage_rings_destroy((uintptr_t)native_device, (uintptr_t)native_swapchain);
    destroy_swapchain((VkDevice)native_device, (VkSwapchainKHR)native_swapchain, NULL);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[1] ||
          (handles[i].type == EOM_VK_HANDLE_IMAGE && handles[i].parent == (uintptr_t)a[1]))
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_QUEUE_PRESENT: {
    uintptr_t native_queue = handle_lookup(a[0], EOM_VK_HANDLE_QUEUE);
    uintptr_t device_token = handle_parent(a[0], EOM_VK_HANDLE_QUEUE);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_queue || !native_device || !instance || !a[1] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkPresentInfoKHR), 0)) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr, "[VK-PRES] early-reject q=%d dev=%d inst=%d info=%#llx\n",
                native_queue != 0, native_device != 0, instance != 0,
                (unsigned long long)a[1]);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkPresentInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_PRESENT_INFO_KHR ||
        !guest_info.swapchainCount ||
        guest_info.swapchainCount > EOM_VK_MAX_PRESENT_SWAPCHAINS ||
        !guest_info.pSwapchains || !guest_info.pImageIndices ||
        guest_info.waitSemaphoreCount > EOM_VK_MAX_PRESENT_WAITS ||
        (guest_info.waitSemaphoreCount && !guest_info.pWaitSemaphores) ||
        (guest_info.waitSemaphoreCount &&
         !eom_opencl_guest_range((uintptr_t)guest_info.pWaitSemaphores,
                                 (uint64_t)guest_info.waitSemaphoreCount * sizeof(uint64_t), 0)) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pSwapchains,
                                (uint64_t)guest_info.swapchainCount * sizeof(uint64_t), 0) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pImageIndices,
                                (uint64_t)guest_info.swapchainCount * sizeof(uint32_t), 0) ||
        (guest_info.pResults &&
         !eom_opencl_guest_range((uintptr_t)guest_info.pResults,
                                 (uint64_t)guest_info.swapchainCount * sizeof(VkResult), 0)) ||
        !present_pnext_validate(guest_info.pNext, guest_info.swapchainCount)) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr,
                "[VK-PRES] reject type=%u next=%p waits=%u sem=%#llx chains=%u sw=%#llx "
                "idx=%#llx res=%#llx\n",
                guest_info.sType, guest_info.pNext, guest_info.waitSemaphoreCount,
                (unsigned long long)(uintptr_t)guest_info.pWaitSemaphores,
                guest_info.swapchainCount, (unsigned long long)(uintptr_t)guest_info.pSwapchains,
                (unsigned long long)(uintptr_t)guest_info.pImageIndices,
                (unsigned long long)(uintptr_t)guest_info.pResults);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkSwapchainKHR guest_swapchains[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    uint32_t image_indices[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    VkSwapchainKHR native_swapchains[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    int swapchain_is_x11[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    int swapchain_is_wayland[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    uint32_t x11_count = 0;
    uint32_t wayland_count = 0;
    int invalid = 0;
    for (uint32_t s = 0; s < guest_info.swapchainCount && !invalid; ++s) {
      memcpy(&guest_swapchains[s],
             (const uint8_t *)(uintptr_t)guest_info.pSwapchains + s * sizeof(uint64_t),
             sizeof(guest_swapchains[s]));
      memcpy(&image_indices[s],
             (const uint8_t *)(uintptr_t)guest_info.pImageIndices + s * sizeof(uint32_t),
             sizeof(image_indices[s]));
      uintptr_t native_swapchain =
          handle_lookup_child(guest_swapchains[s], EOM_VK_HANDLE_SWAPCHAIN, device_token);
      if (!native_swapchain || !handle_image(guest_swapchains[s], image_indices[s])) {
        invalid = 1;
        break;
      }
      native_swapchains[s] = (VkSwapchainKHR)native_swapchain;
      uint64_t x11_window = 0;
      uint32_t x11_width = 0, x11_height = 0;
      swapchain_is_x11[s] =
          handle_x11_extent(guest_swapchains[s], &x11_window, &x11_width, &x11_height) ? 1 : 0;
      x11_count += (uint32_t)swapchain_is_x11[s];
      swapchain_is_wayland[s] =
          handle_metadata(guest_swapchains[s], EOM_VK_HANDLE_SWAPCHAIN) ? 1 : 0;
      wayland_count += (uint32_t)swapchain_is_wayland[s];
    }
    uint64_t wait_semaphores[EOM_VK_MAX_PRESENT_WAITS];
    uint32_t wait_count = 0;
    for (uint32_t i = 0; i < guest_info.waitSemaphoreCount && !invalid; ++i) {
      uint64_t guest_semaphore;
      memcpy(&guest_semaphore,
             (const uint8_t *)(uintptr_t)guest_info.pWaitSemaphores + i * sizeof(uint64_t),
             sizeof(guest_semaphore));
      uintptr_t native_semaphore =
          handle_lookup_child(guest_semaphore, EOM_VK_HANDLE_SEMAPHORE, device_token);
      if (!native_semaphore) {
        invalid = 1;
        break;
      }
      /* The same semaphore may be shared by several swapchains in the batch;
       * it is still waited exactly once. */
      int duplicate = 0;
      for (uint32_t k = 0; k < wait_count; ++k)
        if (wait_semaphores[k] == (uint64_t)native_semaphore)
          duplicate = 1;
      if (!duplicate)
        wait_semaphores[wait_count++] = (uint64_t)native_semaphore;
    }
    if (invalid) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr, "[VK-PRES] invalid swapchain/semaphore handle\n");
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_queue_present_fn present =
        get_device_proc
            ? (vk_queue_present_fn)get_device_proc((VkDevice)native_device, "vkQueuePresentKHR")
            : NULL;
    VkResult per_swapchain[EOM_VK_MAX_PRESENT_SWAPCHAINS];
    for (uint32_t s = 0; s < guest_info.swapchainCount; ++s)
      per_swapchain[s] = VK_SUCCESS;
    VkResult overall = VK_SUCCESS;
    if (x11_count) {
      /* The X11 path reads every image back and hands it to the presenter. A
       * single X11 swapchain can attach the batch waits to its staging copy;
       * with several swapchains (possibly sharing a wait semaphore) all waits
       * are consumed once up front instead. */
      int fold_waits = x11_count == 1 && guest_info.swapchainCount == 1 && wait_count > 0 &&
                       !getenv("EOM_VK_NO_FOLD_WAITS");
      VkResult waited = VK_SUCCESS;
      if (!fold_waits) {
        g_present_stats.consume_submits++;
        waited = present_consume_waits(native_device, native_queue, get_device_proc,
                                       wait_semaphores, wait_count);
      }
      if (waited != VK_SUCCESS) {
        overall = waited;
        for (uint32_t s = 0; s < guest_info.swapchainCount; ++s)
          per_swapchain[s] = waited;
      } else {
        for (uint32_t s = 0; s < guest_info.swapchainCount; ++s) {
          VkResult one = VK_ERROR_EXTENSION_NOT_PRESENT;
          if (swapchain_is_x11[s]) {
            one = present_swapchain_xlib(device_token, a[0], guest_swapchains[s],
                                         image_indices[s],
                                         fold_waits ? wait_semaphores : NULL,
                                         fold_waits ? wait_count : 0,
                                         NULL, 0);
          } else if (present) {
            VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                     .swapchainCount = 1,
                                     .pSwapchains = &native_swapchains[s],
                                     .pImageIndices = &image_indices[s]};
            one = present((VkQueue)native_queue, &info);
            eom_macos_window_pump();
          }
          per_swapchain[s] = one;
          overall = present_aggregate(overall, one);
        }
      }
    } else if (wayland_count == 1 && guest_info.swapchainCount == 1 && a[2]) {
      /* The guest owns the Wayland surface: read the image back into its
       * wl_shm buffer; it attaches and commits after this call returns. */
      VkResult one = VK_ERROR_INITIALIZATION_FAILED;
      if (eom_opencl_guest_range((uintptr_t)a[2], (uint64_t)a[3], 1)) {
        VkResult waited = wait_count ? present_consume_waits(
                                           native_device, native_queue, get_device_proc,
                                           wait_semaphores, wait_count)
                                     : VK_SUCCESS;
        one = waited == VK_SUCCESS
                  ? present_swapchain_xlib(device_token, a[0], guest_swapchains[0],
                                           image_indices[0], NULL, 0,
                                           (unsigned char *)(uintptr_t)a[2], a[3])
                  : waited;
      }
      per_swapchain[0] = one;
      overall = one;
    } else if (present) {
      /* No readback: one native present call preserves the Vulkan batch
       * contract (each wait semaphore consumed once, per-swapchain results). */
      VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                               .waitSemaphoreCount = wait_count,
                               .pWaitSemaphores = wait_count ? wait_semaphores : NULL,
                               .swapchainCount = guest_info.swapchainCount,
                               .pSwapchains = native_swapchains,
                               .pImageIndices = image_indices,
                               .pResults = per_swapchain};
      overall = present((VkQueue)native_queue, &info);
      eom_macos_window_pump();
      /* A batch-wide error leaves the per-swapchain entries that the driver
       * did not touch at their initial value. */
      if (overall < 0)
        for (uint32_t s = 0; s < guest_info.swapchainCount; ++s)
          if (per_swapchain[s] == VK_SUCCESS)
            per_swapchain[s] = overall;
    } else {
      overall = VK_ERROR_EXTENSION_NOT_PRESENT;
      for (uint32_t s = 0; s < guest_info.swapchainCount; ++s)
        per_swapchain[s] = overall;
    }
    if (guest_info.pResults)
      memcpy((void *)(uintptr_t)guest_info.pResults, per_swapchain,
             guest_info.swapchainCount * sizeof(VkResult));
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-PRES] batch chains=%u waits=%u unique=%u x11=%u aggregate=%d\n",
              guest_info.swapchainCount, guest_info.waitSemaphoreCount, wait_count, x11_count,
              overall);
    result = overall;
    break;
  }
  case EOM_VK_CREATE_SEMAPHORE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || a[2] || !a[1] || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkSemaphoreCreateInfo), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkSemaphoreCreateInfo info;
    memcpy(&info, (const void *)(uintptr_t)a[1], sizeof(info));
    if (info.sType != VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO || info.flags ||
        (info.pNext && !guest_struct_chain_ok((uintptr_t)info.pNext))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_create_semaphore_fn create =
        get_device_proc
            ? (vk_create_semaphore_fn)get_device_proc((VkDevice)native_device, "vkCreateSemaphore")
            : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    uint64_t native_semaphore = 0;
    result = create((VkDevice)native_device, &info, NULL, &native_semaphore);
    if (result == VK_SUCCESS) {
      uintptr_t token =
          handle_insert((uintptr_t)native_semaphore, EOM_VK_HANDLE_SEMAPHORE, (uintptr_t)a[0]);
      if (!token) {
        vk_destroy_semaphore_fn destroy =
            (vk_destroy_semaphore_fn)get_device_proc((VkDevice)native_device, "vkDestroySemaphore");
        if (destroy)
          destroy((VkDevice)native_device, native_semaphore, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        memcpy((void *)(uintptr_t)a[3], &token, sizeof(token));
      }
    }
    break;
  }
  case EOM_VK_DESTROY_SEMAPHORE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_semaphore =
        handle_lookup_child(a[1], EOM_VK_HANDLE_SEMAPHORE, (uintptr_t)a[0]);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !native_semaphore || !instance || a[2]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_destroy_semaphore_fn destroy =
        get_device_proc ? (vk_destroy_semaphore_fn)get_device_proc((VkDevice)native_device,
                                                                   "vkDestroySemaphore")
                        : NULL;
    if (!destroy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    destroy((VkDevice)native_device, native_semaphore, NULL);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[1])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_ACQUIRE_NEXT_IMAGE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_swapchain =
        handle_lookup_child(a[1], EOM_VK_HANDLE_SWAPCHAIN, (uintptr_t)a[0]);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_semaphore =
        a[3] ? handle_lookup_child(a[3], EOM_VK_HANDLE_SEMAPHORE, (uintptr_t)a[0]) : 0;
    if (!native_device || !native_swapchain || !instance || a[4] || !native_semaphore || !a[5] ||
        !eom_opencl_guest_range((uintptr_t)a[5], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* Window resized: in strict mode report it so the app recreates the
     * swapchain. By default the acquired image stays valid and is presented
     * scaled into the new window extent (see present_swapchain_xlib). */
    {
      uint64_t x11_window = 0;
      uint32_t swap_width = 0, swap_height = 0;
      if (handle_x11_extent(a[1], &x11_window, &swap_width, &swap_height)) {
        uint32_t window_width = 0, window_height = 0;
        int have_bounds = eom_x11_window_bounds(x11_window, &window_width, &window_height);
        if (!have_bounds ||
            (wsi_strict_resize() &&
             (window_width != swap_width || window_height != swap_height))) {
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[VULKAN] acquire out of date win=%#llx swapchain=%ux%u window=%ux%u\n",
                    (unsigned long long)x11_window, swap_width, swap_height, window_width,
                    window_height);
          result = EOM_VK_ERROR_OUT_OF_DATE_KHR;
          break;
        }
      }
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_acquire_next_image_fn acquire =
        get_device_proc ? (vk_acquire_next_image_fn)get_device_proc((VkDevice)native_device,
                                                                    "vkAcquireNextImageKHR")
                        : NULL;
    if (!acquire) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    uint32_t image_index = 0;
    result = acquire((VkDevice)native_device, (VkSwapchainKHR)native_swapchain, (uint64_t)a[2],
                     (uint64_t)native_semaphore, 0, &image_index);
    if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
      memcpy((void *)(uintptr_t)a[5], &image_index, sizeof(image_index));
    break;
  }
  case EOM_VK_CMD_COPY_BUFFER_TO_IMAGE: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_buffer = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    uintptr_t native_image = handle_lookup(a[2], EOM_VK_HANDLE_IMAGE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*copy_fn)(void *, void *, void *, uint32_t, uint32_t, const void *);
    copy_fn copy =
        get_device_proc ? (copy_fn)get_device_proc((VkDevice)native_device,
                                                   "vkCmdCopyBufferToImage") : NULL;
    if (!copy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_image_state *dst_state = image_state_find(a[2]);
    if (dst_state && dst_state->virtual_nv12) {
      uint32_t region_count = (uint32_t)a[4];
      const uint64_t *regions = (const uint64_t *)(uintptr_t)a[5];
      if (region_count > 16 ||
          (region_count &&
           (!regions || !eom_opencl_guest_range((uintptr_t)regions,
                                                (uint64_t)region_count * 56, 0)))) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      int bad = 0;
      for (uint32_t k = 0; k < region_count && !bad; k++) {
        const uint64_t *r = regions + (size_t)k * 7;
        uint32_t aspect = (uint32_t)r[2];
        int planes[2];
        unsigned plane_count = 0;
        if (aspect & EOM_VK_IMAGE_ASPECT_COLOR) {
          planes[plane_count++] = 0;
          planes[plane_count++] = 1;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_0) {
          planes[plane_count++] = 0;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_1) {
          planes[plane_count++] = 1;
        }
        if (!plane_count) {
          bad = 1;
          break;
        }
        for (unsigned p = 0; p < plane_count; p++) {
          uint64_t region[7];
          memcpy(region, r, sizeof(region));
          uint32_t plane_aspect = EOM_VK_IMAGE_ASPECT_COLOR;
          memcpy((char *)region + 16, &plane_aspect, 4);
          if (plane_count == 2 && planes[p] == 1) {
            /* COLOR copy of a multi-planar image: the UV plane follows the
             * Y plane in the buffer (as in the image->buffer path), and its
             * image offset/extent are in UV texels. */
            uint32_t w = (uint32_t)(r[5] >> 32);
            uint32_t h = (uint32_t)r[6];
            uint32_t x = (uint32_t)r[4];
            uint32_t y = (uint32_t)(r[4] >> 32);
            uint32_t row_length = (uint32_t)r[1];
            uint32_t image_height = (uint32_t)(r[1] >> 32);
            uint64_t y_bytes = (uint64_t)(row_length ? row_length : w) *
                               (image_height ? image_height : h);
            uint64_t offset = r[0] + y_bytes;
            memcpy((char *)region, &offset, 8);
            uint32_t px = x / 2, py = y / 2;
            uint64_t word = px | ((uint64_t)py << 32);
            memcpy((char *)region + 32, &word, 8);
            uint32_t pw = (w + 1) / 2;
            word = (r[5] & 0xffffffffull) | ((uint64_t)pw << 32);
            memcpy((char *)region + 40, &word, 8);
            uint32_t ph = (h + 1) / 2;
            word = ph | (r[6] & 0xffffffff00000000ull);
            memcpy((char *)region + 48, &word, 8);
          }
          copy((void *)native_cb, (void *)native_buffer,
               (void *)dst_state->plane_native[planes[p]], (uint32_t)a[3], 1, region);
        }
      }
      if (bad) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] NV12 virtual buffer-to-image copy unsupported aspect\n");
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
      result = VK_SUCCESS;
      break;
    }
    copy((void *)native_cb, (void *)native_buffer, (void *)native_image, (uint32_t)a[3],
         (uint32_t)a[4], (const void *)(uintptr_t)a[5]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_UPDATE_DESCRIPTOR_SETS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    uint32_t write_count = (uint32_t)a[1];
    const uint64_t *writes = (const uint64_t *)(uintptr_t)a[2];
    uint32_t copy_count = (uint32_t)a[3];
    const uint64_t *copies = (const uint64_t *)(uintptr_t)a[4];
    if (!native_device || !instance || write_count > 8 || copy_count > 8 ||
        (write_count && (!writes ||
                          !eom_opencl_guest_range((uintptr_t)writes, (uint64_t)write_count * 64, 0))) ||
        (copy_count && (!copies ||
                         !eom_opencl_guest_range((uintptr_t)copies, (uint64_t)copy_count * 56, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t local_writes[8][8];
    uint64_t local_copies[8][7];
    uint64_t img_pool[64][3];
    uint64_t buf_pool[64][3];
    uint64_t texel_pool[64];
    unsigned img_used = 0, buf_used = 0, texel_used = 0;
    int bad = 0;
    for (uint32_t k = 0; k < write_count && !bad; k++) {
      memcpy(local_writes[k], writes + (size_t)k * 8, 64);
      uint64_t raw_set = local_writes[k][2];
      local_writes[k][2] = (uint64_t)handle_lookup(local_writes[k][2], EOM_VK_HANDLE_DESCRIPTOR_SET);
      uint32_t count = (uint32_t)(local_writes[k][4] & 0xffffffffu);
      uint32_t type = (uint32_t)(local_writes[k][4] >> 32);
      if (!local_writes[k][2])
        bad = 1;
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr,
                "[VULKAN] desc write raw_set=%#llx set=%#llx binding=%u type=%u count=%u\n",
                (unsigned long long)raw_set, (unsigned long long)local_writes[k][2],
                (unsigned)local_writes[k][3], type, count);
      if (count > 32) {
        bad = 1;
        break;
      }
      const uint64_t *imgs = (const uint64_t *)(uintptr_t)local_writes[k][5];
      const uint64_t *bufs = (const uint64_t *)(uintptr_t)local_writes[k][6];
      if (count && imgs && (type <= 3 || type == 10)) {
        if (img_used + count > 64 ||
            !eom_opencl_guest_range((uintptr_t)imgs, (uint64_t)count * 24, 0)) {
          bad = 1;
          break;
        }
        for (uint32_t j = 0; j < count; j++) {
          const uint64_t *src = imgs + (size_t)j * 3;
          uint64_t *dst = img_pool[img_used++];
          memcpy(dst, src, 24);
          if (type == 0 || type == 1)
            dst[0] = (uint64_t)handle_lookup(src[0], EOM_VK_HANDLE_SAMPLER);
          dst[1] = (uint64_t)handle_lookup(src[1], EOM_VK_HANDLE_IMAGE_VIEW);
          /* A null sampler/view is legal with the nullDescriptor feature
           * (VK_EXT_robustness2), which Zink uses for unused bindings. */
          if ((type == 0 && !dst[0] && src[0]) ||
              ((type >= 1 && type <= 3) || type == 10) && !dst[1] && src[1])
            bad = 1;
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr,
                    "[VULKAN] img write type=%u sampler=%#llx view=%#llx layout=%#llx\n",
                    type, (unsigned long long)dst[0], (unsigned long long)dst[1],
                    (unsigned long long)dst[2]);
        }
        local_writes[k][5] = (uint64_t)(uintptr_t)img_pool[img_used - count];
      } else if (count && bufs && type >= 6 && type <= 9) {
        if (buf_used + count > 64 ||
            !eom_opencl_guest_range((uintptr_t)bufs, (uint64_t)count * 24, 0)) {
          bad = 1;
          break;
        }
        for (uint32_t j = 0; j < count; j++) {
          const uint64_t *src = bufs + (size_t)j * 3;
          uint64_t *dst = buf_pool[buf_used++];
          memcpy(dst, src, 24);
          dst[0] = (uint64_t)handle_lookup(src[0], EOM_VK_HANDLE_BUFFER);
          if (!dst[0] && src[0])
            bad = 1;
          if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr,
                    "[VULKAN] buf write type=%u buffer=%#llx offset=%#llx range=%#llx\n",
                    type, (unsigned long long)dst[0], (unsigned long long)dst[1],
                    (unsigned long long)dst[2]);
        }
        local_writes[k][6] = (uint64_t)(uintptr_t)buf_pool[buf_used - count];
      } else if (count && (type == 4 || type == 5)) {
        /* Uniform/storage texel buffers carry a VkBufferView array in
         * pTexelBufferView (word 7), not pBufferInfo. */
        const uint64_t *views = (const uint64_t *)(uintptr_t)local_writes[k][7];
        if (!views || texel_used + count > 64 ||
            !eom_opencl_guest_range((uintptr_t)views, (uint64_t)count * 8, 0)) {
          bad = 1;
          break;
        }
        for (uint32_t j = 0; j < count; j++) {
          texel_pool[texel_used] =
              (uint64_t)handle_lookup(views[j], EOM_VK_HANDLE_BUFFER_VIEW);
          if (!texel_pool[texel_used] && views[j])
            bad = 1;
          texel_used++;
        }
        local_writes[k][7] = (uint64_t)(uintptr_t)&texel_pool[texel_used - count];
      }
    }
    for (uint32_t k = 0; k < copy_count && !bad; k++) {
      memcpy(local_copies[k], copies + (size_t)k * 7, 56);
      local_copies[k][2] = (uint64_t)handle_lookup(local_copies[k][2], EOM_VK_HANDLE_DESCRIPTOR_SET);
      local_copies[k][4] = (uint64_t)handle_lookup(local_copies[k][4], EOM_VK_HANDLE_DESCRIPTOR_SET);
      if (!local_copies[k][2] || !local_copies[k][4])
        bad = 1;
    }
    if (bad) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*update_fn)(void *, uint32_t, const void *, uint32_t, const void *);
    update_fn update = get_device_proc ? (update_fn)get_device_proc((VkDevice)native_device,
                                                                    "vkUpdateDescriptorSets")
                                       : NULL;
    if (!update) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    update((void *)native_device, write_count, local_writes, copy_count, local_copies);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_MEMORY_PROPERTIES: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    void *out = (void *)(uintptr_t)a[1];
    if (!native_physical || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, sizeof(eom_vk_memory_properties), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* The guest picks a memory type index from this list and passes it back
     * to vkAllocateMemory, so it must be the real device's list. */
    eom_vk_get_physical_device_memory_properties_fn get_mp =
        (eom_vk_get_physical_device_memory_properties_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceMemoryProperties");
    if (!get_mp) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_memory_properties props = {0};
    get_mp(native_physical, &props);
    memcpy(out, &props, sizeof(props));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_MEMORY_FD_PROPERTIES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    eom_vk_memory_fd_properties *out = (eom_vk_memory_fd_properties *)(uintptr_t)a[2];
    struct eom_drm_descriptor descriptor;
    if (!native_device || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, sizeof(*out), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (read_drm_descriptor((int)a[1], &descriptor)) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr, "[VULKAN] memory fd rejected: fd=%lld\n", (long long)a[1]);
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    /* Native descriptors must resolve through the token registry before the
     * guest is told the fd is usable. */
    if (!(descriptor.flags & EOM_DRM_FLAG_CPU_PIXELS)) {
      void *frame = NULL, *surface = NULL;
      unsigned width = 0, height = 0;
      if (eom_video_token_retain_iosurface(descriptor.objects[0], &frame, &surface, &width,
                                          &height)) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] memory fd token %#llx not registered\n",
                  (unsigned long long)descriptor.objects[0]);
        result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
        break;
      }
      eom_video_token_release(frame);
    }
    uintptr_t physical = 0;
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].type == EOM_VK_HANDLE_PHYSICAL_DEVICE &&
          handles[i].parent == instance_token) {
        physical = handles[i].native;
        break;
      }
    uint32_t bits = 0;
    eom_vk_get_physical_device_memory_properties_fn get_mp =
        (eom_vk_get_physical_device_memory_properties_fn)host_get_instance_proc_addr(
            instance, "vkGetPhysicalDeviceMemoryProperties");
    if (physical && get_mp) {
      eom_vk_memory_properties props = {0};
      get_mp(physical, &props);
      uint32_t host_visible = 0, coherent = 0;
      for (uint32_t i = 0; i < props.memory_type_count && i < 32; ++i) {
        if (props.memory_types[i].property_flags & 0x2)
          host_visible |= 1u << i;
        if ((props.memory_types[i].property_flags & 0x6) == 0x6)
          coherent |= 1u << i;
      }
      bits = coherent ? coherent : host_visible;
    }
    if (!bits)
      bits = 0xffffffffu; /* no constraint reported: let the driver validate */
    out->s_type = EOM_VK_MEMORY_FD_PROPERTIES_S_TYPE;
    out->memory_type_bits = bits;
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_MEMORY_FD: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    int *out = (int *)(uintptr_t)a[2];
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, 32, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, sizeof(int), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t handle_type = (uint32_t)info[3];
    if ((uint32_t)info[0] != EOM_VK_MEMORY_GET_FD_INFO_S_TYPE ||
        (handle_type != 1 /* OPAQUE_FD */ && handle_type != EOM_VK_HANDLE_TYPE_DMA_BUF)) {
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    uint64_t memory_token = info[2];
    if (!handle_lookup_child(memory_token, EOM_VK_HANDLE_DEVICE_MEMORY, (uintptr_t)a[0])) {
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    eom_vk_import_record *record = import_find(memory_token);
    /* Only memories backed by an imported native frame can be re-exported:
     * the fd contract is a resolvable opaque token, and CPU-payload imports
     * have none. */
    if (!record || !record->frame || !record->width || !record->height) {
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    if (!record->export_token)
      record->export_token = eom_video_token_register((void *)(uintptr_t)record->frame,
                                                     record->width, record->height);
    if (!record->export_token) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
    }
    struct eom_drm_descriptor descriptor = {
        .magic = EOM_DRM_MAGIC,
        .abi = EOM_DRM_ABI,
        .kind = EOM_DRM_KIND_SURFACE,
        .pid = (uint32_t)getpid(),
        .fourcc = record->fourcc,
        .width = record->width,
        .height = record->height,
        .num_objects = 1,
        .num_planes = record->plane_pitch[1] ? 2u : 1u,
        .objects = {record->export_token},
    };
    uint32_t pitch0 =
        record->plane_pitch[0] ? (uint32_t)record->plane_pitch[0] : record->width;
    descriptor.planes[0].object = 0;
    descriptor.planes[0].offset = 0;
    descriptor.planes[0].pitch = pitch0;
    descriptor.planes[0].size = (uint64_t)pitch0 * record->height;
    if (descriptor.num_planes > 1) {
      uint64_t offset =
          record->plane_offset[1] ? record->plane_offset[1] : descriptor.planes[0].size;
      descriptor.planes[1].object = 0;
      descriptor.planes[1].offset = (uint32_t)offset;
      descriptor.planes[1].pitch = (uint32_t)record->plane_pitch[1];
      descriptor.planes[1].size =
          (uint64_t)record->plane_pitch[1] * (record->height / 2);
    }
    int fd = eom_drm_descriptor_create(&descriptor);
    if (fd < 0) {
      result = EOM_VK_ERROR_TOO_MANY_OBJECTS;
      break;
    }
    *out = fd;
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_image = handle_lookup(a[1], EOM_VK_HANDLE_IMAGE);
    void *out = (void *)(uintptr_t)a[2];
    eom_vk_image_state *state = image_state_find(a[1]);
    if (!native_device || !native_image || !out ||
        !eom_opencl_guest_range((uintptr_t)out, 24, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* Only images created with DRM tiling have a modifier; everything else
     * is refused instead of reporting a made-up linear modifier. */
    if (!state || !state->drm_import) {
      result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
      break;
    }
    struct {
      uint32_t s_type;
      uint32_t pad;
      uint64_t p_next;
      uint64_t modifier;
    } props = {EOM_VK_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_S_TYPE, 0, 0,
               EOM_VK_DRM_FORMAT_MOD_LINEAR};
    memcpy(out, &props, sizeof(props));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_PHYSICAL_DEVICE_FEATURES: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    void *out = (void *)(uintptr_t)a[1];
    if (!native_physical || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, sizeof(eom_vk_physical_device_features), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    typedef void (*get_features_fn)(VkPhysicalDevice, void *);
    get_features_fn get_features =
        (get_features_fn)host_get_instance_proc_addr(instance, "vkGetPhysicalDeviceFeatures");
    if (!get_features) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    get_features((VkPhysicalDevice)native_physical, out);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_PHYSICAL_DEVICE_FEATURES2: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    eom_vk_physical_device_features2 *out = (void *)(uintptr_t)a[1];
    if (!native_physical || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, sizeof(*out), 1) ||
        !guest_struct_chain_ok((uintptr_t)out->p_next)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    typedef void (*get_features2_fn)(VkPhysicalDevice, void *);
    get_features2_fn get_features2 =
        (get_features2_fn)host_get_instance_proc_addr(instance, "vkGetPhysicalDeviceFeatures2");
    if (!get_features2)
      get_features2 = (get_features2_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceFeatures2KHR");
    if (!get_features2) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    /* The bridge does not advertise swapchain maintenance, shared-presentable
     * images or present wait/id. Do not let the host expose their features
     * through pNext: an application would enable a feature whose extension is
     * dropped at device creation. */
    uintptr_t blocked_features[8] = {0};
    size_t blocked_count = 0;
    result = VK_SUCCESS;
    for (const void *next = out->p_next; next;) {
      struct {
        uint32_t type;
        const void *next;
      } header;
      memcpy(&header, next, sizeof(header));
      uint32_t blocked =
          header.type == 1000275000 /* PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR */ ||
          header.type == EOM_VK_PRESENT_WAIT_FEATURES_S_TYPE ||
          header.type == EOM_VK_PRESENT_ID_FEATURES_S_TYPE ||
          header.type == EOM_VK_PRESENT_ID_2_FEATURES_S_TYPE ||
          header.type == EOM_VK_PRESENT_WAIT_2_FEATURES_S_TYPE;
      if (blocked) {
        uintptr_t field = (uintptr_t)next + sizeof(header);
        if (!eom_opencl_guest_range(field, sizeof(VkBool32), 1)) {
          result = VK_ERROR_INITIALIZATION_FAILED;
          break;
        }
        if (blocked_count < sizeof(blocked_features) / sizeof(blocked_features[0]))
          blocked_features[blocked_count++] = field;
      }
      next = header.next;
    }
    if (result != VK_SUCCESS)
      break;
    get_features2((VkPhysicalDevice)native_physical, out);
    {
      const VkBool32 disabled = 0;
      for (size_t i = 0; i < blocked_count; ++i)
        memcpy((void *)blocked_features[i], &disabled, sizeof(disabled));
    }
    break;
  }
  case EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES2: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    void *out = (void *)(uintptr_t)a[1];
    if (!native_physical || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, 16 + sizeof(VkPhysicalDeviceProperties), 1) ||
        !guest_struct_chain_ok(struct_pnext((uintptr_t)out))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    typedef void (*get_properties2_fn)(VkPhysicalDevice, void *);
    get_properties2_fn get_properties2 = (get_properties2_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceProperties2");
    if (!get_properties2)
      get_properties2 = (get_properties2_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceProperties2KHR");
    if (!get_properties2) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    get_properties2((VkPhysicalDevice)native_physical, out);
    {
      /* Same API clamp as vkGetPhysicalDeviceProperties (see above). */
      uint32_t api = 0;
      memcpy(&api, (const void *)((uintptr_t)out + 16), sizeof(api));
      uint32_t supported = (1u << 22) | (2u << 12);
      if (api > supported) {
        api = supported;
        memcpy((void *)((uintptr_t)out + 16), &api, sizeof(api));
      }
    }
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_FORMAT_PROPERTIES2: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    void *out = (void *)(uintptr_t)a[2];
    if (!native_physical || !instance || !out ||
        !eom_opencl_guest_range((uintptr_t)out, 32, 1) ||
        !guest_struct_chain_ok(struct_pnext((uintptr_t)out))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    typedef void (*get_format2_fn)(VkPhysicalDevice, uint32_t, void *);
    get_format2_fn get_format2 = (get_format2_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceFormatProperties2");
    if (!get_format2)
      get_format2 = (get_format2_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceFormatProperties2KHR");
    if (!get_format2) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    get_format2((VkPhysicalDevice)native_physical, (uint32_t)a[1], out);
    /* The host has no DRM modifier list. Report the linear modifier for the
     * formats the DRM PRIME import can actually expose (R8/R8G8 planes); the
     * features are the host's optimal-tiling features for the same format. */
    {
      uint32_t optimal = 0;
      memcpy(&optimal, (const void *)((uintptr_t)out + 20), sizeof(optimal));
      uintptr_t chain = 0;
      memcpy(&chain, (const void *)((uintptr_t)out + 8), sizeof(chain));
      uintptr_t list = chain_find(chain, EOM_VK_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_S_TYPE);
      uintptr_t list2 = chain_find(chain, EOM_VK_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_2_S_TYPE);
      int plane = drm_plane_format((uint32_t)a[1]);
      uint32_t planes = nv12_format((uint32_t)a[1]) ? 2 : plane >= 0 ? 1 : 0;
      if (list && eom_opencl_guest_range(list, 32, 1)) {
        eom_vk_drm_format_modifier_list header;
        memcpy(&header, (const void *)list, sizeof(header));
        uint32_t capacity = header.count;
        header.count = planes ? 1 : 0;
        if (header.properties && capacity && planes &&
            eom_opencl_guest_range((uintptr_t)header.properties,
                                   sizeof(eom_vk_drm_format_modifier_properties), 1)) {
          eom_vk_drm_format_modifier_properties entry = {
              .modifier = EOM_VK_DRM_FORMAT_MOD_LINEAR,
              .plane_count = planes,
              .tiling_features = optimal,
          };
          memcpy(header.properties, &entry, sizeof(entry));
        }
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr,
                  "[VULKAN] DRM list format=%u plane=%d planes=%u capacity=%u optimal=%#x "
                  "props=%p\n",
                  (uint32_t)a[1], plane, planes, capacity, optimal, header.properties);
        memcpy((void *)list, &header, sizeof(header));
      }
      if (list2 && eom_opencl_guest_range(list2, 32, 1)) {
        eom_vk_drm_format_modifier_list header;
        memcpy(&header, (const void *)list2, sizeof(header));
        uint32_t capacity = header.count;
        header.count = planes ? 1 : 0;
        if (header.properties && capacity && planes &&
            eom_opencl_guest_range((uintptr_t)header.properties,
                                   sizeof(eom_vk_drm_format_modifier_properties2), 1)) {
          eom_vk_drm_format_modifier_properties2 entry = {
              .modifier = EOM_VK_DRM_FORMAT_MOD_LINEAR,
              .plane_count = planes,
              .tiling_features = optimal,
          };
          memcpy(header.properties, &entry, sizeof(entry));
        }
        memcpy((void *)list2, &header, sizeof(header));
      }
    }
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_IMAGE_FORMAT_PROPERTIES2: {
    uintptr_t native_physical = handle_lookup(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_PHYSICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    void *info = (void *)(uintptr_t)a[1];
    void *out = (void *)(uintptr_t)a[2];
    /* VkPhysicalDeviceImageFormatInfo2 is 40 bytes, VkImageFormatProperties2
     * is 16 + 32; pNext chains are forwarded as guest memory is host memory. */
    int range_info = eom_opencl_guest_range((uintptr_t)info, 40, 0);
    int range_out = eom_opencl_guest_range((uintptr_t)out, 48, 1);
    uintptr_t info_chain = 0, out_chain = 0;
    if (info)
      memcpy(&info_chain, (const void *)((uintptr_t)info + 8), sizeof(info_chain));
    if (out)
      memcpy(&out_chain, (const void *)((uintptr_t)out + 8), sizeof(out_chain));
    int chain_info = guest_struct_chain_ok(info_chain);
    int chain_out = guest_struct_chain_ok(out_chain);
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-IFP2] info=%#llx out=%#llx range_info=%d range_out=%d "
              "chain_info=%d chain_out=%d\n",
              (unsigned long long)a[1], (unsigned long long)a[2], range_info, range_out,
              chain_info, chain_out);
    if (!native_physical || !instance || !info || !out || !range_info || !range_out ||
        !chain_out) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* The host has no dma-buf import. Answer the external-image query for the
     * descriptor-backed contract: R8/R8G8 planes, linear modifier, importable
     * through the DMA_BUF handle type. Anything else external is refused
     * instead of being forwarded as if the host could import it. */
    {
      uint32_t format = 0, tiling = 0;
      memcpy(&format, (const void *)((uintptr_t)info + 16), sizeof(format));
      memcpy(&tiling, (const void *)((uintptr_t)info + 24), sizeof(tiling));
      uintptr_t ext_node =
          chain_find(info_chain, EOM_VK_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO_S_TYPE);
      eom_vk_external_image_format_info ext = {0};
      int has_external = ext_node &&
                         eom_opencl_guest_range(ext_node, sizeof(ext), 0);
      if (has_external)
        memcpy(&ext, (const void *)ext_node, sizeof(ext));
      if (getenv("EOM_VULKAN_TRACE")) {
        fprintf(stderr, "[VULKAN] IFP2 format=%u tiling=%u ext=%d handle=%#x\n", format, tiling,
                has_external, has_external ? ext.handle_type : 0u);
        uintptr_t node = 0;
        memcpy(&node, (const void *)((uintptr_t)info + 8), sizeof(node));
        for (int depth = 0; node && depth < 4; ++depth) {
          uint64_t header[2];
          memcpy(header, (const void *)node, sizeof(header));
          fprintf(stderr, "[VULKAN]   IFP2 node=%#llx type=%u next=%#llx\n",
                  (unsigned long long)node, (uint32_t)header[0],
                  (unsigned long long)header[1]);
          node = (uintptr_t)header[1];
        }
      }
      if (has_external && ext.handle_type == EOM_VK_HANDLE_TYPE_DMA_BUF) {
        uintptr_t mod_node = chain_find(
            info_chain, EOM_VK_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_S_TYPE);
        eom_vk_image_drm_format_modifier_info mod = {0};
        int has_modifier = mod_node &&
                           eom_opencl_guest_range(mod_node, sizeof(mod), 0);
        if (has_modifier)
          memcpy(&mod, (const void *)mod_node, sizeof(mod));
        if (tiling != EOM_VK_IMAGE_TILING_DRM_FORMAT_MODIFIER || !has_modifier ||
            mod.drm_format_modifier != EOM_VK_DRM_FORMAT_MOD_LINEAR ||
            !drm_import_format(format)) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] IFP2 DMA_BUF rejected: format=%u tiling=%u modifier=%#llx\n",
                    format, tiling, has_modifier ? (unsigned long long)mod.drm_format_modifier
                                                 : 0ULL);
          result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
          break;
        }
        unsigned char *o = out;
        memset(o + 16, 0, 32);
        struct {
          uint32_t width, height, depth;
          uint32_t mip_levels, array_layers, sample_counts;
          uint64_t max_resource_size;
        } props = {16384, 16384, 1, 1, 1, 1, UINT64_MAX};
        memcpy(o + 16, &props, sizeof(props));
        uintptr_t ext_props_node =
            chain_find(out_chain, EOM_VK_EXTERNAL_IMAGE_FORMAT_PROPERTIES_S_TYPE);
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN]   IFP2 out_chain=%#llx ext_props=%#llx writable=%d\n",
                  (unsigned long long)out_chain, (unsigned long long)ext_props_node,
                  ext_props_node ? eom_opencl_guest_range(
                                       ext_props_node,
                                       sizeof(eom_vk_external_image_format_properties), 1)
                                 : 0);
        if (ext_props_node &&
            eom_opencl_guest_range(ext_props_node,
                                   sizeof(eom_vk_external_image_format_properties), 1)) {
          eom_vk_external_image_format_properties ext_props;
          memcpy(&ext_props, (const void *)ext_props_node, sizeof(ext_props));
          ext_props.external_memory_features = EOM_VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE;
          ext_props.export_from_imported = 0;
          ext_props.compatible_handle_types = EOM_VK_HANDLE_TYPE_DMA_BUF;
          memcpy((void *)ext_props_node, &ext_props, sizeof(ext_props));
          if (getenv("EOM_VULKAN_TRACE")) {
            eom_vk_external_image_format_properties verify;
            memcpy(&verify, (const void *)ext_props_node, sizeof(verify));
            fprintf(stderr,
                    "[VULKAN]   IFP2 wrote features=%#x compatible=%#x at %#llx "
                    "readback=%#x/%#x\n",
                    ext_props.external_memory_features, ext_props.compatible_handle_types,
                    (unsigned long long)ext_props_node, verify.external_memory_features,
                    verify.compatible_handle_types);
          }
        }
        result = VK_SUCCESS;
        break;
      }
      if (has_external && ext.handle_type) {
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
    }
    const void *query_info = info;
    uint64_t local_info[5];
    if (!chain_info) {
      memcpy(local_info, info, sizeof(local_info));
      local_info[1] = 0;
      query_info = local_info;
    }
    typedef VkResult (*get_ifp2_fn)(VkPhysicalDevice, const void *, void *);
    get_ifp2_fn get_ifp2 = (get_ifp2_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceImageFormatProperties2");
    if (!get_ifp2)
      get_ifp2 = (get_ifp2_fn)host_get_instance_proc_addr(
          instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
    if (!get_ifp2) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    result = get_ifp2((VkPhysicalDevice)native_physical, query_info, out);
    break;
  }
  case EOM_VK_WAIT_FOR_FENCES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[1];
    const uint64_t *fences = (const uint64_t *)(uintptr_t)a[2];
    if (!native_device || !instance || !count || count > 16 ||
        !fences || !eom_opencl_guest_range((uintptr_t)fences, (uint64_t)count * 8, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native[16];
    for (uint32_t k = 0; k < count; k++)
      native[k] = handle_lookup(fences[k], EOM_VK_HANDLE_FENCE);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*wait_fn)(void *, uint32_t, const void *, uint32_t, uint64_t);
    wait_fn wait = get_device_proc ? (wait_fn)get_device_proc((VkDevice)native_device,
                                                              "vkWaitForFences")
                                   : NULL;
    result = wait ? (int32_t)wait((void *)native_device, count, native, (uint32_t)a[3], a[4])
                  : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  case EOM_VK_RESET_FENCES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[1];
    const uint64_t *fences = (const uint64_t *)(uintptr_t)a[2];
    if (!native_device || !instance || !count || count > 16 ||
        !fences || !eom_opencl_guest_range((uintptr_t)fences, (uint64_t)count * 8, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native[16];
    for (uint32_t k = 0; k < count; k++)
      native[k] = handle_lookup(fences[k], EOM_VK_HANDLE_FENCE);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*reset_fn)(void *, uint32_t, const void *);
    reset_fn reset = get_device_proc ? (reset_fn)get_device_proc((VkDevice)native_device,
                                                                 "vkResetFences")
                                     : NULL;
    result = reset ? (int32_t)reset((void *)native_device, count, native)
                   : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  case EOM_VK_RESET_DESCRIPTOR_POOL: {
    uintptr_t native_pool = handle_lookup(a[1], EOM_VK_HANDLE_DESCRIPTOR_POOL);
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    if (!native_pool || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*reset_dp_fn)(void *, void *, uint32_t);
    reset_dp_fn reset = get_device_proc ? (reset_dp_fn)get_device_proc((VkDevice)native_device,
                                                                       "vkResetDescriptorPool")
                                       : NULL;
    result = reset ? (int32_t)reset((void *)native_device, (void *)native_pool, (uint32_t)a[2])
                   : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (result == VK_SUCCESS)
      for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
        if (handles[i].type == EOM_VK_HANDLE_DESCRIPTOR_SET && handles[i].parent == a[1])
          handles[i] = (eom_vk_handle){0};
    break;
  }
  case EOM_VK_RESET_COMMAND_POOL: {
    uintptr_t native_pool = handle_lookup(a[1], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t device_token = handle_parent(a[1], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    if (!native_pool || !native_device || !instance || device_token != a[0]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*reset_pool_fn)(void *, void *, uint32_t);
    reset_pool_fn reset = get_device_proc
                              ? (reset_pool_fn)get_device_proc((VkDevice)native_device,
                                                              "vkResetCommandPool")
                              : NULL;
    result = reset ? (int32_t)reset((void *)native_device, (void *)native_pool, (uint32_t)a[2])
                   : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  case EOM_VK_RESET_COMMAND_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*reset_fn)(void *, uint32_t);
    reset_fn reset = get_device_proc ? (reset_fn)get_device_proc((VkDevice)native_device,
                                                                 "vkResetCommandBuffer")
                                     : NULL;
    result = reset ? (int32_t)reset((void *)native_cb, (uint32_t)a[1])
                   : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  case EOM_VK_QUEUE_SUBMIT: {
    uintptr_t native_queue = handle_lookup(a[0], EOM_VK_HANDLE_QUEUE);
    uintptr_t device_token = handle_parent(a[0], EOM_VK_HANDLE_QUEUE);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[1];
    const uint64_t *submits = (const uint64_t *)(uintptr_t)a[2];
    uintptr_t native_fence = handle_lookup(a[3], EOM_VK_HANDLE_FENCE);
    if (!native_queue || !native_device || !instance || count > 4 ||
        (count && (!submits || !eom_opencl_guest_range((uintptr_t)submits, (uint64_t)count * 72, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t local[4][9];
    uint64_t wait_pool[4][16];
    uint64_t signal_pool[4][16];
    uintptr_t cb_pool[4][8];
    int bad = 0;
    for (uint32_t k = 0; k < count && !bad; k++) {
      const uint64_t *si = submits + (size_t)k * 9;
      memcpy(local[k], si, 72);
      uint32_t waits = (uint32_t)(local[k][2] & 0xffffffffu);
      const uint64_t *wsems = (const uint64_t *)(uintptr_t)local[k][3];
      uint32_t cbs = (uint32_t)(local[k][5] & 0xffffffffu);
      const uint64_t *cbufs = (const uint64_t *)(uintptr_t)local[k][6];
      uint32_t sigs = (uint32_t)(local[k][7] & 0xffffffffu);
      const uint64_t *ssems = (const uint64_t *)(uintptr_t)local[k][8];
      if (waits > 16 || cbs > 8 || sigs > 16 ||
          (waits && (!wsems || !eom_opencl_guest_range((uintptr_t)wsems, (uint64_t)waits * 8, 0))) ||
          (cbs && (!cbufs || !eom_opencl_guest_range((uintptr_t)cbufs, (uint64_t)cbs * 8, 0))) ||
          (sigs && (!ssems || !eom_opencl_guest_range((uintptr_t)ssems, (uint64_t)sigs * 8, 0)))) {
        bad = 1;
        break;
      }
      for (uint32_t j = 0; j < waits; j++)
        wait_pool[k][j] =
            handle_lookup_child(wsems[j], EOM_VK_HANDLE_SEMAPHORE, device_token);
      for (uint32_t j = 0; j < cbs; j++)
        cb_pool[k][j] = (uintptr_t)handle_lookup(cbufs[j], EOM_VK_HANDLE_COMMAND_BUFFER);
      for (uint32_t j = 0; j < sigs; j++)
        signal_pool[k][j] =
            handle_lookup_child(ssems[j], EOM_VK_HANDLE_SEMAPHORE, device_token);
      for (uint32_t j = 0; j < waits; j++)
        bad |= !wait_pool[k][j];
      for (uint32_t j = 0; j < sigs; j++)
        bad |= !signal_pool[k][j];
      local[k][3] = (uint64_t)(uintptr_t)wait_pool[k];
      local[k][6] = (uint64_t)(uintptr_t)cb_pool[k];
      local[k][8] = (uint64_t)(uintptr_t)signal_pool[k];
    }
    if (bad) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*submit_fn)(void *, uint32_t, const void *, void *);
    submit_fn submit = get_device_proc ? (submit_fn)get_device_proc((VkDevice)native_device,
                                                                    "vkQueueSubmit") : NULL;
    if (!submit) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    result = (int32_t)submit((void *)native_queue, count, local, (void *)native_fence);
    break;
  }
  case EOM_VK_MAP_MEMORY:
  case EOM_VK_UNMAP_MEMORY: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_memory = handle_lookup(a[1], EOM_VK_HANDLE_DEVICE_MEMORY);
    if (!native_device || !instance || !native_memory) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    int map = request.operation == EOM_VK_MAP_MEMORY;
    if (map) {
      uint64_t *out = (uint64_t *)(uintptr_t)a[5];
      if (!out || !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      typedef int32_t (*map_fn)(void *, void *, uint64_t, uint64_t, uint32_t, void **);
      map_fn fn = get_device_proc ? (map_fn)get_device_proc((VkDevice)native_device,
                                                            "vkMapMemory") : NULL;
      if (!fn) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      void *ptr = NULL;
      result = (int32_t)fn((void *)native_device, (void *)native_memory, a[2], a[3], (uint32_t)a[4],
                           &ptr);
      if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr,
                "[VULKAN] map memory=%#llx offset=%#llx size=%#llx flags=%#llx "
                "ptr=%p valid=%d result=%d\n",
                (unsigned long long)native_memory, (unsigned long long)a[2],
                (unsigned long long)a[3], (unsigned long long)a[4], ptr,
                ptr ? eom_opencl_guest_range((uintptr_t)ptr, 1, 1) : 0, (int)result);
      if (result == VK_SUCCESS) {
        *out = (uint64_t)(uintptr_t)ptr;
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[VULKAN] map wrote out=%#llx value=%#llx\n",
                  (unsigned long long)a[5], (unsigned long long)*out);
      }
    } else {
      typedef void (*unmap_fn)(void *, void *);
      unmap_fn fn = get_device_proc ? (unmap_fn)get_device_proc((VkDevice)native_device,
                                                               "vkUnmapMemory") : NULL;
      if (!fn) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      fn((void *)native_device, (void *)native_memory);
      result = VK_SUCCESS;
    }
    break;
  }
  case EOM_VK_GET_FENCE_STATUS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_fence = handle_lookup(a[1], EOM_VK_HANDLE_FENCE);
    if (!native_device || !instance || !native_fence) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*status_fn)(void *, void *);
    status_fn status = get_device_proc
                           ? (status_fn)get_device_proc((VkDevice)native_device,
                                                        "vkGetFenceStatus")
                           : NULL;
    result = status ? (int32_t)status((void *)native_device, (void *)native_fence)
                    : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  case EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS:
  case EOM_VK_GET_BUFFER_MEMORY_REQUIREMENTS: {
    int is_image = request.operation == EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS;
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_object = is_image ? handle_lookup(a[1], EOM_VK_HANDLE_IMAGE)
                                       : handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    uint64_t *out = (uint64_t *)(uintptr_t)a[2];
    if (!native_device || !instance || !native_object || !out ||
        !eom_opencl_guest_range((uintptr_t)out, 24, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*req_fn)(void *, void *, void *);
    req_fn req = get_device_proc
                     ? (req_fn)get_device_proc((VkDevice)native_device,
                                               is_image ? "vkGetImageMemoryRequirements"
                                                        : "vkGetBufferMemoryRequirements")
                     : NULL;
    if (!req) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    struct { uint64_t size, alignment; uint32_t memory_type_bits, pad; } mr = {0, 0, 0, 0};
    req((void *)native_device, (void *)native_object, &mr);
    eom_vk_image_state *state = is_image ? image_state_find(a[1]) : NULL;
    if (state && state->virtual_nv12) {
      /* One guest memory backs both plane images: report the sum at the
       * plane offsets the bind uses, so a consumer allocating from this
       * size can bind both planes. */
      struct { uint64_t size, alignment; uint32_t memory_type_bits, pad; } uv = {0, 0, 0, 0};
      req((void *)native_device, (void *)state->plane_native[1], &uv);
      if (uv.alignment > mr.alignment)
        mr.alignment = uv.alignment;
      mr.size = state->plane_offset[1] + state->plane_size[1];
      mr.memory_type_bits &= uv.memory_type_bits;
      if (state->external)
        mr.memory_type_bits = 0xffffffffu;
    } else if (state && state->external) {
      /* The fd import can change the backing store (IOSurface) at bind time,
       * so let any memory type be chosen; the bind validates the final
       * combination. A DRM plane already has its exact R8/RG8 size, so only
       * the BGRA token path needs the 4-byte worst case. */
      if (!state->drm_import) {
        uint64_t worst = (uint64_t)state->info.extent.width * state->info.extent.height * 4;
        worst = (worst + 65535) & ~(uint64_t)65535;
        if (mr.size < worst)
          mr.size = worst;
      }
      mr.memory_type_bits = 0xffffffffu;
    }
    memcpy(out, &mr, 24);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS2:
  case EOM_VK_GET_BUFFER_MEMORY_REQUIREMENTS2: {
    int is_image = request.operation == EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS2;
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    int range_info = a[1] && eom_opencl_guest_range((uintptr_t)a[1], 24, 0);
    int range_out = a[2] && eom_opencl_guest_range((uintptr_t)a[2], 40, 1);
    int chain_info = range_info && guest_struct_chain_ok(struct_pnext((uintptr_t)a[1]));
    int chain_out = range_out && guest_struct_chain_ok(struct_pnext((uintptr_t)a[2]));
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-IMR2] dev=%d inst=%d info=%#llx out=%#llx ri=%d ro=%d ci=%d co=%d\n",
              native_device != 0, instance != 0, (unsigned long long)a[1],
              (unsigned long long)a[2], range_info, range_out, chain_info, chain_out);
    if (!native_device || !instance || !range_info || !range_out) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t guest_object = 0;
    memcpy(&guest_object, (const void *)((uintptr_t)a[1] + 16), sizeof(guest_object));
    uintptr_t native_object =
        handle_lookup(guest_object, is_image ? EOM_VK_HANDLE_IMAGE : EOM_VK_HANDLE_BUFFER);
    if (!native_object) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr, "[VULKAN] IMR2 lookup failed token=%#llx image=%d\n",
                (unsigned long long)guest_object, is_image);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*req2_fn)(void *, const void *, void *);
    req2_fn req2 =
        get_device_proc
            ? (req2_fn)get_device_proc((VkDevice)native_device,
                                      is_image ? "vkGetImageMemoryRequirements2"
                                               : "vkGetBufferMemoryRequirements2")
            : NULL;
    if (!req2) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    struct {
      uint32_t s_type, pad;
      uint64_t p_next, image;
    } info = {0, 0, 0, native_object};
    memcpy(&info.s_type, (const void *)(uintptr_t)a[1], sizeof(info.s_type));
    if (chain_info)
      memcpy(&info.p_next, (const void *)((uintptr_t)a[1] + 8), sizeof(info.p_next));
    uint64_t out[5] = {0};
    memcpy(out, (const void *)(uintptr_t)a[2], sizeof(out));
    if (!chain_out)
      out[1] = 0;
    eom_vk_image_state *req_state = is_image ? image_state_find(guest_object) : NULL;
    if (req_state && req_state->virtual_nv12) {
      typedef void (*req_fn)(void *, void *, void *);
      req_fn req =
          get_device_proc
              ? (req_fn)get_device_proc((VkDevice)native_device, "vkGetImageMemoryRequirements")
              : NULL;
      if (!req) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      /* VkImagePlaneMemoryRequirementsInfo selects one plane; without it the
       * requirements describe the whole multi-planar image. */
      uintptr_t plane_node = chain_info ? chain_find(info.p_next, 1000158003u) : 0;
      uint32_t aspect = 0;
      if (plane_node && eom_opencl_guest_range(plane_node, 24, 0))
        memcpy(&aspect, (const void *)(plane_node + 16), sizeof(aspect));
      int plane = aspect & EOM_VK_IMAGE_ASPECT_PLANE_0 ? 0
                  : aspect & EOM_VK_IMAGE_ASPECT_PLANE_1 ? 1
                                                       : -1;
      struct {
        uint32_t s_type, pad;
        uint64_t p_next, image;
      } plane_query = {info.s_type, 0, 0, req_state->plane_native[plane > 0 ? 1 : 0]};
      req2((void *)native_device, &plane_query, out);
      if (plane < 0) {
        uint64_t *requirements = out + 2;
        struct { uint64_t size, alignment; uint32_t memory_type_bits, pad; } uv = {0, 0, 0, 0};
        req((void *)native_device, (void *)req_state->plane_native[1], &uv);
        if (uv.alignment > requirements[1])
          requirements[1] = uv.alignment;
        requirements[0] = req_state->plane_offset[1] + req_state->plane_size[1];
        requirements[2] &= uv.memory_type_bits;
        if (req_state->external)
          requirements[2] = 0xffffffffu;
        /* A virtual image is two real images, so no single one owns the
         * memory: do not ask for a dedicated allocation. */
        for (uintptr_t node = out[1]; node; ) {
          uint64_t header[2];
          memcpy(header, (const void *)node, sizeof(header));
          if ((uint32_t)header[0] == 1000127000u && eom_opencl_guest_range(node, 24, 1)) {
            uint32_t zero[2] = {0, 0};
            memcpy((void *)(node + 16), zero, sizeof(zero));
          }
          node = (uintptr_t)header[1];
        }
      }
    } else {
      req2((void *)native_device, &info, out);
    }
    memcpy((void *)(uintptr_t)a[2], out, sizeof(out));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_GET_IMAGE_SUBRESOURCE_LAYOUT: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_image = handle_lookup(a[1], EOM_VK_HANDLE_IMAGE);
    if (!native_device || !instance || !native_image ||
        !eom_opencl_guest_range((uintptr_t)a[2], sizeof(VkImageSubresource), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(VkImageSubresourceLayout), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    {
      eom_vk_image_state *layout_state = image_state_find(a[1]);
      if (layout_state && layout_state->virtual_nv12) {
        /* The guest memory is one NV12 buffer while the host images are two
         * IOSurfaces, so report the NV12 plane layout the translation uses:
         * the descriptor's per-plane offset/pitch when the image was imported
         * with explicit DRM layouts, otherwise tightly packed planes. */
        VkImageSubresource sub;
        memcpy(&sub, (const void *)(uintptr_t)a[2], sizeof(sub));
        int plane;
        if (sub.aspectMask & EOM_VK_IMAGE_ASPECT_COLOR)
          plane = 0;
        else if (sub.aspectMask & EOM_VK_IMAGE_ASPECT_PLANE_0)
          plane = 0;
        else if (sub.aspectMask & EOM_VK_IMAGE_ASPECT_PLANE_1)
          plane = 1;
        else
          plane = -1;
        if (plane < 0 || sub.mipLevel || sub.arrayLayer) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] NV12 virtual subresource layout unsupported aspect=%#x "
                    "mip=%u layer=%u\n",
                    sub.aspectMask, sub.mipLevel, sub.arrayLayer);
          result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
          break;
        }
        uint32_t pw, ph;
        nv12_plane_extent(layout_state->info.extent.width,
                          layout_state->info.extent.height, (unsigned)plane, &pw, &ph);
        uint64_t pitch = layout_state->layout_pitch[plane];
        uint64_t offset = layout_state->layout_offset[plane];
        if (!pitch) {
          /* Tight NV12: Y rows at width, UV rows at width bytes (2 per UV
           * texel), UV after the Y plane. Matches the COLOR copy packing. */
          pitch = (uint64_t)pw * (plane ? 2 : 1);
          offset = plane ? (uint64_t)layout_state->info.extent.width *
                               layout_state->info.extent.height
                         : 0;
        }
        VkImageSubresourceLayout out_layout;
        memset(&out_layout, 0, sizeof(out_layout));
        out_layout.offset = offset;
        out_layout.size = pitch * ph;
        out_layout.rowPitch = pitch;
        memcpy((void *)(uintptr_t)a[3], &out_layout, sizeof(out_layout));
        result = VK_SUCCESS;
        break;
      }
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*layout_fn)(void *, void *, const void *, void *);
    layout_fn layout = get_device_proc ? (layout_fn)get_device_proc((VkDevice)native_device,
                                                                   "vkGetImageSubresourceLayout")
                                       : NULL;
    if (!layout) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    VkImageSubresource subresource;
    memcpy(&subresource, (const void *)(uintptr_t)a[2], sizeof(subresource));
    VkImageSubresourceLayout native_layout;
    memset(&native_layout, 0, sizeof(native_layout));
    layout((void *)native_device, (void *)native_image, &subresource, &native_layout);
    memcpy((void *)(uintptr_t)a[3], &native_layout, sizeof(native_layout));
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_FREE_COMMAND_BUFFERS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_pool = handle_lookup_child(a[1], EOM_VK_HANDLE_COMMAND_POOL, a[0]);
    uint32_t count = (uint32_t)a[2];
    const uint64_t *cbs = (const uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !native_pool || count > 64 ||
        (count && (!cbs || !eom_opencl_guest_range((uintptr_t)cbs, (uint64_t)count * 8, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_cbs[64];
    VkResult validation = VK_SUCCESS;
    for (uint32_t k = 0; k < count; k++) {
      native_cbs[k] = handle_lookup_child(cbs[k], EOM_VK_HANDLE_COMMAND_BUFFER, a[1]);
      if (cbs[k] && !native_cbs[k])
        validation = VK_ERROR_INITIALIZATION_FAILED;
    }
    if (validation != VK_SUCCESS) {
      result = validation;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*free_cbs_fn)(void *, void *, uint32_t, const void *);
    free_cbs_fn free_cbs =
        get_device_proc ? (free_cbs_fn)get_device_proc((VkDevice)native_device,
                                                       "vkFreeCommandBuffers") : NULL;
    if (!free_cbs) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    free_cbs((void *)native_device, (void *)native_pool, count, native_cbs);
    for (uint32_t k = 0; k < count; ++k)
      for (size_t i = 0; cbs[k] && i < EOM_VK_HANDLE_CAPACITY; ++i)
        if (handles[i].token == cbs[k])
          handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_DESTROY_OBJECT: {
    static const struct { unsigned type; const char *name; } kinds[] = {
        {EOM_VK_HANDLE_DESCRIPTOR_POOL, "vkDestroyDescriptorPool"},
        {EOM_VK_HANDLE_SAMPLER, "vkDestroySampler"},
        {EOM_VK_HANDLE_IMAGE_VIEW, "vkDestroyImageView"},
        {EOM_VK_HANDLE_SHADER_MODULE, "vkDestroyShaderModule"},
        {EOM_VK_HANDLE_RENDER_PASS, "vkDestroyRenderPass"},
        {EOM_VK_HANDLE_PIPELINE, "vkDestroyPipeline"},
        {EOM_VK_HANDLE_DESCRIPTOR_SET_LAYOUT, "vkDestroyDescriptorSetLayout"},
        {EOM_VK_HANDLE_FENCE, "vkDestroyFence"},
        {EOM_VK_HANDLE_FRAMEBUFFER, "vkDestroyFramebuffer"},
        {EOM_VK_HANDLE_IMAGE, "vkDestroyImage"},
        {EOM_VK_HANDLE_PIPELINE_LAYOUT, "vkDestroyPipelineLayout"},
        {EOM_VK_HANDLE_DEVICE_MEMORY, "vkFreeMemory"},
        {EOM_VK_HANDLE_BUFFER_VIEW, "vkDestroyBufferView"},
    };
    unsigned kind = (unsigned)a[3];
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_obj = kind < 13 ? handle_lookup(a[1], kinds[kind].type) : 0;
    if (!native_device || !instance || !native_obj) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*destroy_obj_fn)(void *, void *, const void *);
    destroy_obj_fn destroy =
        get_device_proc ? (destroy_obj_fn)get_device_proc((VkDevice)native_device,
                                                          kinds[kind].name) : NULL;
    if (!destroy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    destroy((void *)native_device, (void *)native_obj, (const void *)(uintptr_t)a[2]);
    if (kinds[kind].type == EOM_VK_HANDLE_DEVICE_MEMORY) {
      import_release(a[1]);
    } else if (kinds[kind].type == EOM_VK_HANDLE_IMAGE) {
      eom_vk_image_state *state = image_state_find(a[1]);
      typedef void (*free_mem_fn)(void *, void *, const void *);
      free_mem_fn free_mem =
          get_device_proc
              ? (free_mem_fn)get_device_proc((VkDevice)native_device, "vkFreeMemory")
              : NULL;
      /* The native images are gone, so the plane IOSurfaces, the host-pointer
       * imports and the retained frames can be released. */
      if (state && state->virtual_nv12) {
        /* native_obj (plane 0) was destroyed above; retire plane 1 too. */
        destroy((void *)native_device, (void *)state->plane_native[1], NULL);
        for (unsigned p = 0; p < 2; ++p) {
          if (state->plane_surfaces[p])
            eom_gpu_surface_release((void *)(uintptr_t)state->plane_surfaces[p]);
          if (state->plane_aux_locked[p] && state->plane_aux_frame[p])
            eom_gpu_nv12_plane_unlock((void *)(uintptr_t)state->plane_aux_frame[p]);
          if (state->plane_aux_frame[p])
            eom_video_token_release((void *)(uintptr_t)state->plane_aux_frame[p]);
          if (state->plane_aux_memory[p] && free_mem)
            free_mem((void *)native_device, (void *)(uintptr_t)state->plane_aux_memory[p], NULL);
        }
      } else if (state) {
        /* DRM imports own their plane surface in plane_surfaces[]; the
         * singular plane_surface is used by the token import path. Release
         * both: the image may be either kind. */
        for (unsigned p = 0; p < 2; ++p)
          if (state->plane_surfaces[p])
            eom_gpu_surface_release((void *)(uintptr_t)state->plane_surfaces[p]);
        if (state->plane_surface)
          eom_gpu_surface_release((void *)(uintptr_t)state->plane_surface);
        if (state->aux_locked && state->aux_frame)
          eom_gpu_nv12_plane_unlock((void *)(uintptr_t)state->aux_frame);
        if (state->aux_frame)
          eom_video_token_release((void *)(uintptr_t)state->aux_frame);
        if (state->aux_memory && free_mem)
          free_mem((void *)native_device, (void *)(uintptr_t)state->aux_memory, NULL);
      }
      image_state_remove(a[1]);
    }
    /* Retire the token: a driver may hand the same native address to a new
     * object after this destroy, and a stale entry would alias both. */
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == (uintptr_t)a[1])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_DESTROY_COMMAND_POOL: {
    uintptr_t native_pool = handle_lookup(a[1], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t device_token = handle_parent(a[1], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_pool || !native_device || !instance || device_token != a[0] || a[2]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*destroy_pool_fn)(void *, void *, const void *);
    destroy_pool_fn destroy =
        get_device_proc ? (destroy_pool_fn)get_device_proc((VkDevice)native_device,
                                                           "vkDestroyCommandPool") : NULL;
    if (!destroy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    destroy((void *)native_device, (void *)native_pool, (const void *)(uintptr_t)a[2]);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == a[1] || handles[i].parent == a[1])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_DESTROY_BUFFER: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_buffer = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    if (!native_device || !instance || !native_buffer) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*destroy_buffer_fn)(void *, void *, const void *);
    destroy_buffer_fn destroy =
        get_device_proc ? (destroy_buffer_fn)get_device_proc((VkDevice)native_device,
                                                             "vkDestroyBuffer") : NULL;
    if (!destroy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    destroy((void *)native_device, (void *)native_buffer, (const void *)(uintptr_t)a[2]);
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      if (handles[i].token == a[1] || handles[i].parent == a[1])
        handles[i] = (eom_vk_handle){0};
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CREATE_SAMPLER: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 48, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_sampler_fn)(void *, const void *, const void *, void *);
    create_sampler_fn create =
        get_device_proc ? (create_sampler_fn)get_device_proc((VkDevice)native_device,
                                                             "vkCreateSampler") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, (const void *)(uintptr_t)a[1],
                             (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_SAMPLER, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_IMAGE_VIEW: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *info = (uint64_t *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, 80, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* VkImageViewCreateInfo: image at offset 24. A stale token (for example
     * an image from a swapchain destroyed during resize) must not reach the
     * driver as a NULL image handle. */
    uint64_t guest_image = info[3];
    uint64_t native_image = (uint64_t)handle_lookup(guest_image, EOM_VK_HANDLE_IMAGE);
    if (!native_image) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    eom_vk_image_state *view_state = image_state_find(guest_image);
    const uint32_t view_format = (uint32_t)(info[4] >> 32);
    if (view_state && view_state->virtual_nv12) {
      /* A virtual NV12 image has no combined host view: the guest must ask
       * for one plane (plane aspect or the matching plane format). */
      uint32_t aspect = (uint32_t)info[7];
      int plane = nv12_plane_for(aspect, view_format);
      uint32_t plane_format = plane ? EOM_VK_FORMAT_R8G8_UNORM : EOM_VK_FORMAT_R8_UNORM;
      if (plane < 0 || view_format != plane_format) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr,
                  "[VULKAN] NV12 image view rejected: format=%u aspect=%#x (combined "
                  "multi-plane view needs one host image with sampler YCbCr conversion)\n",
                  view_format, aspect);
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
      info[4] = (info[4] & 0xffffffffu) | ((uint64_t)plane_format << 32);
      info[7] = (info[7] & 0xffffffff00000000ull) | EOM_VK_IMAGE_ASPECT_COLOR;
      native_image = view_state->plane_native[plane];
    }
    uint64_t saved = info[3];
    info[3] = native_image;
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_view_fn)(void *, const void *, const void *, void *);
    create_view_fn create =
        get_device_proc ? (create_view_fn)get_device_proc((VkDevice)native_device,
                                                          "vkCreateImageView") : NULL;
    if (!create) {
      info[3] = saved;
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, info, (const void *)(uintptr_t)a[2], &native);
    info[3] = saved;
    if (result == VK_SUCCESS && native) {
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_IMAGE_VIEW, (uintptr_t)a[0]);
      if (*out)
        handle_set_metadata(*out, EOM_VK_HANDLE_IMAGE_VIEW, (uint64_t)view_format);
    }
    break;
  }
  case EOM_VK_CREATE_IMAGE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    eom_vk_image_info image;
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(image), 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    memcpy(&image, (const void *)(uintptr_t)a[1], sizeof(image));
    eom_vk_image_format_list format_list;
    uint32_t formats[32];
    int external = 0;
    int drm_import = 0;
    int drm_plane = -1;
    uint64_t drm_offset = 0, drm_row_pitch = 0;
    uint64_t drm_layout_offset[2] = {0, 0};
    uint64_t drm_layout_pitch[2] = {0, 0};
    /* A 2-plane NV12 image is served virtually: two single-plane host images
     * behind the one guest token. Only the shape the translation implements
     * (one mip, one layer, non-disjoint) is accepted. */
    int nv12_requested = nv12_format(image.format);
    int virtual_nv12 =
        nv12_requested && image.image_type == 1 && image.extent.depth == 1 &&
        image.mip_levels == 1 && image.array_layers == 1 && image.samples == 1 &&
        !(image.flags & EOM_VK_IMAGE_CREATE_DISJOINT_BIT) &&
        (image.tiling == 0 || image.tiling == EOM_VK_IMAGE_TILING_DRM_FORMAT_MODIFIER);
    if (nv12_requested && !virtual_nv12) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr,
                "[VULKAN] NV12 image rejected: type=%u depth=%u mips=%u layers=%u samples=%u "
                "tiling=%u flags=%#x\n",
                image.image_type, image.extent.depth, image.mip_levels, image.array_layers,
                image.samples, image.tiling, image.flags);
      result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
      break;
    }
    {
      const void *node = image.p_next;
      for (int depth = 0; node && depth < 16; ++depth) {
        struct {
          uint32_t type;
          uint32_t pad;
          const void *next;
        } header;
        if (!eom_opencl_guest_range((uintptr_t)node, sizeof(header), 0))
          break;
        memcpy(&header, node, sizeof(header));
        if (header.type == EOM_VK_EXTERNAL_MEMORY_IMAGE_CREATE_S_TYPE)
          external = 1;
        node = header.next;
      }
    }
    if (image.tiling == EOM_VK_IMAGE_TILING_DRM_FORMAT_MODIFIER) {
      /* DRM PRIME import: the guest image describes a dma-buf plane layout.
       * Only the ElfOnMac descriptor contract is supported: a single-plane
       * R8/RG8 image with the linear modifier, imported through an opaque
       * token. The native image is created without DRM/external pNext and is
       * replaced by an IOSurface-backed one at bind time. */
      uintptr_t ext_node = chain_find((uintptr_t)image.p_next,
                                      EOM_VK_EXTERNAL_MEMORY_IMAGE_CREATE_S_TYPE);
      uintptr_t explicit_node = chain_find((uintptr_t)image.p_next,
                                           EOM_VK_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_S_TYPE);
      eom_vk_external_memory_image_create ext = {0};
      eom_vk_image_drm_format_modifier_explicit explicit_info = {0};
      eom_vk_subresource_layout layout = {0};
      drm_plane = drm_plane_format(image.format);
      unsigned drm_plane_count = virtual_nv12 ? 2 : 1;
      if (!ext_node || !explicit_node ||
          !eom_opencl_guest_range(ext_node, sizeof(ext), 0) ||
          !eom_opencl_guest_range(explicit_node, sizeof(explicit_info), 0)) {
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
      memcpy(&ext, (const void *)ext_node, sizeof(ext));
      memcpy(&explicit_info, (const void *)explicit_node, sizeof(explicit_info));
      if (ext.handle_types != EOM_VK_HANDLE_TYPE_DMA_BUF ||
          explicit_info.drm_format_modifier != EOM_VK_DRM_FORMAT_MOD_LINEAR ||
          explicit_info.plane_count != drm_plane_count || !explicit_info.plane_layouts ||
          !eom_opencl_guest_range((uintptr_t)explicit_info.plane_layouts,
                                  (uint64_t)drm_plane_count * sizeof(layout), 0) ||
          (!virtual_nv12 && drm_plane < 0)) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr,
                  "[VULKAN] DRM image rejected: handles=%#x modifier=%#llx planes=%u "
                  "format=%u\n",
                  ext.handle_types, (unsigned long long)explicit_info.drm_format_modifier,
                  explicit_info.plane_count, image.format);
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
      int layout_ok = 1;
      for (unsigned p = 0; p < drm_plane_count; ++p) {
        memcpy(&layout, (const char *)explicit_info.plane_layouts + p * sizeof(layout),
               sizeof(layout));
        if (!layout.row_pitch) {
          layout_ok = 0;
          break;
        }
        drm_layout_offset[p] = layout.offset;
        drm_layout_pitch[p] = layout.row_pitch;
      }
      if (!layout_ok) {
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
      drm_offset = drm_layout_offset[0];
      drm_row_pitch = drm_layout_pitch[0];
      drm_import = 1;
      /* Strip tiling/external nodes the host cannot implement. */
      image.tiling = 0; /* VK_IMAGE_TILING_OPTIMAL */
      image.p_next = NULL;
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr,
                "[VULKAN] DRM image accepted: %ux%u format=%u plane=%d offset=%llu "
                "pitch=%llu planes=%u\n",
                image.extent.width, image.extent.height, image.format, drm_plane,
                (unsigned long long)drm_offset, (unsigned long long)drm_row_pitch,
                drm_plane_count);
    } else if (image.p_next) {
      /* Format list is a hint; the guest allocator (a[2]) is never passed to
       * the host driver, which uses its default allocator. */
      if (copy_image_format_list(image.p_next, &format_list, formats))
        image.p_next = &format_list;
      else {
        image.p_next = NULL;
      }
    }
    uint32_t queues[32];
    if (image.sharing_mode != VK_SHARING_MODE_EXCLUSIVE && image.queue_count) {
      if (image.queue_count > 32 ||
          !eom_opencl_guest_range((uintptr_t)image.queue_indices,
                                  image.queue_count * sizeof(*queues), 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memcpy(queues, image.queue_indices, image.queue_count * sizeof(*queues));
      image.queue_indices = queues;
    } else {
      image.queue_count = 0;
      image.queue_indices = NULL;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_img_fn)(void *, const void *, const void *, void *);
    create_img_fn create =
        get_device_proc ? (create_img_fn)get_device_proc((VkDevice)native_device,
                                                         "vkCreateImage") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    eom_vk_image_info plane_info[2];
    void *plane_native[2] = {NULL, NULL};
    uint64_t plane_size[2] = {0, 0};
    memset(plane_info, 0, sizeof(plane_info));
    if (virtual_nv12) {
      typedef void (*get_req_fn)(void *, void *, void *);
      get_req_fn get_req =
          get_device_proc
              ? (get_req_fn)get_device_proc((VkDevice)native_device,
                                           "vkGetImageMemoryRequirements")
              : NULL;
      if (!get_req) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      for (unsigned p = 0; p < 2; ++p) {
        plane_info[p] = image;
        plane_info[p].format = p ? EOM_VK_FORMAT_R8G8_UNORM : EOM_VK_FORMAT_R8_UNORM;
        nv12_plane_extent(image.extent.width, image.extent.height, p,
                          &plane_info[p].extent.width, &plane_info[p].extent.height);
        plane_info[p].extent.depth = 1;
        plane_info[p].tiling = 0; /* VK_IMAGE_TILING_OPTIMAL */
        plane_info[p].p_next = NULL;
        plane_info[p].flags &= ~EOM_VK_IMAGE_CREATE_DISJOINT_BIT;
        result = (int32_t)create((void *)native_device, &plane_info[p], NULL,
                                &plane_native[p]);
        if (result != VK_SUCCESS || !plane_native[p])
          break;
      }
      if (result != VK_SUCCESS || !plane_native[1]) {
        typedef void (*destroy_img_fn)(void *, void *, const void *);
        destroy_img_fn destroy_img =
            get_device_proc
                ? (destroy_img_fn)get_device_proc((VkDevice)native_device, "vkDestroyImage")
                : NULL;
        for (unsigned p = 0; p < 2; ++p)
          if (plane_native[p] && destroy_img)
            destroy_img((void *)native_device, plane_native[p], NULL);
        break;
      }
      for (unsigned p = 0; p < 2; ++p) {
        struct { uint64_t size, alignment; uint32_t memory_type_bits, pad; } mr = {0, 0, 0, 0};
        get_req((void *)native_device, plane_native[p], &mr);
        /* The IOSurface-backed image created at bind can need more than the
         * plain optimal-tiling one; reserve four bytes per plane texel. */
        uint64_t worst = (uint64_t)plane_info[p].extent.width * plane_info[p].extent.height * 4;
        uint64_t size = mr.size > worst ? mr.size : worst;
        plane_size[p] = (size + EOM_VK_NV12_PLANE_ALIGN - 1) & ~(EOM_VK_NV12_PLANE_ALIGN - 1);
      }
      native = plane_native[0];
    } else {
      result = (int32_t)create((void *)native_device, &image, NULL, &native);
    }
    if (result == VK_SUCCESS && native) {
      uintptr_t token = handle_insert((uintptr_t)native, EOM_VK_HANDLE_IMAGE, (uintptr_t)a[0]);
      if (!token) {
        /* Registry exhausted: never return a null image with VK_SUCCESS. */
        typedef void (*destroy_img_fn)(void *, void *, const void *);
        destroy_img_fn destroy_img =
            get_device_proc
                ? (destroy_img_fn)get_device_proc((VkDevice)native_device, "vkDestroyImage")
                : NULL;
        if (destroy_img) {
          destroy_img((void *)native_device, (void *)native, NULL);
          if (virtual_nv12)
            destroy_img((void *)native_device, (void *)plane_native[1], NULL);
        }
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        break;
      }
      *out = token;
      eom_vk_image_state *state = image_state_alloc((uintptr_t)a[0], *out);
      if (state) {
        state->info = image;
        state->info.p_next = NULL;
        state->external = external;
        state->drm_import = drm_import;
        state->drm_plane = drm_plane < 0 ? 0 : (uint32_t)drm_plane;
        state->drm_offset = drm_offset;
        state->drm_row_pitch = drm_row_pitch;
        if (virtual_nv12) {
          state->virtual_nv12 = 1;
          state->plane_info[0] = plane_info[0];
          state->plane_info[1] = plane_info[1];
          state->plane_native[0] = (uintptr_t)plane_native[0];
          state->plane_native[1] = (uintptr_t)plane_native[1];
          state->plane_size[0] = plane_size[0];
          state->plane_size[1] = plane_size[1];
          state->plane_offset[0] = 0;
          state->plane_offset[1] = plane_size[0];
          state->layout_offset[0] = drm_layout_offset[0];
          state->layout_offset[1] = drm_layout_offset[1];
          state->layout_pitch[0] = drm_layout_pitch[0];
          state->layout_pitch[1] = drm_layout_pitch[1];
        }
      }
    }
    break;
  }
  case EOM_VK_CREATE_BUFFER_VIEW: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    eom_vk_buffer_view_info info;
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(info), 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    memcpy(&info, (const void *)(uintptr_t)a[1], sizeof(info));
    uintptr_t native_buffer = handle_lookup(info.buffer, EOM_VK_HANDLE_BUFFER);
    if (info.s_type != 13 /* VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO */ || info.p_next ||
        info.flags || !native_buffer) {
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr, "[VK-BVIEW] reject type=%u next=%p flags=%u buffer=%#llx native=%d\n",
                info.s_type, info.p_next, info.flags, (unsigned long long)info.buffer,
                native_buffer != 0);
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    info.buffer = native_buffer;
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_view_fn)(void *, const void *, const void *, void *);
    create_view_fn create =
        get_device_proc ? (create_view_fn)get_device_proc((VkDevice)native_device,
                                                         "vkCreateBufferView")
                        : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, &info, NULL, &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_BUFFER_VIEW, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_PIPELINE_LAYOUT: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, 48, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t count = (uint32_t)(info[2] >> 32);
    const uint64_t *sets = (const uint64_t *)(uintptr_t)info[3];
    if (count > 16 ||
        (count && (!sets || !eom_opencl_guest_range((uintptr_t)sets, (uint64_t)count * 8, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t native_sets[16];
    for (uint32_t k = 0; k < count; k++)
      native_sets[k] = (uint64_t)handle_lookup(sets[k], EOM_VK_HANDLE_DESCRIPTOR_SET_LAYOUT);
    struct {
      uint32_t sType, pad;
      uint64_t pNext;
      uint32_t flags, count;
      const uint64_t *sets;
      uint32_t pc_count, pad2;
      const void *pc_ranges;
    } local = {0, 0, 0, 0, 0, 0, 0, 0};
    local.sType = (uint32_t)info[0];
    local.flags = (uint32_t)info[2];
    local.count = count;
    local.sets = native_sets;
    local.pc_count = (uint32_t)info[4];
    local.pc_ranges = (const void *)(uintptr_t)info[5];
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_pl_fn)(void *, const void *, const void *, void *);
    create_pl_fn create =
        get_device_proc ? (create_pl_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCreatePipelineLayout") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, &local, (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_PIPELINE_LAYOUT, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_GRAPHICS_PIPELINES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[2];
    const uint64_t *infos = (const uint64_t *)(uintptr_t)a[3];
    uint64_t *out = (uint64_t *)(uintptr_t)a[5];
    if (!native_device || !instance || !count || count > 4 || !infos || !out ||
        !eom_opencl_guest_range((uintptr_t)infos, (uint64_t)count * 144, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, (uint64_t)count * 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t local[4][18];
    uint64_t stages[4][6 * 6];
    int bad = 0;
    for (uint32_t k = 0; k < count && !bad; k++) {
      memcpy(local[k], infos + (size_t)k * 18, 144);
      if (getenv("EOM_VULKAN_TRACE")) {
        const void *next = (const void *)(uintptr_t)local[k][1];
        for (int depth = 0; next && depth < 8; ++depth) {
          struct {
            uint32_t type;
            uint32_t pad;
            const void *next;
          } header;
          memcpy(&header, next, sizeof(header));
          fprintf(stderr, "[VULKAN] pipeline[%u] pNext type=%u\n", k, header.type);
          if (header.type == 1000044002) {
            const uint8_t *rp = (const uint8_t *)next;
            uint32_t view_mask = 0, color_count = 0, depth_format = 0, stencil_format = 0;
            uint64_t color_formats = 0;
            memcpy(&view_mask, rp + 16, 4);
            memcpy(&color_count, rp + 20, 4);
            memcpy(&color_formats, rp + 24, 8);
            memcpy(&depth_format, rp + 32, 4);
            memcpy(&stencil_format, rp + 36, 4);
            const uint32_t *formats = (const uint32_t *)(uintptr_t)color_formats;
            fprintf(stderr,
                    "[VULKAN] pipeline[%u] rendering viewMask=%u colors=%u first=%u depth=%u "
                    "stencil=%u\n",
                    k, view_mask, color_count, formats && color_count ? formats[0] : 0,
                    depth_format, stencil_format);
          }
          next = header.next;
        }
      }
      local[k][13] = (uint64_t)handle_lookup(local[k][13], EOM_VK_HANDLE_PIPELINE_LAYOUT);
      local[k][14] = (uint64_t)handle_lookup(local[k][14], EOM_VK_HANDLE_RENDER_PASS);
      local[k][16] = (uint64_t)handle_lookup(local[k][16], EOM_VK_HANDLE_PIPELINE);
      uint32_t stage_count = (uint32_t)(local[k][2] >> 32);
      const uint64_t *st = (const uint64_t *)(uintptr_t)local[k][3];
      if (stage_count > 6 ||
          (stage_count && (!st || !eom_opencl_guest_range((uintptr_t)st,
                                                          (uint64_t)stage_count * 48, 0)))) {
        bad = 1;
        break;
      }
      for (uint32_t j = 0; j < stage_count; j++) {
        memcpy(stages[k] + (size_t)j * 6, st + (size_t)j * 6, 48);
        stages[k][(size_t)j * 6 + 3] =
            (uint64_t)handle_lookup(stages[k][(size_t)j * 6 + 3], EOM_VK_HANDLE_SHADER_MODULE);
      }
      local[k][3] = (uint64_t)(uintptr_t)stages[k];
    }
    if (bad) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_gp_fn)(void *, void *, uint32_t, const void *, const void *, void *);
    create_gp_fn create =
        get_device_proc ? (create_gp_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCreateGraphicsPipelines") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    uintptr_t native[4] = {0, 0, 0, 0};
    result = (int32_t)create((void *)native_device, NULL, count, local,
                             (const void *)(uintptr_t)a[4], native);
    if (result == VK_SUCCESS)
      for (uint32_t k = 0; k < count; k++)
        out[k] = handle_insert(native[k], EOM_VK_HANDLE_PIPELINE, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_SHADER_MODULE:
  case EOM_VK_CREATE_RENDER_PASS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 24, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    int shader = request.operation == EOM_VK_CREATE_SHADER_MODULE;
    const char *fname = shader ? "vkCreateShaderModule" : "vkCreateRenderPass";
    typedef int32_t (*create_fn)(void *, const void *, const void *, void *);
    create_fn create =
        get_device_proc ? (create_fn)get_device_proc((VkDevice)native_device, fname) : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, (const void *)(uintptr_t)a[1],
                            (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native,
                           shader ? EOM_VK_HANDLE_SHADER_MODULE : EOM_VK_HANDLE_RENDER_PASS,
                           (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_FRAMEBUFFER: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, 64, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t attachments = (uint32_t)(info[4] & 0xffffffffu);
    const uint64_t *views = (const uint64_t *)(uintptr_t)info[5];
    if (attachments > 16 ||
        (attachments && (!views ||
                          !eom_opencl_guest_range((uintptr_t)views, (uint64_t)attachments * 8, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    struct {
      uint32_t sType, pad;
      uint64_t pNext;
      uint32_t flags, pad2;
      uint64_t render_pass;
      uint32_t attachment_count, pad3;
      const uint64_t *attachments;
      uint32_t width, height, layers, pad4;
    } local = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint64_t native_views[16];
    local.sType = (uint32_t)info[0];
    local.flags = (uint32_t)info[2];
    local.render_pass = (uint64_t)handle_lookup(info[3], EOM_VK_HANDLE_RENDER_PASS);
    local.attachment_count = attachments;
    for (uint32_t k = 0; k < attachments; k++)
      native_views[k] = (uint64_t)handle_lookup(views[k], EOM_VK_HANDLE_IMAGE_VIEW);
    local.attachments = native_views;
    local.width = (uint32_t)(info[6] & 0xffffffffu);
    local.height = (uint32_t)(info[6] >> 32);
    local.layers = (uint32_t)(info[7] & 0xffffffffu);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_fb_fn)(void *, const void *, const void *, void *);
    create_fb_fn create =
        get_device_proc ? (create_fb_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCreateFramebuffer") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, &local, (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_FRAMEBUFFER, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_FENCE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 24, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_fence_fn)(void *, const void *, const void *, void *);
    create_fence_fn create =
        get_device_proc ? (create_fence_fn)get_device_proc((VkDevice)native_device,
                                                          "vkCreateFence") : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, (const void *)(uintptr_t)a[1],
                            (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_FENCE, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CREATE_COMMAND_POOL: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 24, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_pool_fn)(void *, const void *, const void *, void *);
    create_pool_fn create_pool =
        get_device_proc ? (create_pool_fn)get_device_proc((VkDevice)native_device,
                                                          "vkCreateCommandPool") : NULL;
    if (!create_pool) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    result = (int32_t)create_pool((void *)native_device, (const void *)(uintptr_t)a[1],
                                  (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_COMMAND_POOL, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CMD_SET_VIEWPORT: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*viewport_fn)(void *, uint32_t, uint32_t, const void *);
    viewport_fn viewport =
        get_device_proc ? (viewport_fn)get_device_proc((VkDevice)native_device,
                                                       "vkCmdSetViewport") : NULL;
    if (!viewport) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    viewport((void *)native_cb, (uint32_t)a[1], (uint32_t)a[2], (const void *)(uintptr_t)a[3]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_SET_SCISSOR: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*scissor_fn)(void *, uint32_t, uint32_t, const void *);
    scissor_fn scissor =
        get_device_proc ? (scissor_fn)get_device_proc((VkDevice)native_device,
                                                      "vkCmdSetScissor") : NULL;
    if (!scissor) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    scissor((void *)native_cb, (uint32_t)a[1], (uint32_t)a[2], (const void *)(uintptr_t)a[3]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_PUSH_CONSTANTS: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_layout = handle_lookup(a[1], EOM_VK_HANDLE_PIPELINE_LAYOUT);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*push_fn)(void *, void *, uint32_t, uint32_t, uint32_t, const void *);
    push_fn push = get_device_proc ? (push_fn)get_device_proc((VkDevice)native_device,
                                                              "vkCmdPushConstants") : NULL;
    if (!push) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    push((void *)native_cb, (void *)native_layout, (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[4],
         (const void *)(uintptr_t)a[5]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_PIPELINE_BARRIER: {
    /* Ten parameters: the shim stages them in guest memory. */
    const uint64_t *args = (const uint64_t *)(uintptr_t)a[0];
    if (!args || !eom_opencl_guest_range((uintptr_t)args, 80, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_cb = handle_lookup(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*barrier_fn)(void *, uint32_t, uint32_t, uint32_t, uint32_t, const void *,
                               uint32_t, const void *, uint32_t, const void *);
    barrier_fn barrier =
        get_device_proc ? (barrier_fn)get_device_proc((VkDevice)native_device,
                                                      "vkCmdPipelineBarrier") : NULL;
    if (!barrier) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    /* Copy the handle-bearing barriers with translated object handles. */
    uint32_t buf_count = (uint32_t)args[6], img_count = (uint32_t)args[8];
    if (buf_count > 16 || img_count > 16) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    unsigned char buf_barriers[16 * 56];
    /* One guest multi-planar barrier can expand to one barrier per plane. */
    unsigned char img_barriers[32 * 72];
    uint32_t img_out_count = 0;
    const uint64_t *buf_src = (const uint64_t *)(uintptr_t)args[7];
    const uint64_t *img_src = (const uint64_t *)(uintptr_t)args[9];
    if (buf_count) {
      if (!buf_src || !eom_opencl_guest_range((uintptr_t)buf_src, (uint64_t)buf_count * 56, 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memcpy(buf_barriers, buf_src, (size_t)buf_count * 56);
      for (uint32_t k = 0; k < buf_count; k++) {
        uint64_t token = 0;
        memcpy(&token, buf_barriers + (size_t)k * 56 + 32, 8);
        uint64_t native = (uint64_t)handle_lookup(token, EOM_VK_HANDLE_BUFFER);
        memcpy(buf_barriers + (size_t)k * 56 + 32, &native, 8);
      }
    }
    if (img_count) {
      if (!img_src || !eom_opencl_guest_range((uintptr_t)img_src, (uint64_t)img_count * 72, 0)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      for (uint32_t k = 0; k < img_count; k++) {
        unsigned char barrier_copy[72];
        memcpy(barrier_copy, (const char *)img_src + (size_t)k * 72, 72);
        uint64_t token = 0;
        memcpy(&token, barrier_copy + 40, 8);
        uint64_t native = (uint64_t)handle_lookup(token, EOM_VK_HANDLE_IMAGE);
        eom_vk_image_state *state = image_state_find(token);
        if (state && state->virtual_nv12) {
          /* Split a virtual NV12 barrier into its plane images. A COLOR
           * barrier applies to both planes; a plane aspect to one. */
          uint32_t aspect = 0;
          memcpy(&aspect, barrier_copy + 48, 4);
          int planes[2];
          unsigned count = 0;
          if (aspect & EOM_VK_IMAGE_ASPECT_COLOR) {
            planes[count++] = 0;
            planes[count++] = 1;
          } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_0) {
            planes[count++] = 0;
          } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_1) {
            planes[count++] = 1;
          }
          for (unsigned p = 0; p < count && img_out_count < 32; ++p) {
            unsigned char *dst = img_barriers + (size_t)img_out_count++ * 72;
            memcpy(dst, barrier_copy, 72);
            uint64_t plane_native = state->plane_native[planes[p]];
            memcpy(dst + 40, &plane_native, 8);
            uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
            memcpy(dst + 48, &color, 4);
          }
        } else if (img_out_count < 32) {
          unsigned char *dst = img_barriers + (size_t)img_out_count++ * 72;
          memcpy(dst, barrier_copy, 72);
          memcpy(dst + 40, &native, 8);
        }
      }
    }
    barrier((void *)native_cb, (uint32_t)args[1], (uint32_t)args[2], (uint32_t)args[3],
            (uint32_t)args[4], (const void *)(uintptr_t)args[5], buf_count,
            buf_count ? buf_barriers : NULL, img_out_count,
            img_out_count ? img_barriers : NULL);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_DRAW: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*draw_fn)(void *, uint32_t, uint32_t, uint32_t, uint32_t);
    draw_fn draw = get_device_proc ? (draw_fn)get_device_proc((VkDevice)native_device,
                                                              "vkCmdDraw") : NULL;
    if (!draw) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    draw((void *)native_cb, (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[4]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_DRAW_INDEXED: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*draw_indexed_fn)(void *, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);
    draw_indexed_fn draw_indexed =
        get_device_proc ? (draw_indexed_fn)get_device_proc((VkDevice)native_device,
                                                           "vkCmdDrawIndexed")
                        : NULL;
    if (!draw_indexed) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    draw_indexed((void *)native_cb, (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (int32_t)a[4],
                 (uint32_t)a[5]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BIND_INDEX_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_buffer = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    if (!native_cb || !native_device || !instance || !native_buffer) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*bind_index_fn)(void *, void *, uint64_t, uint32_t);
    bind_index_fn bind_index =
        get_device_proc ? (bind_index_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCmdBindIndexBuffer")
                        : NULL;
    if (!bind_index) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    bind_index((void *)native_cb, (void *)native_buffer, a[2], (uint32_t)a[3]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_DISPATCH: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*dispatch_fn)(void *, uint32_t, uint32_t, uint32_t);
    dispatch_fn dispatch =
        get_device_proc ? (dispatch_fn)get_device_proc((VkDevice)native_device, "vkCmdDispatch")
                        : NULL;
    if (!dispatch) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    dispatch((void *)native_cb, (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CREATE_COMPUTE_PIPELINES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[2];
    const uint8_t *infos = (const uint8_t *)(uintptr_t)a[3];
    uint64_t *out = (uint64_t *)(uintptr_t)a[5];
    if (!native_device || !instance || !count || count > 4 || !infos || !out ||
        !eom_opencl_guest_range((uintptr_t)infos, (uint64_t)count * 96, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, (uint64_t)count * 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* VkComputePipelineCreateInfo (96 bytes, 12 words): stage.module at
     * word 6, stage.pName at 7, stage.pSpecializationInfo at 8, layout at 9,
     * basePipelineHandle at 10. */
    uint64_t local[4][12];
    int bad = 0;
    for (uint32_t k = 0; k < count && !bad; k++) {
      memcpy(local[k], infos + (size_t)k * 96, 96);
      uintptr_t native_module = handle_lookup(local[k][6], EOM_VK_HANDLE_SHADER_MODULE);
      uintptr_t native_layout = handle_lookup(local[k][9], EOM_VK_HANDLE_PIPELINE_LAYOUT);
      if (!native_module || !native_layout || !guest_string((uintptr_t)local[k][7])) {
        bad = 1;
        break;
      }
      local[k][1] = 0; /* pNext */
      local[k][6] = (uint64_t)native_module;
      local[k][9] = (uint64_t)native_layout;
      local[k][10] = 0; /* basePipelineHandle */
    }
    if (bad) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*create_compute_fn)(void *, void *, uint32_t, const void *, const void *,
                                        void *);
    create_compute_fn create_compute =
        get_device_proc ? (create_compute_fn)get_device_proc((VkDevice)native_device,
                                                             "vkCreateComputePipelines")
                        : NULL;
    if (!create_compute) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    uint64_t native[4] = {0, 0, 0, 0};
    result = create_compute((void *)native_device, NULL, count, local, NULL, native);
    if (result == VK_SUCCESS)
      for (uint32_t k = 0; k < count; k++)
        out[k] = (uint64_t)handle_insert(native[k], EOM_VK_HANDLE_PIPELINE, (uintptr_t)a[0]);
    break;
  }
  case EOM_VK_CMD_COPY_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_src = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    uintptr_t native_dst = handle_lookup(a[2], EOM_VK_HANDLE_BUFFER);
    uint32_t count = (uint32_t)a[3];
    if (!native_cb || !native_device || !instance || !native_src || !native_dst || count > 64 ||
        (count && (!a[4] ||
                   !eom_opencl_guest_range((uintptr_t)a[4], (uint64_t)count * 24, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*copy_buffer_fn)(void *, void *, void *, uint32_t, const void *);
    copy_buffer_fn copy =
        get_device_proc
            ? (copy_buffer_fn)get_device_proc((VkDevice)native_device, "vkCmdCopyBuffer")
            : NULL;
    if (!copy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    copy((void *)native_cb, (void *)native_src, (void *)native_dst, count,
         (const void *)(uintptr_t)a[4]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_COPY_IMAGE: {
    const uint64_t *args = (const uint64_t *)(uintptr_t)a[0];
    if (!args || !eom_opencl_guest_range((uintptr_t)args, 7 * sizeof(uint64_t), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_cb = handle_lookup(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_src = handle_lookup(args[1], EOM_VK_HANDLE_IMAGE);
    uintptr_t native_dst = handle_lookup(args[3], EOM_VK_HANDLE_IMAGE);
    uint32_t count = (uint32_t)args[5];
    if (!native_cb || !native_device || !instance || !native_src || !native_dst || count > 64 ||
        (count && (!args[6] ||
                   !eom_opencl_guest_range((uintptr_t)args[6], (uint64_t)count * 68, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*copy_image_fn)(void *, void *, uint32_t, void *, uint32_t, uint32_t,
                                  const void *);
    copy_image_fn copy =
        get_device_proc
            ? (copy_image_fn)get_device_proc((VkDevice)native_device, "vkCmdCopyImage")
            : NULL;
    if (!copy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    {
      eom_vk_image_state *src_state = image_state_find(args[1]);
      eom_vk_image_state *dst_state = image_state_find(args[3]);
      int src_v = src_state && src_state->virtual_nv12;
      int dst_v = dst_state && dst_state->virtual_nv12;
      if (src_v || dst_v) {
        int bad = 0;
        for (uint32_t k = 0; k < count && !bad; k++) {
          uint8_t region[68];
          memcpy(region, (const void *)((uintptr_t)args[6] + (size_t)k * 68), sizeof(region));
          uint32_t src_aspect, dst_aspect;
          memcpy(&src_aspect, region, 4);
          memcpy(&dst_aspect, region + 28, 4);
          int sp = src_v ? nv12_plane_for(src_aspect, EOM_VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) : -3;
          int dp = dst_v ? nv12_plane_for(dst_aspect, EOM_VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) : -3;
          if (sp == -2 || dp == -2) {
            bad = 1;
            break;
          }
          if (src_v && dst_v) {
            if (sp == -1 && dp == -1) {
              if (getenv("EOM_VULKAN_TRACE"))
                fprintf(stderr, "[VULKAN] NV12 virtual COLOR copy region=%u\n", k);
              /* Combined COLOR copy: Y as-is, UV with halved offsets and
               * extent. */
              uint8_t second[68];
              memcpy(second, region, sizeof(second));
              uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
              memcpy(region, &color, 4);
              memcpy(region + 28, &color, 4);
              copy((void *)native_cb, (void *)src_state->plane_native[0], (uint32_t)args[2],
                   (void *)dst_state->plane_native[0], (uint32_t)args[4], 1, region);
              nv12_halve_region(second);
              memcpy(second, &color, 4);
              memcpy(second + 28, &color, 4);
              copy((void *)native_cb, (void *)src_state->plane_native[1], (uint32_t)args[2],
                   (void *)dst_state->plane_native[1], (uint32_t)args[4], 1, second);
            } else if (sp >= 0 && sp == dp) {
              uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
              memcpy(region, &color, 4);
              memcpy(region + 28, &color, 4);
              copy((void *)native_cb, (void *)src_state->plane_native[sp], (uint32_t)args[2],
                   (void *)dst_state->plane_native[dp], (uint32_t)args[4], 1, region);
            } else {
              bad = 1;
            }
          } else if (src_v) {
            uint32_t f = dst_state->info.format;
            if (sp < 0 || (sp == 0 && f != EOM_VK_FORMAT_R8_UNORM) ||
                (sp == 1 && f != EOM_VK_FORMAT_R8G8_UNORM)) {
              bad = 1;
              break;
            }
            uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
            memcpy(region, &color, 4);
            memcpy(region + 28, &color, 4);
            copy((void *)native_cb, (void *)src_state->plane_native[sp], (uint32_t)args[2],
                 (void *)native_dst, (uint32_t)args[4], 1, region);
          } else {
            uint32_t f = src_state->info.format;
            if (dp < 0 || (dp == 0 && f != EOM_VK_FORMAT_R8_UNORM) ||
                (dp == 1 && f != EOM_VK_FORMAT_R8G8_UNORM)) {
              bad = 1;
              break;
            }
            uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
            memcpy(region, &color, 4);
            memcpy(region + 28, &color, 4);
            copy((void *)native_cb, (void *)native_src, (uint32_t)args[2],
                 (void *)dst_state->plane_native[dp], (uint32_t)args[4], 1, region);
          }
        }
        if (bad) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] NV12 virtual image-to-image copy unsupported "
                    "(src=%d dst=%d regions=%u)\n",
                    src_v, dst_v, count);
          result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
          break;
        }
        result = VK_SUCCESS;
        break;
      }
    }
    copy((void *)native_cb, (void *)native_src, (uint32_t)args[2], (void *)native_dst,
         (uint32_t)args[4], count, (const void *)(uintptr_t)args[6]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BLIT_IMAGE: {
    const uint64_t *args = (const uint64_t *)(uintptr_t)a[0];
    if (!args || !eom_opencl_guest_range((uintptr_t)args, 8 * sizeof(uint64_t), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_cb = handle_lookup(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_src = handle_lookup(args[1], EOM_VK_HANDLE_IMAGE);
    uintptr_t native_dst = handle_lookup(args[3], EOM_VK_HANDLE_IMAGE);
    uint32_t count = (uint32_t)args[5];
    if (!native_cb || !native_device || !instance || !native_src || !native_dst || count > 64 ||
        (count && (!args[6] ||
                   !eom_opencl_guest_range((uintptr_t)args[6], (uint64_t)count * 80, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    {
      eom_vk_image_state *src_state = image_state_find(args[1]);
      eom_vk_image_state *dst_state = image_state_find(args[3]);
      if ((src_state && src_state->virtual_nv12) || (dst_state && dst_state->virtual_nv12)) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr,
                  "[VULKAN] NV12 virtual blit rejected: multi-planar formats require a "
                  "sampler YCbCr conversion, forbidden for blits "
                  "(VUID-vkCmdBlitImage-srcImage-06421/dstImage-06422) src=%d dst=%d regions=%u\n",
                  src_state && src_state->virtual_nv12, dst_state && dst_state->virtual_nv12,
                  count);
        result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
        break;
      }
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*blit_image_fn)(void *, void *, uint32_t, void *, uint32_t, uint32_t,
                                  const void *, uint32_t);
    blit_image_fn blit =
        get_device_proc
            ? (blit_image_fn)get_device_proc((VkDevice)native_device, "vkCmdBlitImage")
            : NULL;
    if (!blit) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    blit((void *)native_cb, (void *)native_src, (uint32_t)args[2], (void *)native_dst,
         (uint32_t)args[4], count, (const void *)(uintptr_t)args[6], (uint32_t)args[7]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_FLUSH_MAPPED_MEMORY_RANGES:
  case EOM_VK_INVALIDATE_MAPPED_MEMORY_RANGES: {
    int flush = request.operation == EOM_VK_FLUSH_MAPPED_MEMORY_RANGES;
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[1];
    const uint64_t *ranges = (const uint64_t *)(uintptr_t)a[2];
    if (!native_device || !instance || count > 32 ||
        (count && (!ranges ||
                   !eom_opencl_guest_range((uintptr_t)ranges, (uint64_t)count * 40, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t local[32][5];
    int bad = 0;
    for (uint32_t k = 0; k < count; k++) {
      memcpy(local[k], ranges + (size_t)k * 5, 40);
      local[k][2] = (uint64_t)handle_lookup(local[k][2], EOM_VK_HANDLE_DEVICE_MEMORY);
      if (!local[k][2]) {
        bad = 1;
        break;
      }
    }
    if (bad) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*mapped_fn)(void *, uint32_t, const void *);
    mapped_fn mapped =
        get_device_proc
            ? (mapped_fn)get_device_proc((VkDevice)native_device,
                                        flush ? "vkFlushMappedMemoryRanges"
                                              : "vkInvalidateMappedMemoryRanges")
            : NULL;
    if (!mapped) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    result = mapped((void *)native_device, count, local);
    break;
  }
  case EOM_VK_WAIT_SEMAPHORES: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    if (!native_device || !instance || !info ||
        !eom_opencl_guest_range((uintptr_t)info, 40, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t flags = (uint32_t)info[2];
    uint32_t count = (uint32_t)(info[2] >> 32);
    const uint64_t *sems = (const uint64_t *)(uintptr_t)info[3];
    const uint64_t *values = (const uint64_t *)(uintptr_t)info[4];
    if (!count || count > 32 || !sems || !values ||
        !eom_opencl_guest_range((uintptr_t)sems, (uint64_t)count * 8, 0) ||
        !eom_opencl_guest_range((uintptr_t)values, (uint64_t)count * 8, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint64_t native_sems[32];
    for (uint32_t k = 0; k < count; k++) {
      native_sems[k] = (uint64_t)handle_lookup(sems[k], EOM_VK_HANDLE_SEMAPHORE);
      if (!native_sems[k]) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED)
      break;
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*wait_sems_fn)(void *, const void *, uint64_t);
    wait_sems_fn wait_sems =
        get_device_proc
            ? (wait_sems_fn)get_device_proc((VkDevice)native_device, "vkWaitSemaphores")
            : NULL;
    if (!wait_sems && get_device_proc)
      wait_sems = (wait_sems_fn)get_device_proc((VkDevice)native_device, "vkWaitSemaphoresKHR");
    if (!wait_sems) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    struct {
      uint32_t s_type, pad;
      uint64_t p_next;
      uint32_t flags, count;
      const uint64_t *sems;
      const uint64_t *values;
    } local = {0, 0, 0, flags, count, native_sems, values};
    local.s_type = (uint32_t)info[0];
    result = wait_sems((void *)native_device, &local, a[2]);
    break;
  }
  case EOM_VK_CMD_UPDATE_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_buffer = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
    if (!native_cb || !native_device || !instance || !native_buffer || !a[3] ||
        a[3] > 65536 || (a[3] & 3) ||
        !eom_opencl_guest_range((uintptr_t)a[4], (size_t)a[3], 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*update_fn)(void *, void *, uint64_t, uint64_t, const void *);
    update_fn update = get_device_proc ? (update_fn)get_device_proc((VkDevice)native_device,
                                                                    "vkCmdUpdateBuffer")
                                       : NULL;
    if (!update) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    update((void *)native_cb, (void *)native_buffer, a[2], a[3],
           (const void *)(uintptr_t)a[4]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_COPY_IMAGE_TO_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_image = handle_lookup(a[1], EOM_VK_HANDLE_IMAGE);
    uintptr_t native_buffer = handle_lookup(a[3], EOM_VK_HANDLE_BUFFER);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*copy_fn)(void *, void *, uint32_t, void *, uint32_t, const void *);
    copy_fn copy =
        get_device_proc ? (copy_fn)get_device_proc((VkDevice)native_device,
                                                   "vkCmdCopyImageToBuffer") : NULL;
    if (!copy) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_image_state *copy_state = image_state_find(a[1]);
    uint32_t region_count = (uint32_t)a[4];
    const uint64_t *regions = (const uint64_t *)(uintptr_t)a[5];
    if (region_count > 16 ||
        (region_count &&
         (!regions || !eom_opencl_guest_range((uintptr_t)regions,
                                              (uint64_t)region_count * 56, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (copy_state && copy_state->virtual_nv12) {
      int copy_failed = 0;
      for (uint32_t k = 0; k < region_count && !copy_failed; k++) {
        const uint64_t *r = regions + (size_t)k * 7;
        uint32_t aspect = (uint32_t)r[2];
        int planes[2];
        unsigned plane_count = 0;
        if (aspect & EOM_VK_IMAGE_ASPECT_COLOR) {
          planes[plane_count++] = 0;
          planes[plane_count++] = 1;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_0) {
          planes[plane_count++] = 0;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_1) {
          planes[plane_count++] = 1;
        }
        if (!plane_count) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr, "[VULKAN] NV12 image->buffer copy unsupported aspect=%#x\n",
                    aspect);
          result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
          copy_failed = 1;
          break;
        }
        for (unsigned p = 0; p < plane_count; p++) {
          uint64_t region[7];
          memcpy(region, r, sizeof(region));
          uint32_t plane_aspect = EOM_VK_IMAGE_ASPECT_COLOR;
          memcpy((char *)region + 16, &plane_aspect, 4);
          if (plane_count == 2 && planes[p] == 1) {
            /* A COLOR copy of a multi-planar image writes each plane
             * tightly packed: the UV plane starts after the Y plane and its
             * offsets/extents are in UV texels. */
            uint32_t w = (uint32_t)(r[5] >> 32);
            uint32_t h = (uint32_t)r[6];
            uint32_t x = (uint32_t)r[4];
            uint32_t y = (uint32_t)(r[4] >> 32);
            uint32_t row_length = (uint32_t)r[1];
            uint32_t image_height = (uint32_t)(r[1] >> 32);
            uint64_t y_bytes = (uint64_t)(row_length ? row_length : w) *
                               (image_height ? image_height : h);
            uint64_t offset = r[0] + y_bytes;
            memcpy((char *)region, &offset, 8);
            uint32_t px = x / 2, py = y / 2;
            uint64_t word = px | ((uint64_t)py << 32);
            memcpy((char *)region + 32, &word, 8);
            uint32_t pw = (w + 1) / 2;
            word = (r[5] & 0xffffffffull) | ((uint64_t)pw << 32);
            memcpy((char *)region + 40, &word, 8);
            uint32_t ph = (h + 1) / 2;
            word = ph | (r[6] & 0xffffffff00000000ull);
            memcpy((char *)region + 48, &word, 8);
          }
          copy((void *)native_cb, (void *)copy_state->plane_native[planes[p]], (uint32_t)a[2],
               (void *)native_buffer, 1, region);
        }
      }
      if (copy_failed)
        break;
    } else {
      copy((void *)native_cb, (void *)native_image, (uint32_t)a[2], (void *)native_buffer,
           region_count, regions);
    }
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_CLEAR_COLOR_IMAGE: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_image = handle_lookup(a[1], EOM_VK_HANDLE_IMAGE);
    if (!native_cb || !native_device || !instance || !native_image || !a[3]) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*clear_img_fn)(void *, void *, uint32_t, const void *, uint32_t, const void *);
    clear_img_fn clear_img =
        get_device_proc ? (clear_img_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCmdClearColorImage") : NULL;
    if (!clear_img) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_image_state *clear_state = image_state_find(a[1]);
    if (clear_state && clear_state->virtual_nv12) {
      uint32_t range_count = (uint32_t)a[4];
      const void *ranges = (const void *)(uintptr_t)a[5];
      if (range_count > 16 ||
          (range_count &&
           (!ranges || !eom_opencl_guest_range((uintptr_t)ranges,
                                               (uint64_t)range_count * 20, 0)))) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      int clear_failed = 0;
      for (uint32_t k = 0; k < range_count && !clear_failed; k++) {
        unsigned char range[20];
        memcpy(range, (const char *)ranges + (size_t)k * 20, sizeof(range));
        uint32_t aspect = 0;
        memcpy(&aspect, range, 4);
        int planes[2];
        unsigned plane_count = 0;
        if (aspect & EOM_VK_IMAGE_ASPECT_COLOR) {
          planes[plane_count++] = 0;
          planes[plane_count++] = 1;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_0) {
          planes[plane_count++] = 0;
        } else if (aspect & EOM_VK_IMAGE_ASPECT_PLANE_1) {
          planes[plane_count++] = 1;
        }
        if (!plane_count) {
          clear_failed = 1;
          result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
          break;
        }
        uint32_t color = EOM_VK_IMAGE_ASPECT_COLOR;
        memcpy(range, &color, 4);
        for (unsigned p = 0; p < plane_count; p++)
          clear_img((void *)native_cb, (void *)clear_state->plane_native[planes[p]],
                    (uint32_t)a[2], (const void *)(uintptr_t)a[3], 1, range);
      }
      if (clear_failed)
        break;
    } else {
      clear_img((void *)native_cb, (void *)native_image, (uint32_t)a[2],
                (const void *)(uintptr_t)a[3], (uint32_t)a[4], (const void *)(uintptr_t)a[5]);
    }
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BIND_VERTEX_BUFFERS: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint32_t count = (uint32_t)a[2];
    const uint64_t *buffers = (const uint64_t *)(uintptr_t)a[3];
    if (!native_cb || !native_device || !instance || count > 16 ||
        (count && (!buffers || !eom_opencl_guest_range((uintptr_t)buffers, (uint64_t)count * 8, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_buffers[16];
    for (uint32_t k = 0; k < count; k++)
      native_buffers[k] = handle_lookup(buffers[k], EOM_VK_HANDLE_BUFFER);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*bind_vb_fn)(void *, uint32_t, uint32_t, const void *, const void *);
    bind_vb_fn bind_vb =
        get_device_proc ? (bind_vb_fn)get_device_proc((VkDevice)native_device,
                                                      "vkCmdBindVertexBuffers") : NULL;
    if (!bind_vb) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    bind_vb((void *)native_cb, (uint32_t)a[1], count, native_buffers,
            (const void *)(uintptr_t)a[4]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BIND_PIPELINE: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_pipeline = handle_lookup(a[2], EOM_VK_HANDLE_PIPELINE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*bind_pipe_fn)(void *, uint32_t, void *);
    bind_pipe_fn bind_pipe =
        get_device_proc ? (bind_pipe_fn)get_device_proc((VkDevice)native_device,
                                                        "vkCmdBindPipeline") : NULL;
    if (!bind_pipe) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    bind_pipe((void *)native_cb, (uint32_t)a[1], (void *)native_pipeline);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BIND_DESCRIPTOR_SETS: {
    /* Eight parameters: the shim stages them in guest memory. */
    const uint64_t *args = (const uint64_t *)(uintptr_t)a[0];
    if (!args || !eom_opencl_guest_range((uintptr_t)args, 64, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_cb = handle_lookup(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(args[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_layout = handle_lookup(args[2], EOM_VK_HANDLE_PIPELINE_LAYOUT);
    uint32_t count = (uint32_t)args[4];
    const uint64_t *sets = (const uint64_t *)(uintptr_t)args[5];
    if (!native_cb || !native_device || !instance || count > 16 ||
        (count && (!sets || !eom_opencl_guest_range((uintptr_t)sets, (uint64_t)count * 8, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t native_sets[16];
    for (uint32_t k = 0; k < count; k++)
      native_sets[k] = handle_lookup(sets[k], EOM_VK_HANDLE_DESCRIPTOR_SET);
    if (getenv("EOM_VULKAN_TRACE"))
      fprintf(stderr,
              "[VULKAN] bind sets cb=%#llx native_cb=%p layout=%#llx native_layout=%p count=%u "
              "set0=%#llx native_set0=%p\n",
              (unsigned long long)args[0], (void *)native_cb,
              (unsigned long long)args[2], (void *)native_layout, count,
              count ? (unsigned long long)sets[0] : 0ULL, count ? (void *)native_sets[0] : NULL);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*bind_sets_fn)(void *, uint32_t, void *, uint32_t, uint32_t, const void *,
                                uint32_t, const void *);
    bind_sets_fn bind_sets =
        get_device_proc ? (bind_sets_fn)get_device_proc((VkDevice)native_device,
                                                       "vkCmdBindDescriptorSets") : NULL;
    if (!bind_sets) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    bind_sets((void *)native_cb, (uint32_t)args[1], (void *)native_layout, (uint32_t)args[3],
              count, native_sets, (uint32_t)args[6], (const void *)(uintptr_t)args[7]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BEGIN_RENDERING:
  case EOM_VK_CMD_END_RENDERING: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    int begin = request.operation == EOM_VK_CMD_BEGIN_RENDERING;
    if (!native_cb || !native_device || !instance ||
        (begin && (!a[1] || !eom_opencl_guest_range((uintptr_t)a[1],
                                                    sizeof(eom_vk_rendering_info), 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*end_pass_fn)(void *);
    end_pass_fn end_pass =
        get_device_proc
            ? (end_pass_fn)get_device_proc((VkDevice)native_device, "vkCmdEndRenderPass")
            : NULL;
    if (!begin) {
      if (!end_pass) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      end_pass((void *)native_cb);
      result = VK_SUCCESS;
      break;
    }
    typedef void (*begin_pass_fn)(void *, const void *, uint32_t);
    typedef int32_t (*create_pass_fn)(void *, const void *, const void *, void *);
    typedef int32_t (*create_fb_fn)(void *, const void *, const void *, void *);
    begin_pass_fn begin_pass =
        get_device_proc
            ? (begin_pass_fn)get_device_proc((VkDevice)native_device, "vkCmdBeginRenderPass")
            : NULL;
    create_pass_fn create_pass =
        get_device_proc
            ? (create_pass_fn)get_device_proc((VkDevice)native_device, "vkCreateRenderPass")
            : NULL;
    create_fb_fn create_fb =
        get_device_proc
            ? (create_fb_fn)get_device_proc((VkDevice)native_device, "vkCreateFramebuffer")
            : NULL;
    if (!begin_pass || !create_pass || !create_fb) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_rendering_info ri;
    memcpy(&ri, (const void *)(uintptr_t)a[1], sizeof(ri));
    if (getenv("EOM_VULKAN_TRACE"))
      fprintf(stderr,
              "[VULKAN] dyn begin color=%u depth=%d area=%ux%u+%d+%d layer=%u flags=%u\n",
              ri.color_count, ri.depth_attachment != 0, ri.area_width, ri.area_height,
              ri.area_x, ri.area_y, ri.layer_count, ri.flags);
    if (ri.s_type != 1000044000 || ri.color_count > 8) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (ri.color_count &&
        (!ri.color_attachments ||
         !eom_opencl_guest_range((uintptr_t)ri.color_attachments,
                                 (uint64_t)ri.color_count * sizeof(eom_vk_rendering_attachment),
                                 0))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (ri.depth_attachment &&
        !eom_opencl_guest_range((uintptr_t)ri.depth_attachment,
                                sizeof(eom_vk_rendering_attachment), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (ri.stencil_attachment &&
        !eom_opencl_guest_range((uintptr_t)ri.stencil_attachment,
                                sizeof(eom_vk_rendering_attachment), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    eom_vk_dyn_attachment attachments[10];
    eom_vk_dyn_attachment_reference color_refs[8];
    eom_vk_dyn_attachment_reference depth_ref;
    uint64_t views[10];
    uint32_t dyn_clears[10][4];
    uint32_t attachment_count = 0;
    int has_depth = 0;
    int bad = 0;
    uint64_t pass_key = UINT64_C(1469598103934665603);
    uint64_t fb_key = UINT64_C(1469598103934665603);
    pass_key = dyn_hash(pass_key, ri.color_count);
    for (uint32_t i = 0; i < ri.color_count; ++i) {
      eom_vk_rendering_attachment att;
      memcpy(&att, (const uint8_t *)(uintptr_t)ri.color_attachments + i * sizeof(att),
             sizeof(att));
      uintptr_t native_view = handle_lookup(att.image_view, EOM_VK_HANDLE_IMAGE_VIEW);
      uint32_t format =
          (uint32_t)handle_metadata(att.image_view, EOM_VK_HANDLE_IMAGE_VIEW);
      if (!native_view || !format) {
        bad = 1;
        break;
      }
      eom_vk_dyn_attachment *da = &attachments[attachment_count];
      da->format = format;
      da->samples = 1;
      da->load_op = dyn_load_op(att.load_op);
      da->store_op = dyn_store_op(att.store_op);
      da->stencil_load_op = 2;
      da->stencil_store_op = 1;
      da->initial_layout = att.image_layout;
      da->final_layout = att.image_layout;
      color_refs[i].attachment = attachment_count;
      color_refs[i].layout = att.image_layout;
      views[attachment_count] = native_view;
      memcpy(dyn_clears[attachment_count], att.clear_value, 16);
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr,
                "[VULKAN] dyn color[%u] view=%#llx fmt=%u load=%u store=%u layout=%u\n", i,
                (unsigned long long)att.image_view, format, da->load_op, da->store_op,
                att.image_layout);
      pass_key = dyn_hash(pass_key, ((uint64_t)format << 32) | da->load_op);
      pass_key = dyn_hash(pass_key, ((uint64_t)da->store_op << 32) | att.image_layout);
      fb_key = dyn_hash(fb_key, att.image_view);
      attachment_count++;
    }
    if (!bad && ri.depth_attachment) {
      eom_vk_rendering_attachment att;
      memcpy(&att, (const void *)(uintptr_t)ri.depth_attachment, sizeof(att));
      uintptr_t native_view = handle_lookup(att.image_view, EOM_VK_HANDLE_IMAGE_VIEW);
      uint32_t format =
          (uint32_t)handle_metadata(att.image_view, EOM_VK_HANDLE_IMAGE_VIEW);
      if (!native_view || !format) {
        bad = 1;
      } else {
        eom_vk_dyn_attachment *da = &attachments[attachment_count];
        da->format = format;
        da->samples = 1;
        da->load_op = dyn_load_op(att.load_op);
        da->store_op = dyn_store_op(att.store_op);
        da->stencil_load_op = 2;
        da->stencil_store_op = 1;
        if (ri.stencil_attachment) {
          eom_vk_rendering_attachment stencil;
          memcpy(&stencil, (const void *)(uintptr_t)ri.stencil_attachment, sizeof(stencil));
          if (stencil.image_view == att.image_view) {
            da->stencil_load_op = dyn_load_op(stencil.load_op);
            da->stencil_store_op = dyn_store_op(stencil.store_op);
          }
        }
        da->initial_layout = att.image_layout;
        da->final_layout = att.image_layout;
        depth_ref.attachment = attachment_count;
        depth_ref.layout = att.image_layout;
        views[attachment_count] = native_view;
        memcpy(dyn_clears[attachment_count], att.clear_value, 16);
        pass_key = dyn_hash(pass_key, ((uint64_t)format << 32) | da->load_op);
        pass_key = dyn_hash(pass_key, ((uint64_t)da->store_op << 32) | att.image_layout);
        fb_key = dyn_hash(fb_key, att.image_view);
        has_depth = 1;
        attachment_count++;
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr,
                  "[VULKAN] dyn depth view=%#llx fmt=%u load=%u store=%u layout=%u stencil=%u/%u\n",
                  (unsigned long long)att.image_view, format, da->load_op, da->store_op,
                  att.image_layout, da->stencil_load_op, da->stencil_store_op);
      }
    }
    if (bad || !attachment_count) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    eom_vk_dyn_subpass subpass;
    memset(&subpass, 0, sizeof(subpass));
    subpass.pipeline_bind_point = 0; /* VK_PIPELINE_BIND_POINT_GRAPHICS */
    subpass.color_count = ri.color_count;
    subpass.colors = color_refs;
    subpass.depth_stencil = has_depth ? &depth_ref : NULL;
    eom_vk_dyn_render_pass_create_info pass_info;
    memset(&pass_info, 0, sizeof(pass_info));
    pass_info.s_type = 38; /* VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO */
    pass_info.attachment_count = attachment_count;
    pass_info.attachments = attachments;
    pass_info.subpass_count = 1;
    pass_info.subpasses = &subpass;
    eom_vk_dynamic_pass *entry = dyn_pass_find(native_device, pass_key, fb_key);
    if (!entry) {
      if (dynamic_pass_count >= EOM_VK_DYNAMIC_PASS_CAPACITY) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        break;
      }
      uint64_t native_pass = 0;
      result = (int32_t)create_pass((void *)native_device, &pass_info, NULL, &native_pass);
      if (result != VK_SUCCESS)
        break;
      eom_vk_dyn_framebuffer_create_info fb;
      memset(&fb, 0, sizeof(fb));
      fb.s_type = 37; /* VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO */
      fb.render_pass = native_pass;
      fb.attachment_count = attachment_count;
      fb.attachments = views;
      fb.width = ri.area_x + ri.area_width;
      fb.height = ri.area_y + ri.area_height;
      fb.layers = ri.layer_count ? ri.layer_count : 1;
      uint64_t native_fb = 0;
      result = (int32_t)create_fb((void *)native_device, &fb, NULL, &native_fb);
      if (result != VK_SUCCESS) {
        typedef void (*destroy_pass_fn)(void *, void *, const void *);
        destroy_pass_fn destroy_pass =
            get_device_proc
                ? (destroy_pass_fn)get_device_proc((VkDevice)native_device,
                                                   "vkDestroyRenderPass")
                : NULL;
        if (destroy_pass)
          destroy_pass((void *)native_device, (void *)native_pass, NULL);
        break;
      }
      entry = &dynamic_passes[dynamic_pass_count++];
      entry->device = native_device;
      entry->pass_key = pass_key;
      entry->fb_key = fb_key;
      entry->render_pass = native_pass;
      entry->framebuffer = native_fb;
    }
    eom_vk_dyn_render_pass_begin_info begin_info;
    memset(&begin_info, 0, sizeof(begin_info));
    begin_info.s_type = 43; /* VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO */
    begin_info.render_pass = entry->render_pass;
    begin_info.framebuffer = entry->framebuffer;
    begin_info.area_x = ri.area_x;
    begin_info.area_y = ri.area_y;
    begin_info.area_width = ri.area_width;
    begin_info.area_height = ri.area_height;
    begin_info.clear_count = attachment_count;
    begin_info.clear_values = dyn_clears;
    begin_pass((void *)native_cb, &begin_info, (ri.flags & 1) ? 0 : 1);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_BEGIN_RENDER_PASS: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    if (!native_cb || !native_device || !instance || !info ||
        !eom_opencl_guest_range((uintptr_t)info, 64, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uintptr_t render_pass = handle_lookup(info[2], EOM_VK_HANDLE_RENDER_PASS);
    uintptr_t framebuffer = handle_lookup(info[3], EOM_VK_HANDLE_FRAMEBUFFER);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*begin_rp_fn)(void *, const void *, unsigned);
    begin_rp_fn begin = get_device_proc
                            ? (begin_rp_fn)get_device_proc((VkDevice)native_device,
                                                          "vkCmdBeginRenderPass")
                            : NULL;
    if (!begin) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    struct {
      uint32_t sType, pad;
      uint64_t pNext, render_pass, framebuffer;
      int32_t area[4];
      uint32_t clear_count, pad2;
      uint64_t clear_values;
    } local = {0, 0, 0, 0, 0, {0, 0, 0, 0}, 0, 0, 0};
    local.sType = (uint32_t)info[0];
    local.pNext = info[1];
    local.render_pass = (uint64_t)render_pass;
    local.framebuffer = (uint64_t)framebuffer;
    memcpy(local.area, &info[4], sizeof(local.area));
    local.clear_count = (uint32_t)info[6];
    local.clear_values = info[7];
    begin((void *)native_cb, &local, (unsigned)a[2]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CMD_END_RENDER_PASS: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*end_rp_fn)(void *);
    end_rp_fn end = get_device_proc
                        ? (end_rp_fn)get_device_proc((VkDevice)native_device,
                                                    "vkCmdEndRenderPass")
                        : NULL;
    if (!end) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    end((void *)native_cb);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_BIND_IMAGE_MEMORY: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uintptr_t native_image = handle_lookup(a[1], EOM_VK_HANDLE_IMAGE);
    uintptr_t native_memory = handle_lookup(a[2], EOM_VK_HANDLE_DEVICE_MEMORY);
    if (!native_device || !instance || !native_image || !native_memory) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*bind_img_fn)(void *, void *, void *, uint64_t);
    bind_img_fn bind = get_device_proc ? (bind_img_fn)get_device_proc((VkDevice)native_device,
                                                                      "vkBindImageMemory")
                                       : NULL;
    eom_vk_image_state *state = image_state_find(a[1]);
    eom_vk_import_record *record = import_find(a[2]);
    if (!record) {
      if (!bind) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      if (state && state->virtual_nv12) {
        /* A virtual NV12 image is two host images: bind both to the one
         * guest allocation at the plane offsets the requirements report. */
        result = (int32_t)bind((void *)native_device, (void *)state->plane_native[0],
                               (void *)native_memory, a[3]);
        if (result == VK_SUCCESS)
          result = (int32_t)bind((void *)native_device, (void *)state->plane_native[1],
                                 (void *)native_memory, a[3] + state->plane_offset[1]);
        break;
      }
      result = (int32_t)bind((void *)native_device, (void *)native_image,
                             (void *)native_memory, a[3]);
      break;
    }
    if (record->image_token && record->image_token != a[1]) {
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    record->image_token = a[1];
    if (!state || !bind) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    typedef int32_t (*create_img_fn)(void *, const void *, const void *, void *);
    create_img_fn create =
        get_device_proc
            ? (create_img_fn)get_device_proc((VkDevice)native_device, "vkCreateImage")
            : NULL;
    typedef void (*get_req_fn)(void *, void *, void *);
    get_req_fn get_req =
        get_device_proc
            ? (get_req_fn)get_device_proc((VkDevice)native_device, "vkGetImageMemoryRequirements")
            : NULL;
    typedef void (*destroy_img_fn)(void *, void *, const void *);
    destroy_img_fn destroy_img =
        get_device_proc
            ? (destroy_img_fn)get_device_proc((VkDevice)native_device, "vkDestroyImage")
            : NULL;
    /* VK_EXT_metal_objects imports a single-plane IOSurface. MoltenVK cannot
     * import NV12: the IOSurface plane count and bytes per element do not
     * match a multi-planar VkImage. A guest NV12 image is virtual (two host
     * plane images), and the VA-API NV12 token is exposed as per-plane R8 (Y)
     * and RG8 (interleaved UV) imports. Each plane is GPU-copied into its own
     * single-plane IOSurface; a request for any other format is rejected,
     * never silently handed BGRA. */
    if ((!record->frame || !record->iosurface) && !record->cpu_payload) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr, "[VULKAN] DRM import rejected at bind: fourcc=%#x frame=%d cpu=%d\n",
                record->fourcc, !!record->frame, !!record->cpu_payload);
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    const unsigned plane_total = state->virtual_nv12 ? 2 : 1;
    result = VK_SUCCESS;
    for (unsigned vp = 0; vp < plane_total && result == VK_SUCCESS; ++vp) {
      const eom_vk_image_info *plane_info =
          state->virtual_nv12 ? &state->plane_info[vp] : &state->info;
      uint64_t memory_offset = state->virtual_nv12 ? state->plane_offset[vp] : 0;
      uint64_t *surface_owner = state->virtual_nv12 ? &state->plane_surfaces[vp]
                                                   : &record->plane_surface;
      uint64_t *aux_memory_slot =
          state->virtual_nv12 ? &state->plane_aux_memory[vp] : &state->aux_memory;
      uint64_t *aux_frame_slot =
          state->virtual_nv12 ? &state->plane_aux_frame[vp] : &state->aux_frame;
      int *aux_locked_slot =
          state->virtual_nv12 ? &state->plane_aux_locked[vp] : &state->aux_locked;
      uint64_t import_surface = record->iosurface;
      unsigned plane = 0;
      int plane_import = 0;
      if (record->fourcc == EOM_DRM_FORMAT_NV12) {
        plane = state->virtual_nv12 ? vp
                : state->drm_import ? state->drm_plane
                : plane_info->format == EOM_VK_FORMAT_R8_UNORM ? 0
                : plane_info->format == EOM_VK_FORMAT_R8G8_UNORM ? 1
                                                                 : 2;
        if (plane > 1) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] NV12 import rejected: image format=%u is not R8/RG8\n",
                    plane_info->format);
          result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
          break;
        }
        /* The image extent must match the plane it aliases: R8 is the luma
         * plane (full size), RG8 the interleaved chroma plane (half size,
         * rounded up). A mismatch would silently import the wrong plane. */
        if (record->width && record->height) {
          uint32_t pw = 0, ph = 0;
          nv12_plane_extent(record->width, record->height, plane, &pw, &ph);
          if (plane_info->extent.width != pw || plane_info->extent.height != ph) {
            if (getenv("EOM_VULKAN_TRACE"))
              fprintf(stderr,
                      "[VULKAN] NV12 import rejected: image extent %ux%u != plane %u "
                      "%ux%u\n",
                      plane_info->extent.width, plane_info->extent.height, plane, pw, ph);
            result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            break;
          }
        }
      } else if (plane_info->format != EOM_VK_FORMAT_B8G8R8A8_UNORM) {
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] token import rejected: image format=%u\n",
                  plane_info->format);
        result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
        break;
      }

      /* ICDs without VK_EXT_metal_objects cannot import an IOSurface. When
       * VK_EXT_external_memory_host is available, alias the decoded plane
       * instead: a linear image bound to host-pointer memory reads the
       * CVPixelBuffer bytes directly (no pixel copy). */
      if ((record->frame || record->cpu_payload) && !host_has_metal_objects &&
          host_has_external_memory_host) {
        typedef VkResult (*host_ptr_props_fn)(void *, uint32_t, const void *, void *);
        typedef int32_t (*alloc_mem_fn)(void *, const void *, const void *, void *);
        typedef void (*free_mem_fn)(void *, void *, const void *);
        host_ptr_props_fn host_ptr_props =
            get_device_proc ? (host_ptr_props_fn)get_device_proc(
                                  (VkDevice)native_device, "vkGetMemoryHostPointerPropertiesEXT")
                            : NULL;
        alloc_mem_fn alloc_host =
            get_device_proc ? (alloc_mem_fn)get_device_proc((VkDevice)native_device,
                                                           "vkAllocateMemory")
                            : NULL;
        free_mem_fn free_host =
            get_device_proc ? (free_mem_fn)get_device_proc((VkDevice)native_device, "vkFreeMemory")
                            : NULL;
        unsigned pw = plane ? (record->width + 1) / 2 : record->width;
        unsigned ph = plane ? (record->height + 1) / 2 : record->height;
        const void *base = NULL;
        unsigned pitch = 0;
        void *held = NULL, *held_surface = NULL;
        unsigned held_w = 0, held_h = 0;
        int locked = 0;
        if (!host_ptr_props || !alloc_host || !free_host ||
            plane_info->extent.width != pw || plane_info->extent.height != ph) {
          result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
          break;
        }
        if (record->frame) {
          if (eom_gpu_nv12_plane_pointer((void *)(uintptr_t)record->frame, plane, &base, &pitch) ||
              eom_video_token_retain_iosurface(record->token, &held, &held_surface, &held_w,
                                              &held_h)) {
            result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            break;
          }
          locked = 1;
        } else {
          if (!record->plane_pitch[plane] ||
              record->plane_offset[plane] +
                      (uint64_t)record->plane_pitch[plane] * ph >
                  record->cpu_size) {
            result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            break;
          }
          base = (const char *)record->cpu_payload + record->plane_offset[plane];
          pitch = record->plane_pitch[plane];
        }
        eom_vk_image_info linear = *plane_info;
        linear.tiling = 1; /* VK_IMAGE_TILING_LINEAR */
        linear.p_next = NULL;
        void *imported = NULL;
        VkResult r = (VkResult)(int32_t)create((void *)native_device, &linear, NULL, &imported);
        struct {
          uint64_t size, alignment;
          uint32_t memory_type_bits, pad;
        } mr = {0, 0, 0, 0};
        if (r == VK_SUCCESS && imported)
          get_req((void *)native_device, imported, &mr);
        struct {
          uint32_t s_type, pad;
          void *p_next;
          uint32_t memory_type_bits, pad2;
        } pointer_props = {1000178001u, 0, NULL, 0, 0};
        if (r == VK_SUCCESS)
          r = host_ptr_props((void *)native_device, 0x80 /* HOST_ALLOCATION */, base,
                             &pointer_props);
        uint32_t memory_type = UINT32_MAX;
        for (uint32_t i = 0; r == VK_SUCCESS && i < 32; ++i)
          if ((pointer_props.memory_type_bits & mr.memory_type_bits & (1u << i))) {
            memory_type = i;
            break;
          }
        if (r == VK_SUCCESS && memory_type == UINT32_MAX)
          r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        uint64_t aux_memory = 0;
        if (r == VK_SUCCESS) {
          struct {
            uint32_t s_type, pad;
            void *p_next;
            uint32_t handle_type, pad2;
            void *pointer;
          } host_import = {1000178000u, 0, NULL, 0x80, 0, (void *)base};
          struct {
            uint32_t s_type, pad;
            void *p_next;
            uint64_t size;
            uint32_t type, pad2;
          } alloc_info = {5, 0, &host_import, mr.size, memory_type, 0};
          r = (VkResult)(int32_t)alloc_host((void *)native_device, &alloc_info, NULL,
                                           &aux_memory);
        }
        if (r == VK_SUCCESS)
          r = (VkResult)(int32_t)bind((void *)native_device, imported,
                                     (void *)(uintptr_t)aux_memory, 0);
        if (r == VK_SUCCESS) {
          uintptr_t current_native =
              state->virtual_nv12 ? state->plane_native[vp] : native_image;
          destroy_img((void *)native_device, (void *)current_native, NULL);
          if (state->virtual_nv12)
            state->plane_native[vp] = (uintptr_t)imported;
          if (!state->virtual_nv12 || vp == 0)
            for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
              if (handles[i].token == a[1])
                handles[i].native = (uintptr_t)imported;
          *aux_memory_slot = aux_memory;
          *aux_frame_slot = (uint64_t)(uintptr_t)held;
          *aux_locked_slot = locked;
          state->memory_token = a[2];
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] host-pointer import image=%#llx plane=%u %ux%u pitch=%u "
                    "size=%llu type=%u\n",
                    (unsigned long long)a[1], plane, plane_info->extent.width,
                    plane_info->extent.height, pitch, (unsigned long long)mr.size,
                    memory_type);
        } else {
          if (aux_memory)
            free_host((void *)native_device, (void *)(uintptr_t)aux_memory, NULL);
          if (imported)
            destroy_img((void *)native_device, imported, NULL);
          if (locked)
            eom_gpu_nv12_plane_unlock((void *)(uintptr_t)record->frame);
          if (held)
            eom_video_token_release(held);
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr, "[VULKAN] host-pointer import failed result=%d pitch=%u\n", (int)r,
                    pitch);
          result = r;
        }
        continue;
      }

      if (record->fourcc == EOM_DRM_FORMAT_NV12) {
        void *surface = eom_gpu_nv12_plane_iosurface_create(plane, plane_info->extent.width,
                                                           plane_info->extent.height);
        if (!surface) {
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr, "[VULKAN] NV12 plane %u surface allocation failed (%ux%u)\n", plane,
                    plane_info->extent.width, plane_info->extent.height);
          result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
          break;
        }
        /* A DRM-import or virtual image owns its plane surface for its whole
         * lifetime: the same VkDeviceMemory descriptor is shared by the Y and
         * UV plane images, so the import record cannot own a single surface. */
        if (state->drm_import || state->virtual_nv12) {
          surface_owner = &state->plane_surfaces[state->virtual_nv12 ? vp : 0];
          if (getenv("EOM_VULKAN_TRACE"))
            fprintf(stderr,
                    "[VULKAN] DRM plane bind image=%#llx plane=%u offset=%llu pitch=%llu\n",
                    (unsigned long long)a[1], plane,
                    (unsigned long long)(state->virtual_nv12 ? state->layout_offset[vp]
                                                             : state->drm_offset),
                    (unsigned long long)(state->virtual_nv12 ? state->layout_pitch[vp]
                                                             : state->drm_row_pitch));
        }
        if (*surface_owner)
          eom_gpu_surface_release((void *)(uintptr_t)*surface_owner);
        *surface_owner = (uint64_t)(uintptr_t)surface;
        import_surface = *surface_owner;
        plane_import = 1;
      }
      eom_vk_image_info info = *plane_info;
      eom_vk_import_metal_iosurface metal = {.s_type = EOM_VK_IMPORT_METAL_IOSURFACE_S_TYPE,
                                            .io_surface = (void *)(uintptr_t)import_surface};
      info.p_next = &metal;
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      if (create && get_req && destroy_img) {
        void *imported = NULL;
        result = (VkResult)(int32_t)create((void *)native_device, &info, NULL, &imported);
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] IOSurface import create=%d image=%p format=%u usage=%#x\n",
                  (int)result, imported, info.format, info.usage);
        struct { uint64_t size, alignment; uint32_t memory_type_bits, pad; } mr = {0, 0, 0, 0};
        if (result == VK_SUCCESS && imported) {
          get_req((void *)native_device, imported, &mr);
          if (!(mr.memory_type_bits & (1u << record->memory_type_index)) ||
              memory_offset > record->allocation_size ||
              mr.size > record->allocation_size - memory_offset) {
            if (getenv("EOM_VULKAN_TRACE"))
              fprintf(stderr,
                      "[VULKAN] IOSurface import memory mismatch need size=%llu offset=%llu "
                      "bits=%#x have size=%llu type=%u\n",
                      (unsigned long long)mr.size, (unsigned long long)memory_offset,
                      mr.memory_type_bits, (unsigned long long)record->allocation_size,
                      record->memory_type_index);
            result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
          } else {
            result = (VkResult)(int32_t)bind((void *)native_device, imported,
                                            (void *)native_memory, a[3] + memory_offset);
          }
          /* MoltenVK can re-initialize the imported IOSurface during
           * vkBindImageMemory (observed with host-visible memory types), so
           * the NV12 plane is copied after the bind, not before it. */
          if (result == VK_SUCCESS && plane_import) {
            int fill_failed = 0;
            if (record->frame) {
              fill_failed =
                  eom_gpu_nv12_plane_iosurface_fill((void *)(uintptr_t)*surface_owner,
                                                   (void *)(uintptr_t)record->frame, plane,
                                                   plane_info->extent.width,
                                                   plane_info->extent.height);
            } else {
              unsigned pw = plane ? (record->width + 1) / 2 : record->width;
              unsigned ph = plane ? (record->height + 1) / 2 : record->height;
              if (plane_info->extent.width != pw || plane_info->extent.height != ph ||
                  !record->plane_pitch[plane] ||
                  record->plane_offset[plane] + (uint64_t)record->plane_pitch[plane] * ph >
                      record->cpu_size) {
                fill_failed = 1;
              } else {
                fill_failed = eom_gpu_nv12_plane_iosurface_write(
                    (void *)(uintptr_t)*surface_owner,
                    (const char *)record->cpu_payload + record->plane_offset[plane], plane,
                    pw, ph, record->plane_pitch[plane]);
              }
            }
            if (fill_failed) {
              if (getenv("EOM_VULKAN_TRACE"))
                fprintf(stderr, "[VULKAN] NV12 plane %u copy failed after bind (cpu=%d)\n",
                        plane, !record->frame);
              result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            }
          }
          if (result == VK_SUCCESS) {
            uintptr_t current_native =
                state->virtual_nv12 ? state->plane_native[vp] : native_image;
            destroy_img((void *)native_device, (void *)current_native, NULL);
            if (state->virtual_nv12)
              state->plane_native[vp] = (uintptr_t)imported;
            if (!state->virtual_nv12 || vp == 0)
              for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
                if (handles[i].token == a[1])
                  handles[i].native = (uintptr_t)imported;
            if (getenv("EOM_VULKAN_TRACE"))
              fprintf(stderr, "[VULKAN] IOSurface import ok image=%#llx plane=%u size=%llu\n",
                      (unsigned long long)a[1], plane, (unsigned long long)mr.size);
          } else {
            destroy_img((void *)native_device, imported, NULL);
          }
        }
      }
    }
    break;
  }
  case EOM_VK_CREATE_BUFFER:
  case EOM_VK_BIND_BUFFER_MEMORY: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    if (request.operation == EOM_VK_CREATE_BUFFER) {
      uint64_t *out = (uint64_t *)(uintptr_t)a[3];
      if (!a[1] || !out || !eom_opencl_guest_range((uintptr_t)a[1], 56, 0) ||
          !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      typedef int32_t (*create_buf_fn)(void *, const void *, const void *, void *);
      create_buf_fn create =
          get_device_proc ? (create_buf_fn)get_device_proc((VkDevice)native_device,
                                                          "vkCreateBuffer") : NULL;
      if (!create) {
        result = VK_ERROR_EXTENSION_NOT_PRESENT;
        break;
      }
      void *native = NULL;
      result = (int32_t)create((void *)native_device, (const void *)(uintptr_t)a[1],
                               (const void *)(uintptr_t)a[2], &native);
      if (result == VK_SUCCESS && native)
        *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_BUFFER, (uintptr_t)a[0]);
    } else {
      uintptr_t native_buffer = handle_lookup(a[1], EOM_VK_HANDLE_BUFFER);
      uintptr_t native_memory = handle_lookup(a[2], EOM_VK_HANDLE_DEVICE_MEMORY);
      if (!native_buffer || !native_memory) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      typedef int32_t (*bind_buf_fn)(void *, void *, void *, uint64_t);
      bind_buf_fn bind =
          get_device_proc ? (bind_buf_fn)get_device_proc((VkDevice)native_device,
                                                         "vkBindBufferMemory") : NULL;
      result = bind ? (int32_t)bind((void *)native_device, (void *)native_buffer,
                                    (void *)native_memory, a[3])
                    : VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    break;
  }
  case EOM_VK_BEGIN_COMMAND_BUFFER:
  case EOM_VK_END_COMMAND_BUFFER: {
    uintptr_t native_cb = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t pool_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_BUFFER);
    uintptr_t device_token = handle_parent(pool_token, EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_cb || !native_device || !instance ||
        (request.operation == EOM_VK_BEGIN_COMMAND_BUFFER &&
         (!a[1] || !eom_opencl_guest_range((uintptr_t)a[1], 32, 0)))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*begin_fn)(void *, const void *);
    typedef int32_t (*end_fn)(void *);
    if (request.operation == EOM_VK_BEGIN_COMMAND_BUFFER) {
      begin_fn begin = get_device_proc
                           ? (begin_fn)get_device_proc((VkDevice)native_device,
                                                       "vkBeginCommandBuffer")
                           : NULL;
      result = begin ? (int32_t)begin((void *)native_cb, (const void *)(uintptr_t)a[1])
                     : VK_ERROR_EXTENSION_NOT_PRESENT;
    } else {
      end_fn end = get_device_proc
                       ? (end_fn)get_device_proc((VkDevice)native_device, "vkEndCommandBuffer")
                       : NULL;
      result = end ? (int32_t)end((void *)native_cb) : VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    break;
  }
  case EOM_VK_ALLOCATE_MEMORY: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 32, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*alloc_mem_fn)(void *, const void *, const void *, void *);
    alloc_mem_fn alloc_mem =
        get_device_proc ? (alloc_mem_fn)get_device_proc((VkDevice)native_device,
                                                       "vkAllocateMemory") : NULL;
    if (!alloc_mem) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    void *native = NULL;
    uint64_t local_info[4];
    memcpy(local_info, (const void *)(uintptr_t)a[1], sizeof(local_info));
    int import_fd = -1;
    int import_failed = 0;
    uint64_t dedicated_image_token = 0;
    struct eom_drm_descriptor import_desc;
    memset(&import_desc, 0, sizeof(import_desc));
    {
      /* First pass: locate and validate VkImportMemoryFdInfoKHR. The native
       * Vulkan driver has no Linux DRM fd to import, so the node is consumed
       * by the bridge instead of being forwarded. */
      uintptr_t src = (uintptr_t)local_info[1];
      for (int k = 0; src && k < 8; k++) {
        if (!eom_opencl_guest_range(src, 16, 0))
          break;
        uint64_t hdr[2];
        memcpy(hdr, (const void *)src, sizeof(hdr));
        if ((uint32_t)hdr[0] == EOM_VK_IMPORT_MEMORY_FD_INFO_S_TYPE &&
            eom_opencl_guest_range(src, sizeof(eom_vk_import_memory_fd_info), 0)) {
          eom_vk_import_memory_fd_info import;
          memcpy(&import, (const void *)src, sizeof(import));
          if ((import.handle_type != 1 /* OPAQUE_FD */ &&
               import.handle_type != EOM_VK_HANDLE_TYPE_DMA_BUF) ||
              read_drm_descriptor(import.fd, &import_desc)) {
            import_failed = 1;
          } else {
            import_fd = import.fd;
          }
          break;
        }
        src = (uintptr_t)hdr[1];
      }
      /* Second pass: copy the remaining nodes into a local arena. Dedicated
       * allocation info is dropped for imports: the VkImage is replaced at
       * bind time, so the memory cannot stay dedicated to the original. */
      uint8_t chain[8][64];
      src = (uintptr_t)local_info[1];
      uintptr_t next_slot = 0;
      local_info[1] = 0;
      for (int k = 0; src && k < 8; k++) {
        if (!eom_opencl_guest_range(src, 16, 0))
          break;
        uint64_t hdr[2];
        memcpy(hdr, (const void *)src, sizeof(hdr));
        /* Never read past the struct we model: nodes the bridge handles have
         * a fixed size, only unknown extension nodes get the 64-byte arena
         * copy. */
        size_t want = 64;
        if ((uint32_t)hdr[0] == EOM_VK_IMPORT_MEMORY_FD_INFO_S_TYPE)
          want = sizeof(eom_vk_import_memory_fd_info);
        else if ((uint32_t)hdr[0] == EOM_VK_MEMORY_DEDICATED_ALLOCATE_S_TYPE)
          want = 32;
        size_t copy = eom_opencl_guest_range(src, want, 0) ? want : 16;
        memcpy(chain[k], (const void *)src, copy);
        if ((uint32_t)hdr[0] == EOM_VK_IMPORT_MEMORY_FD_INFO_S_TYPE) {
          src = (uintptr_t)hdr[1];
          continue;
        }
        if ((uint32_t)hdr[0] == EOM_VK_MEMORY_DEDICATED_ALLOCATE_S_TYPE && copy >= 32) {
          uint64_t v;
          memcpy(&v, chain[k] + 16, 8);
          if (v)
            dedicated_image_token = v;
          eom_vk_image_state *dedicated_state = v ? image_state_find(v) : NULL;
          if (import_fd >= 0 || (dedicated_state && dedicated_state->virtual_nv12)) {
            /* A virtual image is two host images: no single one owns the
             * allocation. */
            src = (uintptr_t)hdr[1];
            continue;
          }
          if (v) {
            v = (uint64_t)handle_lookup(v, EOM_VK_HANDLE_IMAGE);
            memcpy(chain[k] + 16, &v, 8);
          }
          memcpy(&v, chain[k] + 24, 8);
          if (v) {
            v = (uint64_t)handle_lookup(v, EOM_VK_HANDLE_BUFFER);
            memcpy(chain[k] + 24, &v, 8);
          }
        }
        uint64_t zero = 0;
        memcpy(chain[k] + 8, &zero, 8);
        if (next_slot) {
          uint64_t np = (uint64_t)(uintptr_t)chain[k];
          memcpy((void *)next_slot, &np, 8);
        } else {
          local_info[1] = (uint64_t)(uintptr_t)chain[k];
        }
        next_slot = (uintptr_t)(chain[k] + 8);
        src = (uintptr_t)hdr[1];
      }
    }
    if (import_failed) {
      result = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
      break;
    }
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-MEM] size=%llu type=%u import=%d\n",
              (unsigned long long)local_info[2], (unsigned)local_info[3], import_fd >= 0);
    result = (int32_t)alloc_mem((void *)native_device, local_info,
                               (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native) {
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_DEVICE_MEMORY, (uintptr_t)a[0]);
      if (!*out) {
        typedef void (*free_mem_fn)(void *, void *, const void *);
        free_mem_fn free_mem =
            get_device_proc
                ? (free_mem_fn)get_device_proc((VkDevice)native_device, "vkFreeMemory")
                : NULL;
        if (free_mem)
          free_mem((void *)native_device, native, NULL);
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
        break;
      }
      if (import_fd >= 0) {
        VkResult import_error = VK_SUCCESS;
        eom_vk_import_record *record = import_alloc((uintptr_t)a[0], *out);
        if (!record) {
          import_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        } else {
          record->allocation_size = local_info[2];
          record->memory_type_index = (uint32_t)local_info[3];
          record->image_token = dedicated_image_token;
          record->flags = import_desc.flags;
          record->fourcc = import_desc.fourcc;
          record->width = import_desc.width;
          record->height = import_desc.height;
          for (unsigned p = 0; p < 2 && p < import_desc.num_planes; ++p) {
            record->plane_pitch[p] = import_desc.planes[p].pitch;
            record->plane_offset[p] = import_desc.planes[p].offset;
          }
          if (import_desc.flags & EOM_DRM_FLAG_CPU_PIXELS) {
            /* No native frame: keep the pixel payload, the fd may be closed
             * by the importer before the image is bound. */
            uint64_t need = 0;
            for (unsigned p = 0; p < import_desc.num_planes; ++p) {
              uint64_t end = import_desc.planes[p].offset + import_desc.planes[p].size;
              if (end > need)
                need = end;
            }
            void *payload = need ? malloc((size_t)need) : NULL;
            if (!payload ||
                pread(import_fd, payload, (size_t)need, sizeof(import_desc)) !=
                    (ssize_t)need) {
              free(payload);
              import_error = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            } else {
              record->cpu_payload = payload;
              record->cpu_size = need;
            }
          } else {
            void *frame = NULL, *surface = NULL;
            unsigned width = 0, height = 0;
            if (eom_video_token_retain_iosurface(import_desc.objects[0], &frame, &surface,
                                                &width, &height)) {
              import_error = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
            } else {
              record->frame = (uint64_t)(uintptr_t)frame;
              record->token = import_desc.objects[0];
              record->iosurface = (uint64_t)(uintptr_t)surface;
              if ((import_desc.width && width && import_desc.width != width) ||
                  (import_desc.height && height && import_desc.height != height)) {
                import_error = EOM_VK_ERROR_INVALID_EXTERNAL_HANDLE;
              }
            }
          }
        }
        if (import_error != VK_SUCCESS) {
          import_release(*out);
          typedef void (*free_mem_fn)(void *, void *, const void *);
          free_mem_fn free_mem =
              get_device_proc
                  ? (free_mem_fn)get_device_proc((VkDevice)native_device, "vkFreeMemory")
                  : NULL;
          if (free_mem)
            free_mem((void *)native_device, native, NULL);
          for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
            if (handles[i].token == *out)
              handles[i] = (eom_vk_handle){0};
          *out = 0;
          result = import_error;
          break;
        }
        struct stat import_stat;
        if (!fstat(import_fd, &import_stat)) {
          record->import_fd = import_fd;
          record->import_dev = (uint64_t)import_stat.st_dev;
          record->import_ino = (uint64_t)import_stat.st_ino;
        }
        if (getenv("EOM_VULKAN_TRACE"))
          fprintf(stderr, "[VULKAN] imported DRM fd memory=%#llx token=%#llx %ux%u cpu=%d\n",
                  (unsigned long long)*out, (unsigned long long)import_desc.objects[0],
                  import_desc.width, import_desc.height,
                  !!(import_desc.flags & EOM_DRM_FLAG_CPU_PIXELS));
      }
    }
    break;
  }
  case EOM_VK_ALLOCATE_DESCRIPTOR_SETS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const uint64_t *info = (const uint64_t *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[2];
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, 40, 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t count = (uint32_t)(info[3] & 0xffffffffu);
    uintptr_t native_pool = handle_lookup(info[2], EOM_VK_HANDLE_DESCRIPTOR_POOL);
    const uint64_t *layouts = (const uint64_t *)(uintptr_t)info[4];
    if (!native_pool || !count || count > 256 || !layouts ||
        !eom_opencl_guest_range((uintptr_t)layouts, (uint64_t)count * 8, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, (uint64_t)count * 8, 1)) {
      if (getenv("EOM_VULKAN_TRACE"))
        fprintf(stderr,
                "[VULKAN] alloc reject pool=%d count=%u layouts=%p layouts_ok=%d out_ok=%d\n",
                native_pool != 0, count, (const void *)layouts,
                layouts && eom_opencl_guest_range((uintptr_t)layouts, (uint64_t)count * 8, 0),
                eom_opencl_guest_range((uintptr_t)out, (uint64_t)count * 8, 1));
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* VkDescriptorSetAllocateInfo: pSetLayouts is a pointer to an array of
     * handles, not the array itself. */
    uint64_t native_layouts[256] = {0};
    struct {
      uint32_t sType, pad;
      uint64_t pNext, pool;
      uint32_t count, pad2;
      uint64_t layouts;
    } ai = {0, 0, 0, 0, 0, 0, 0};
    ai.sType = (uint32_t)info[0];
    ai.pool = (uint64_t)native_pool;
    ai.count = count;
    ai.layouts = (uint64_t)(uintptr_t)native_layouts;
    for (uint32_t k = 0; k < count; k++)
      native_layouts[k] = (uint64_t)handle_lookup_child(
          layouts[k], EOM_VK_HANDLE_DESCRIPTOR_SET_LAYOUT, (uintptr_t)a[0]);
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*alloc_sets_fn)(void *, const void *, void *);
    alloc_sets_fn alloc_sets =
        get_device_proc ? (alloc_sets_fn)get_device_proc((VkDevice)native_device,
                                                         "vkAllocateDescriptorSets") : NULL;
    if (!alloc_sets) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    if (getenv("ELFONMAC_DEBUG"))
      for (uint32_t k = 0; k < count; ++k) {
        eom_vk_layout_record *record = layout_record_find(layouts[k]);
        fprintf(stderr, "[VULKAN] alloc layout[%u]=%#llx native=%#llx bindings=%u",
                k, (unsigned long long)layouts[k],
                (unsigned long long)native_layouts[k], record ? record->count : 0);
        for (uint32_t b = 0; record && b < record->count && b < 8; ++b)
          fprintf(stderr, " t%u:%u", record->types[b], record->counts[b]);
        fprintf(stderr, "\n");
      }
    uintptr_t native_sets[256];
    memset(native_sets, 0, sizeof(native_sets));
    result = (int32_t)alloc_sets((void *)native_device, &ai, native_sets);
    int missing_set = result != VK_SUCCESS;
    for (uint32_t k = 0; k < count && !missing_set; ++k)
      if (!native_sets[k])
        missing_set = 1;
    if (getenv("EOM_VULKAN_TRACE"))
      fprintf(stderr,
              "[VULKAN] alloc count=%u pool=%#llx layout0=%#llx result=%d set0=%p missing=%d\n",
              count, (unsigned long long)ai.pool, (unsigned long long)native_layouts[0],
              (int)result, (void *)native_sets[0], missing_set);
    if (missing_set) {
      if (count != 1) {
        /* The single-set backup pool cannot satisfy a multi-set allocation. */
        if (result == VK_SUCCESS)
          result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      eom_vk_pool_backup *backup = pool_backup_find(info[2]);
      uintptr_t alt[16] = {0};
      int32_t alt_result = EOM_VK_ERROR_OUT_OF_POOL_MEMORY;
      uint64_t alt_layout = native_layouts[0];
      uint64_t alt_ai[5] = {34, 0, (uint64_t)ai.pool, 1, (uint64_t)(uintptr_t)&alt_layout};
      if (backup) {
        for (uint32_t p = 0; p < backup->pool_count; ++p) {
          if (backup->used[p] >= backup->max_sets)
            continue;
          memset(alt, 0, sizeof(alt));
          alt_result = (int32_t)alloc_sets((void *)native_device, alt_ai, alt);
          if (alt_result == VK_SUCCESS && alt[0]) {
            backup->used[p]++;
            break;
          }
        }
        typedef int32_t (*create_pool_fn)(void *, const void *, const void *, void *);
        create_pool_fn create_pool =
            get_device_proc ? (create_pool_fn)get_device_proc((VkDevice)native_device,
                                                              "vkCreateDescriptorPool")
                            : NULL;
        if (!alt[0] && create_pool && backup->pool_count < EOM_VK_MAX_BACKUP_POOLS) {
          struct {
            uint32_t s_type, pad;
            uint64_t next;
            uint32_t flags, max_sets, size_count, pad2;
            uint64_t sizes;
          } pi = {33, 0, 0, 0, backup->max_sets, backup->size_count, 0,
                  (uint64_t)(uintptr_t)backup->sizes};
          void *pool = NULL;
          if (create_pool((void *)native_device, &pi, NULL, &pool) == VK_SUCCESS && pool) {
            for (int attempt = 0; attempt < 4 && !alt[0]; ++attempt) {
              memset(alt, 0, sizeof(alt));
              alt_result = (int32_t)alloc_sets((void *)native_device, alt_ai, alt);
            }
            if (getenv("ELFONMAC_DEBUG"))
              fprintf(stderr, "[VULKAN] backup pool=%p alloc=%d set=%p\n", pool,
                      (int)alt_result, (void *)alt[0]);
            if (alt[0]) {
              backup->pools[backup->pool_count] = (uintptr_t)pool;
              backup->used[backup->pool_count] = 1;
              backup->pool_count++;
            }
          }
        }
      }
      if (alt[0]) {
        memcpy(native_sets, alt, (size_t)count * sizeof(native_sets[0]));
        result = VK_SUCCESS;
      } else if (result == VK_SUCCESS) {
        result = alt_result;
      }
    }
    if (result == VK_SUCCESS)
      for (uint32_t k = 0; k < count; k++) {
        out[k] = handle_insert(native_sets[k], EOM_VK_HANDLE_DESCRIPTOR_SET, info[2]);
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[VULKAN] alloc set[%u]=%#llx native=%p\n", k,
                  (unsigned long long)out[k], (void *)native_sets[k]);
      }
    break;
  }
  case EOM_VK_GET_DESCRIPTOR_SET_LAYOUT_SUPPORT: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || !a[1] || !a[2] ||
        !eom_opencl_guest_range((uintptr_t)a[1], 40, 0) ||
        !eom_opencl_guest_range((uintptr_t)a[2], 24, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef void (*support_fn)(void *, const void *, void *);
    support_fn get_support =
        get_device_proc
            ? (support_fn)get_device_proc((VkDevice)native_device,
                                         "vkGetDescriptorSetLayoutSupport")
            : NULL;
    if (!get_support) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    get_support((void *)native_device, (const void *)(uintptr_t)a[1],
                (void *)(uintptr_t)a[2]);
    result = VK_SUCCESS;
    break;
  }
  case EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT:
  case EOM_VK_CREATE_DESCRIPTOR_POOL: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    uint64_t *out = (uint64_t *)(uintptr_t)a[3];
    if (!native_device || !instance || !a[1] || a[2] || !out ||
        !eom_opencl_guest_range((uintptr_t)a[1], 32, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    const char *fname = request.operation == EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT
                            ? "vkCreateDescriptorSetLayout"
                            : "vkCreateDescriptorPool";
    typedef int32_t (*create_fn)(void *, const void *, const void *, void *);
    create_fn create = get_device_proc
                           ? (create_fn)get_device_proc((VkDevice)native_device, fname)
                           : NULL;
    if (!create) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    if (getenv("ELFONMAC_DEBUG")) {
      const unsigned char *g = (const unsigned char *)(uintptr_t)a[1];
      if (request.operation == EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT) {
        uint32_t bindings = *(const uint32_t *)(g + 20);
        const unsigned char *list = (const unsigned char *)(uintptr_t)*(const uint64_t *)(g + 24);
        fprintf(stderr,
                "[VULKAN] layout info device=%p token=%#llx sType=%u flags=%u bindings=%u "
                "pBindings=%p\n",
                (void *)native_device, (unsigned long long)a[0], *(const uint32_t *)(g + 0),
                *(const uint32_t *)(g + 16), bindings, (const void *)list);
        for (uint32_t b = 0; list && b < bindings && b < 8; ++b) {
          const uint32_t *e = (const uint32_t *)(list + (size_t)b * 24);
          fprintf(stderr,
                  "[VULKAN]   binding=%u type=%u count=%u stage=%#x immutable=%#llx\n",
                  e[0], e[1], e[2], e[3], (unsigned long long)*(const uint64_t *)(e + 4));
        }
      } else {
        uint32_t sizes = *(const uint32_t *)(g + 24);
        const unsigned char *list = (const unsigned char *)(uintptr_t)*(const uint64_t *)(g + 32);
        fprintf(stderr,
                "[VULKAN] pool info device=%p token=%#llx sType=%u flags=%u maxSets=%u "
                "sizes=%u pSizes=%p\n",
                (void *)native_device, (unsigned long long)a[0], *(const uint32_t *)(g + 0),
                *(const uint32_t *)(g + 16), *(const uint32_t *)(g + 20), sizes,
                (const void *)list);
        for (uint32_t s = 0; list && s < sizes && s < 8; ++s) {
          const uint32_t *e = (const uint32_t *)(list + (size_t)s * 8);
          fprintf(stderr, "[VULKAN]   pool type=%u count=%u\n", e[0], e[1]);
        }
      }
    }
    /* Hand MoltenVK host-owned copies: guest pNext chains and immutable
     * sampler pointers must not leak into the native driver. */
    struct {
      uint32_t s_type, pad;
      uint64_t next;
      uint32_t flags, count;
      uint64_t bindings;
    } layout_info;
    struct {
      uint32_t s_type, pad;
      uint64_t next;
      uint32_t flags, max_sets, size_count, pad2;
      uint64_t sizes;
    } pool_info;
    uint64_t bindings[32][3];
    uint64_t sizes[16];
    const void *host_info = NULL;
    const unsigned char *g = (const unsigned char *)(uintptr_t)a[1];
    if (request.operation == EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT) {
      uint32_t count = *(const uint32_t *)(g + 20);
      const unsigned char *list = (const unsigned char *)(uintptr_t)*(const uint64_t *)(g + 24);
      if (count > 32 ||
          (count && (!list || !eom_opencl_guest_range((uintptr_t)list, (uint64_t)count * 24, 0)))) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memset(&layout_info, 0, sizeof(layout_info));
      layout_info.s_type = 32; /* VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO */
      layout_info.flags = *(const uint32_t *)(g + 16);
      layout_info.count = count;
      layout_info.bindings = (uint64_t)(uintptr_t)bindings;
      for (uint32_t k = 0; k < count; ++k) {
        memcpy(&bindings[k], list + (size_t)k * 24, 24);
        bindings[k][2] = 0; /* pImmutableSamplers */
      }
      host_info = &layout_info;
    } else {
      uint32_t count = *(const uint32_t *)(g + 24);
      const unsigned char *list = (const unsigned char *)(uintptr_t)*(const uint64_t *)(g + 32);
      if (count > 16 ||
          (count && (!list || !eom_opencl_guest_range((uintptr_t)list, (uint64_t)count * 8, 0)))) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      memset(&pool_info, 0, sizeof(pool_info));
      pool_info.s_type = 33; /* VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO */
      pool_info.flags = *(const uint32_t *)(g + 16);
      pool_info.max_sets = *(const uint32_t *)(g + 20);
      pool_info.size_count = count;
      pool_info.sizes = (uint64_t)(uintptr_t)sizes;
      for (uint32_t k = 0; k < count; ++k)
        memcpy(&sizes[k], list + (size_t)k * 8, 8);
      host_info = &pool_info;
    }
    void *native = NULL;
    result = (int32_t)create((void *)native_device, host_info, NULL, &native);
    if (getenv("ELFONMAC_DEBUG")) {
      Dl_info dl = {0};
      dladdr((void *)create, &dl);
      uintptr_t vtable16 = (uintptr_t)dl.dli_fbase + 0x370108;
      fprintf(stderr,
              "[VULKAN] created %s native=%p result=%d create=%p off=%#llx "
              "vtable16=%#llx match=%d\n",
              fname, native, (int)result, (void *)create,
              (unsigned long long)((uintptr_t)create - (uintptr_t)dl.dli_fbase),
              (unsigned long long)vtable16, native == (void *)vtable16);
    }
    if (result == VK_SUCCESS && native) {
      *out = handle_insert((uintptr_t)native,
                           request.operation == EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT
                               ? EOM_VK_HANDLE_DESCRIPTOR_SET_LAYOUT
                               : EOM_VK_HANDLE_DESCRIPTOR_POOL,
                           (uintptr_t)a[0]);
      if (request.operation == EOM_VK_CREATE_DESCRIPTOR_POOL && *out &&
          pool_backup_count < EOM_VK_MAX_POOL_BACKUPS) {
        eom_vk_pool_backup *backup = &pool_backups[pool_backup_count++];
        memset(backup, 0, sizeof(*backup));
        backup->token = *out;
        backup->max_sets = pool_info.max_sets;
        backup->size_count = pool_info.size_count;
        memcpy(backup->sizes, sizes, sizeof(backup->sizes));
      }
      if (request.operation == EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT && *out &&
          layout_record_count < 64) {
        eom_vk_layout_record *record = &layout_records[layout_record_count++];
        memset(record, 0, sizeof(*record));
        record->token = *out;
        record->count = layout_info.count;
        for (uint32_t k = 0; k < layout_info.count && k < 8; ++k) {
          record->types[k] = (uint32_t)(bindings[k][0] >> 32);
          record->counts[k] = (uint32_t)bindings[k][1];
        }
      }
    }
    break;
  }
  case EOM_VK_ALLOCATE_COMMAND_BUFFERS: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    const void *info = (const void *)(uintptr_t)a[1];
    uint64_t *out = (uint64_t *)(uintptr_t)a[2];
    eom_vk_command_buffer_allocate_info allocation;
    if (!native_device || !instance || !info || !out ||
        !eom_opencl_guest_range((uintptr_t)info, sizeof(allocation), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    memcpy(&allocation, info, sizeof(allocation));
    uint32_t count = allocation.command_buffer_count;
    uintptr_t pool_token = allocation.command_pool;
    uintptr_t native_pool = handle_lookup_child(pool_token, EOM_VK_HANDLE_COMMAND_POOL, a[0]);
    if (allocation.s_type != 40 || allocation.p_next || allocation.level > 1 || !native_pool ||
        !count || count > 64 ||
        !eom_opencl_guest_range((uintptr_t)out, count * sizeof(*out), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    typedef int32_t (*alloc_cb_fn)(void *, const void *, void *);
    alloc_cb_fn alloc_cb =
        get_device_proc ? (alloc_cb_fn)get_device_proc((VkDevice)native_device,
                                                       "vkAllocateCommandBuffers") : NULL;
    if (!alloc_cb) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    unsigned available = 0;
    for (size_t i = 0; i < EOM_VK_HANDLE_CAPACITY; ++i)
      available += handles[i].token == 0;
    if (available < count) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
    }
    allocation.command_pool = native_pool;
    uintptr_t native_cb[64];
    result = alloc_cb((void *)native_device, &allocation, native_cb);
    if (result != VK_SUCCESS)
      break;
    for (uint32_t k = 0; k < count; k++)
      out[k] = handle_insert(native_cb[k], EOM_VK_HANDLE_COMMAND_BUFFER, pool_token);
    break;
  }
  case EOM_VK_QUEUE_WAIT_IDLE:
  case EOM_VK_DEVICE_WAIT_IDLE: {
    int is_queue = request.operation == EOM_VK_QUEUE_WAIT_IDLE;
    uintptr_t device_token = is_queue ? handle_parent(a[0], EOM_VK_HANDLE_QUEUE) : a[0];
    uintptr_t native_device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t native_object = is_queue ? handle_lookup(a[0], EOM_VK_HANDLE_QUEUE) : native_device;
    uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !native_object || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    eom_vk_queue_wait_idle_fn wait_idle =
        get_device_proc
            ? (eom_vk_queue_wait_idle_fn)get_device_proc(
                  (VkDevice)native_device, is_queue ? "vkQueueWaitIdle" : "vkDeviceWaitIdle")
            : NULL;
    result = wait_idle ? wait_idle(native_object) : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  default:
    result = VK_ERROR_INITIALIZATION_FAILED;
    break;
  }
  if (getenv("EOM_VULKAN_TRACE") || getenv("ELFONMAC_DEBUG")) {
    uint64_t tid = 0;
    pthread_threadid_np(NULL, &tid);
    fprintf(stderr, "[VULKAN] op=%u result=%d arg0=%#llx tid=%llu\n", request.operation, result,
            (unsigned long long)a[0], (unsigned long long)tid);
  }
  pthread_mutex_unlock(&dispatch_lock);
  return result;
}

int64_t eom_vulkan_syscall(uint64_t request_address, uint64_t a1, uint64_t a2, uint64_t a3,
                           uint64_t a4, uint64_t a5) {
  (void)a1;
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  return eom_vulkan_dispatch(request_address);
}
