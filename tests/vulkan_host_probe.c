#include <vulkan/vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int has_instance_extension(const char *name) {
  uint32_t count = 0;
  if (vkEnumerateInstanceExtensionProperties(NULL, &count, NULL) != VK_SUCCESS)
    return 0;
  VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
  if (!extensions)
    return 0;
  VkResult result = vkEnumerateInstanceExtensionProperties(NULL, &count, extensions);
  int found = 0;
  if (result == VK_SUCCESS)
    for (uint32_t i = 0; i < count; ++i)
      if (!strcmp(extensions[i].extensionName, name))
        found = 1;
  free(extensions);
  return found;
}

int main(void) {
  uint32_t loader_version = VK_API_VERSION_1_0;
  PFN_vkEnumerateInstanceVersion enumerate_version =
      (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(VK_NULL_HANDLE,
                                                            "vkEnumerateInstanceVersion");
  if (enumerate_version && enumerate_version(&loader_version) != VK_SUCCESS) {
    fputs("vkEnumerateInstanceVersion failed\n", stderr);
    return 1;
  }

  const char *extensions[1];
  uint32_t extension_count = 0;
  VkInstanceCreateFlags flags = 0;
  if (has_instance_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
    extensions[extension_count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
  }
  VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "ElfOnMac Vulkan host probe",
      .apiVersion = loader_version < VK_API_VERSION_1_1 ? loader_version : VK_API_VERSION_1_1,
  };
  VkInstanceCreateInfo create = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pNext = NULL,
      .flags = flags,
      .pApplicationInfo = &app,
      .enabledExtensionCount = extension_count,
      .ppEnabledExtensionNames = extensions,
  };
  VkInstance instance = VK_NULL_HANDLE;
  VkResult result = vkCreateInstance(&create, NULL, &instance);
  if (result != VK_SUCCESS) {
    fprintf(stderr, "vkCreateInstance failed: %d\n", result);
    return 1;
  }

  uint32_t count = 0;
  result = vkEnumeratePhysicalDevices(instance, &count, NULL);
  if (result != VK_SUCCESS || !count) {
    fprintf(stderr, "no Vulkan physical device enumerated (result=%d)\n", result);
    vkDestroyInstance(instance, NULL);
    return 77;
  }
  VkPhysicalDevice *devices = calloc(count, sizeof(*devices));
  if (!devices) {
    vkDestroyInstance(instance, NULL);
    return 1;
  }
  result = vkEnumeratePhysicalDevices(instance, &count, devices);
  if (result != VK_SUCCESS) {
    fprintf(stderr, "physical-device enumeration failed: %d\n", result);
    free(devices);
    vkDestroyInstance(instance, NULL);
    return 1;
  }

  VkPhysicalDeviceProperties properties;
  vkGetPhysicalDeviceProperties(devices[0], &properties);
  printf("Vulkan host ICD probe PASS: %s (API %u.%u.%u, devices=%u)\n", properties.deviceName,
         VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion),
         VK_VERSION_PATCH(properties.apiVersion), count);
  free(devices);
  vkDestroyInstance(instance, NULL);
  return 0;
}
