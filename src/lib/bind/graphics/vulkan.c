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

#define EOM_VK_HANDLE_CAPACITY 512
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
#define EOM_VK_DEVICE_QUEUE_S_TYPE UINT32_C(2)
#define EOM_VK_DEVICE_CREATE_S_TYPE UINT32_C(3)
#define EOM_VK_SWAPCHAIN_CREATE_S_TYPE UINT32_C(1000001000)
#define EOM_VK_TEST_CLEAR_R 0.91f
#define EOM_VK_TEST_CLEAR_G 0.13f
#define EOM_VK_TEST_CLEAR_B 0.67f
#define EOM_VK_ERROR_FORMAT_NOT_SUPPORTED (-11)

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
  EOM_VK_HANDLE_IMAGE = 8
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
typedef VkResult (*vk_device_wait_idle_fn)(VkDevice);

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
        "/opt/local/share/vulkan/icd.d", "/etc/vulkan/icd.d"};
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
  if (format == 44) {
    const uint8_t *bgra = mapped;
    for (size_t i = 0; i < (size_t)buffer_size; i += 4) {
      rgba[i] = bgra[i + 2];
      rgba[i + 1] = bgra[i + 1];
      rgba[i + 2] = bgra[i];
      rgba[i + 3] = bgra[i + 3];
    }
  } else if (format == 37) {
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

/* Ordinary vkQueuePresentKHR on an Xlib swapchain: copy the acquired image
 * into host-visible memory with a transfer command buffer, keep the normal
 * present ordering through a private semaphore, then push the pixels to the
 * guest XQuartz window with XPutImage/XGetImage. */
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
  vk_create_semaphore_fn create_semaphore =
      EOM_GET_DEVICE_PROC(vk_create_semaphore_fn, "vkCreateSemaphore");
  vk_destroy_semaphore_fn destroy_semaphore =
      EOM_GET_DEVICE_PROC(vk_destroy_semaphore_fn, "vkDestroySemaphore");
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
  if (!create_semaphore || !destroy_semaphore || !present || !create_pool || !destroy_pool ||
      !allocate_commands || !free_commands || !begin_command || !end_command || !pipeline_barrier ||
      !create_buffer || !destroy_buffer || !get_requirements || !allocate_memory || !free_memory ||
      !bind_memory || !map_memory || !unmap_memory || !copy_image || !queue_submit ||
      !queue_wait_idle || !get_memory_properties) {
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  }

  VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  uintptr_t command_pool = 0, command_buffer = 0;
  uint64_t readback_buffer = 0, readback_memory = 0, private_semaphore = 0;
  void *mapped = NULL;
  const uint64_t buffer_size = (uint64_t)width * height * 4;
  const uint32_t queue_family = (uint32_t)handle_auxiliary(queue_token, EOM_VK_HANDLE_QUEUE);
  eom_vk_command_pool_info pool_info = {
      .s_type = 39, .flags = 2, .queue_family_index = queue_family};
  if (create_pool(device, &pool_info, NULL, &command_pool) != VK_SUCCESS)
    goto cleanup;
  eom_vk_command_buffer_allocate_info command_info = {
      .s_type = 40, .command_pool = command_pool, .level = 0, .command_buffer_count = 1};
  if (allocate_commands(device, &command_info, &command_buffer) != VK_SUCCESS)
    goto cleanup;
  eom_vk_buffer_create_info buffer_info = {
      .s_type = 12, .size = buffer_size, .usage = 2, .sharing_mode = VK_SHARING_MODE_EXCLUSIVE};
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
  if (memory_type == UINT32_MAX)
    goto cleanup;
  eom_vk_memory_allocate_info memory_info = {
      .s_type = 5, .allocation_size = requirements.size, .memory_type_index = memory_type};
  if (allocate_memory(device, &memory_info, NULL, &readback_memory) != VK_SUCCESS ||
      bind_memory(device, readback_buffer, readback_memory, 0) != VK_SUCCESS ||
      map_memory(device, readback_memory, 0, buffer_size, 0, &mapped) != VK_SUCCESS || !mapped)
    goto cleanup;

  eom_vk_command_buffer_begin_info begin_info = {.s_type = 42, .flags = 1};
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
  if (end_command(command_buffer) != VK_SUCCESS)
    goto cleanup;

  VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  if (create_semaphore((VkDevice)device, &semaphore_info, NULL, &private_semaphore) != VK_SUCCESS)
    goto cleanup;
  const uint64_t wait_semaphores[] = {wait_semaphore};
  const uint32_t wait_stages[] = {0x1000};
  const uintptr_t command_buffers[] = {command_buffer};
  const uint64_t signal_semaphores[] = {private_semaphore};
  const eom_vk_submit_info submit = {.s_type = 4,
                                     .wait_semaphore_count = 1,
                                     .wait_semaphores = wait_semaphores,
                                     .wait_dst_stage_masks = wait_stages,
                                     .command_buffer_count = 1,
                                     .command_buffers = command_buffers,
                                     .signal_semaphore_count = 1,
                                     .signal_semaphores = signal_semaphores};
  if (queue_submit(queue, 1, &submit, 0) != VK_SUCCESS || queue_wait_idle(queue) != VK_SUCCESS)
    goto cleanup;

  VkSwapchainKHR native_swapchains[1] = {(VkSwapchainKHR)swapchain};
  uint32_t image_indices[1] = {image_index};
  VkResult per_swapchain_result = VK_SUCCESS;
  VkPresentInfoKHR present_info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                   .waitSemaphoreCount = 1,
                                   .pWaitSemaphores = &private_semaphore,
                                   .swapchainCount = 1,
                                   .pSwapchains = native_swapchains,
                                   .pImageIndices = image_indices,
                                   .pResults = &per_swapchain_result};
  result = present((VkQueue)queue, &present_info);
  eom_macos_window_pump();
  if (result == VK_SUCCESS)
    result = per_swapchain_result;
  if (result != VK_SUCCESS)
    goto cleanup;

  uint32_t format = handle_format(swapchain_token);
  uint8_t *rgba = malloc((size_t)buffer_size);
  if (!rgba) {
    result = VK_ERROR_OUT_OF_HOST_MEMORY;
    goto cleanup;
  }
  if (format == 44) {
    const uint8_t *bgra = mapped;
    for (size_t i = 0; i < (size_t)buffer_size; i += 4) {
      rgba[i] = bgra[i + 2];
      rgba[i + 1] = bgra[i + 1];
      rgba[i + 2] = bgra[i];
      rgba[i + 3] = bgra[i + 3];
    }
  } else if (format == 37) {
    memcpy(rgba, mapped, (size_t)buffer_size);
  } else {
    free(rgba);
    result = EOM_VK_ERROR_FORMAT_NOT_SUPPORTED;
    goto cleanup;
  }
  int presented = eom_x11_present_rgba(x11_window, rgba, width, height);
  if (getenv("ELFONMAC_DEBUG")) {
    const uint8_t *center = rgba + ((size_t)(height / 2) * width + width / 2) * 4;
    fprintf(stderr, "[VULKAN-PRESENT] X11 %ux%u center=(%u,%u,%u) present=%s\n", width, height,
            center[0], center[1], center[2], presented ? "PASS" : "FAIL");
  }
  free(rgba);
  if (!presented)
    result = VK_ERROR_INITIALIZATION_FAILED;
  else
    (void)handle_image_layout(swapchain_token, image_index, 1, 1000001002);

