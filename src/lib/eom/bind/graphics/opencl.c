#define CL_SILENCE_DEPRECATION
#include "eom/opencl_bridge.h"
#include "eom/opencl_handles.h"
#include "eom/bind/graphics/opencl_memory.h"

#include <OpenCL/opencl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Older Apple OpenCL headers do not declare this channel order. */
#ifndef CL_ABGR
#define CL_ABGR 0x10C3
#endif

#define EOM_OPENCL_MAX_ITEMS 4096U
#define EOM_OPENCL_MAX_TEXT (16U * 1024U * 1024U)

static int valid_range(uint64_t address, size_t size, int write_access) {
  return eom_opencl_guest_range((uintptr_t)address, size, write_access);
}

static uintptr_t lookup_handle(eom_opencl_handle_type type, uint64_t guest) {
  return eom_opencl_handle_lookup(type, (uintptr_t)guest);
}

static cl_int write_error(uint64_t address, cl_int error) {
  if (address && valid_range(address, sizeof(error), 1))
    memcpy((void *)(uintptr_t)address, &error, sizeof(error));
  return error;
}

static char *copy_guest_string(uint64_t address, size_t limit, size_t *length) {
  size_t n = 0;
  if (!eom_opencl_guest_string((uintptr_t)address, limit, &n))
    return NULL;
  char *copy = malloc(n + 1);
  if (!copy)
    return NULL;
  memcpy(copy, (const void *)(uintptr_t)address, n);
  copy[n] = '\0';
  if (length)
    *length = n;
  return copy;
}

static cl_int insert_handle(eom_opencl_handle_type type, uintptr_t native, uintptr_t *guest) {
  *guest = eom_opencl_handle_insert(type, native);
  return *guest ? CL_SUCCESS : CL_OUT_OF_RESOURCES;
}

static cl_int map_platforms(cl_uint count, const cl_platform_id *native, cl_platform_id *guest) {
  for (cl_uint i = 0; i < count; ++i) {
    uintptr_t token = 0;
    cl_int error = insert_handle(EOM_OPENCL_HANDLE_PLATFORM, (uintptr_t)native[i], &token);
    if (error != CL_SUCCESS)
      return error;
    guest[i] = (cl_platform_id)token;
  }
  return CL_SUCCESS;
}

static cl_int map_devices(cl_uint count, const cl_device_id *native, cl_device_id *guest) {
  for (cl_uint i = 0; i < count; ++i) {
    uintptr_t token = 0;
    cl_int error = insert_handle(EOM_OPENCL_HANDLE_DEVICE, (uintptr_t)native[i], &token);
    if (error != CL_SUCCESS)
      return error;
    guest[i] = (cl_device_id)token;
  }
  return CL_SUCCESS;
}

static cl_int translate_devices(cl_uint count, uint64_t guest_address, cl_device_id **native) {
  *native = NULL;
  if (!count || count > EOM_OPENCL_MAX_ITEMS ||
      !valid_range(guest_address, (size_t)count * sizeof(uint64_t), 0))
    return CL_INVALID_VALUE;
  cl_device_id *items = calloc(count, sizeof(*items));
  if (!items)
    return CL_OUT_OF_HOST_MEMORY;
  const uint64_t *guest = (const uint64_t *)(uintptr_t)guest_address;
  for (cl_uint i = 0; i < count; ++i) {
    uintptr_t handle = lookup_handle(EOM_OPENCL_HANDLE_DEVICE, guest[i]);
    if (!handle) {
      free(items);
      return CL_INVALID_DEVICE;
    }
    items[i] = (cl_device_id)handle;
  }
  *native = items;
  return CL_SUCCESS;
}

#define EOM_CL_CONTEXT_PLATFORM 0x1084
#define EOM_CL_CONTEXT_INTEROP_USER_SYNC 0x1085

/* Copies a guest (name, value) property list, translating platform tokens to
 * native handles. Pointer-valued properties are rejected: the host driver
 * must not receive a guest address. */
static cl_int translate_context_properties(uint64_t guest_address,
                                            cl_context_properties *out,
                                            size_t capacity) {
  if (!guest_address)
    return CL_SUCCESS;
  for (size_t pairs = 0; 2 * pairs + 2 <= capacity; ++pairs) {
    uint64_t slot = guest_address + (uint64_t)pairs * 2 * sizeof(intptr_t);
    if (!valid_range(slot, 2 * sizeof(intptr_t), 0))
      return CL_INVALID_VALUE;
    intptr_t pair[2];
    memcpy(pair, (const void *)(uintptr_t)slot, sizeof(pair));
    if (!pair[0]) {
      out[2 * pairs] = 0;
      out[2 * pairs + 1] = 0;
      return CL_SUCCESS;
    }
    if (pair[0] == EOM_CL_CONTEXT_PLATFORM) {
      uintptr_t platform =
          lookup_handle(EOM_OPENCL_HANDLE_PLATFORM, (uint64_t)pair[1]);
      if (!platform)
        return CL_INVALID_PLATFORM;
      out[2 * pairs] = (cl_context_properties)pair[0];
      out[2 * pairs + 1] = (cl_context_properties)platform;
    } else if (pair[0] == EOM_CL_CONTEXT_INTEROP_USER_SYNC) {
      out[2 * pairs] = (cl_context_properties)pair[0];
      out[2 * pairs + 1] = (cl_context_properties)pair[1];
    } else {
      return CL_INVALID_PROPERTY;
    }
  }
  return CL_INVALID_VALUE;
}

static cl_int validate_optional_output(uint64_t address, size_t size) {
  return !address || valid_range(address, size, 1) ? CL_SUCCESS : CL_INVALID_VALUE;
}

static pthread_mutex_t eom_opencl_dispatch_lock = PTHREAD_MUTEX_INITIALIZER;

/* Translates a guest wait list into host events. The host retains the events
 * it needs while the command is queued, so the array is only valid for the
 * duration of the enqueue call. `list_error` is returned for an unreadable
 * list and `handle_error` for a token that is not a live event. */
