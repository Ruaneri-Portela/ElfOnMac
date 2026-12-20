#include <vulkan/vulkan.h>
#include "src/lib/bind/graphics/vulkan_native_bridge.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

static int calls;
long eom_vk_dispatch(long op, long a, long b, long c, long d, long e) {
  (void)c; (void)d; (void)e;
  ++calls;
  switch (op) {
  case EOM_VKB_PROBE: return VK_SUCCESS;
  case EOM_VKB_CREATE_INSTANCE:
    assert(a == VK_API_VERSION_1_0);
    *(VkInstance *)(uintptr_t)b = (VkInstance)(uintptr_t)17;
    return VK_SUCCESS;
  case EOM_VKB_ENUM_PHYSICAL:
    assert(a == 17);
    if (c) {
      assert(*(uint32_t *)(uintptr_t)b == 1);
      *(VkPhysicalDevice *)(uintptr_t)c = (VkPhysicalDevice)(uintptr_t)18;
    }
    *(uint32_t *)(uintptr_t)b = 1;
    return VK_SUCCESS;
  case EOM_VKB_PROPERTIES:
    assert(a == 18);
    ((VkPhysicalDeviceProperties *)(uintptr_t)b)->vendorID = 0x106b;
    return VK_SUCCESS;
  case EOM_VKB_CREATE_DEVICE:
    assert(a == 18 && b);
    *(VkDevice *)(uintptr_t)c = (VkDevice)(uintptr_t)19;
    return VK_SUCCESS;
  case EOM_VKB_GET_QUEUE:
    assert(a == 19 && b == 0 && c == 0);
    *(VkQueue *)(uintptr_t)d = (VkQueue)(uintptr_t)20;
    return VK_SUCCESS;
  case EOM_VKB_DEVICE_IDLE: assert(a == 19); return VK_SUCCESS;
  case EOM_VKB_QUEUE_IDLE: assert(a == 20); return VK_SUCCESS;
  case EOM_VKB_DESTROY_DEVICE: assert(a == 19); return VK_SUCCESS;
  case EOM_VKB_DESTROY_INSTANCE: assert(a == 17); return VK_SUCCESS;
  default: return VK_ERROR_INITIALIZATION_FAILED;
  }
}
int main(void) {
  uint32_t version = 0, n = 99;
  assert(vkEnumerateInstanceVersion(&version) == VK_SUCCESS && version == VK_API_VERSION_1_0);
  assert(vkEnumerateInstanceExtensionProperties(NULL,&n,NULL) == VK_SUCCESS && n == 0);
  assert(!vkGetInstanceProcAddr(NULL,"vkCreateDevice"));
  assert(!vkGetInstanceProcAddr(NULL,"vkCreateXlibSurfaceKHR"));
  assert(vkGetInstanceProcAddr(NULL,"vkCreateInstance"));
  VkApplicationInfo app = {.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_0};
  VkInstanceCreateInfo ci = {.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
  VkInstance i = VK_NULL_HANDLE;
  ci.enabledExtensionCount = 1;
  int before = calls;
  assert(vkCreateInstance(&ci,NULL,&i) == VK_ERROR_EXTENSION_NOT_PRESENT && calls == before);
  ci.enabledExtensionCount = 0;
  assert(vkCreateInstance(&ci,NULL,&i) == VK_SUCCESS && (uintptr_t)i == 17);
  assert(!vkGetInstanceProcAddr(i,"vkCreateSwapchainKHR"));
  assert(vkGetInstanceProcAddr(i,"vkEnumeratePhysicalDevices"));
  assert(vkEnumeratePhysicalDevices(i,&n,NULL) == VK_SUCCESS && n == 1);
  VkPhysicalDevice p;
  assert(vkEnumeratePhysicalDevices(i,&n,&p) == VK_SUCCESS && (uintptr_t)p == 18);
  VkPhysicalDeviceProperties props = {0};
  vkGetPhysicalDeviceProperties(p,&props);
  assert(props.vendorID == 0x106b);
  VkDeviceCreateInfo di = {.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  VkDevice device = VK_NULL_HANDLE;
  assert(vkCreateDevice(p,&di,NULL,&device) == VK_SUCCESS && (uintptr_t)device == 19);
  assert(vkGetDeviceProcAddr(device,"vkGetDeviceQueue"));
  assert(!vkGetDeviceProcAddr(device,"vkQueueSubmit"));
  VkQueue queue = VK_NULL_HANDLE;
  vkGetDeviceQueue(device,0,0,&queue);
  assert((uintptr_t)queue == 20);
  assert(vkDeviceWaitIdle(device) == VK_SUCCESS && vkQueueWaitIdle(queue) == VK_SUCCESS);
  vkDestroyDevice(device,NULL);
  vkDestroyInstance(i,NULL);
  return 0;
}
