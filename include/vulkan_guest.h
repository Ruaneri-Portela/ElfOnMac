#ifndef EOM_VULKAN_GUEST_H
#define EOM_VULKAN_GUEST_H

#include <stdint.h>

typedef int32_t VkResult;
typedef uint32_t VkBool32;
typedef uint32_t VkFlags;
typedef uint32_t VkStructureType;
typedef uint32_t VkInstanceCreateFlags;
typedef uint32_t VkApiVersion;
typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef struct VkDevice_T *VkDevice;
typedef struct VkQueue_T *VkQueue;
typedef uint64_t VkSurfaceKHR;
typedef uint64_t VkSwapchainKHR;
typedef uint32_t VkHeadlessSurfaceCreateFlagsEXT;

typedef struct VkPhysicalDeviceProperties {
  uint32_t apiVersion;
  uint32_t driverVersion;
  uint32_t vendorID;
  uint32_t deviceID;
  uint32_t deviceType;
  char deviceName[256];
  uint8_t pipelineCacheUUID[16];
  uint64_t limits_opaque[63];
  uint32_t sparse_properties_opaque[5];
} VkPhysicalDeviceProperties;

typedef struct VkApplicationInfo {
  VkStructureType sType;
  const void *pNext;
  const char *pApplicationName;
  uint32_t applicationVersion;
  const char *pEngineName;
  uint32_t engineVersion;
  VkApiVersion apiVersion;
} VkApplicationInfo;