static cl_int translate_events(cl_uint count, uint64_t guest_address, cl_event **native,
                               cl_int list_error, cl_int handle_error) {
  *native = NULL;
  if (!count)
    return CL_SUCCESS;
  if (!guest_address || count > EOM_OPENCL_MAX_ITEMS ||
      !valid_range(guest_address, (size_t)count * sizeof(uint64_t), 0))
    return list_error;
  cl_event *items = calloc(count, sizeof(*items));
  if (!items)
    return CL_OUT_OF_HOST_MEMORY;
  const uint64_t *guest = (const uint64_t *)(uintptr_t)guest_address;
  for (cl_uint i = 0; i < count; ++i) {
    uintptr_t handle = lookup_handle(EOM_OPENCL_HANDLE_EVENT, guest[i]);
    if (!handle) {
      free(items);
      return handle_error;
    }
    items[i] = (cl_event)handle;
  }
  *native = items;
  return CL_SUCCESS;
}

/* Drops the dispatch lock while a blocking command completes. The command
 * event (and the command itself) keep the queue and memory objects alive, so
 * another guest thread can still submit the commands this one waits for. */
static cl_int wait_for_command(cl_event command) {
  pthread_mutex_unlock(&eom_opencl_dispatch_lock);
  cl_int error = clWaitForEvents(1, &command);
  pthread_mutex_lock(&eom_opencl_dispatch_lock);
  return error;
}

/* Consumes the host reference of `event` into the guest handle table, or
 * releases it when the guest did not ask for an event. */
static cl_int publish_event(cl_event event, uint64_t guest_address) {
  if (!event)
    return CL_SUCCESS;
  if (!guest_address) {
    clReleaseEvent(event);
    return CL_SUCCESS;
  }
  uintptr_t token = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_EVENT, (uintptr_t)event);
  if (!token) {
    clReleaseEvent(event);
    return CL_OUT_OF_RESOURCES;
  }
  memcpy((void *)(uintptr_t)guest_address, &token, sizeof(token));
  return CL_SUCCESS;
}

static cl_int finish_enqueue(cl_int error, cl_event command, uint64_t guest_event) {
  if (error != CL_SUCCESS) {
    if (command)
      clReleaseEvent(command);
    return error;
  }
  return publish_event(command, guest_event);
}

/* clGetEventInfo parameters that return a host object pointer are translated
 * back to the guest token; host pointers never cross the bridge. */
static cl_int translate_event_object(cl_event event, cl_event_info param, size_t size,
                                     uint64_t value_address, uint64_t actual_address,
                                     eom_opencl_handle_type type) {
  if (!value_address)
    return clGetEventInfo(event, param, size, NULL, (size_t *)(uintptr_t)actual_address);
  if (size < sizeof(uintptr_t))
    return CL_INVALID_VALUE;
  uintptr_t native_object = 0;
  size_t actual = 0;
  cl_int error =
      clGetEventInfo(event, param, sizeof(native_object), &native_object, &actual);
  if (error != CL_SUCCESS)
    return error;
  uintptr_t guest_object = native_object ? eom_opencl_handle_find(type, native_object) : 0;
  memcpy((void *)(uintptr_t)value_address, &guest_object, sizeof(guest_object));
  if (actual_address) {
    actual = sizeof(guest_object);
    memcpy((void *)(uintptr_t)actual_address, &actual, sizeof(actual));
  }
  return CL_SUCCESS;
}

/* Bytes per image element, from the format the host driver reports for the
 * image. 0 when the format is unknown. */
static size_t image_element_size(cl_mem memory) {
  cl_image_format format;
  if (clGetImageInfo(memory, CL_IMAGE_FORMAT, sizeof(format), &format, NULL) != CL_SUCCESS)
    return 0;
  size_t channels;
  switch (format.image_channel_order) {
  case CL_R: case CL_A: case CL_INTENSITY: case CL_LUMINANCE: case CL_Rx: channels = 1; break;
  case CL_RG: case CL_RA: channels = 2; break;
  case CL_RGB: channels = 3; break;
  case CL_RGBA: case CL_ARGB: case CL_BGRA: case CL_RGBx: channels = 4; break;
  default: return 0;
  }
  size_t bytes;
  switch (format.image_channel_data_type) {
  case CL_UNORM_INT8: case CL_SNORM_INT8:
  case CL_SIGNED_INT8: case CL_UNSIGNED_INT8: bytes = 1; break;
  case CL_UNORM_INT16: case CL_SNORM_INT16: case CL_HALF_FLOAT:
  case CL_SIGNED_INT16: case CL_UNSIGNED_INT16: bytes = 2; break;
  case CL_SIGNED_INT32: case CL_UNSIGNED_INT32: case CL_FLOAT: bytes = 4; break;
  default: return 0;
  }
  return channels * bytes;
}

