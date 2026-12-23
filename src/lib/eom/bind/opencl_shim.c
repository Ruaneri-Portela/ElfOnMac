#include "eom/opencl_bridge.h"
#include "eom/opencl_guest.h"

static int64_t opencl_call(eom_opencl_request *request) {
#if defined(__x86_64__)
  int64_t result = EOM_OPENCL_SYSCALL;
  register int64_t r10 __asm__("r10") = 0;
  register int64_t r8 __asm__("r8") = 0;
  register int64_t r9 __asm__("r9") = 0;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(result)
                   : "D"((int64_t)(uintptr_t)request), "S"(0L), "d"(0L),
                     "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return result;
#elif defined(__aarch64__)
  register int64_t x0 __asm__("x0") = (int64_t)(uintptr_t)request;
  register int64_t x8 __asm__("x8") = EOM_OPENCL_SYSCALL;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
  return x0;
#else
#error Unsupported guest architecture
#endif
}

static int64_t invoke(uint32_t operation, uint64_t a0, uint64_t a1,
                      uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5,
                      uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9,
                      uint64_t a10, uint64_t a11) {
  eom_opencl_request request = {.operation = operation,
                                .argument = {a0, a1, a2, a3, a4, a5, a6, a7,
                                             a8, a9, a10, a11}};
  return opencl_call(&request);
}

#define P(value) ((uint64_t)(uintptr_t)(value))
#define U(value) ((uint64_t)(value))