typedef struct VkInstanceCreateInfo {
  VkStructureType sType;
  const void *pNext;
  VkInstanceCreateFlags flags;
  const VkApplicationInfo *pApplicationInfo;
  uint32_t enabledLayerCount;
  const char *const *ppEnabledLayerNames;
  uint32_t enabledExtensionCount;
  const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkHeadlessSurfaceCreateInfoEXT {
  VkStructureType sType;
  const void *pNext;
  VkHeadlessSurfaceCreateFlagsEXT flags;
} VkHeadlessSurfaceCreateInfoEXT;

typedef struct VkMetalSurfaceCreateInfoEXT {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  const void *pLayer;
} VkMetalSurfaceCreateInfoEXT;

typedef struct VkXlibSurfaceCreateInfoKHR {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  void *dpy;
  unsigned long window;
} VkXlibSurfaceCreateInfoKHR;

typedef struct VkXcbSurfaceCreateInfoKHR {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  void *connection;
  uint32_t window;
} VkXcbSurfaceCreateInfoKHR;

typedef struct VkWaylandSurfaceCreateInfoKHR {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  void *display;
  void *surface;
} VkWaylandSurfaceCreateInfoKHR;

typedef struct VkExtent2D {
  uint32_t width;
  uint32_t height;
} VkExtent2D;

typedef struct VkSurfaceCapabilitiesKHR {
  uint32_t minImageCount;
  uint32_t maxImageCount;
  VkExtent2D currentExtent;
  VkExtent2D minImageExtent;
  VkExtent2D maxImageExtent;
  uint32_t maxImageArrayLayers;
  VkFlags supportedTransforms;
  uint32_t currentTransform;
  VkFlags supportedCompositeAlpha;
  VkFlags supportedUsageFlags;
} VkSurfaceCapabilitiesKHR;

typedef struct VkSurfaceFormatKHR {
  uint32_t format;
  uint32_t colorSpace;
} VkSurfaceFormatKHR;

typedef struct VkDeviceQueueCreateInfo {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  uint32_t queueFamilyIndex;
  uint32_t queueCount;
  const float *pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct VkDeviceCreateInfo {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  uint32_t queueCreateInfoCount;
  const VkDeviceQueueCreateInfo *pQueueCreateInfos;
  uint32_t enabledLayerCount;
  const char *const *ppEnabledLayerNames;
  uint32_t enabledExtensionCount;
  const char *const *ppEnabledExtensionNames;
  const void *pEnabledFeatures;
} VkDeviceCreateInfo;

typedef struct VkSwapchainCreateInfoKHR {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  VkSurfaceKHR surface;
  uint32_t minImageCount;
  uint32_t imageFormat;
  uint32_t imageColorSpace;
  VkExtent2D imageExtent;
  uint32_t imageArrayLayers;
  VkFlags imageUsage;
  uint32_t imageSharingMode;
  uint32_t queueFamilyIndexCount;
  const uint32_t *pQueueFamilyIndices;
  uint32_t preTransform;
  VkFlags compositeAlpha;
  uint32_t presentMode;
  VkBool32 clipped;
  VkSwapchainKHR oldSwapchain;
} VkSwapchainCreateInfoKHR;

typedef struct VkPresentInfoKHR {
  VkStructureType sType;
  const void *pNext;
  uint32_t waitSemaphoreCount;
  const uint64_t *pWaitSemaphores;
  uint32_t swapchainCount;
  const VkSwapchainKHR *pSwapchains;
  const uint32_t *pImageIndices;
  VkResult *pResults;
} VkPresentInfoKHR;

typedef struct VkSemaphoreCreateInfo {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
} VkSemaphoreCreateInfo;

typedef void VkAllocationCallbacks;

typedef uint32_t VkImageAspectFlags;
typedef struct VkImageSubresource {
  VkImageAspectFlags aspectMask;
  uint32_t mipLevel;
  uint32_t arrayLayer;
} VkImageSubresource;

typedef struct VkImageSubresourceLayout {
  uint64_t offset;
  uint64_t size;
  uint64_t rowPitch;
  uint64_t arrayPitch;
  uint64_t depthPitch;
} VkImageSubresourceLayout;

#define VK_SUCCESS 0
#define VK_INCOMPLETE 5
#define VK_SUBOPTIMAL_KHR 1000001003
#define VK_ERROR_OUT_OF_HOST_MEMORY (-1)
#define VK_ERROR_INITIALIZATION_FAILED (-3)
#define VK_ERROR_EXTENSION_NOT_PRESENT (-7)
#define VK_ERROR_INCOMPATIBLE_DRIVER (-9)
#define VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)
#define VK_ERROR_INVALID_EXTERNAL_HANDLE (-1000072003)
#define VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR 1000074000
#define VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR 1000074001
#define VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR 1000074002
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT 0x00000001u
/* Linux DRM PRIME fds in the guest are ElfOnMac descriptors; the DMA_BUF
 * handle type is accepted only for descriptors produced by this process. */
#define VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT 0x00000200u

/* Linux DRM PRIME import: the fd carries an eom_drm_descriptor (guest_drm.h).
 * The bridge resolves its opaque host token; the guest never sees a native
 * pointer, Mach port or IOSurface id. */
typedef struct VkImportMemoryFdInfoKHR {
  VkStructureType sType;
  const void *pNext;
  uint32_t handleType;
  int fd;
} VkImportMemoryFdInfoKHR;

typedef struct VkMemoryFdPropertiesKHR {
  VkStructureType sType;
  void *pNext;
  uint32_t memoryTypeBits;
} VkMemoryFdPropertiesKHR;

/* Export counterpart of VkImportMemoryFdInfoKHR: only memories created by
 * importing one of the descriptors above can be exported. */
typedef struct VkMemoryGetFdInfoKHR {
  VkStructureType sType;
  const void *pNext;
  uint64_t memory;
  uint32_t handleType;
} VkMemoryGetFdInfoKHR;
#define VK_PHYSICAL_DEVICE_TYPE_OTHER 0
#define VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU 1
#define VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU 2
#define VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU 3
#define VK_PHYSICAL_DEVICE_TYPE_CPU 4
#define VK_STRUCTURE_TYPE_APPLICATION_INFO 0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT 1000256000
#define VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT 1000217000
#define VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR 1000004000
#define VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR 1000006000
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO 2
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO 3
#define VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR 1000001000
#define VK_STRUCTURE_TYPE_PRESENT_INFO_KHR 1000001001
#define VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO 9
#define VK_TIMEOUT 2
#define VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR 0x00000001
#define VK_KHR_SURFACE_EXTENSION_NAME "VK_KHR_surface"
#define VK_HEADLESS_SURFACE_EXTENSION_NAME "VK_EXT_headless_surface"
#define VK_EXT_METAL_SURFACE_EXTENSION_NAME "VK_EXT_metal_surface"
#define VK_KHR_XLIB_SURFACE_EXTENSION_NAME "VK_KHR_xlib_surface"
#define VK_KHR_XCB_SURFACE_EXTENSION_NAME "VK_KHR_xcb_surface"
#define VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME "VK_KHR_wayland_surface"
#define VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR 1000005000
#define VK_KHR_SWAPCHAIN_EXTENSION_NAME "VK_KHR_swapchain"
#define VK_SHARING_MODE_EXCLUSIVE 0
#define VK_PRESENT_MODE_FIFO_KHR 2
#define VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR 0x1
#define VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT 0x10
#define VK_IMAGE_USAGE_TRANSFER_SRC_BIT 0x1
#define VK_IMAGE_USAGE_TRANSFER_DST_BIT 0x2

typedef struct VkExtent3D {
  uint32_t width;
  uint32_t height;
  uint32_t depth;
} VkExtent3D;

typedef struct VkQueueFamilyProperties {
  VkFlags queueFlags;
  uint32_t queueCount;
  uint32_t timestampValidBits;
  VkExtent3D minImageTransferGranularity;
} VkQueueFamilyProperties;

VkResult vkCreateInstance(const VkInstanceCreateInfo *create_info,
                          const VkAllocationCallbacks *allocator, VkInstance *instance);
void vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *allocator);
VkResult vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
                                    VkPhysicalDevice *devices);