cleanup:
  if (result != VK_SUCCESS && getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN-PRESENT] failed result=%d\n", result);
  if (mapped)
    unmap_memory(device, readback_memory);
  if (private_semaphore)
    destroy_semaphore((VkDevice)device, private_semaphore, NULL);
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
    if (a[2] || !a[0] || !a[1] ||
        !eom_opencl_guest_range((uintptr_t)a[0], sizeof(VkInstanceCreateInfo), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (!host_create_instance)
      break;
    VkInstanceCreateInfo guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[0], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO || guest_info.pNext ||
        guest_info.enabledLayerCount || guest_info.ppEnabledLayerNames ||
        guest_info.enabledExtensionCount > 32 ||
        (guest_info.enabledExtensionCount &&
         (!guest_info.ppEnabledExtensionNames ||
          !eom_opencl_guest_range((uintptr_t)guest_info.ppEnabledExtensionNames,
                                  guest_info.enabledExtensionCount * sizeof(char *), 0)))) {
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
      if (app.sType != VK_STRUCTURE_TYPE_APPLICATION_INFO || app.pNext ||
          !guest_string((uintptr_t)app.pApplicationName) ||
          !guest_string((uintptr_t)app.pEngineName)) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        break;
      }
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
    guest_info.pApplicationInfo = app_ptr;
    guest_info.ppEnabledExtensionNames = extension_names;
    guest_info.enabledExtensionCount = host_extension_count;
    if (direct_moltenvk)
      guest_info.flags &= ~EOM_VK_PORTABILITY_ENUMERATION_BIT;
    VkInstance native = NULL;
    result = host_create_instance(&guest_info, NULL, &native);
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
    if (!host_enumerate_devices || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    if (!a[1] || !eom_opencl_guest_range((uintptr_t)a[1], sizeof(uint32_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[1], sizeof(capacity));
    if (capacity > EOM_VK_MAX_DEVICES) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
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
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[1], sizeof(capacity));
    if (capacity > EOM_VK_MAX_DEVICES ||
        (a[2] &&
         !eom_opencl_guest_range((uintptr_t)a[2], capacity * sizeof(VkQueueFamilyProperties), 1))) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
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
    uint32_t capacity = 0;
    memcpy(&capacity, (const void *)(uintptr_t)a[2], sizeof(capacity));
    size_t item_size = request.operation == EOM_VK_GET_SURFACE_FORMATS ? sizeof(VkSurfaceFormatKHR)
                                                                       : sizeof(uint32_t);
    if (capacity > EOM_VK_MAX_SURFACE_ITEMS ||
        (a[3] && !eom_opencl_guest_range((uintptr_t)a[3], capacity * item_size, 1))) {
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
    if (guest_info.sType != EOM_VK_DEVICE_CREATE_S_TYPE || guest_info.pNext || guest_info.flags ||
        guest_info.queueCreateInfoCount != 1 || !guest_info.pQueueCreateInfos ||
        guest_info.enabledLayerCount || guest_info.ppEnabledLayerNames ||
        !guest_info.enabledExtensionCount || guest_info.enabledExtensionCount > 16 ||
        !guest_info.ppEnabledExtensionNames || guest_info.pEnabledFeatures ||
        !eom_opencl_guest_range((uintptr_t)guest_info.pQueueCreateInfos,
                                sizeof(VkDeviceQueueCreateInfo), 0) ||
        !eom_opencl_guest_range((uintptr_t)guest_info.ppEnabledExtensionNames,
                                guest_info.enabledExtensionCount * sizeof(char *), 0)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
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
    guest_info.ppEnabledExtensionNames = extension_names;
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
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance || a[2] || !a[1] || !a[3] ||
        !eom_opencl_guest_range((uintptr_t)a[1], sizeof(VkSwapchainCreateInfoKHR), 0) ||
        !eom_opencl_guest_range((uintptr_t)a[3], sizeof(uint64_t), 1)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkSwapchainCreateInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    uintptr_t surface_token = (uintptr_t)guest_info.surface;
    uintptr_t native_surface =
        handle_lookup_child(surface_token, EOM_VK_HANDLE_SURFACE, instance_token);
    if (guest_info.sType != EOM_VK_SWAPCHAIN_CREATE_S_TYPE || guest_info.pNext ||
        guest_info.flags || !native_surface || !guest_info.minImageCount ||
        guest_info.minImageCount > EOM_VK_MAX_SURFACE_ITEMS || !guest_info.imageExtent.width ||
        !guest_info.imageExtent.height || !guest_info.imageArrayLayers ||
        guest_info.imageArrayLayers > 1 || !guest_info.imageUsage ||
        guest_info.imageSharingMode != VK_SHARING_MODE_EXCLUSIVE ||
        guest_info.queueFamilyIndexCount || guest_info.pQueueFamilyIndices ||
        !guest_info.compositeAlpha || !guest_info.clipped || guest_info.oldSwapchain) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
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
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    VkPresentInfoKHR guest_info;
    memcpy(&guest_info, (const void *)(uintptr_t)a[1], sizeof(guest_info));
    if (guest_info.sType != VK_STRUCTURE_TYPE_PRESENT_INFO_KHR || guest_info.pNext ||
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
      if (native_swapchain && native_semaphore) {
        if (handle_x11_extent(guest_swapchain, &x11_window, &x11_width, &x11_height)) {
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
    if (info.sType != VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO || info.pNext || info.flags) {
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
  case EOM_VK_DEVICE_WAIT_IDLE: {
    uintptr_t native_device = handle_lookup(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance_token = handle_parent(a[0], EOM_VK_HANDLE_LOGICAL_DEVICE);
    uintptr_t instance = handle_lookup(instance_token, EOM_VK_HANDLE_INSTANCE);
    if (!native_device || !instance) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    vk_get_device_proc_addr_fn get_device_proc =
        (vk_get_device_proc_addr_fn)host_get_instance_proc_addr(instance, "vkGetDeviceProcAddr");
    vk_device_wait_idle_fn wait_idle =
        get_device_proc
            ? (vk_device_wait_idle_fn)get_device_proc((VkDevice)native_device, "vkDeviceWaitIdle")
            : NULL;
    result = wait_idle ? wait_idle((VkDevice)native_device) : VK_ERROR_EXTENSION_NOT_PRESENT;
    break;
  }
  default:
    result = VK_ERROR_INITIALIZATION_FAILED;
    break;
  }
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[VULKAN] op=%u result=%d arg0=%#llx\n", request.operation, result,
            (unsigned long long)a[0]);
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
