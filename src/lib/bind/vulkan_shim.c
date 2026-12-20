#include "vulkan_bridge.h"
#include "vulkan_guest.h"
#include <stddef.h>

void *memset(void *destination, int value, size_t size) {
  unsigned char *bytes = destination;
  for (size_t i = 0; i < size; ++i)
    bytes[i] = (unsigned char)value;
  return destination;
}

static VkResult vulkan_call(eom_vulkan_request *request) {
#if defined(__x86_64__)
  int64_t result = EOM_VULKAN_SYSCALL;
  register int64_t r10 __asm__("r10") = 0;
  register int64_t r8 __asm__("r8") = 0;
  register int64_t r9 __asm__("r9") = 0;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(result)
                   : "D"((int64_t)(uintptr_t)request), "S"(0L), "d"(0L), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return (VkResult)result;
#elif defined(__aarch64__)
  register int64_t x0 __asm__("x0") = (int64_t)(uintptr_t)request;
  register int64_t x8 __asm__("x8") = EOM_VULKAN_SYSCALL;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
  return (VkResult)x0;
#else
#error Unsupported guest architecture
#endif
}

VkResult vkCreateInstance(const VkInstanceCreateInfo *create_info,
                          const VkAllocationCallbacks *allocator, VkInstance *instance) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CREATE_INSTANCE,
      .argument = {(uintptr_t)create_info, (uintptr_t)instance, (uintptr_t)allocator, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_INSTANCE,
      .argument = {(uintptr_t)instance, 0, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
                                    VkPhysicalDevice *devices) {
  eom_vulkan_request request = {
      .operation = EOM_VK_ENUMERATE_PHYSICAL_DEVICES,
      .argument = {(uintptr_t)instance, (uintptr_t)count, (uintptr_t)devices, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetPhysicalDeviceProperties(VkPhysicalDevice device,
                                   VkPhysicalDeviceProperties *properties) {
  eom_vulkan_request request = {.operation = EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES,
                                .argument = {(uintptr_t)device, (uintptr_t)properties, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateHeadlessSurfaceEXT(VkInstance instance,
                                    const VkHeadlessSurfaceCreateInfoEXT *create_info,
                                    const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_HEADLESS_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateMetalSurfaceEXT(VkInstance instance,
                                 const VkMetalSurfaceCreateInfoEXT *create_info,
                                 const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_MACOS_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateXlibSurfaceKHR(VkInstance instance, const VkXlibSurfaceCreateInfoKHR *create_info,
                                const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_XLIB_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                         const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SURFACE,
      .argument = {(uintptr_t)instance, surface, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice device, uint32_t *count,
                                              VkQueueFamilyProperties *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_QUEUE_FAMILY_PROPERTIES,
      .argument = {(uintptr_t)device, (uintptr_t)count, (uintptr_t)properties, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice device, uint32_t queue_family,
                                              VkSurfaceKHR surface, VkBool32 *supported) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_SUPPORT,
      .argument = {(uintptr_t)device, queue_family, surface, (uintptr_t)supported, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   VkSurfaceCapabilitiesKHR *capabilities) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_CAPABILITIES,
      .argument = {(uintptr_t)device, surface, (uintptr_t)capabilities, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                              uint32_t *count, VkSurfaceFormatKHR *formats) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_FORMATS,
      .argument = {(uintptr_t)device, surface, (uintptr_t)count, (uintptr_t)formats, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   uint32_t *count, uint32_t *modes) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_PRESENT_MODES,
      .argument = {(uintptr_t)device, surface, (uintptr_t)count, (uintptr_t)modes, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *create_info,
                        const VkAllocationCallbacks *allocator, VkDevice *device) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_DEVICE,
                                .argument = {(uintptr_t)physical_device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)device, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_DEVICE,
                                .argument = {(uintptr_t)device, (uintptr_t)allocator, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkDeviceWaitIdle(VkDevice device) {
  eom_vulkan_request request = {.operation = EOM_VK_DEVICE_WAIT_IDLE,
                                .argument = {(uintptr_t)device, 0, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetDeviceQueue(VkDevice device, uint32_t queue_family, uint32_t queue_index,
                      VkQueue *queue) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_DEVICE_QUEUE,
      .argument = {(uintptr_t)device, queue_family, queue_index, (uintptr_t)queue, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator, VkSwapchainKHR *swapchain) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SWAPCHAIN,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)swapchain, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t *count,
                                 uint64_t *images) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SWAPCHAIN_IMAGES,
      .argument = {(uintptr_t)device, swapchain, (uintptr_t)count, (uintptr_t)images, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                           const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SWAPCHAIN,
      .argument = {(uintptr_t)device, swapchain, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *present_info) {
  eom_vulkan_request request = {
      .operation = EOM_VK_QUEUE_PRESENT,
      .argument = {(uintptr_t)queue, (uintptr_t)present_info, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *create_info,
                           const VkAllocationCallbacks *allocator, uint64_t *semaphore) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SEMAPHORE,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)semaphore, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroySemaphore(VkDevice device, uint64_t semaphore,
                        const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SEMAPHORE,
      .argument = {(uintptr_t)device, semaphore, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                               uint64_t semaphore, uint64_t fence, uint32_t *image_index) {
  eom_vulkan_request request = {.operation = EOM_VK_ACQUIRE_NEXT_IMAGE,
                                .argument = {(uintptr_t)device, swapchain, timeout, semaphore,
                                             fence, (uintptr_t)image_index}};
  return vulkan_call(&request);
}

VkResult eomVulkanTestClearReadbackXlib(VkDevice device, VkQueue queue, VkSwapchainKHR swapchain,
                                        uint32_t image_index, uint64_t acquire_semaphore,
                                        uint64_t present_semaphore) {
  eom_vulkan_request request = {.operation = EOM_VK_TEST_CLEAR_READBACK_XLIB,
                                .argument = {(uintptr_t)device, (uintptr_t)queue, swapchain,
                                             image_index, acquire_semaphore, present_semaphore}};
  return vulkan_call(&request);
}

/* The guest's Vulkan loader fetches every entry point through these. Only
 * the bridged subset exists here; anything else stays NULL so callers can
 * fall back or report the missing extension. */
typedef void (*eom_vk_proc_fn)(void);
eom_vk_proc_fn vkGetInstanceProcAddr(VkInstance instance, const char *name);
eom_vk_proc_fn vkGetDeviceProcAddr(VkDevice device, const char *name);
VkResult vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count, void *properties);
VkResult vkEnumerateInstanceLayerProperties(uint32_t *count, void *properties);
VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                              uint32_t *count, void *properties);
VkResult vkCreateWaylandSurfaceKHR(VkInstance instance, const void *create_info,
                                   const void *allocator, VkSurfaceKHR *surface);
VkResult vkCreateDisplayPlaneSurfaceKHR(VkInstance instance, const void *create_info,
                                        const void *allocator, VkSurfaceKHR *surface);
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice device, uint32_t *count,
                                               void *properties);
VkResult vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                 void *properties);
VkResult vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                      void *properties);
VkResult vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice device, uint32_t plane_index,
                                               uint32_t *count, void *displays);
VkResult vkGetDisplayModePropertiesKHR(VkPhysicalDevice device, uint64_t display, uint32_t *count,
                                       void *properties);
static void *eom_vk_proc(const char *name) {
  static const struct {
    const char *name;
    void *fn;
  } procs[] = {
#define EOM_VK_PROC(f) {#f, (void *)f}
      EOM_VK_PROC(vkCreateInstance), EOM_VK_PROC(vkDestroyInstance),
      EOM_VK_PROC(vkEnumeratePhysicalDevices), EOM_VK_PROC(vkGetPhysicalDeviceProperties),
      EOM_VK_PROC(vkCreateHeadlessSurfaceEXT), EOM_VK_PROC(vkCreateMetalSurfaceEXT),
      EOM_VK_PROC(vkCreateXlibSurfaceKHR), EOM_VK_PROC(vkDestroySurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceSupportKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR), EOM_VK_PROC(vkCreateDevice),
      EOM_VK_PROC(vkDestroyDevice), EOM_VK_PROC(vkDeviceWaitIdle), EOM_VK_PROC(vkGetDeviceQueue),
      EOM_VK_PROC(vkCreateSwapchainKHR), EOM_VK_PROC(vkGetSwapchainImagesKHR),
      EOM_VK_PROC(vkDestroySwapchainKHR), EOM_VK_PROC(vkQueuePresentKHR),
      EOM_VK_PROC(vkCreateSemaphore), EOM_VK_PROC(vkDestroySemaphore),
      EOM_VK_PROC(vkAcquireNextImageKHR), EOM_VK_PROC(vkGetInstanceProcAddr),
      EOM_VK_PROC(vkGetDeviceProcAddr),
      EOM_VK_PROC(vkEnumerateInstanceExtensionProperties),
      EOM_VK_PROC(vkEnumerateInstanceLayerProperties),
      EOM_VK_PROC(vkEnumerateDeviceExtensionProperties),
      EOM_VK_PROC(vkCreateWaylandSurfaceKHR), EOM_VK_PROC(vkCreateDisplayPlaneSurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceDisplayPropertiesKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceDisplayPlanePropertiesKHR),
      EOM_VK_PROC(vkGetDisplayPlaneSupportedDisplaysKHR),
      EOM_VK_PROC(vkGetDisplayModePropertiesKHR),
#undef EOM_VK_PROC
  };
  for (size_t i = 0; i < sizeof(procs) / sizeof(procs[0]); ++i) {
    const char *a = name, *b = procs[i].name;
    while (*a && *a == *b) {
      ++a;
      ++b;
    }
    if (*a == *b)
      return procs[i].fn;
  }
  return NULL;
}

/* Loader queries and core 1.1 entry points that guest binaries (mpv and
 * libplacebo) need at relocation time. The bridge has no layer/extension
 * support and no display enumeration. */
VkResult vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                void *properties) {
  (void)layer;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkEnumerateInstanceLayerProperties(uint32_t *count, void *properties) {
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                              uint32_t *count, void *properties) {
  (void)device;
  (void)layer;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkCreateWaylandSurfaceKHR(VkInstance instance, const void *create_info,
                                   const void *allocator, VkSurfaceKHR *surface) {
  (void)instance;
  (void)create_info;
  (void)allocator;
  if (surface)
    *surface = 0;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

VkResult vkCreateDisplayPlaneSurfaceKHR(VkInstance instance, const void *create_info,
                                        const void *allocator, VkSurfaceKHR *surface) {
  (void)instance;
  (void)create_info;
  (void)allocator;
  if (surface)
    *surface = 0;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

void vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, void *properties) {
  /* VkPhysicalDeviceProperties2 starts with sType/pNext (16 bytes on
   * LP64) before the VkPhysicalDeviceProperties member. */
  if (properties)
    vkGetPhysicalDeviceProperties(device, (VkPhysicalDeviceProperties *)((char *)properties + 16));
}

void vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice device, uint32_t *count,
                                               void *properties) {
  if (!count)
    return;
  unsigned char first[8 * 24];
  uint32_t n = *count > 8 ? 8 : *count;
  if (!properties || !n) {
    vkGetPhysicalDeviceQueueFamilyProperties(device, count, NULL);
    return;
  }
  vkGetPhysicalDeviceQueueFamilyProperties(device, &n, (VkQueueFamilyProperties *)first);
  for (uint32_t i = 0; i < n; ++i)
    for (size_t b = 0; b < 24; ++b)
      ((unsigned char *)properties)[(size_t)i * 32 + 16 + b] = first[(size_t)i * 24 + b];
  *count = n;
}

VkResult vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                 void *properties) {
  (void)device;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                      void *properties) {
  (void)device;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice device, uint32_t plane_index,
                                               uint32_t *count, void *displays) {
  (void)device;
  (void)plane_index;
  (void)displays;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetDisplayModePropertiesKHR(VkPhysicalDevice device, uint64_t display, uint32_t *count,
                                       void *properties) {
  (void)device;
  (void)display;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

eom_vk_proc_fn vkGetInstanceProcAddr(VkInstance instance, const char *name) {
  (void)instance;
  return (eom_vk_proc_fn)eom_vk_proc(name);
}

eom_vk_proc_fn vkGetDeviceProcAddr(VkDevice device, const char *name) {
  (void)device;
  return (eom_vk_proc_fn)eom_vk_proc(name);
}
