#ifndef EOM_VULKAN_BRIDGE_H
#define EOM_VULKAN_BRIDGE_H

/* Private native guest/host protocol. Never pass host function pointers to ELF. */
#define EOM_VK_SYSCALL 0x2100
enum eom_vk_op {
  EOM_VK_PROBE = 1,
  EOM_VK_CREATE_INSTANCE,
  EOM_VK_DESTROY_INSTANCE,
  EOM_VK_ENUM_PHYSICAL,
  EOM_VK_PROPERTIES,
  EOM_VK_FEATURES,
  EOM_VK_MEMORY,
  EOM_VK_QUEUE_FAMILIES,
  EOM_VK_FORMAT,
  EOM_VK_CREATE_DEVICE,
  EOM_VK_DESTROY_DEVICE,
  EOM_VK_GET_QUEUE,
  EOM_VK_DEVICE_IDLE,
  EOM_VK_QUEUE_IDLE
};

long eom_vk_dispatch(long op, long a, long b, long c, long d, long e);
#endif
