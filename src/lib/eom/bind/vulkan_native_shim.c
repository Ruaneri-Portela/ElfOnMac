/* ELF-side Vulkan entry points. All returned function pointers are guest code. */
#include <vulkan/vulkan.h>
#include "eom/bind/graphics/vulkan_native_bridge.h"
#include <stdint.h>

#ifdef EOM_VK_TEST_TRANSPORT
#define transport eom_vk_dispatch
#else
static long transport(long op, long a, long b, long c, long d, long e) {
#if defined(__x86_64__)
  register long r10 __asm__("r10") = c;
  register long r8 __asm__("r8") = d;
  register long r9 __asm__("r9") = e;
  long ret = EOM_VK_SYSCALL;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
    : "+a"(ret) : "D"(op), "S"(a), "d"(b), "r"(r10), "r"(r8), "r"(r9)
    : "rcx", "r11", "memory");
  return ret;
#elif defined(__aarch64__)
  register long x8 __asm__("x8") = EOM_VK_SYSCALL;
  register long x0 __asm__("x0") = op;
  register long x1 __asm__("x1") = a;
  register long x2 __asm__("x2") = b;
  register long x3 __asm__("x3") = c;
  register long x4 __asm__("x4") = d;
  register long x5 __asm__("x5") = e;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2),
                    "r"(x3), "r"(x4), "r"(x5) : "memory", "cc");
  return x0;
