#include "eom/vulkan_bridge.h"
#include "eom/vulkan_guest.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height) {
  (void)window;
  (void)width;
  (void)height;
  return 0;
}

int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width, uint32_t height) {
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

/* The dispatcher resolves DRM PRIME tokens through the video bridge; this
 * unit test exercises only invalid requests, so the import never resolves. */
int eom_video_token_retain_iosurface(uint64_t token, void **frame, void **iosurface,
                                    unsigned *width, unsigned *height) {
  (void)token;
  (void)frame;
  (void)iosurface;
  (void)width;
  (void)height;
  return -1;
}

void eom_video_token_release(void *frame) { (void)frame; }

uint64_t eom_video_token_register(void *frame, unsigned width, unsigned height) {
  (void)frame;
  (void)width;
  (void)height;
  return 0;
}

void eom_video_token_unregister(uint64_t token) { (void)token; }

int main(void) {
  char icd[64];
  assert(eom_vulkan_icd_library(
             "{\"file_format_version\":\"1.0.0\",\"ICD\":{\"library_path\":"
             "\"/opt/homebrew/lib/libMoltenVK.dylib\"}}",
             icd, sizeof(icd)) &&
         !strcmp(icd, "/opt/homebrew/lib/libMoltenVK.dylib"));
  assert(eom_vulkan_icd_library(
             "{\"ICD\":{\"library_path\":\"rel/libvk.dylib\"}}", icd,
             sizeof(icd)) &&
         !strcmp(icd, "rel/libvk.dylib"));
  assert(!eom_vulkan_icd_library("{}", icd, sizeof(icd)));
  assert(!eom_vulkan_icd_library("{\"library_path\":\"x\"}", icd, 1));
  assert(eom_vulkan_dispatch(1) == VK_ERROR_INITIALIZATION_FAILED);

  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_INSTANCE,
                                .argument = {UINT64_C(0x12345678), 0, 0, 0, 0, 0}};
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);

  request.operation = EOM_VK_ENUMERATE_PHYSICAL_DEVICES;
  request.argument[0] = UINT64_C(0x12345678);
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);

  request.operation = EOM_VK_CREATE_INSTANCE;
  request.argument[0] = 1;
  request.argument[1] = 2;
  request.argument[2] = 0;
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);

  VkPhysicalDeviceProperties properties;
  for (size_t i = 0; i < sizeof(properties); ++i)
    ((unsigned char *)&properties)[i] = 0xa5;
  request.operation = EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES;
  request.argument[0] = UINT64_C(0xe04d000000000202);
  request.argument[1] = (uintptr_t)&properties;
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);
  for (size_t i = 0; i < sizeof(properties); ++i)
    assert(((unsigned char *)&properties)[i] == 0);
  request.argument[1] = 1;
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);

  VkHeadlessSurfaceCreateInfoEXT surface_info = {
      .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
  VkSurfaceKHR surface = 0;
  request.operation = EOM_VK_CREATE_HEADLESS_SURFACE;
  request.argument[0] = UINT64_C(0xe04d000000000101);
  request.argument[1] = (uintptr_t)&surface_info;
  request.argument[2] = (uintptr_t)&surface;
  request.argument[3] = 0;
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);
  request.operation = EOM_VK_DESTROY_SURFACE;
  request.argument[1] = UINT64_C(0xe04d000000000303);
  request.argument[2] = 0;
  assert(eom_vulkan_dispatch((uintptr_t)&request) == VK_ERROR_INITIALIZATION_FAILED);

  puts("Vulkan guest dispatch rejects invalid requests and handles PASS");
  return 0;
}
