#include "eom/opencl_handles.h"

#include <pthread.h>
#include <stddef.h>

#define EOM_OPENCL_HANDLE_CAPACITY 4096
#define EOM_OPENCL_HANDLE_TAG UINT64_C(0xe04c000000000000)
#define EOM_OPENCL_HANDLE_MASK UINT64_C(0xffff000000000000)

typedef struct {
  uintptr_t guest;
  uintptr_t native;
  eom_opencl_handle_type type;
  unsigned references;
} handle_entry;

static handle_entry entries[EOM_OPENCL_HANDLE_CAPACITY];
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t next_handle = 1;

static int valid_type(eom_opencl_handle_type type) {
  return type >= EOM_OPENCL_HANDLE_PLATFORM && type <= EOM_OPENCL_HANDLE_EVENT;
}

uintptr_t eom_opencl_handle_insert(eom_opencl_handle_type type, uintptr_t native_handle) {
  if (!valid_type(type) || !native_handle)
    return 0;
  pthread_mutex_lock(&handle_lock);
  size_t empty = EOM_OPENCL_HANDLE_CAPACITY;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if ((type == EOM_OPENCL_HANDLE_PLATFORM || type == EOM_OPENCL_HANDLE_DEVICE) &&
        entries[i].native == native_handle && entries[i].type == type) {
      uintptr_t guest = entries[i].guest;
      pthread_mutex_unlock(&handle_lock);
      return guest;
    }
    if (!entries[i].guest && empty == EOM_OPENCL_HANDLE_CAPACITY)
      empty = i;
  }
  if (empty == EOM_OPENCL_HANDLE_CAPACITY || next_handle >= (UINT64_C(1) << 40)) {
    pthread_mutex_unlock(&handle_lock);
    return 0;
  }
  uintptr_t guest = (uintptr_t)(EOM_OPENCL_HANDLE_TAG | (next_handle++ << 8) | (uint64_t)type);
  entries[empty] = (handle_entry){guest, native_handle, type, 1};
  pthread_mutex_unlock(&handle_lock);
  return guest;
}

uintptr_t eom_opencl_handle_lookup(eom_opencl_handle_type type, uintptr_t guest_handle) {
  if (!valid_type(type) || !guest_handle ||
      ((uint64_t)guest_handle & EOM_OPENCL_HANDLE_MASK) != EOM_OPENCL_HANDLE_TAG)
    return 0;
  pthread_mutex_lock(&handle_lock);
  uintptr_t native = 0;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].guest == guest_handle && entries[i].type == type) {
      native = entries[i].native;
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return native;
}

int eom_opencl_handle_remove(eom_opencl_handle_type type, uintptr_t guest_handle,
                             uintptr_t *native_handle) {
  if (!valid_type(type) || !guest_handle)
    return 0;
  pthread_mutex_lock(&handle_lock);
  int found = 0;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].guest == guest_handle && entries[i].type == type) {
      if (native_handle)
        *native_handle = entries[i].native;
      entries[i] = (handle_entry){0};
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return found;
}

uintptr_t eom_opencl_handle_retain(eom_opencl_handle_type type, uintptr_t guest_handle) {
  if (!valid_type(type) || !guest_handle)
    return 0;
  pthread_mutex_lock(&handle_lock);
  uintptr_t native = 0;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].guest == guest_handle && entries[i].type == type) {
      entries[i].references++;
      native = entries[i].native;
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return native;
}

int eom_opencl_handle_release(eom_opencl_handle_type type, uintptr_t guest_handle,
                              uintptr_t *native_handle) {
  if (!valid_type(type) || !guest_handle)
    return -1;
  pthread_mutex_lock(&handle_lock);
  int result = -1;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].guest == guest_handle && entries[i].type == type) {
      if (native_handle)
        *native_handle = entries[i].native;
      if (entries[i].references > 1) {
        entries[i].references--;
        result = 1;
      } else {
        entries[i] = (handle_entry){0};
        result = 0;
      }
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return result;
}

int eom_opencl_handle_refcount(eom_opencl_handle_type type, uintptr_t guest_handle) {
  if (!valid_type(type) || !guest_handle)
    return 0;
  pthread_mutex_lock(&handle_lock);
  int count = 0;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].guest == guest_handle && entries[i].type == type) {
      count = (int)entries[i].references;
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return count;
}

uintptr_t eom_opencl_handle_find(eom_opencl_handle_type type, uintptr_t native_handle) {
  if (!valid_type(type) || !native_handle)
    return 0;
  pthread_mutex_lock(&handle_lock);
  uintptr_t guest = 0;
  for (size_t i = 0; i < EOM_OPENCL_HANDLE_CAPACITY; ++i) {
    if (entries[i].native == native_handle && entries[i].type == type) {
      guest = entries[i].guest;
      break;
    }
  }
  pthread_mutex_unlock(&handle_lock);
  return guest;
}
