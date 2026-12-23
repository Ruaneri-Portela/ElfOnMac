#include "eom/opencl_guest.h"

typedef long linux_long;

void *memset(void *destination, int value, size_t size) {
  unsigned char *bytes = destination;
  for (size_t i = 0; i < size; i++) bytes[i] = (unsigned char)value;
  return destination;
}

static linux_long linux_syscall3(linux_long number, linux_long a0,
                                 linux_long a1, linux_long a2) {
#if defined(__x86_64__)
  register linux_long r10 __asm__("r10") = 0;
  register linux_long r8 __asm__("r8") = 0;
  register linux_long r9 __asm__("r9") = 0;
  __asm__ volatile("syscall"
                   : "+a"(number)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
#elif defined(__aarch64__)
  register linux_long x0 __asm__("x0") = a0;
  register linux_long x1 __asm__("x1") = a1;
  register linux_long x2 __asm__("x2") = a2;
  register linux_long x8 __asm__("x8") = number;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8)
                   : "memory");
  number = x0;
#else
#error Unsupported guest architecture
#endif
  return number;
}

static void write_text(const char *text) {
  unsigned long size = 0;
  while (text[size]) size++;
#if defined(__x86_64__)
  (void)linux_syscall3(1, 1, (linux_long)text, (linux_long)size);
#else
  (void)linux_syscall3(64, 1, (linux_long)text, (linux_long)size);
#endif
}

static void write_number(cl_int value) {
  char digits[16];
  unsigned count = 0;
  unsigned number = value < 0 ? (unsigned)-value : (unsigned)value;
  if (value < 0) write_text("-");
  do {
    digits[count++] = (char)('0' + number % 10);
    number /= 10;
  } while (number && count < sizeof(digits));
  while (count) {
    char digit = digits[--count];
#if defined(__x86_64__)
    (void)linux_syscall3(1, 1, (linux_long)&digit, 1);
#else
    (void)linux_syscall3(64, 1, (linux_long)&digit, 1);
#endif
  }
  write_text("\n");
}

__attribute__((noreturn)) static void finish(int status) {
#if defined(__x86_64__)
  (void)linux_syscall3(231, status, 0, 0);
#else
  (void)linux_syscall3(94, status, 0, 0);
#endif
  for (;;) {}
}

static int failed(const char *where, cl_int error) {
  write_text("OpenCL failed at ");
  write_text(where);
  write_text(": ");
  write_number(error);
  finish(1);
}

static int failures;
static void check(int ok, const char *what) {
  write_text(ok ? "PASS " : "FAIL ");
  write_text(what);
  write_text("\n");
  if (!ok)
    failures++;
}

