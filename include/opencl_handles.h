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
  EOM_OPENCL_HANDLE_KERNEL,
  EOM_OPENCL_HANDLE_EVENT
} eom_opencl_handle_type;

uintptr_t eom_opencl_handle_insert(eom_opencl_handle_type type, uintptr_t native_handle);
uintptr_t eom_opencl_handle_lookup(eom_opencl_handle_type type, uintptr_t guest_handle);
int eom_opencl_handle_remove(eom_opencl_handle_type type, uintptr_t guest_handle,
                             uintptr_t *native_handle);

/* Reference-counted handles (used by cl_event). The table owns one host
 * reference per count; retain adds one, release removes one and deletes the
 * entry when the count reaches zero. */
uintptr_t eom_opencl_handle_retain(eom_opencl_handle_type type, uintptr_t guest_handle);
int eom_opencl_handle_release(eom_opencl_handle_type type, uintptr_t guest_handle,
                              uintptr_t *native_handle);
int eom_opencl_handle_refcount(eom_opencl_handle_type type, uintptr_t guest_handle);

/* Reverse lookup: guest token for a native object, 0 when it is not in the
 * table (for example a queue the guest already released). */
uintptr_t eom_opencl_handle_find(eom_opencl_handle_type type, uintptr_t native_handle);

#endif
