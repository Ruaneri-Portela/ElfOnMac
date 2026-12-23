#ifndef EOM_OPENCL_MEMORY_H
#define EOM_OPENCL_MEMORY_H

#include <stddef.h>
#include <stdint.h>

int eom_opencl_guest_range(uintptr_t address, size_t size, int write_access);
int eom_opencl_guest_string(uintptr_t address, size_t max_size, size_t *string_size);

#endif