int main(void) {
  cl_int error = CL_SUCCESS;
  cl_uint platform_count = 0;
  cl_platform_id platform = 0;
  cl_uint device_count = 0;
  cl_device_id device = 0;
  cl_context context = 0;
  cl_command_queue queue = 0;
  cl_program program = 0;
  cl_kernel kernel = 0;
  cl_mem a_buffer = 0, b_buffer = 0, c_buffer = 0;
  const cl_uint a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  const cl_uint b[8] = {8, 7, 6, 5, 4, 3, 2, 1};
  cl_uint result[8] = {0};
  const char *source =
      "__kernel void vector_add(__global const uint *a, "
      "__global const uint *b, __global uint *c) { "
      "size_t i=get_global_id(0); c[i]=a[i]+b[i]; }";
  size_t global_size = 8;
  const size_t bytes = sizeof(a);

  error = clGetPlatformIDs(1, &platform, &platform_count);
  if (error || platform_count != 1 || !platform)
    failed("platform", error);
  error = clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 1, &device,
                         &device_count);
  if (error || device_count < 1 || !device)
    failed("device", error);
  context = clCreateContext(0, 1, &device, 0, 0, &error);
  if (!context || error) failed("context", error);
  queue = clCreateCommandQueue(context, device, 0, &error);
  if (!queue || error) failed("queue", error);
  a_buffer = clCreateBuffer(context, CL_MEM_READ_WRITE, bytes, 0, &error);
  if (!a_buffer || error) failed("buffer-a", error);
  b_buffer = clCreateBuffer(context, CL_MEM_READ_WRITE, bytes, 0, &error);
  if (!b_buffer || error) failed("buffer-b", error);
  c_buffer = clCreateBuffer(context, CL_MEM_READ_WRITE, bytes, 0, &error);
  if (!c_buffer || error) failed("buffer-c", error);
  error = clEnqueueWriteBuffer(queue, a_buffer, CL_TRUE, 0, bytes, a, 0, 0, 0);
  if (error) failed("write-a", error);
  error = clEnqueueWriteBuffer(queue, b_buffer, CL_TRUE, 0, bytes, b, 0, 0, 0);
  if (error) failed("write-b", error);
  program = clCreateProgramWithSource(context, 1, &source, 0, &error);
  if (!program || error) failed("program", error);
  error = clBuildProgram(program, 1, &device, 0, 0, 0);
  if (error) failed("build", error);
  kernel = clCreateKernel(program, "vector_add", &error);
  if (!kernel || error) failed("kernel", error);
  error = clSetKernelArg(kernel, 0, sizeof(a_buffer), &a_buffer);
  if (error) failed("arg-a", error);
  error = clSetKernelArg(kernel, 1, sizeof(b_buffer), &b_buffer);
  if (error) failed("arg-b", error);
  error = clSetKernelArg(kernel, 2, sizeof(c_buffer), &c_buffer);
  if (error) failed("arg-c", error);
  error = clEnqueueNDRangeKernel(queue, kernel, 1, 0, &global_size, 0, 0, 0, 0);
  if (error) failed("enqueue", error);
  error = clEnqueueReadBuffer(queue, c_buffer, CL_TRUE, 0, bytes, result,
                              0, 0, 0);
  if (error) failed("read", error);
  for (cl_uint i = 0; i < 8; i++)
    if (result[i] != 9) failed("verify", -1);
  error = clFinish(queue);
  if (error) failed("finish", error);

  /* Event bridging: the guest only ever sees opaque tokens; the host cl_event
   * stays behind the handle table. */
  {
    cl_event write_event = 0;
    error = clEnqueueWriteBuffer(queue, a_buffer, CL_TRUE, 0, bytes, a, 0, 0,
                                 &write_event);
    check(error == 0 && write_event != 0, "write returns an event token");
    if (write_event) {
      cl_command_queue event_queue = 0;
      error = clGetEventInfo(write_event, CL_EVENT_COMMAND_QUEUE,
                             sizeof(event_queue), &event_queue, 0);
      check(error == 0 && event_queue == queue,
            "event command queue is the guest token");
      cl_context event_context = 0;
      error = clGetEventInfo(write_event, CL_EVENT_CONTEXT,
                             sizeof(event_context), &event_context, 0);
      check(error == 0 && event_context == context,
            "event context is the guest token");
      cl_command_type command_type = 0;
      error = clGetEventInfo(write_event, CL_EVENT_COMMAND_TYPE,
                             sizeof(command_type), &command_type, 0);
      check(error == 0 && command_type == CL_COMMAND_WRITE_BUFFER,
            "event command type");
      cl_uint references = 0;
      error = clGetEventInfo(write_event, CL_EVENT_REFERENCE_COUNT,
                             sizeof(references), &references, 0);
      check(error == 0 && references == 1, "event reference count is one");
      check(clRetainEvent(write_event) == 0, "retain event");
      error = clGetEventInfo(write_event, CL_EVENT_REFERENCE_COUNT,
                             sizeof(references), &references, 0);
      check(error == 0 && references == 2, "retained event count is two");
      check(clReleaseEvent(write_event) == 0, "release retained event");
      cl_int status = -1;
      error = clGetEventInfo(write_event, CL_EVENT_COMMAND_EXECUTION_STATUS,
                             sizeof(status), &status, 0);
      check(error == 0 && status >= CL_COMPLETE && status <= CL_QUEUED,
            "event status is a valid value");
      check(clWaitForEvents(1, &write_event) == 0, "wait for event");
      error = clGetEventInfo(write_event, CL_EVENT_COMMAND_EXECUTION_STATUS,
                             sizeof(status), &status, 0);
      check(error == 0 && status == CL_COMPLETE, "event completes");
      cl_ulong start = 0;
      error = clGetEventProfilingInfo(write_event, CL_PROFILING_COMMAND_START,
                                      sizeof(start), &start, 0);
      check(error == CL_PROFILING_INFO_NOT_AVAILABLE,
            "no profiling without a profiling queue");
      check(clReleaseEvent(write_event) == 0, "release event");
      check(clReleaseEvent(write_event) == CL_INVALID_EVENT,
            "second release is CL_INVALID_EVENT");
    }
  }

  /* Wait lists: a kernel waits on a pending non-blocking write, and a blocking
   * read waits on the pending kernel event (the dispatch lock must not be held
   * while a blocking command waits). */
  {
    cl_event write_event = 0;
    error = clEnqueueWriteBuffer(queue, b_buffer, CL_FALSE, 0, bytes, b, 0, 0,
                                 &write_event);
    check(error == 0 && write_event != 0,
          "non-blocking write returns an event");
    cl_event kernel_event = 0;
    error = clEnqueueNDRangeKernel(queue, kernel, 1, 0, &global_size, 0, 1,
                                   &write_event, &kernel_event);
    check(error == 0 && kernel_event != 0,
          "kernel accepts a wait list and returns an event");
    cl_command_type command_type = 0;
    error = clGetEventInfo(kernel_event, CL_EVENT_COMMAND_TYPE,
                           sizeof(command_type), &command_type, 0);
    check(error == 0 && command_type == CL_COMMAND_NDRANGE_KERNEL,
          "kernel event command type");
    error = clEnqueueReadBuffer(queue, c_buffer, CL_TRUE, 0, bytes, result, 1,
                                &kernel_event, 0);
    check(error == 0, "blocking read waits on an event");
    int ok = 1;
    for (cl_uint i = 0; i < 8; i++)
      if (result[i] != 9) ok = 0;
    check(ok, "wait-list read sees the kernel result");
    clWaitForEvents(1, &kernel_event);
    clReleaseEvent(kernel_event);
    clReleaseEvent(write_event);
    cl_event bogus = (cl_event)1;
    error = clEnqueueReadBuffer(queue, c_buffer, CL_TRUE, 0, bytes, result, 1,
                                &bogus, 0);
    check(error == CL_INVALID_EVENT_WAIT_LIST, "unknown wait event rejected");
    error = clWaitForEvents(1, &bogus);
    check(error == CL_INVALID_EVENT, "wait on unknown event rejected");
    error = clWaitForEvents(0, 0);
    check(error == CL_INVALID_VALUE, "wait without events rejected");
  }

  /* Profiling: Apple's GPU device advertises CL_QUEUE_PROFILING_ENABLE. */
  {
    cl_command_queue_properties properties = 0;
    error = clGetDeviceInfo(device, CL_DEVICE_QUEUE_PROPERTIES,
                            sizeof(properties), &properties, 0);
    check(error == 0, "device queue properties query");
    if (properties & CL_QUEUE_PROFILING_ENABLE) {
      cl_command_queue profiling = clCreateCommandQueue(
          context, device, CL_QUEUE_PROFILING_ENABLE, &error);
      check(profiling != 0 && error == 0, "profiling queue created");
      if (profiling) {
        cl_event event = 0;
        error = clEnqueueWriteBuffer(profiling, a_buffer, CL_TRUE, 0, bytes, a,
                                     0, 0, &event);
        check(error == 0 && event != 0, "profiled enqueue returns an event");
        cl_ulong start = 0, end = 0;
        cl_int start_error = clGetEventProfilingInfo(
            event, CL_PROFILING_COMMAND_START, sizeof(start), &start, 0);
        cl_int end_error = clGetEventProfilingInfo(
            event, CL_PROFILING_COMMAND_END, sizeof(end), &end, 0);
        check(start_error == 0 && end_error == 0 && end >= start,
              "profiling start/end available after completion");
        clReleaseEvent(event);
        clReleaseCommandQueue(profiling);
      }
    } else {
      check(1, "host does not advertise queue profiling");
    }
  }

  /* User events (host supports them; measured). */
  {
    cl_event user_event = clCreateUserEvent(context, &error);
    check(user_event != 0 && error == 0, "create user event");
    if (user_event) {
      cl_command_type command_type = 0;
      error = clGetEventInfo(user_event, CL_EVENT_COMMAND_TYPE,
                             sizeof(command_type), &command_type, 0);
      check(error == 0 && command_type == CL_COMMAND_USER,
            "user event command type");
      cl_command_queue event_queue = (cl_command_queue)1;
      error = clGetEventInfo(user_event, CL_EVENT_COMMAND_QUEUE,
                             sizeof(event_queue), &event_queue, 0);
      check(error == 0 && event_queue == 0, "user event has no queue");
      cl_int status = -1;
      error = clGetEventInfo(user_event, CL_EVENT_COMMAND_EXECUTION_STATUS,
                             sizeof(status), &status, 0);
      check(error == 0 && status == CL_SUBMITTED,
            "user event starts submitted");
      check(clSetUserEventStatus(user_event, CL_COMPLETE) == 0,
            "complete user event");
      check(clWaitForEvents(1, &user_event) == 0, "wait for user event");
      clReleaseEvent(user_event);
    }
  }

  /* Out-of-order queues: Apple's GPU device advertises only
   * CL_QUEUE_PROFILING_ENABLE (measured 0x2), so the request must be rejected
   * rather than silently served in order. */
  {
    cl_command_queue_properties properties = 0;
    error = clGetDeviceInfo(device, CL_DEVICE_QUEUE_PROPERTIES,
                            sizeof(properties), &properties, 0);
    check(error == 0, "device queue properties for out-of-order");
    check((properties & CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE) == 0,
          "device does not advertise out-of-order queues");
    cl_int ooo_error = 0;
    cl_command_queue ooo = clCreateCommandQueue(
        context, device, CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE, &ooo_error);
    write_text("out-of-order queue: ");
    write_text(ooo ? "created" : "rejected");
    write_text(" err=");
    write_number(ooo_error);
    if (ooo) {
      cl_event event = 0;
      error = clEnqueueWriteBuffer(ooo, a_buffer, CL_FALSE, 0, bytes, a, 0, 0,
                                   &event);
      check(error == 0 && event != 0, "out-of-order queue returns events");
      if (event) {
        clWaitForEvents(1, &event);
        clReleaseEvent(event);
      }
      clReleaseCommandQueue(ooo);
    } else {
      check(ooo_error == CL_INVALID_VALUE ||
                ooo_error == CL_INVALID_QUEUE_PROPERTIES,
            "out-of-order queue rejected by the host");
    }
  }

  check(clGetExtensionFunctionAddress("clCreateFromGLBuffer") == 0,
        "unknown extension function address is null");

  /* Image roundtrip through clEnqueueWriteImage/ReadImage with a padded row
   * pitch (3 RGBA bytes = 12, pitch 16). */
  {
    struct { cl_uint order, type; } format = {0x10B5u /* CL_RGBA */,
                                              0x10DAu /* CL_UNSIGNED_INT8 */};
    struct {
      cl_uint image_type;
      size_t width, height, depth, array_size, row_pitch, slice_pitch;
      cl_uint mip_levels, samples;
      cl_mem buffer;
    } desc;
    memset(&desc, 0, sizeof(desc));
    desc.image_type = 0x10F1u; /* CL_MEM_OBJECT_IMAGE2D */
    desc.width = 3;
    desc.height = 2;
    cl_mem image = clCreateImage(context, CL_MEM_READ_WRITE, &format, &desc, 0,
                                 &error);
    if (!image || error) failed("image", error);
    unsigned char source[2 * 16];
    for (unsigned i = 0; i < sizeof(source); i++)
      source[i] = (unsigned char)(i * 7 + 3);
    size_t origin[3] = {0, 0, 0}, region[3] = {3, 2, 1};
    error = clEnqueueWriteImage(queue, image, CL_TRUE, origin, region, 16, 0,
                                source, 0, 0, 0);
    if (error) failed("write-image", error);
    unsigned char readback[2 * 16];
    memset(readback, 0, sizeof(readback));
    error = clEnqueueReadImage(queue, image, CL_TRUE, origin, region, 16, 0,
                               readback, 0, 0, 0);
    if (error) failed("read-image", error);
    for (unsigned y = 0; y < 2; y++)
      for (unsigned x = 0; x < 12; x++)
        if (readback[y * 16 + x] != source[y * 16 + x])
          failed("verify-image", -1);
    cl_event write_event = 0;
    error = clEnqueueWriteImage(queue, image, CL_TRUE, origin, region, 16, 0,
                                source, 0, 0, &write_event);
    check(error == 0 && write_event != 0,
          "image enqueue returns an event token");
    if (write_event) {
      cl_command_type command_type = 0;
      error = clGetEventInfo(write_event, CL_EVENT_COMMAND_TYPE,
                             sizeof(command_type), &command_type, 0);
      check(error == 0 && command_type == CL_COMMAND_WRITE_IMAGE,
            "image event command type");
      clWaitForEvents(1, &write_event);
      clReleaseEvent(write_event);
    }
    cl_event read_event = 0;
    error = clEnqueueReadImage(queue, image, CL_TRUE, origin, region, 16, 0,
                               readback, 0, 0, &read_event);
    check(error == 0 && read_event != 0,
          "image read returns an event token");
    if (read_event) {
      clWaitForEvents(1, &read_event);
      clReleaseEvent(read_event);
    }
    clReleaseMemObject(image);
  }

  clReleaseKernel(kernel);
  clReleaseProgram(program);
  clReleaseMemObject(c_buffer);
  clReleaseMemObject(b_buffer);
  clReleaseMemObject(a_buffer);
  clReleaseCommandQueue(queue);
  clReleaseContext(context);
  write_text("OpenCL vector-add PASS\n");
  finish(failures ? 1 : 0);
}
