#define CL_SILENCE_DEPRECATION
#include "../include/opencl_bridge.h"
#include "../include/opencl_handles.h"
#include <OpenCL/opencl.h>

#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>

static int64_t dispatch(uint32_t operation, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
  eom_opencl_request request = {.operation = operation, .argument = {a0, a1, a2, a3}};
  return eom_opencl_dispatch((uintptr_t)&request);
}

static void *dispatch_worker(void *opaque) {
  atomic_int *failed = opaque;
  for (int i = 0; i < 1000; ++i) {
    if (dispatch(EOM_CL_RELEASE_CONTEXT, 1, 0, 0, 0) != CL_INVALID_CONTEXT) {
      atomic_store(failed, 1);
      break;
    }
  }
  return NULL;
}

int main(void) {
  assert(eom_opencl_dispatch(1) == CL_INVALID_VALUE);

  assert(dispatch(EOM_CL_RELEASE_CONTEXT, 1, 0, 0, 0) == CL_INVALID_CONTEXT);
  assert(dispatch(EOM_CL_RELEASE_MEM_OBJECT, 1, 0, 0, 0) == CL_INVALID_MEM_OBJECT);
  assert(dispatch(EOM_CL_GET_PLATFORM_INFO, 1, CL_PLATFORM_NAME, 0, 0) == CL_INVALID_PLATFORM);
  assert(dispatch(EOM_CL_GET_CONTEXT_INFO, 1, CL_CONTEXT_DEVICES, 0, 0) ==
         CL_INVALID_CONTEXT);
  assert(dispatch(EOM_CL_GET_KERNEL_WORK_GROUP_INFO, 1, 1, 0, 0) == CL_INVALID_KERNEL);
  assert(dispatch(EOM_CL_GET_EXTENSION_FUNCTION_ADDRESS, 0, 0, 0, 0) == CL_INVALID_VALUE);
  assert(dispatch(EOM_CL_RELEASE_EVENT, 1, 0, 0, 0) == CL_INVALID_EVENT);
  assert(dispatch(EOM_CL_RETAIN_EVENT, 1, 0, 0, 0) == CL_INVALID_EVENT);
  assert(dispatch(EOM_CL_GET_EVENT_INFO, 1, 0, 0, 0) == CL_INVALID_EVENT);
  assert(dispatch(EOM_CL_GET_EVENT_PROFILING_INFO, 1, 0, 0, 0) == CL_INVALID_EVENT);
  assert(dispatch(EOM_CL_SET_USER_EVENT_STATUS, 1, 0, 0, 0) == CL_INVALID_EVENT);
  assert(dispatch(EOM_CL_WAIT_FOR_EVENTS, 0, 0, 0, 0) == CL_INVALID_VALUE);

  uintptr_t platform_token =
      eom_opencl_handle_insert(EOM_OPENCL_HANDLE_PLATFORM, UINT64_C(0x12345678));
  assert(platform_token);
  assert(dispatch(EOM_CL_GET_DEVICE_INFO, platform_token, CL_DEVICE_NAME, 0, 0) ==
         CL_INVALID_DEVICE);
  assert(dispatch(EOM_CL_GET_PLATFORM_INFO, platform_token + 1, CL_PLATFORM_NAME, 0, 0) ==
         CL_INVALID_PLATFORM);

  cl_uint count = 0;
  assert(dispatch(EOM_CL_GET_PLATFORM_IDS, 1, 1, (uintptr_t)&count, 0) == CL_INVALID_VALUE);
  assert(dispatch(EOM_CL_GET_DEVICE_INFO, 1, CL_DEVICE_NAME, 0, 0) == CL_INVALID_DEVICE);

  long page_size = sysconf(_SC_PAGESIZE);
  assert(page_size > 0);
  void *read_only =
      mmap(NULL, (size_t)page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(read_only != MAP_FAILED);
  assert(mprotect(read_only, (size_t)page_size, PROT_READ) == 0);
  assert(dispatch(EOM_CL_GET_PLATFORM_IDS, 1, (uintptr_t)read_only, (uintptr_t)&count, 0) ==
         CL_INVALID_VALUE);
  assert(munmap(read_only, (size_t)page_size) == 0);

  pthread_t workers[4];
  atomic_int failed = 0;
  for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i)
    assert(pthread_create(&workers[i], NULL, dispatch_worker, &failed) == 0);
  for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i)
    assert(pthread_join(workers[i], NULL) == 0);
  assert(atomic_load(&failed) == 0);

  puts("OpenCL dispatch rejects invalid pointers and handles PASS");
  return 0;
}