cl_int clGetPlatformIDs(cl_uint n, cl_platform_id *ids, cl_uint *count) {
  return (cl_int)invoke(EOM_CL_GET_PLATFORM_IDS, U(n), P(ids), P(count),
                        0, 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clGetPlatformInfo(cl_platform_id id, cl_platform_info key, size_t size,
                         void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_PLATFORM_INFO, P(id), U(key), U(size),
                        P(value), P(actual), 0, 0, 0, 0, 0, 0, 0);
}
cl_int clGetDeviceIDs(cl_platform_id id, cl_device_type type, cl_uint n,
                      cl_device_id *ids, cl_uint *count) {
  return (cl_int)invoke(EOM_CL_GET_DEVICE_IDS, P(id), U(type), U(n), P(ids),
                        P(count), 0, 0, 0, 0, 0, 0, 0);
}
cl_int clGetDeviceInfo(cl_device_id id, cl_device_info key, size_t size,
                       void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_DEVICE_INFO, P(id), U(key), U(size),
                        P(value), P(actual), 0, 0, 0, 0, 0, 0, 0);
}
cl_context clCreateContext(const cl_context_properties *props, cl_uint n,
                           const cl_device_id *devices,
                           void (*notify)(const char *, const void *, size_t,
                                          void *),
                           void *user, cl_int *err) {
  return (cl_context)(uintptr_t)invoke(EOM_CL_CREATE_CONTEXT, P(props), U(n),
                                      P(devices), P(notify), P(user), P(err),
                                      0, 0, 0, 0, 0, 0);
}
cl_context clCreateContextFromType(const cl_context_properties *props,
                                   cl_device_type type,
                                   void (*notify)(const char *, const void *,
                                                  size_t, void *),
                                   void *user, cl_int *err) {
  return (cl_context)(uintptr_t)invoke(EOM_CL_CREATE_CONTEXT_FROM_TYPE, P(props),
                                      U(type), P(notify), P(user), P(err), 0,
                                      0, 0, 0, 0, 0, 0);
}
cl_int clGetContextInfo(cl_context context, cl_uint key, size_t size,
                        void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_CONTEXT_INFO, P(context), U(key), U(size),
                        P(value), P(actual), 0, 0, 0, 0, 0, 0, 0);
}
cl_int clReleaseContext(cl_context context) {
  return (cl_int)invoke(EOM_CL_RELEASE_CONTEXT, P(context), 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0);
}
cl_command_queue clCreateCommandQueue(cl_context context, cl_device_id device,
                                      cl_bitfield props, cl_int *err) {
  return (cl_command_queue)(uintptr_t)invoke(
      EOM_CL_CREATE_COMMAND_QUEUE, P(context), P(device), U(props), P(err),
      0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clReleaseCommandQueue(cl_command_queue queue) {
  return (cl_int)invoke(EOM_CL_RELEASE_COMMAND_QUEUE, P(queue), 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0);
}
cl_mem clCreateBuffer(cl_context context, cl_mem_flags flags, size_t size,
                      void *host, cl_int *err) {
  return (cl_mem)(uintptr_t)invoke(EOM_CL_CREATE_BUFFER, P(context), U(flags),
                                  U(size), P(host), P(err), 0, 0, 0, 0, 0, 0, 0);
}
cl_mem clCreateSubBuffer(cl_mem buffer, cl_mem_flags flags,
                         cl_uint buffer_create_type,
                         const void *buffer_create_info, cl_int *err) {
  return (cl_mem)(uintptr_t)invoke(EOM_CL_CREATE_SUB_BUFFER, P(buffer), U(flags),
                                  U(buffer_create_type), P(buffer_create_info),
                                  P(err), 0, 0, 0, 0, 0, 0, 0);
}
cl_mem clCreateImage(cl_context context, cl_mem_flags flags,
                     const void *image_format, const void *image_desc,
                     void *host, cl_int *err) {
  return (cl_mem)(uintptr_t)invoke(EOM_CL_CREATE_IMAGE, P(context), U(flags),
                                  P(image_format), P(image_desc), P(host),
                                  P(err), 0, 0, 0, 0, 0, 0);
}
cl_int clReleaseMemObject(cl_mem memory) {
  return (cl_int)invoke(EOM_CL_RELEASE_MEM_OBJECT, P(memory), 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0);
}
cl_int clEnqueueWriteBuffer(cl_command_queue queue, cl_mem memory,
                            cl_bool blocking, size_t offset, size_t size,
                            const void *data, cl_uint n, const cl_event *wait,
                            cl_event *event) {
  return (cl_int)invoke(EOM_CL_ENQUEUE_WRITE_BUFFER, P(queue), P(memory),
                        U(blocking), U(offset), U(size), P(data), U(n),
                        P(wait), P(event), 0, 0, 0);
}
cl_int clEnqueueReadBuffer(cl_command_queue queue, cl_mem memory,
                           cl_bool blocking, size_t offset, size_t size,
                           void *data, cl_uint n, const cl_event *wait,
                           cl_event *event) {
  return (cl_int)invoke(EOM_CL_ENQUEUE_READ_BUFFER, P(queue), P(memory),
                        U(blocking), U(offset), U(size), P(data), U(n),
                        P(wait), P(event), 0, 0, 0);
}
cl_program clCreateProgramWithSource(cl_context context, cl_uint n,
                                     const char **strings,
                                     const size_t *lengths, cl_int *err) {
  return (cl_program)(uintptr_t)invoke(
      EOM_CL_CREATE_PROGRAM_WITH_SOURCE, P(context), U(n), P(strings),
      P(lengths), P(err), 0, 0, 0, 0, 0, 0, 0);
}
cl_int clBuildProgram(cl_program program, cl_uint n,
                      const cl_device_id *devices, const char *options,
                      void (*notify)(cl_program, void *), void *user) {
  return (cl_int)invoke(EOM_CL_BUILD_PROGRAM, P(program), U(n), P(devices),
                        P(options), P(notify), P(user), 0, 0, 0, 0, 0, 0);
}
cl_int clGetProgramBuildInfo(cl_program program, cl_device_id device,
                             cl_program_build_info key, size_t size,
                             void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_PROGRAM_BUILD_INFO, P(program), P(device),
                        U(key), U(size), P(value), P(actual), 0, 0, 0, 0, 0, 0);
}
cl_int clReleaseProgram(cl_program program) {
  return (cl_int)invoke(EOM_CL_RELEASE_PROGRAM, P(program), 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0);
}
cl_kernel clCreateKernel(cl_program program, const char *name, cl_int *err) {
  return (cl_kernel)(uintptr_t)invoke(EOM_CL_CREATE_KERNEL, P(program), P(name),
                                     P(err), 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clReleaseKernel(cl_kernel kernel) {
  return (cl_int)invoke(EOM_CL_RELEASE_KERNEL, P(kernel), 0, 0, 0, 0,
                        0, 0, 0, 0, 0, 0, 0);
}
cl_int clSetKernelArg(cl_kernel kernel, cl_uint index, size_t size,
                      const void *value) {
  return (cl_int)invoke(EOM_CL_SET_KERNEL_ARG, P(kernel), U(index), U(size),
                        P(value), 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clEnqueueNDRangeKernel(cl_command_queue queue, cl_kernel kernel,
                              cl_uint dimensions, const size_t *offset,
                              const size_t *global, const size_t *local,
                              cl_uint n, const cl_event *wait,
                              cl_event *event) {
  return (cl_int)invoke(EOM_CL_ENQUEUE_NDRANGE_KERNEL, P(queue), P(kernel),
                        U(dimensions), P(offset), P(global), P(local), U(n),
                        P(wait), P(event), 0, 0, 0);
}
cl_int clGetKernelWorkGroupInfo(cl_kernel kernel, cl_device_id device,
                                cl_uint key, size_t size, void *value,
                                size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_KERNEL_WORK_GROUP_INFO, P(kernel), P(device),
                        U(key), U(size), P(value), P(actual), 0, 0, 0, 0, 0, 0);
}
cl_int clFinish(cl_command_queue queue) {
  return (cl_int)invoke(EOM_CL_FINISH, P(queue), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clRetainEvent(cl_event event) {
  return (cl_int)invoke(EOM_CL_RETAIN_EVENT, P(event), 0, 0, 0, 0, 0, 0, 0, 0,
                        0, 0, 0);
}
cl_int clReleaseEvent(cl_event event) {
  return (cl_int)invoke(EOM_CL_RELEASE_EVENT, P(event), 0, 0, 0, 0, 0, 0, 0, 0,
                        0, 0, 0);
}
cl_int clWaitForEvents(cl_uint n, const cl_event *events) {
  return (cl_int)invoke(EOM_CL_WAIT_FOR_EVENTS, U(n), P(events), 0, 0, 0, 0, 0,
                        0, 0, 0, 0, 0);
}
cl_int clGetEventInfo(cl_event event, cl_event_info key, size_t size,
                      void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_EVENT_INFO, P(event), U(key), U(size),
                        P(value), P(actual), 0, 0, 0, 0, 0, 0, 0);
}
cl_int clGetEventProfilingInfo(cl_event event, cl_profiling_info key,
                               size_t size, void *value, size_t *actual) {
  return (cl_int)invoke(EOM_CL_GET_EVENT_PROFILING_INFO, P(event), U(key),
                        U(size), P(value), P(actual), 0, 0, 0, 0, 0, 0, 0);
}
cl_event clCreateUserEvent(cl_context context, cl_int *err) {
  return (cl_event)(uintptr_t)invoke(EOM_CL_CREATE_USER_EVENT, P(context),
                                    P(err), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clSetUserEventStatus(cl_event event, cl_int status) {
  return (cl_int)invoke(EOM_CL_SET_USER_EVENT_STATUS, P(event), U(status), 0,
                        0, 0, 0, 0, 0, 0, 0, 0, 0);
}
void *clGetExtensionFunctionAddress(const char *name) {
  return (void *)(uintptr_t)invoke(EOM_CL_GET_EXTENSION_FUNCTION_ADDRESS, P(name),
                                  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
cl_int clEnqueueReadImage(cl_command_queue queue, cl_mem image, cl_bool blocking,
                          const size_t *origin, const size_t *region,
                          size_t row_pitch, size_t slice_pitch, void *data,
                          cl_uint n, const cl_event *wait, cl_event *event) {
  return (cl_int)invoke(EOM_CL_ENQUEUE_READ_IMAGE, P(queue), P(image),
                        P(origin), P(region), U(row_pitch), U(slice_pitch),
                        P(data), U(blocking), U(n), P(wait), P(event), 0);
}
cl_int clEnqueueWriteImage(cl_command_queue queue, cl_mem image, cl_bool blocking,
                           const size_t *origin, const size_t *region,
                           size_t row_pitch, size_t slice_pitch,
                           const void *data, cl_uint n, const cl_event *wait,
                           cl_event *event) {
  return (cl_int)invoke(EOM_CL_ENQUEUE_WRITE_IMAGE, P(queue), P(image),
                        P(origin), P(region), U(row_pitch), U(slice_pitch),
                        P(data), U(blocking), U(n), P(wait), P(event), 0);
}
