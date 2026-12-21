#include "vulkan_bridge.h"
#include "vulkan_guest.h"
#include "opencl_memory.h"
#include "macos_window.h"
#include "x11_window.h"

#include <dlfcn.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A browser compositor can keep hundreds of descriptor sets and images live. */
#define EOM_VK_HANDLE_CAPACITY 4096
#define EOM_VK_MAX_DEVICES 128
#define EOM_VK_MAX_NAME 4096
#define EOM_VK_MAX_SURFACE_ITEMS 128
#define EOM_VK_TOKEN_TAG UINT64_C(0xe04d000000000000)
#define EOM_VK_TOKEN_MASK UINT64_C(0xffff000000000000)
#define EOM_VK_PORTABILITY_ENUMERATION_EXTENSION "VK_KHR_portability_enumeration"
#define EOM_VK_XLIB_SURFACE_EXTENSION "VK_KHR_xlib_surface"
#define EOM_VK_HEADLESS_SURFACE_EXTENSION "VK_EXT_headless_surface"
#define EOM_VK_PORTABILITY_ENUMERATION_BIT UINT32_C(0x00000001)
#define EOM_VK_HEADLESS_SURFACE_S_TYPE UINT32_C(1000256000)
#define EOM_VK_METAL_SURFACE_S_TYPE UINT32_C(1000217000)
#define EOM_VK_VARIABLE_POINTERS_FEATURES_S_TYPE UINT32_C(1000120000)
#define EOM_VK_IMAGE_FORMAT_LIST_S_TYPE UINT32_C(1000147000)
#define EOM_VK_DEVICE_QUEUE_S_TYPE UINT32_C(2)
#define EOM_VK_DEVICE_CREATE_S_TYPE UINT32_C(3)
#define EOM_VK_SWAPCHAIN_CREATE_S_TYPE UINT32_C(1000001000)
#define EOM_VK_TEST_CLEAR_R 0.91f
#define EOM_VK_TEST_CLEAR_G 0.13f
#define EOM_VK_TEST_CLEAR_B 0.67f
#define EOM_VK_ERROR_FORMAT_NOT_SUPPORTED (-11)
#define EOM_VK_ERROR_OUT_OF_POOL_MEMORY (-1000069000)
#define EOM_VK_ERROR_OUT_OF_DATE_KHR (-1000001004)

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
static vk_create_instance_fn host_create_instance;
static vk_destroy_instance_fn host_destroy_instance;
static vk_enumerate_devices_fn host_enumerate_devices;
static vk_get_device_properties_fn host_get_device_properties;
static vk_get_instance_proc_addr_fn host_get_instance_proc_addr;
static vk_create_device_fn host_create_device;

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
  const char *override = getenv("ELFONMAC_VULKAN_LIBRARY");
  if (override && *override) {
    vulkan_library = dlopen(override, RTLD_NOW | RTLD_LOCAL);
    if (!vulkan_library)
      return;
    direct_moltenvk = strstr(override, "MoltenVK") != NULL;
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
    /* ICD padrao: a biblioteca so exporta vk_icdGetInstanceProcAddr. */
    typedef void *(*icd_proc_fn)(void *, const char *);
    icd_proc_fn icd_get =
        (icd_proc_fn)dlsym(vulkan_library, "vk_icdGetInstanceProcAddr");
    if (icd_get) {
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
  if (!host_create_instance || !host_destroy_instance || !host_enumerate_devices ||
      !host_get_device_properties || !host_get_instance_proc_addr || !host_create_device) {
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
  if (slot == EOM_VK_HANDLE_CAPACITY)
    return 0;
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

static int copy_image_format_list(const void *source, eom_vk_image_format_list *list,
                                  uint32_t formats[32]) {
  if (!eom_opencl_guest_range((uintptr_t)source, sizeof(*list), 0))
    return 0;
  memcpy(list, source, sizeof(*list));
  if (list->s_type != EOM_VK_IMAGE_FORMAT_LIST_S_TYPE || list->p_next ||
      list->view_format_count > 32 ||
      !eom_opencl_guest_range((uintptr_t)list->view_formats,
                              list->view_format_count * sizeof(*formats), 0))
    return 0;
  if (list->view_format_count)
    memcpy(formats, list->view_formats, list->view_format_count * sizeof(*formats));
  list->view_formats = list->view_format_count ? formats : NULL;
  return 1;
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

/* Copy the acquired image into host-visible memory after the render semaphore
 * signals, then push the pixels to the guest XQuartz window. */
static VkResult present_swapchain_xlib(uintptr_t device_token, uintptr_t queue_token,
                                       uintptr_t swapchain_token, uint32_t image_index,
                                       uintptr_t wait_semaphore_token) {
  uintptr_t device = handle_lookup(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t queue = handle_lookup_child(queue_token, EOM_VK_HANDLE_QUEUE, device_token);
  uintptr_t instance_token = handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE);
  uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
  uintptr_t swapchain = handle_lookup_child(swapchain_token, EOM_VK_HANDLE_SWAPCHAIN, device_token);
  uintptr_t wait_semaphore =
      handle_lookup_child(wait_semaphore_token, EOM_VK_HANDLE_SEMAPHORE, device_token);
  uint64_t x11_window = 0;
  uint32_t width = 0, height = 0;
  uintptr_t image = handle_image(swapchain_token, image_index);
  if (!device || !queue || !instance || !swapchain || !wait_semaphore || !image ||
      !handle_x11_extent(swapchain_token, &x11_window, &width, &height) || !width || !height ||
      width > 4096 || height > 4096)
    return VK_ERROR_INITIALIZATION_FAILED;
  /* The X11 window is the real surface: when it no longer fits the
   * swapchain the app must recreate it instead of presenting stale pixels. */
  uint32_t window_width = 0, window_height = 0;
  if (!eom_x11_window_bounds(x11_window, &window_width, &window_height) ||
      window_width < width || window_height < height) {
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[VULKAN-PRESENT] out of date win=%#llx swapchain=%ux%u window=%ux%u\n",
              (unsigned long long)x11_window, width, height, window_width, window_height);
    return EOM_VK_ERROR_OUT_OF_DATE_KHR;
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

  const uint64_t render_finished = wait_semaphore;
  const uint32_t wait_stage = 0x1000; /* VK_PIPELINE_STAGE_TRANSFER_BIT */
  const uintptr_t command_buffers[] = {command_buffer};
  /* Present waits are binary semaphores. Consume the wait in the readback
   * submission; native present can run once the synchronous copy is complete. */
  const eom_vk_submit_info submit = {.s_type = 4,
                                     .wait_semaphore_count = 1,
                                     .wait_semaphores = &render_finished,
                                     .wait_dst_stage_masks = &wait_stage,
                                     .command_buffer_count = 1,
                                     .command_buffers = command_buffers};
  step = 10;
  if (queue_submit(queue, 1, &submit, readback_fence) != VK_SUCCESS)
    goto cleanup;
  if (from_ring) {
    slot->in_flight = 1;
    ring->next = (ring->next + 1) % VK_STAGE_SLOTS;
    /* Wait only on this submission, never on the whole queue. */
    if (wait_fences(device, 1, &slot->fence, 1, ~0ull) != VK_SUCCESS)
      goto cleanup;
  } else if (queue_wait_idle(queue) != VK_SUCCESS) {
    goto cleanup;
  }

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
  if (result == VK_SUCCESS)
    result = per_swapchain_result;
  if (result != VK_SUCCESS)
    goto cleanup;

  step = 12;
  uint32_t format = handle_format(swapchain_token);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN-PRESENT] swapchain format=%u\n", format);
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
  step = 13;
  int presented = eom_x11_present_rgba(x11_window, rgba, width, height);
  if (getenv("EOM_VK_PRES_DEBUG")) {
    const uint8_t *center = rgba + ((size_t)(height / 2) * width + width / 2) * 4;
    fprintf(stderr, "[VULKAN-PRESENT] X11 win=%#llx %ux%u center=(%u,%u,%u) present=%s\n",
            (unsigned long long)x11_window, width, height, center[0], center[1], center[2],
            presented ? "PASS" : "FAIL");
  }
  free(rgba);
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
    int headless_surface_requested = 0;
    for (uint32_t i = 0; i < guest_info.enabledExtensionCount; ++i) {
      uintptr_t slot = (uintptr_t)&guest_extensions[i];
      if (!eom_opencl_guest_range(slot, sizeof(const char *), 0) ||
          !guest_string((uintptr_t)guest_extensions[i])) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      if (direct_moltenvk && !strcmp(guest_extensions[i], EOM_VK_PORTABILITY_ENUMERATION_EXTENSION))
        continue; /* This is a Vulkan-loader extension, not a MoltenVK ICD ext. */
      if (!strcmp(guest_extensions[i], EOM_VK_XLIB_SURFACE_EXTENSION)) {
        xlib_surface_requested = 1;
        continue;
      }
      if (!strcmp(guest_extensions[i], EOM_VK_HEADLESS_SURFACE_EXTENSION))
        headless_surface_requested = 1;
      extension_names[host_extension_count++] = guest_extensions[i];
    }
    if (result == VK_ERROR_INITIALIZATION_FAILED)
      break;
    if (xlib_surface_requested && !headless_surface_requested) {
      if (host_extension_count >= sizeof(extension_names) / sizeof(extension_names[0])) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      extension_names[host_extension_count++] = EOM_VK_HEADLESS_SURFACE_EXTENSION;
    }
    /* The Vulkan loader on macOS treats MoltenVK as a portability ICD and
     * refuses instance creation without this extension/flag. */
    if (!direct_moltenvk) {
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
    if (direct_moltenvk)
      guest_info.flags &= ~EOM_VK_PORTABILITY_ENUMERATION_BIT;
    VkInstance native = NULL;
    result = host_create_instance(&guest_info, NULL, &native);
    if (trace)
      fprintf(stderr, "[VULKAN] host vkCreateInstance=%d (X11=%d)\n", result,
              xlib_surface_requested);
    if (result == VK_SUCCESS) {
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
    eom_vk_extension_properties supported[2];
    uint32_t total = 0;
    for (uint32_t i = 0; i < count && total < 2; ++i) {
      if (!strcmp(native[i].name, "VK_KHR_swapchain") ||
          !strcmp(native[i].name, "VK_KHR_image_format_list"))
        supported[total++] = native[i];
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
    if (!create_surface) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_headless_surface_create_info host_info = {
        .sType = EOM_VK_HEADLESS_SURFACE_S_TYPE,
    };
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
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      } else {
        handle_set_x11_window(token, (uint64_t)guest_info.window);
        memcpy((void *)(uintptr_t)a[2], &token, sizeof(VkSurfaceKHR));
      }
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
    vk_destroy_surface_fn destroy_surface =
        (vk_destroy_surface_fn)host_get_instance_proc_addr(instance, "vkDestroySurfaceKHR");
    vk_surface_support_fn get_support = (vk_surface_support_fn)host_get_instance_proc_addr(
        instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    if (!create_surface || !destroy_surface || !get_support) {
      result = VK_ERROR_EXTENSION_NOT_PRESENT;
      break;
    }
    eom_vk_headless_surface_create_info info = {.sType = EOM_VK_HEADLESS_SURFACE_S_TYPE};
    VkSurfaceKHR surface = 0;
    result = create_surface(instance, &info, NULL, &surface);
    if (result == VK_SUCCESS) {
      VkBool32 supported = 0;
      result = get_support((VkPhysicalDevice)physical, (uint32_t)a[1], surface, &supported);
      destroy_surface(instance, surface, NULL);
      if (result == VK_SUCCESS)
        memcpy((void *)(uintptr_t)a[4], &supported, sizeof(supported));
    }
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
      uint32_t count = a[3] ? capacity : 0;
      result = enumerate((VkPhysicalDevice)physical, (VkSurfaceKHR)surface, &count,
                         a[3] ? values : NULL);
      if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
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
        guest_info.queueCreateInfoCount != 1 || !guest_info.pQueueCreateInfos ||
        guest_info.enabledLayerCount || guest_info.enabledExtensionCount > 16 ||
        (guest_info.enabledExtensionCount &&
         (!guest_info.ppEnabledExtensionNames ||
          !eom_opencl_guest_range((uintptr_t)guest_info.ppEnabledExtensionNames,
                                  guest_info.enabledExtensionCount * sizeof(char *), 0))) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pQueueCreateInfos,
                                sizeof(VkDeviceQueueCreateInfo), 0)) {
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
    VkDeviceQueueCreateInfo queue_info;
    memcpy(&queue_info, guest_info.pQueueCreateInfos, sizeof(queue_info));
    if (queue_info.sType != EOM_VK_DEVICE_QUEUE_S_TYPE || queue_info.pNext || queue_info.flags ||
        !queue_info.queueCount || queue_info.queueCount > 16 || !queue_info.pQueuePriorities ||
        !eom_opencl_guest_range((uintptr_t)queue_info.pQueuePriorities,
                                queue_info.queueCount * sizeof(float), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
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
    guest_info.pQueueCreateInfos = &queue_info;
    guest_info.ppEnabledLayerNames = NULL;
    guest_info.ppEnabledExtensionNames =
        guest_info.enabledExtensionCount ? extension_names : NULL;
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
    stage_bind_teardown((uintptr_t)native_device, get_device_proc);
    stage_rings_destroy((uintptr_t)native_device, 0);
    destroy_device((VkDevice)native_device, NULL);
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
        guest_info.imageSharingMode != VK_SHARING_MODE_EXCLUSIVE) {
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
    /* pNext carries optional present-fence/timing hints; the bridge does not
     * model them, so drop the chain instead of rejecting the present. */
    guest_info.pNext = NULL;
    if (guest_info.sType != VK_STRUCTURE_TYPE_PRESENT_INFO_KHR ||
        !guest_info.waitSemaphoreCount || !guest_info.pWaitSemaphores ||
        guest_info.waitSemaphoreCount != guest_info.swapchainCount ||
        guest_info.swapchainCount > 4 || !guest_info.pSwapchains || !guest_info.pImageIndices ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pWaitSemaphores,
                                (uint64_t)guest_info.waitSemaphoreCount * sizeof(uint64_t), 0) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pSwapchains,
                                (uint64_t)guest_info.swapchainCount * sizeof(uint64_t), 0) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pImageIndices,
                                (uint64_t)guest_info.swapchainCount * sizeof(uint32_t), 0) ||
        (guest_info.pResults &&
         !eom_opencl_guest_range((uintptr_t)guest_info.pResults,
                                 (uint64_t)guest_info.swapchainCount * sizeof(VkResult), 0))) {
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
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_queue_present_fn present =
        get_device_proc
            ? (vk_queue_present_fn)get_device_proc((VkDevice)native_device, "vkQueuePresentKHR")
            : NULL;
    VkResult overall = VK_SUCCESS;
    for (uint32_t s = 0; s < guest_info.swapchainCount; ++s) {
      VkSwapchainKHR guest_swapchain;
      uint32_t image_index;
      uint64_t guest_semaphore;
      memcpy(&guest_swapchain,
             (const uint8_t *)(uintptr_t)guest_info.pSwapchains + s * sizeof(uint64_t),
             sizeof(guest_swapchain));
      memcpy(&image_index,
             (const uint8_t *)(uintptr_t)guest_info.pImageIndices + s * sizeof(uint32_t),
             sizeof(image_index));
      memcpy(&guest_semaphore,
             (const uint8_t *)(uintptr_t)guest_info.pWaitSemaphores + s * sizeof(uint64_t),
             sizeof(guest_semaphore));
      uintptr_t native_swapchain =
          handle_lookup_child(guest_swapchain, EOM_VK_HANDLE_SWAPCHAIN, device_token);
      uintptr_t native_semaphore =
          handle_lookup_child(guest_semaphore, EOM_VK_HANDLE_SEMAPHORE, device_token);
      VkResult one = VK_ERROR_INITIALIZATION_FAILED;
      uint64_t x11_window = 0;
      uint32_t x11_width = 0, x11_height = 0;
      int x11_extent = native_swapchain && handle_x11_extent(guest_swapchain, &x11_window,
                                                            &x11_width, &x11_height);
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr, "[VK-PRES] s=%u swap=%d sem=%d x11=%d present=%d img=%u\n", s,
                native_swapchain != 0, native_semaphore != 0, x11_extent, present != 0,
                image_index);
      if (native_swapchain && native_semaphore) {
        if (x11_extent) {
          /* Guest Xlib swapchain: present the real image pixels to XQuartz. */
          one = present_swapchain_xlib(device_token, a[0], guest_swapchain, image_index,
                                       guest_semaphore);
        } else if (present) {
          uint64_t wait = native_semaphore;
          VkSwapchainKHR native_chain = (VkSwapchainKHR)native_swapchain;
          VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                   .waitSemaphoreCount = 1,
                                   .pWaitSemaphores = &wait,
                                   .swapchainCount = 1,
                                   .pSwapchains = &native_chain,
                                   .pImageIndices = &image_index};
          one = present((VkQueue)native_queue, &info);
          eom_macos_window_pump();
        } else {
          one = VK_ERROR_EXTENSION_NOT_PRESENT;
        }
      }
      if (getenv("EOM_VK_PRES_DEBUG"))
        fprintf(stderr, "[VK-PRES] -> %d\n", one);
      if (guest_info.pResults)
        memcpy((uint8_t *)(uintptr_t)guest_info.pResults + s * sizeof(VkResult), &one, sizeof(one));
      if (one != VK_SUCCESS)
        overall = one;
    }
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
    /* Window resized: report it so the app recreates the swapchain instead
     * of blocking forever on an out-of-date drawable. */
    {
      uint64_t x11_window = 0;
      uint32_t swap_width = 0, swap_height = 0;
      if (handle_x11_extent(a[1], &x11_window, &swap_width, &swap_height)) {
        uint32_t window_width = 0, window_height = 0;
        if (!eom_x11_window_bounds(x11_window, &window_width, &window_height) ||
            window_width != swap_width || window_height != swap_height) {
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
          if ((type == 0 && !dst[0]) || (type >= 1 && type <= 3 && !dst[1]) ||
              (type == 10 && !dst[1]))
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
          if (!dst[0])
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
          if (!texel_pool[texel_used])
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
    /* The bridge does not advertise swapchain maintenance or forward its
     * present fences. Do not let the host expose the feature through pNext. */
    uintptr_t maintenance = 0;
    result = VK_SUCCESS;
    for (const void *next = out->p_next; next;) {
      struct {
        uint32_t type;
        const void *next;
      } header;
      memcpy(&header, next, sizeof(header));
      if (header.type == 1000275000 /* PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR */) {
        maintenance = (uintptr_t)next + sizeof(header);
        if (!eom_opencl_guest_range(maintenance, sizeof(VkBool32), 1))
          result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
      next = header.next;
    }
    if (result != VK_SUCCESS)
      break;
    get_features2((VkPhysicalDevice)native_physical, out);
    if (maintenance) {
      const VkBool32 disabled = 0;
      memcpy((void *)maintenance, &disabled, sizeof(disabled));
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
        !guest_struct_chain_ok((uintptr_t)out + 8)) {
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
        !guest_struct_chain_ok((uintptr_t)out + 8)) {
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
    int chain_info = info && guest_struct_chain_ok((uintptr_t)info + 8);
    int chain_out = out && guest_struct_chain_ok((uintptr_t)out + 8);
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
    /* pNext entries of the query struct are optional hints (external format,
     * format list) the bridge does not model; query the base properties. */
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
    uintptr_t native_pool = handle_lookup(a[0], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t native_device = handle_lookup(handle_parent(a[0], EOM_VK_HANDLE_COMMAND_POOL),
                                            EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t device_token = handle_parent(a[0], EOM_VK_HANDLE_COMMAND_POOL);
    uintptr_t instance = handle_lookup(handle_parent(device_token, EOM_VK_HANDLE_LOGICAL_DEVICE),
                                       EOM_VK_HANDLE_INSTANCE);
    if (!native_pool || !native_device || !instance) {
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
    result = reset ? (int32_t)reset((void *)native_device, (void *)native_pool, (uint32_t)a[1])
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
    int chain_info = range_info && guest_struct_chain_ok((uintptr_t)a[1] + 8);
    int chain_out = range_out && guest_struct_chain_ok((uintptr_t)a[2] + 8);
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
    req2((void *)native_device, &info, out);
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
    uint64_t native_image = (uint64_t)handle_lookup(info[3], EOM_VK_HANDLE_IMAGE);
    if (!native_image) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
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
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_IMAGE_VIEW, (uintptr_t)a[0]);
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
    if (image.p_next) {
      /* Format list is a hint; the guest allocator (a[2]) is never passed to
       * the host driver, which uses its default allocator. */
      if (copy_image_format_list(image.p_next, &format_list, formats))
        image.p_next = &format_list;
      else
        image.p_next = NULL;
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
    result = (int32_t)create((void *)native_device, &image, NULL, &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_IMAGE, (uintptr_t)a[0]);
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
    unsigned char img_barriers[16 * 72];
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
      memcpy(img_barriers, img_src, (size_t)img_count * 72);
      for (uint32_t k = 0; k < img_count; k++) {
        uint64_t token = 0;
        memcpy(&token, img_barriers + (size_t)k * 72 + 40, 8);
        uint64_t native = (uint64_t)handle_lookup(token, EOM_VK_HANDLE_IMAGE);
        memcpy(img_barriers + (size_t)k * 72 + 40, &native, 8);
      }
    }
    barrier((void *)native_cb, (uint32_t)args[1], (uint32_t)args[2], (uint32_t)args[3],
            (uint32_t)args[4], (const void *)(uintptr_t)args[5], buf_count,
            buf_count ? buf_barriers : NULL, img_count, img_count ? img_barriers : NULL);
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
    copy((void *)native_cb, (void *)native_image, (uint32_t)a[2], (void *)native_buffer,
         (uint32_t)a[4], (const void *)(uintptr_t)a[5]);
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
    clear_img((void *)native_cb, (void *)native_image, (uint32_t)a[2], (const void *)(uintptr_t)a[3],
              (uint32_t)a[4], (const void *)(uintptr_t)a[5]);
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
    result = bind ? (int32_t)bind((void *)native_device, (void *)native_image,
                                   (void *)native_memory, a[3])
                  : VK_ERROR_EXTENSION_NOT_PRESENT;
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
    {
      /* The pNext chain can carry VkMemoryDedicatedAllocateInfo with guest
       * image/buffer handles; copy the nodes into a local arena and
       * translate those handles so the host driver never dereferences a
       * guest token as a pointer. */
      uint8_t chain[8][64];
      uintptr_t src = (uintptr_t)local_info[1];
      uintptr_t next_slot = 0;
      local_info[1] = 0;
      for (int k = 0; src && k < 8; k++) {
        if (!eom_opencl_guest_range(src, 16, 0))
          break;
        uint64_t hdr[2];
        memcpy(hdr, (const void *)src, sizeof(hdr));
        size_t copy = eom_opencl_guest_range(src, 64, 0) ? 64 : 16;
        memcpy(chain[k], (const void *)src, copy);
        if ((uint32_t)hdr[0] == 1000127001 /* MEMORY_DEDICATED_ALLOCATE_INFO */ &&
            copy >= 32) {
          uint64_t v;
          memcpy(&v, chain[k] + 16, 8);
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
    if (getenv("EOM_VK_PRES_DEBUG"))
      fprintf(stderr, "[VK-MEM] size=%llu type=%u\n", (unsigned long long)local_info[2],
              (unsigned)local_info[3]);
    result = (int32_t)alloc_mem((void *)native_device, local_info,
                               (const void *)(uintptr_t)a[2], &native);
    if (result == VK_SUCCESS && native)
      *out = handle_insert((uintptr_t)native, EOM_VK_HANDLE_DEVICE_MEMORY, (uintptr_t)a[0]);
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
    if (!native_pool || !count || count > 16 || !layouts ||
        !eom_opencl_guest_range((uintptr_t)layouts, (uint64_t)count * 8, 0) ||
        !eom_opencl_guest_range((uintptr_t)out, (uint64_t)count * 8, 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    /* VkDescriptorSetAllocateInfo: pSetLayouts is a pointer to an array of
     * handles, not the array itself. */
    uint64_t native_layouts[16] = {0};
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
    uintptr_t native_sets[16];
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