#else
#error Unsupported Vulkan guest ABI
#endif
}
#endif
#define ARG(x) ((long)(uintptr_t)(x))
#define CALL(op,a,b,c,d) transport(op,ARG(a),ARG(b),ARG(c),ARG(d),0)
static int same(const char *a, const char *b) {
  if (!a) return 0;
  while (*a && *a == *b) { ++a; ++b; }
  return *a == *b;
}
static void clear(void *p, size_t size) {
  unsigned char *b = p;
  while (size--) *b++ = 0;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *v) {
  if (!v) return VK_ERROR_INITIALIZATION_FAILED;
  long r = CALL(EOM_VKB_PROBE,0,0,0,0);
  if (r) return (VkResult)r;
  *v = VK_API_VERSION_1_0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char *layer, uint32_t *count, VkExtensionProperties *out) {
  (void)out;
  if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
  if (!count) return VK_ERROR_INITIALIZATION_FAILED;
  long r = CALL(EOM_VKB_PROBE,0,0,0,0);
  if (r) return (VkResult)r;
  *count = 0; /* WSI and arbitrary extension chains are not implemented. */
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(
    uint32_t *count, VkLayerProperties *out) {
  (void)out;
  if (!count) return VK_ERROR_INITIALIZATION_FAILED;
  *count = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *ci,
    const VkAllocationCallbacks *allocator, VkInstance *out) {
  if (!out) return VK_ERROR_INITIALIZATION_FAILED;
  *out = VK_NULL_HANDLE;
  if (!ci || ci->sType != VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO || ci->pNext ||
      ci->flags || allocator) return VK_ERROR_INITIALIZATION_FAILED;
  if (ci->enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
  if (ci->enabledExtensionCount) return VK_ERROR_EXTENSION_NOT_PRESENT;
  uint32_t version = 0;
  if (ci->pApplicationInfo) {
    if (ci->pApplicationInfo->sType != VK_STRUCTURE_TYPE_APPLICATION_INFO ||
        ci->pApplicationInfo->pNext) return VK_ERROR_INITIALIZATION_FAILED;
    version = ci->pApplicationInfo->apiVersion;
  }
  return (VkResult)CALL(EOM_VKB_CREATE_INSTANCE,version,out,0,0);
}
VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance i,
    const VkAllocationCallbacks *allocator) {
  if (i && !allocator) (void)CALL(EOM_VKB_DESTROY_INSTANCE,i,0,0,0);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance i,
    uint32_t *count, VkPhysicalDevice *out) {
  if (!i || !count) return VK_ERROR_INITIALIZATION_FAILED;
  return (VkResult)CALL(EOM_VKB_ENUM_PHYSICAL,i,count,out,0);
}
#define QUERY(name,type,op) \
VKAPI_ATTR void VKAPI_CALL name(VkPhysicalDevice p, type *out) { \
  if (out && (!p || CALL(op,p,out,0,0))) clear(out,sizeof(*out)); \
}
QUERY(vkGetPhysicalDeviceProperties,VkPhysicalDeviceProperties,EOM_VKB_PROPERTIES)
QUERY(vkGetPhysicalDeviceFeatures,VkPhysicalDeviceFeatures,EOM_VKB_FEATURES)
QUERY(vkGetPhysicalDeviceMemoryProperties,VkPhysicalDeviceMemoryProperties,EOM_VKB_MEMORY)
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(
    VkPhysicalDevice p, VkFormat format, VkFormatProperties *out) {
  if (out && (!p || CALL(EOM_VKB_FORMAT,p,format,out,0))) clear(out,sizeof(*out));
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(
    VkPhysicalDevice p, uint32_t *count, VkQueueFamilyProperties *out) {
  if (count && (!p || CALL(EOM_VKB_QUEUE_FAMILIES,p,count,out,0))) *count = 0;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice p, const char *layer, uint32_t *count, VkExtensionProperties *out) {
  (void)out;
  if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
  if (!p || !count) return VK_ERROR_INITIALIZATION_FAILED;
  *count = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(
    VkPhysicalDevice p, uint32_t *count, VkLayerProperties *out) {
  (void)out;
  if (!p || !count) return VK_ERROR_INITIALIZATION_FAILED;
  *count = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice p,
    const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *allocator, VkDevice *out) {
  if (!out) return VK_ERROR_INITIALIZATION_FAILED;
  *out = VK_NULL_HANDLE;
  if (!p || !ci || allocator) return VK_ERROR_INITIALIZATION_FAILED;
  return (VkResult)CALL(EOM_VKB_CREATE_DEVICE,p,ci,out,0);
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device,
    const VkAllocationCallbacks *allocator) {
  if (device && !allocator) (void)CALL(EOM_VKB_DESTROY_DEVICE,device,0,0,0);
}
VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t family,
    uint32_t index, VkQueue *out) {
  if (out) {
    *out = VK_NULL_HANDLE;
    if (device) (void)CALL(EOM_VKB_GET_QUEUE,device,family,index,out);
  }
}
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device) {
  return device ? (VkResult)CALL(EOM_VKB_DEVICE_IDLE,device,0,0,0)
                : VK_ERROR_INITIALIZATION_FAILED;
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue queue) {
  return queue ? (VkResult)CALL(EOM_VKB_QUEUE_IDLE,queue,0,0,0)
               : VK_ERROR_INITIALIZATION_FAILED;
}
#define RESOLVE(fn) if (same(name,#fn)) return (PFN_vkVoidFunction)fn
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name) {
  if (!device) return NULL;
  RESOLVE(vkGetDeviceProcAddr);
  RESOLVE(vkDestroyDevice);
  RESOLVE(vkGetDeviceQueue);
  RESOLVE(vkDeviceWaitIdle);
  RESOLVE(vkQueueWaitIdle);
  return NULL;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name) {
  RESOLVE(vkGetInstanceProcAddr);
  RESOLVE(vkEnumerateInstanceVersion);
  RESOLVE(vkEnumerateInstanceExtensionProperties);
  RESOLVE(vkEnumerateInstanceLayerProperties);
  RESOLVE(vkCreateInstance);
  if (!instance) return NULL;
  RESOLVE(vkDestroyInstance);
  RESOLVE(vkEnumeratePhysicalDevices);
  RESOLVE(vkGetPhysicalDeviceProperties);
  RESOLVE(vkGetPhysicalDeviceFeatures);
  RESOLVE(vkGetPhysicalDeviceMemoryProperties);
  RESOLVE(vkGetPhysicalDeviceFormatProperties);
  RESOLVE(vkGetPhysicalDeviceQueueFamilyProperties);
  RESOLVE(vkEnumerateDeviceExtensionProperties);
  RESOLVE(vkEnumerateDeviceLayerProperties);
  RESOLVE(vkCreateDevice);
  RESOLVE(vkGetDeviceProcAddr);
  RESOLVE(vkDestroyDevice);
  RESOLVE(vkGetDeviceQueue);
  RESOLVE(vkDeviceWaitIdle);
  RESOLVE(vkQueueWaitIdle);
  return NULL;
}
