#include "opencl_guest.h"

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

  clReleaseKernel(kernel);
  clReleaseProgram(program);
  clReleaseMemObject(c_buffer);
  clReleaseMemObject(b_buffer);
  clReleaseMemObject(a_buffer);
  clReleaseCommandQueue(queue);
  clReleaseContext(context);
  write_text("OpenCL vector-add PASS\n");
  finish(0);
}
