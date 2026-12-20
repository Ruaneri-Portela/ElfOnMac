#ifndef EOM_VULKAN_BRIDGE_H
#define EOM_VULKAN_BRIDGE_H

#include <stdint.h>
#include <stddef.h>

#define EOM_VULKAN_SYSCALL 0x6001

enum eom_vulkan_operation {
  EOM_VK_CREATE_INSTANCE = 1,
  EOM_VK_DESTROY_INSTANCE,
  EOM_VK_ENUMERATE_PHYSICAL_DEVICES,
  EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES,
  EOM_VK_CREATE_HEADLESS_SURFACE,
  EOM_VK_DESTROY_SURFACE,
  EOM_VK_GET_QUEUE_FAMILY_PROPERTIES,
  EOM_VK_GET_SURFACE_SUPPORT,
  EOM_VK_GET_SURFACE_CAPABILITIES,
  EOM_VK_GET_SURFACE_FORMATS,
  EOM_VK_GET_SURFACE_PRESENT_MODES,
  EOM_VK_CREATE_DEVICE,
  EOM_VK_DESTROY_DEVICE,
  EOM_VK_GET_DEVICE_QUEUE,
  EOM_VK_CREATE_SWAPCHAIN,
  EOM_VK_DESTROY_SWAPCHAIN,
  EOM_VK_QUEUE_PRESENT,
  EOM_VK_CREATE_SEMAPHORE,
  EOM_VK_DESTROY_SEMAPHORE,
  EOM_VK_ACQUIRE_NEXT_IMAGE,
  EOM_VK_DEVICE_WAIT_IDLE,
  EOM_VK_CREATE_MACOS_SURFACE,
  EOM_VK_CREATE_XLIB_SURFACE,
  EOM_VK_GET_SWAPCHAIN_IMAGES,
  EOM_VK_TEST_CLEAR_READBACK_XLIB
};

typedef struct {
  uint32_t operation;
  uint32_t reserved;
  uint64_t argument[6];
} eom_vulkan_request;

int64_t eom_vulkan_dispatch(uint64_t request_address);
int64_t eom_vulkan_syscall(uint64_t request_address, uint64_t a1, uint64_t a2, uint64_t a3,
                           uint64_t a4, uint64_t a5);
/* Extrai library_path de um manifesto ICD Vulkan (JSON minimo, sem escapes). */
const char *eom_vulkan_icd_library(const char *manifest, char *out, size_t cap);

#endif
