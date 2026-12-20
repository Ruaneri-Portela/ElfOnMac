#ifndef EOM_OPENCL_HANDLES_H
#define EOM_OPENCL_HANDLES_H

#include <stdint.h>

typedef enum {
  EOM_OPENCL_HANDLE_PLATFORM = 1,
  EOM_OPENCL_HANDLE_DEVICE,
  EOM_OPENCL_HANDLE_CONTEXT,
  EOM_OPENCL_HANDLE_QUEUE,
  EOM_OPENCL_HANDLE_MEMORY,
  EOM_OPENCL_HANDLE_PROGRAM,
  EOM_OPENCL_HANDLE_KERNEL
} eom_opencl_handle_type;

uintptr_t eom_opencl_handle_insert(eom_opencl_handle_type type, uintptr_t native_handle);
uintptr_t eom_opencl_handle_lookup(eom_opencl_handle_type type, uintptr_t guest_handle);
int eom_opencl_handle_remove(eom_opencl_handle_type type, uintptr_t guest_handle,
                             uintptr_t *native_handle);

#endif
