#ifndef EOM_OPENCL_BRIDGE_H
#define EOM_OPENCL_BRIDGE_H

#include <stdint.h>

#define EOM_OPENCL_SYSCALL 0x6000

enum eom_opencl_operation {
  EOM_CL_GET_PLATFORM_IDS = 1,
  EOM_CL_GET_PLATFORM_INFO,
  EOM_CL_GET_DEVICE_IDS,
  EOM_CL_GET_DEVICE_INFO,
  EOM_CL_CREATE_CONTEXT,
  EOM_CL_RELEASE_CONTEXT,
  EOM_CL_CREATE_COMMAND_QUEUE,
  EOM_CL_RELEASE_COMMAND_QUEUE,
  EOM_CL_CREATE_BUFFER,
  EOM_CL_RELEASE_MEM_OBJECT,
  EOM_CL_ENQUEUE_WRITE_BUFFER,
  EOM_CL_ENQUEUE_READ_BUFFER,
  EOM_CL_CREATE_PROGRAM_WITH_SOURCE,
  EOM_CL_BUILD_PROGRAM,
  EOM_CL_GET_PROGRAM_BUILD_INFO,
  EOM_CL_RELEASE_PROGRAM,
  EOM_CL_CREATE_KERNEL,
  EOM_CL_RELEASE_KERNEL,
  EOM_CL_SET_KERNEL_ARG,
  EOM_CL_ENQUEUE_NDRANGE_KERNEL,
  EOM_CL_FINISH,
  EOM_CL_CREATE_CONTEXT_FROM_TYPE,
  EOM_CL_GET_CONTEXT_INFO,
  EOM_CL_GET_KERNEL_WORK_GROUP_INFO,
  EOM_CL_GET_EXTENSION_FUNCTION_ADDRESS,
  /* Appended to keep the existing operation numbers stable. clinfo detects
   * the library version by these symbols (clCreateSubBuffer = 1.1,
   * clCreateImage = 1.2). */
  EOM_CL_CREATE_SUB_BUFFER,
  EOM_CL_CREATE_IMAGE,
  EOM_CL_ENQUEUE_READ_IMAGE,
  EOM_CL_ENQUEUE_WRITE_IMAGE,
  /* Events are opaque guest tokens for host cl_event objects. */
  EOM_CL_RETAIN_EVENT,
  EOM_CL_RELEASE_EVENT,
  EOM_CL_WAIT_FOR_EVENTS,
  EOM_CL_GET_EVENT_INFO,
  EOM_CL_GET_EVENT_PROFILING_INFO,
  EOM_CL_CREATE_USER_EVENT,
  EOM_CL_SET_USER_EVENT_STATUS
};

#define EOM_OPENCL_REQUEST_ARGUMENTS 12

typedef struct {
  uint32_t operation;
  uint32_t reserved;
  uint64_t argument[EOM_OPENCL_REQUEST_ARGUMENTS];
} eom_opencl_request;

int64_t eom_opencl_dispatch(uint64_t request_address);
int64_t eom_opencl_syscall(uint64_t request_address, uint64_t a1,
                           uint64_t a2, uint64_t a3, uint64_t a4,
                           uint64_t a5);

#endif
