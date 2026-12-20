#include <OpenCL/opencl.h>
#include <stdio.h>
#include <stdlib.h>

static void platform_string(cl_platform_id platform, cl_platform_info key,
                            const char *label) {
  size_t size = 0;
  if (clGetPlatformInfo(platform, key, 0, NULL, &size) != CL_SUCCESS ||
      !size)
    return;
  char *value = calloc(size + 1, 1);
  if (!value) return;
  if (clGetPlatformInfo(platform, key, size, value, NULL) == CL_SUCCESS)
    printf("  %s: %s\n", label, value);
  free(value);
}

static void device_string(cl_device_id device, cl_device_info key,
                          const char *label) {
  size_t size = 0;
  if (clGetDeviceInfo(device, key, 0, NULL, &size) != CL_SUCCESS || !size)
    return;
  char *value = calloc(size + 1, 1);
  if (!value) return;
  if (clGetDeviceInfo(device, key, size, value, NULL) == CL_SUCCESS)
    printf("    %s: %s\n", label, value);
  free(value);
}

int main(void) {
  cl_uint count = 0;
  cl_int error = clGetPlatformIDs(0, NULL, &count);
  printf("clGetPlatformIDs: status=%d platforms=%u\n", error, count);
  if (error != CL_SUCCESS || !count) return 0;

  cl_platform_id *platforms = calloc(count, sizeof(*platforms));
  if (!platforms) return 2;
  error = clGetPlatformIDs(count, platforms, NULL);
  if (error != CL_SUCCESS) {
    fprintf(stderr, "clGetPlatformIDs(list): status=%d\n", error);
    free(platforms);
    return 2;
  }

  for (cl_uint i = 0; i < count; i++) {
    printf("platform[%u]\n", i);
    platform_string(platforms[i], CL_PLATFORM_NAME, "name");
    platform_string(platforms[i], CL_PLATFORM_VENDOR, "vendor");
    platform_string(platforms[i], CL_PLATFORM_VERSION, "version");

    cl_uint device_count = 0;
    error = clGetDeviceIDs(platforms[i], CL_DEVICE_TYPE_ALL, 0, NULL,
                           &device_count);
    printf("  clGetDeviceIDs: status=%d devices=%u\n", error, device_count);
    if (error != CL_SUCCESS || !device_count) continue;

    cl_device_id *devices = calloc(device_count, sizeof(*devices));
    if (!devices) {
      free(platforms);
      return 2;
    }
    error = clGetDeviceIDs(platforms[i], CL_DEVICE_TYPE_ALL, device_count,
                           devices, NULL);
    if (error == CL_SUCCESS) {
      for (cl_uint j = 0; j < device_count; j++) {
        cl_device_type type = 0;
        cl_bool available = CL_FALSE;
        (void)clGetDeviceInfo(devices[j], CL_DEVICE_TYPE, sizeof(type),
                              &type, NULL);
        (void)clGetDeviceInfo(devices[j], CL_DEVICE_AVAILABLE,
                              sizeof(available), &available, NULL);
        printf("  device[%u]: type=0x%llx available=%u\n", j,
               (unsigned long long)type, (unsigned)available);
        device_string(devices[j], CL_DEVICE_NAME, "name");
        device_string(devices[j], CL_DEVICE_VERSION, "version");
      }
    }
    free(devices);
  }
  free(platforms);
  return 0;
}