static int64_t eom_opencl_dispatch_unlocked(uint64_t request_address) {
  if (!valid_range(request_address, sizeof(eom_opencl_request), 0))
    return CL_INVALID_VALUE;
  eom_opencl_request request;
  memcpy(&request, (const void *)(uintptr_t)request_address, sizeof(request));
  const uint64_t *a = request.argument;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[OPENCL] op=%u request=%p\n", request.operation,
            (void *)(uintptr_t)request_address);

  switch (request.operation) {
  case EOM_CL_GET_PLATFORM_IDS: {
    cl_uint n = (cl_uint)a[0];
    if (a[0] > EOM_OPENCL_MAX_ITEMS ||
        validate_optional_output(a[2], sizeof(cl_uint)) != CL_SUCCESS ||
        (a[1] && (!n || !valid_range(a[1], (size_t)n * sizeof(uint64_t), 1))))
      return CL_INVALID_VALUE;
    cl_uint count = 0;
    cl_platform_id *native = n ? calloc(n, sizeof(*native)) : NULL;
    if (n && !native)
      return CL_OUT_OF_HOST_MEMORY;
    cl_int error = clGetPlatformIDs(n, native, &count);
    if (error == CL_SUCCESS && a[1])
      error = map_platforms(n < count ? n : count, native, (cl_platform_id *)(uintptr_t)a[1]);
    if (error == CL_SUCCESS && a[2])
      memcpy((void *)(uintptr_t)a[2], &count, sizeof(count));
    free(native);
    return error;
  }
  case EOM_CL_GET_PLATFORM_INFO: {
    uintptr_t platform = lookup_handle(EOM_OPENCL_HANDLE_PLATFORM, a[0]);
    if (!platform)
      return CL_INVALID_PLATFORM;
    if (validate_optional_output(a[3], (size_t)a[2]) != CL_SUCCESS ||
        validate_optional_output(a[4], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    return clGetPlatformInfo((cl_platform_id)platform, (cl_platform_info)a[1], (size_t)a[2],
                             (void *)(uintptr_t)a[3], (size_t *)(uintptr_t)a[4]);
  }
  case EOM_CL_GET_DEVICE_IDS: {
    uintptr_t platform = lookup_handle(EOM_OPENCL_HANDLE_PLATFORM, a[0]);
    if (!platform)
      return CL_INVALID_PLATFORM;
    cl_uint n = (cl_uint)a[2];
    if (a[2] > EOM_OPENCL_MAX_ITEMS ||
        validate_optional_output(a[4], sizeof(cl_uint)) != CL_SUCCESS ||
        (a[3] && (!n || !valid_range(a[3], (size_t)n * sizeof(uint64_t), 1))))
      return CL_INVALID_VALUE;
    cl_uint count = 0;
    cl_device_id *native = n ? calloc(n, sizeof(*native)) : NULL;
    if (n && !native)
      return CL_OUT_OF_HOST_MEMORY;
    cl_int error =
        clGetDeviceIDs((cl_platform_id)platform, (cl_device_type)a[1], n, native, &count);
    if (error == CL_SUCCESS && a[3])
      error = map_devices(n < count ? n : count, native, (cl_device_id *)(uintptr_t)a[3]);
    if (error == CL_SUCCESS && a[4])
      memcpy((void *)(uintptr_t)a[4], &count, sizeof(count));
    free(native);
    return error;
  }
  case EOM_CL_GET_DEVICE_INFO: {
    uintptr_t device = lookup_handle(EOM_OPENCL_HANDLE_DEVICE, a[0]);
    if (!device)
      return CL_INVALID_DEVICE;
    if (validate_optional_output(a[3], (size_t)a[2]) != CL_SUCCESS ||
        validate_optional_output(a[4], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    if (a[1] == CL_DEVICE_PLATFORM || a[1] == CL_DEVICE_PARENT_DEVICE) {
      if (!a[3])
        return clGetDeviceInfo((cl_device_id)device, (cl_device_info)a[1], (size_t)a[2], NULL,
                               (size_t *)(uintptr_t)a[4]);
      if (a[2] < sizeof(uintptr_t))
        return CL_INVALID_VALUE;
      uintptr_t native_object = 0;
      size_t actual = 0;
      cl_int error = clGetDeviceInfo((cl_device_id)device, (cl_device_info)a[1],
                                     sizeof(native_object), &native_object, &actual);
      if (error != CL_SUCCESS)
        return error;
      uintptr_t guest_object = 0;
      if (native_object) {
        eom_opencl_handle_type type =
            a[1] == CL_DEVICE_PLATFORM ? EOM_OPENCL_HANDLE_PLATFORM : EOM_OPENCL_HANDLE_DEVICE;
        error = insert_handle(type, native_object, &guest_object);
        if (error != CL_SUCCESS)
          return error;
      }
      memcpy((void *)(uintptr_t)a[3], &guest_object, sizeof(guest_object));
      if (a[4]) {
        actual = sizeof(guest_object);
        memcpy((void *)(uintptr_t)a[4], &actual, sizeof(actual));
      }
      return CL_SUCCESS;
    }
    return clGetDeviceInfo((cl_device_id)device, (cl_device_info)a[1], (size_t)a[2],
                           (void *)(uintptr_t)a[3], (size_t *)(uintptr_t)a[4]);
  }
  case EOM_CL_CREATE_CONTEXT: {
    if (a[1] > EOM_OPENCL_MAX_ITEMS || (a[4] && !a[3]))
      return write_error(a[5], CL_INVALID_VALUE);
    /* Guest callbacks cannot run on the host framework's thread; drop the
     * notification (the guest can still query errors synchronously). */
    if (a[3] && getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENCL] ignoring clCreateContext callback\n");
    cl_context_properties properties[130];
    cl_int error = translate_context_properties(
        a[0], properties, sizeof(properties) / sizeof(properties[0]));
    if (error != CL_SUCCESS)
      return write_error(a[5], error);
    cl_uint n = (cl_uint)a[1];
    cl_device_id *devices = NULL;
    if (n)
      error = translate_devices(n, a[2], &devices);
    else if (a[2])
      error = CL_INVALID_VALUE;
    if (error != CL_SUCCESS)
      return write_error(a[5], error);
    if (validate_optional_output(a[5], sizeof(cl_int)) != CL_SUCCESS) {
      free(devices);
      return CL_INVALID_VALUE;
    }
    cl_int host_error = CL_SUCCESS;
    cl_context native = clCreateContext(a[0] ? properties : NULL, n, devices, NULL,
                                        NULL, &host_error);
    free(devices);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_CONTEXT, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseContext(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[5])
      memcpy((void *)(uintptr_t)a[5], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_RELEASE_CONTEXT: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!native)
      return CL_INVALID_CONTEXT;
    cl_int error = clReleaseContext((cl_context)native);
    if (error == CL_SUCCESS)
      eom_opencl_handle_remove(EOM_OPENCL_HANDLE_CONTEXT, (uintptr_t)a[0], NULL);
    return error;
  }
  case EOM_CL_CREATE_CONTEXT_FROM_TYPE: {
    if (a[3] && !a[2])
      return write_error(a[4], CL_INVALID_VALUE);
    if (a[2] && getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENCL] ignoring clCreateContextFromType callback\n");
    cl_context_properties properties[130];
    cl_int error = translate_context_properties(
        a[0], properties, sizeof(properties) / sizeof(properties[0]));
    if (error != CL_SUCCESS)
      return write_error(a[4], error);
    if (validate_optional_output(a[4], sizeof(cl_int)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    cl_int host_error = CL_SUCCESS;
    cl_context native = clCreateContextFromType(a[0] ? properties : NULL,
                                                (cl_device_type)a[1], NULL, NULL,
                                                &host_error);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_CONTEXT, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseContext(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[4])
      memcpy((void *)(uintptr_t)a[4], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_GET_CONTEXT_INFO: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!context)
      return CL_INVALID_CONTEXT;
    if (validate_optional_output(a[3], (size_t)a[2]) != CL_SUCCESS ||
        validate_optional_output(a[4], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    if ((cl_context_info)a[1] != CL_CONTEXT_DEVICES || !a[3])
      return clGetContextInfo((cl_context)context, (cl_context_info)a[1],
                              (size_t)a[2], (void *)(uintptr_t)a[3],
                              (size_t *)(uintptr_t)a[4]);
    size_t needed = 0;
    cl_int error = clGetContextInfo((cl_context)context, CL_CONTEXT_DEVICES, 0,
                                    NULL, &needed);
    if (error != CL_SUCCESS)
      return error;
    if ((size_t)a[2] < needed)
      return CL_INVALID_VALUE;
    cl_uint count = (cl_uint)(needed / sizeof(cl_device_id));
    cl_device_id *native = count ? calloc(count, sizeof(*native)) : NULL;
    if (count && !native)
      return CL_OUT_OF_HOST_MEMORY;
    size_t actual = 0;
    error = clGetContextInfo((cl_context)context, CL_CONTEXT_DEVICES, needed,
                             native, &actual);
    if (error == CL_SUCCESS) {
      error = map_devices((cl_uint)(actual / sizeof(*native)), native,
                          (cl_device_id *)(uintptr_t)a[3]);
      if (error == CL_SUCCESS && a[4])
        memcpy((void *)(uintptr_t)a[4], &actual, sizeof(actual));
    }
    free(native);
    return error;
  }
  case EOM_CL_CREATE_COMMAND_QUEUE: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    uintptr_t device = lookup_handle(EOM_OPENCL_HANDLE_DEVICE, a[1]);
    if (!context)
      return write_error(a[3], CL_INVALID_CONTEXT);
    if (!device)
      return write_error(a[3], CL_INVALID_DEVICE);
    if (validate_optional_output(a[3], sizeof(cl_int)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    cl_int host_error = CL_SUCCESS;
    cl_command_queue native = clCreateCommandQueue((cl_context)context, (cl_device_id)device,
                                                   (cl_bitfield)a[2], &host_error);
    uintptr_t guest = 0;
    if (native && insert_handle(EOM_OPENCL_HANDLE_QUEUE, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseCommandQueue(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[3])
      memcpy((void *)(uintptr_t)a[3], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_RELEASE_COMMAND_QUEUE: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_QUEUE, a[0]);
    if (!native)
      return CL_INVALID_COMMAND_QUEUE;
    cl_int error = clReleaseCommandQueue((cl_command_queue)native);
    if (error == CL_SUCCESS)
      eom_opencl_handle_remove(EOM_OPENCL_HANDLE_QUEUE, (uintptr_t)a[0], NULL);
    return error;
  }
  case EOM_CL_CREATE_BUFFER: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!context)
      return write_error(a[4], CL_INVALID_CONTEXT);
    if (a[2] > SIZE_MAX || validate_optional_output(a[4], sizeof(cl_int)) != CL_SUCCESS ||
        (a[3] && !valid_range(a[3], (size_t)a[2], 0)) || ((a[1] & CL_MEM_USE_HOST_PTR) != 0))
      return write_error(a[4], CL_INVALID_HOST_PTR);
    cl_int host_error = CL_SUCCESS;
    cl_mem native = clCreateBuffer((cl_context)context, (cl_mem_flags)a[1], (size_t)a[2],
                                   (void *)(uintptr_t)a[3], &host_error);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_MEMORY, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseMemObject(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[4])
      memcpy((void *)(uintptr_t)a[4], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_CREATE_SUB_BUFFER: {
    uintptr_t parent = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, a[0]);
    if (!parent)
      return write_error(a[4], CL_INVALID_MEM_OBJECT);
    if ((cl_uint)a[2] != CL_BUFFER_CREATE_TYPE_REGION ||
        !valid_range(a[3], sizeof(cl_buffer_region), 0) ||
        validate_optional_output(a[4], sizeof(cl_int)) != CL_SUCCESS)
      return write_error(a[4], CL_INVALID_VALUE);
    cl_buffer_region region;
    memcpy(&region, (const void *)(uintptr_t)a[3], sizeof(region));
    if (region.size == 0 || region.origin + region.size < region.origin)
      return write_error(a[4], CL_INVALID_VALUE);
    cl_int host_error = CL_SUCCESS;
    cl_mem native = clCreateSubBuffer((cl_mem)parent, (cl_mem_flags)a[1],
                                      CL_BUFFER_CREATE_TYPE_REGION, &region, &host_error);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_MEMORY, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseMemObject(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[4])
      memcpy((void *)(uintptr_t)a[4], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_CREATE_IMAGE: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!context)
      return write_error(a[5], CL_INVALID_CONTEXT);
    if (!valid_range(a[2], sizeof(cl_image_format), 0) ||
        !valid_range(a[3], sizeof(cl_image_desc), 0) ||
        validate_optional_output(a[5], sizeof(cl_int)) != CL_SUCCESS ||
        (a[4] && !valid_range(a[4], 1, 0)))
      return write_error(a[5], CL_INVALID_VALUE);
    cl_image_format format;
    cl_image_desc desc;
    memcpy(&format, (const void *)(uintptr_t)a[2], sizeof(format));
    memcpy(&desc, (const void *)(uintptr_t)a[3], sizeof(desc));
    /* The descriptor may embed a cl_mem (image from buffer): translate the
     * guest handle to the host object, never pass the guest token down. */
    if (desc.buffer) {
      uintptr_t embedded = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, (uintptr_t)desc.buffer);
      if (!embedded)
        return write_error(a[5], CL_INVALID_MEM_OBJECT);
      desc.buffer = (cl_mem)embedded;
    }
    cl_int host_error = CL_SUCCESS;
    cl_mem native = clCreateImage((cl_context)context, (cl_mem_flags)a[1], &format, &desc,
                                  (void *)(uintptr_t)a[4], &host_error);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_MEMORY, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseMemObject(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[5])
      memcpy((void *)(uintptr_t)a[5], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_ENQUEUE_READ_IMAGE:
  case EOM_CL_ENQUEUE_WRITE_IMAGE: {
    uintptr_t queue = lookup_handle(EOM_OPENCL_HANDLE_QUEUE, a[0]);
    uintptr_t memory = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, a[1]);
    if (!queue)
      return CL_INVALID_COMMAND_QUEUE;
    if (!memory)
      return CL_INVALID_MEM_OBJECT;
    if (!a[2] || !a[3] || !a[6] || a[7] > CL_TRUE ||
        validate_optional_output(a[10], sizeof(uint64_t)) != CL_SUCCESS ||
        !valid_range(a[2], 3 * sizeof(size_t), 0) ||
        !valid_range(a[3], 3 * sizeof(size_t), 0))
      return CL_INVALID_VALUE;
    size_t origin[3], region[3];
    memcpy(origin, (const void *)(uintptr_t)a[2], sizeof(origin));
    memcpy(region, (const void *)(uintptr_t)a[3], sizeof(region));
    size_t element = image_element_size((cl_mem)memory);
    if (!element || !region[0] || !region[1] || !region[2] ||
        region[0] > SIZE_MAX / element)
      return CL_INVALID_VALUE;
    size_t row_bytes = region[0] * element;
    size_t row = a[4] ? (size_t)a[4] : row_bytes;
    if (row < row_bytes || region[1] > SIZE_MAX / row)
      return CL_INVALID_VALUE;
    size_t slice = a[5] ? (size_t)a[5] : row * region[1];
    if (slice < row * region[1] ||
        (region[2] > 1 && slice > (SIZE_MAX - row * (region[1] - 1)) / (region[2] - 1)))
      return CL_INVALID_VALUE;
    size_t bytes = slice * (region[2] - 1) + row * (region[1] - 1) + row_bytes;
    if (!valid_range(a[6], bytes, request.operation == EOM_CL_ENQUEUE_READ_IMAGE))
      return CL_INVALID_VALUE;
    cl_event *waits = NULL;
    cl_int error = translate_events((cl_uint)a[8], a[9], &waits, CL_INVALID_EVENT_WAIT_LIST,
                                    CL_INVALID_EVENT_WAIT_LIST);
    if (error != CL_SUCCESS)
      return error;
    cl_event command = NULL;
    cl_bool blocking = (cl_bool)a[7];
    int reading = request.operation == EOM_CL_ENQUEUE_READ_IMAGE;
    if (blocking && a[8]) {
      if (reading)
        error = clEnqueueReadImage((cl_command_queue)queue, (cl_mem)memory, CL_FALSE,
                                   origin, region, (size_t)a[4], (size_t)a[5],
                                   (void *)(uintptr_t)a[6], (cl_uint)a[8], waits,
                                   &command);
      else
        error = clEnqueueWriteImage((cl_command_queue)queue, (cl_mem)memory, CL_FALSE,
                                    origin, region, (size_t)a[4], (size_t)a[5],
                                    (const void *)(uintptr_t)a[6], (cl_uint)a[8], waits,
                                    &command);
      if (error == CL_SUCCESS)
        error = wait_for_command(command);
    } else if (reading) {
      error = clEnqueueReadImage((cl_command_queue)queue, (cl_mem)memory, blocking, origin,
                                 region, (size_t)a[4], (size_t)a[5],
                                 (void *)(uintptr_t)a[6], (cl_uint)a[8], waits,
                                 a[10] ? &command : NULL);
    } else {
      error = clEnqueueWriteImage((cl_command_queue)queue, (cl_mem)memory, blocking, origin,
                                  region, (size_t)a[4], (size_t)a[5],
                                  (const void *)(uintptr_t)a[6], (cl_uint)a[8], waits,
                                  a[10] ? &command : NULL);
    }
    free(waits);
    return finish_enqueue(error, command, a[10]);
  }
  case EOM_CL_RELEASE_MEM_OBJECT: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, a[0]);
    if (!native)
      return CL_INVALID_MEM_OBJECT;
    cl_int error = clReleaseMemObject((cl_mem)native);
    if (error == CL_SUCCESS)
      eom_opencl_handle_remove(EOM_OPENCL_HANDLE_MEMORY, (uintptr_t)a[0], NULL);
    return error;
  }
  case EOM_CL_ENQUEUE_WRITE_BUFFER:
  case EOM_CL_ENQUEUE_READ_BUFFER: {
    uintptr_t queue = lookup_handle(EOM_OPENCL_HANDLE_QUEUE, a[0]);
    uintptr_t memory = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, a[1]);
    if (!queue)
      return CL_INVALID_COMMAND_QUEUE;
    if (!memory)
      return CL_INVALID_MEM_OBJECT;
    if (a[2] > CL_TRUE || a[4] > SIZE_MAX ||
        !valid_range(a[5], (size_t)a[4], request.operation == EOM_CL_ENQUEUE_READ_BUFFER) ||
        validate_optional_output(a[8], sizeof(uint64_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    cl_event *waits = NULL;
    cl_int error = translate_events((cl_uint)a[6], a[7], &waits, CL_INVALID_EVENT_WAIT_LIST,
                                    CL_INVALID_EVENT_WAIT_LIST);
    if (error != CL_SUCCESS)
      return error;
    cl_event command = NULL;
    cl_bool blocking = (cl_bool)a[2];
    if (blocking && a[6]) {
      /* Enqueue without blocking, then wait with the dispatch lock dropped:
       * a blocking read whose wait list depends on another guest thread must
       * not deadlock that thread against the dispatch lock. */
      if (request.operation == EOM_CL_ENQUEUE_WRITE_BUFFER)
        error = clEnqueueWriteBuffer((cl_command_queue)queue, (cl_mem)memory, CL_FALSE,
                                     (size_t)a[3], (size_t)a[4],
                                     (const void *)(uintptr_t)a[5], (cl_uint)a[6], waits,
                                     &command);
      else
        error = clEnqueueReadBuffer((cl_command_queue)queue, (cl_mem)memory, CL_FALSE,
                                    (size_t)a[3], (size_t)a[4], (void *)(uintptr_t)a[5],
                                    (cl_uint)a[6], waits, &command);
      if (error == CL_SUCCESS)
        error = wait_for_command(command);
    } else if (request.operation == EOM_CL_ENQUEUE_WRITE_BUFFER) {
      error = clEnqueueWriteBuffer((cl_command_queue)queue, (cl_mem)memory, blocking,
                                   (size_t)a[3], (size_t)a[4],
                                   (const void *)(uintptr_t)a[5], (cl_uint)a[6], waits,
                                   a[8] ? &command : NULL);
    } else {
      error = clEnqueueReadBuffer((cl_command_queue)queue, (cl_mem)memory, blocking,
                                  (size_t)a[3], (size_t)a[4], (void *)(uintptr_t)a[5],
                                  (cl_uint)a[6], waits, a[8] ? &command : NULL);
    }
    free(waits);
    return finish_enqueue(error, command, a[8]);
  }
  case EOM_CL_CREATE_PROGRAM_WITH_SOURCE: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!context)
      return write_error(a[4], CL_INVALID_CONTEXT);
    if (a[1] > 256)
      return write_error(a[4], CL_INVALID_VALUE);
    cl_uint n = (cl_uint)a[1];
    if (!n || n > 256 || !valid_range(a[2], (size_t)n * sizeof(uint64_t), 0) ||
        (a[3] && !valid_range(a[3], (size_t)n * sizeof(size_t), 0)) ||
        validate_optional_output(a[4], sizeof(cl_int)) != CL_SUCCESS)
      return write_error(a[4], CL_INVALID_VALUE);
    const uint64_t *guest_strings = (const uint64_t *)(uintptr_t)a[2];
    const size_t *lengths = (const size_t *)(uintptr_t)a[3];
    char **copies = calloc(n, sizeof(*copies));
    const char **sources = calloc(n, sizeof(*sources));
    size_t *source_lengths = calloc(n, sizeof(*source_lengths));
    if (!copies || !sources || !source_lengths) {
      free(copies);
      free(sources);
      free(source_lengths);
      return write_error(a[4], CL_OUT_OF_HOST_MEMORY);
    }
    cl_int error = CL_SUCCESS;
    for (cl_uint i = 0; i < n; ++i) {
      size_t length = 0;
      if (lengths && lengths[i]) {
        length = lengths[i];
        if (length > EOM_OPENCL_MAX_TEXT || !valid_range(guest_strings[i], length, 0)) {
          error = CL_INVALID_VALUE;
          break;
        }
      } else if (!eom_opencl_guest_string((uintptr_t)guest_strings[i], EOM_OPENCL_MAX_TEXT,
                                          &length)) {
        error = CL_INVALID_VALUE;
        break;
      }
      copies[i] = malloc(length + 1);
      if (!copies[i]) {
        error = CL_OUT_OF_HOST_MEMORY;
        break;
      }
      memcpy(copies[i], (const void *)(uintptr_t)guest_strings[i], length);
      copies[i][length] = '\0';
      sources[i] = copies[i];
      source_lengths[i] = length;
    }
    cl_int host_error = error;
    cl_program native = NULL;
    if (error == CL_SUCCESS)
      native =
          clCreateProgramWithSource((cl_context)context, n, sources, source_lengths, &host_error);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_PROGRAM, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseProgram(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    for (cl_uint i = 0; i < n; ++i)
      free(copies[i]);
    free(copies);
    free(sources);
    free(source_lengths);
    if (a[4])
      memcpy((void *)(uintptr_t)a[4], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_BUILD_PROGRAM: {
    uintptr_t program = lookup_handle(EOM_OPENCL_HANDLE_PROGRAM, a[0]);
    if (!program)
      return CL_INVALID_PROGRAM;
    /* Build callbacks are host-thread notifications we cannot deliver into
     * the guest; the build log stays available via clGetProgramBuildInfo. */
    if ((a[4] || a[5]) && getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OPENCL] ignoring clBuildProgram callback\n");
    if (a[1] > EOM_OPENCL_MAX_ITEMS)
      return CL_INVALID_VALUE;
    cl_uint n = (cl_uint)a[1];
    cl_device_id *devices = NULL;
    cl_int error = CL_SUCCESS;
    if (n)
      error = translate_devices(n, a[2], &devices);
    char *options = NULL;
    if (error == CL_SUCCESS && a[3]) {
      options = copy_guest_string(a[3], 4096, NULL);
      if (!options)
        error = CL_INVALID_BUILD_OPTIONS;
    }
    if (error == CL_SUCCESS)
      error = clBuildProgram((cl_program)program, n, devices, options, NULL, NULL);
    free(options);
    free(devices);
    return error;
  }
  case EOM_CL_GET_PROGRAM_BUILD_INFO: {
    uintptr_t program = lookup_handle(EOM_OPENCL_HANDLE_PROGRAM, a[0]);
    uintptr_t device = lookup_handle(EOM_OPENCL_HANDLE_DEVICE, a[1]);
    if (!program)
      return CL_INVALID_PROGRAM;
    if (!device)
      return CL_INVALID_DEVICE;
    if (validate_optional_output(a[4], (size_t)a[3]) != CL_SUCCESS ||
        validate_optional_output(a[5], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    return clGetProgramBuildInfo((cl_program)program, (cl_device_id)device,
                                 (cl_program_build_info)a[2], (size_t)a[3], (void *)(uintptr_t)a[4],
                                 (size_t *)(uintptr_t)a[5]);
  }
  case EOM_CL_RELEASE_PROGRAM: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_PROGRAM, a[0]);
    if (!native)
      return CL_INVALID_PROGRAM;
    cl_int error = clReleaseProgram((cl_program)native);
    if (error == CL_SUCCESS)
      eom_opencl_handle_remove(EOM_OPENCL_HANDLE_PROGRAM, (uintptr_t)a[0], NULL);
    return error;
  }
  case EOM_CL_CREATE_KERNEL: {
    uintptr_t program = lookup_handle(EOM_OPENCL_HANDLE_PROGRAM, a[0]);
    if (!program)
      return write_error(a[2], CL_INVALID_PROGRAM);
    if (validate_optional_output(a[2], sizeof(cl_int)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    char *name = copy_guest_string(a[1], 4096, NULL);
    if (!name)
      return write_error(a[2], CL_INVALID_KERNEL_NAME);
    cl_int host_error = CL_SUCCESS;
    cl_kernel native = clCreateKernel((cl_program)program, name, &host_error);
    free(name);
    uintptr_t guest = 0;
    if (native &&
        insert_handle(EOM_OPENCL_HANDLE_KERNEL, (uintptr_t)native, &guest) != CL_SUCCESS) {
      clReleaseKernel(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[2])
      memcpy((void *)(uintptr_t)a[2], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_RELEASE_KERNEL: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_KERNEL, a[0]);
    if (!native)
      return CL_INVALID_KERNEL;
    cl_int error = clReleaseKernel((cl_kernel)native);
    if (error == CL_SUCCESS)
      eom_opencl_handle_remove(EOM_OPENCL_HANDLE_KERNEL, (uintptr_t)a[0], NULL);
    return error;
  }
  case EOM_CL_SET_KERNEL_ARG: {
    uintptr_t kernel = lookup_handle(EOM_OPENCL_HANDLE_KERNEL, a[0]);
    if (!kernel)
      return CL_INVALID_KERNEL;
    if (!a[2] || a[2] > EOM_OPENCL_MAX_TEXT || !valid_range(a[3], (size_t)a[2], 0))
      return CL_INVALID_ARG_VALUE;
    void *copy = malloc((size_t)a[2]);
    if (!copy)
      return CL_OUT_OF_HOST_MEMORY;
    memcpy(copy, (const void *)(uintptr_t)a[3], (size_t)a[2]);
    if (a[2] == sizeof(uint64_t)) {
      uint64_t candidate = 0;
      memcpy(&candidate, copy, sizeof(candidate));
      uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_MEMORY, candidate);
      if (native) {
        memset(copy, 0, sizeof(uint64_t));
        memcpy(copy, &native, sizeof(native));
      } else if ((candidate & UINT64_C(0xffff000000000000)) == UINT64_C(0xe04c000000000000)) {
        free(copy);
        return CL_INVALID_MEM_OBJECT;
      }
    }
    cl_int error = clSetKernelArg((cl_kernel)kernel, (cl_uint)a[1], (size_t)a[2], copy);
    free(copy);
    return error;
  }
  case EOM_CL_GET_KERNEL_WORK_GROUP_INFO: {
    uintptr_t kernel = lookup_handle(EOM_OPENCL_HANDLE_KERNEL, a[0]);
    uintptr_t device = lookup_handle(EOM_OPENCL_HANDLE_DEVICE, a[1]);
    if (!kernel)
      return CL_INVALID_KERNEL;
    if (!device)
      return CL_INVALID_DEVICE;
    if (validate_optional_output(a[4], (size_t)a[3]) != CL_SUCCESS ||
        validate_optional_output(a[5], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    return clGetKernelWorkGroupInfo((cl_kernel)kernel, (cl_device_id)device,
                                    (cl_kernel_work_group_info)a[2], (size_t)a[3],
                                    (void *)(uintptr_t)a[4],
                                    (size_t *)(uintptr_t)a[5]);
  }
  case EOM_CL_ENQUEUE_NDRANGE_KERNEL: {
    uintptr_t queue = lookup_handle(EOM_OPENCL_HANDLE_QUEUE, a[0]);
    uintptr_t kernel = lookup_handle(EOM_OPENCL_HANDLE_KERNEL, a[1]);
    if (!queue)
      return CL_INVALID_COMMAND_QUEUE;
    if (!kernel)
      return CL_INVALID_KERNEL;
    if (a[2] > 3)
      return CL_INVALID_WORK_DIMENSION;
    cl_uint dimensions = (cl_uint)a[2];
    if (!dimensions || dimensions > 3 ||
        validate_optional_output(a[8], sizeof(uint64_t)) != CL_SUCCESS ||
        !valid_range(a[4], dimensions * sizeof(size_t), 0) ||
        (a[3] && !valid_range(a[3], dimensions * sizeof(size_t), 0)) ||
        (a[5] && !valid_range(a[5], dimensions * sizeof(size_t), 0)))
      return CL_INVALID_VALUE;
    size_t offset[3] = {0}, global[3] = {0}, local[3] = {0};
    memcpy(global, (const void *)(uintptr_t)a[4], dimensions * sizeof(size_t));
    if (a[3])
      memcpy(offset, (const void *)(uintptr_t)a[3], dimensions * sizeof(size_t));
    if (a[5])
      memcpy(local, (const void *)(uintptr_t)a[5], dimensions * sizeof(size_t));
    cl_event *waits = NULL;
    cl_int error = translate_events((cl_uint)a[6], a[7], &waits, CL_INVALID_EVENT_WAIT_LIST,
                                    CL_INVALID_EVENT_WAIT_LIST);
    if (error != CL_SUCCESS)
      return error;
    cl_event command = NULL;
    error = clEnqueueNDRangeKernel((cl_command_queue)queue, (cl_kernel)kernel, dimensions,
                                   a[3] ? offset : NULL, global, a[5] ? local : NULL,
                                   (cl_uint)a[6], waits, a[8] ? &command : NULL);
    free(waits);
    return finish_enqueue(error, command, a[8]);
  }
  case EOM_CL_FINISH: {
    uintptr_t queue = lookup_handle(EOM_OPENCL_HANDLE_QUEUE, a[0]);
    if (!queue)
      return CL_INVALID_COMMAND_QUEUE;
    /* Keep the queue alive while the lock is dropped: clFinish may wait for
     * commands another guest thread still has to submit. */
    clRetainCommandQueue((cl_command_queue)queue);
    pthread_mutex_unlock(&eom_opencl_dispatch_lock);
    cl_int error = clFinish((cl_command_queue)queue);
    pthread_mutex_lock(&eom_opencl_dispatch_lock);
    clReleaseCommandQueue((cl_command_queue)queue);
    return error;
  }
  case EOM_CL_GET_EXTENSION_FUNCTION_ADDRESS: {
    size_t length = 0;
    if (!eom_opencl_guest_string((uintptr_t)a[0], 4096, &length))
      return CL_INVALID_VALUE;
    /* Host function pointers are not valid guest addresses. Extensions that
     * the guest needs are exported by the shim itself. */
    return 0;
  }
  case EOM_CL_RETAIN_EVENT: {
    uintptr_t native = eom_opencl_handle_retain(EOM_OPENCL_HANDLE_EVENT, a[0]);
    if (!native)
      return CL_INVALID_EVENT;
    cl_int error = clRetainEvent((cl_event)native);
    if (error != CL_SUCCESS) {
      uintptr_t ignored = 0;
      eom_opencl_handle_release(EOM_OPENCL_HANDLE_EVENT, a[0], &ignored);
    }
    return error;
  }
  case EOM_CL_RELEASE_EVENT: {
    uintptr_t native = 0;
    if (eom_opencl_handle_release(EOM_OPENCL_HANDLE_EVENT, a[0], &native) < 0)
      return CL_INVALID_EVENT;
    return clReleaseEvent((cl_event)native);
  }
  case EOM_CL_WAIT_FOR_EVENTS: {
    cl_uint count = (cl_uint)a[0];
    if (!count || !a[1])
      return CL_INVALID_VALUE;
    cl_event *events = NULL;
    cl_int error = translate_events(count, a[1], &events, CL_INVALID_VALUE, CL_INVALID_EVENT);
    if (error != CL_SUCCESS)
      return error;
    /* Retain while the lock is dropped so a concurrent release cannot
     * destroy the host events under clWaitForEvents. */
    for (cl_uint i = 0; i < count; ++i)
      clRetainEvent(events[i]);
    pthread_mutex_unlock(&eom_opencl_dispatch_lock);
    error = clWaitForEvents(count, events);
    pthread_mutex_lock(&eom_opencl_dispatch_lock);
    for (cl_uint i = 0; i < count; ++i)
      clReleaseEvent(events[i]);
    free(events);
    return error;
  }
  case EOM_CL_GET_EVENT_INFO: {
    uintptr_t event = lookup_handle(EOM_OPENCL_HANDLE_EVENT, a[0]);
    if (!event)
      return CL_INVALID_EVENT;
    if (validate_optional_output(a[3], (size_t)a[2]) != CL_SUCCESS ||
        validate_optional_output(a[4], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    cl_event_info param = (cl_event_info)a[1];
    if (param == CL_EVENT_COMMAND_QUEUE || param == CL_EVENT_CONTEXT)
      return translate_event_object(
          (cl_event)event, param, (size_t)a[2], a[3], a[4],
          param == CL_EVENT_COMMAND_QUEUE ? EOM_OPENCL_HANDLE_QUEUE
                                         : EOM_OPENCL_HANDLE_CONTEXT);
    if (param == CL_EVENT_REFERENCE_COUNT) {
      if (!a[3])
        return clGetEventInfo((cl_event)event, param, (size_t)a[2], NULL,
                              (size_t *)(uintptr_t)a[4]);
      if (a[2] < sizeof(cl_uint))
        return CL_INVALID_VALUE;
      /* The guest-visible count is the handle table count: the host event
       * additionally holds references from queued commands. */
      cl_uint references =
          (cl_uint)eom_opencl_handle_refcount(EOM_OPENCL_HANDLE_EVENT, a[0]);
      memcpy((void *)(uintptr_t)a[3], &references, sizeof(references));
      if (a[4]) {
        size_t actual = sizeof(references);
        memcpy((void *)(uintptr_t)a[4], &actual, sizeof(actual));
      }
      return CL_SUCCESS;
    }
    return clGetEventInfo((cl_event)event, param, (size_t)a[2],
                          (void *)(uintptr_t)a[3], (size_t *)(uintptr_t)a[4]);
  }
  case EOM_CL_GET_EVENT_PROFILING_INFO: {
    uintptr_t event = lookup_handle(EOM_OPENCL_HANDLE_EVENT, a[0]);
    if (!event)
      return CL_INVALID_EVENT;
    if (validate_optional_output(a[3], (size_t)a[2]) != CL_SUCCESS ||
        validate_optional_output(a[4], sizeof(size_t)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    return clGetEventProfilingInfo((cl_event)event, (cl_profiling_info)a[1],
                                   (size_t)a[2], (void *)(uintptr_t)a[3],
                                   (size_t *)(uintptr_t)a[4]);
  }
  case EOM_CL_CREATE_USER_EVENT: {
    uintptr_t context = lookup_handle(EOM_OPENCL_HANDLE_CONTEXT, a[0]);
    if (!context)
      return write_error(a[1], CL_INVALID_CONTEXT);
    if (validate_optional_output(a[1], sizeof(cl_int)) != CL_SUCCESS)
      return CL_INVALID_VALUE;
    cl_int host_error = CL_SUCCESS;
    cl_event native = clCreateUserEvent((cl_context)context, &host_error);
    uintptr_t guest = 0;
    if (native)
      guest = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_EVENT, (uintptr_t)native);
    if (native && !guest) {
      clReleaseEvent(native);
      host_error = CL_OUT_OF_HOST_MEMORY;
    }
    if (a[1])
      memcpy((void *)(uintptr_t)a[1], &host_error, sizeof(host_error));
    return native && host_error == CL_SUCCESS ? (int64_t)guest : 0;
  }
  case EOM_CL_SET_USER_EVENT_STATUS: {
    uintptr_t native = lookup_handle(EOM_OPENCL_HANDLE_EVENT, a[0]);
    if (!native)
      return CL_INVALID_EVENT;
    return clSetUserEventStatus((cl_event)native, (cl_int)a[1]);
  }
  default:
    return CL_INVALID_OPERATION;
  }
}

/* Handle lookup and native OpenCL use form one lifetime-critical operation.
 * Callbacks are not supported, so bridge entry can be serialized without
 * re-entrant dispatch. clWaitForEvents and blocking enqueues with wait lists
 * drop the lock while they wait (wait_for_command). */
int64_t eom_opencl_dispatch(uint64_t request_address) {
  pthread_mutex_lock(&eom_opencl_dispatch_lock);
  int64_t result = eom_opencl_dispatch_unlocked(request_address);
  pthread_mutex_unlock(&eom_opencl_dispatch_lock);
  return result;
}

int64_t eom_opencl_syscall(uint64_t request_address, uint64_t a1, uint64_t a2, uint64_t a3,
                           uint64_t a4, uint64_t a5) {
  (void)a1;
  (void)a2;
  (void)a3;
  (void)a4;
  (void)a5;
  return eom_opencl_dispatch(request_address);
}
