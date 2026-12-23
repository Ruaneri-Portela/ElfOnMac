#include "eom/bind/graphics/opencl_memory.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_region.h>
#include <stdint.h>
#include <unistd.h>

#define EOM_OPENCL_MAX_REGIONS 4096

int eom_opencl_guest_range(uintptr_t address, size_t size, int write_access) {
  if (!size)
    return 1;
  if (!address || size > UINTPTR_MAX - address)
    return 0;

  uintptr_t end = address + size;
  uintptr_t current = address;
  unsigned regions = 0;
  while (current < end && regions++ < EOM_OPENCL_MAX_REGIONS) {
    mach_vm_address_t region = current;
    mach_vm_size_t region_size = 0;
    vm_region_basic_info_data_64_t info = {0};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    kern_return_t kr =
        mach_vm_region(mach_task_self(), &region, &region_size, VM_REGION_BASIC_INFO_64,
                       (vm_region_info_t)&info, &count, &object);
    if (object != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), object);
    if (kr != KERN_SUCCESS || region > current || !region_size ||
        region_size > UINTPTR_MAX - (uintptr_t)region)
      return 0;

    uintptr_t region_end = (uintptr_t)region + (uintptr_t)region_size;
    int needed = VM_PROT_READ | (write_access ? VM_PROT_WRITE : 0);
    if ((info.protection & needed) != needed || region_end <= current)
      return 0;
    current = region_end < end ? region_end : end;
  }
  return current == end;
}

int eom_opencl_guest_string(uintptr_t address, size_t max_size, size_t *string_size) {
  if (!address || !max_size)
    return 0;
  long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0)
    return 0;
  size_t offset = 0;
  while (offset < max_size) {
    if (address > UINTPTR_MAX - offset)
      return 0;
    uintptr_t current = address + offset;
    size_t chunk = (size_t)page_size - current % (size_t)page_size;
    if (chunk > max_size - offset)
      chunk = max_size - offset;
    if (!eom_opencl_guest_range(current, chunk, 0))
      return 0;
    const unsigned char *text = (const unsigned char *)current;
    for (size_t i = 0; i < chunk; ++i) {
      if (!text[i]) {
        if (string_size)
          *string_size = offset + i;
        return 1;
      }
    }
    offset += chunk;
  }
  return 0;
}
