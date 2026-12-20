#ifndef EOM_VKB_BRIDGE_H
#define EOM_VKB_BRIDGE_H

/* Private native guest/host protocol. Never pass host function pointers to ELF. */
#define EOM_VK_SYSCALL 0x2100
enum eom_vk_op {
  EOM_VKB_PROBE = 1,
  EOM_VKB_CREATE_INSTANCE,
  EOM_VKB_DESTROY_INSTANCE,
  EOM_VKB_ENUM_PHYSICAL,
  EOM_VKB_PROPERTIES,
  EOM_VKB_FEATURES,
  EOM_VKB_MEMORY,
  EOM_VKB_QUEUE_FAMILIES,
  EOM_VKB_FORMAT,
  EOM_VKB_CREATE_DEVICE,
  EOM_VKB_DESTROY_DEVICE,
  EOM_VKB_GET_QUEUE,
  EOM_VKB_DEVICE_IDLE,
  EOM_VKB_QUEUE_IDLE
};

long eom_vk_dispatch(long op, long a, long b, long c, long d, long e);
#endif