void vkGetPhysicalDeviceProperties(VkPhysicalDevice device, VkPhysicalDeviceProperties *properties);
VkResult vkCreateHeadlessSurfaceEXT(VkInstance instance,
                                    const VkHeadlessSurfaceCreateInfoEXT *create_info,
                                    const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkResult vkCreateMetalSurfaceEXT(VkInstance instance,
                                 const VkMetalSurfaceCreateInfoEXT *create_info,
                                 const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkResult vkCreateXlibSurfaceKHR(VkInstance instance, const VkXlibSurfaceCreateInfoKHR *create_info,
                                const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkResult vkCreateWaylandSurfaceKHR(VkInstance instance,
                                  const VkWaylandSurfaceCreateInfoKHR *create_info,
                                  const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkBool32 vkGetPhysicalDeviceWaylandPresentationSupportKHR(VkPhysicalDevice device,
                                                          uint32_t queue_family,
                                                          void *display);
VkResult vkCreateXcbSurfaceKHR(VkInstance instance, const VkXcbSurfaceCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkBool32 vkGetPhysicalDeviceXcbPresentationSupportKHR(VkPhysicalDevice device,
                                                       uint32_t queue_family, void *connection,
                                                       uint32_t visual);
void vkDestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                         const VkAllocationCallbacks *allocator);
void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice device, uint32_t *count,
                                              VkQueueFamilyProperties *properties);
VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice device, uint32_t queue_family,
                                              VkSurfaceKHR surface, VkBool32 *supported);
VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   VkSurfaceCapabilitiesKHR *capabilities);
VkResult vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                              uint32_t *count, VkSurfaceFormatKHR *formats);
VkResult vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   uint32_t *count, uint32_t *modes);
VkResult vkCreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *create_info,
                        const VkAllocationCallbacks *allocator, VkDevice *device);
void vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator);
VkResult vkDeviceWaitIdle(VkDevice device);
void vkGetDeviceQueue(VkDevice device, uint32_t queue_family, uint32_t queue_index, VkQueue *queue);
VkResult vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator, VkSwapchainKHR *swapchain);
VkResult vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t *count,
                                 uint64_t *images);
void vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                           const VkAllocationCallbacks *allocator);
VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *present_info);
VkResult vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *create_info,
                           const VkAllocationCallbacks *allocator, uint64_t *semaphore);
void vkDestroySemaphore(VkDevice device, uint64_t semaphore,
                        const VkAllocationCallbacks *allocator);
VkResult vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                               uint64_t semaphore, uint64_t fence, uint32_t *image_index);
VkResult eomVulkanTestClearReadbackXlib(VkDevice device, VkQueue queue, VkSwapchainKHR swapchain,
                                        uint32_t image_index, uint64_t acquire_semaphore,
                                        uint64_t present_semaphore);
VkResult vkGetImageSubresourceLayout(VkDevice device, void *image,
                                    const VkImageSubresource *subresource,
                                    VkImageSubresourceLayout *layout);
void vkCmdUpdateBuffer(void *command_buffer, void *dst_buffer, uint64_t dst_offset,
                       uint64_t data_size, const void *data);
VkResult vkGetMemoryFdPropertiesKHR(VkDevice device, uint32_t handle_type, int fd,
                                   VkMemoryFdPropertiesKHR *properties);
VkResult vkGetMemoryFdKHR(VkDevice device, const VkMemoryGetFdInfoKHR *info, int *fd);

#endif
