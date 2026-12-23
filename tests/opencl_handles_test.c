#include "eom/opencl_handles.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#define THREAD_COUNT 4
#define ITERATIONS 2000

typedef struct {
  uintptr_t id;
  atomic_int *failed;
} worker_args;

static void *handle_worker(void *opaque) {
  worker_args *args = opaque;
  for (uintptr_t i = 1; i <= ITERATIONS; ++i) {
    uintptr_t native = (args->id << 32) | i;
    uintptr_t guest = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_KERNEL, native);
    if (!guest || eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_KERNEL, guest) != native) {
      atomic_store(args->failed, 1);
      return NULL;
    }
    uintptr_t removed = 0;
    if (!eom_opencl_handle_remove(EOM_OPENCL_HANDLE_KERNEL, guest, &removed) || removed != native ||
        eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_KERNEL, guest) != 0) {
      atomic_store(args->failed, 1);
      return NULL;
    }
  }
  return NULL;
}

int main(void) {
  uintptr_t native_context = UINT64_C(0x12345678);
  uintptr_t context = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_CONTEXT, native_context);
  assert(context);
  assert(context != native_context);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_CONTEXT, context) == native_context);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_QUEUE, context) == 0);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_CONTEXT, native_context) == 0);
  uintptr_t second_context = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_CONTEXT, native_context);
  assert(second_context && second_context != context);

  uintptr_t native_device = UINT64_C(0x10203040);
  uintptr_t device = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_DEVICE, native_device);
  assert(device);
  assert(eom_opencl_handle_insert(EOM_OPENCL_HANDLE_DEVICE, native_device) == device);

  uintptr_t removed = 0;
  assert(eom_opencl_handle_remove(EOM_OPENCL_HANDLE_CONTEXT, context, &removed));
  assert(removed == native_context);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_CONTEXT, context) == 0);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_CONTEXT, second_context) == native_context);
  assert(!eom_opencl_handle_remove(EOM_OPENCL_HANDLE_CONTEXT, context, NULL));

  uintptr_t native_memory = UINT64_C(0x87654321);
  uintptr_t memory = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_MEMORY, native_memory);
  assert(memory && memory != context && memory != native_memory);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_MEMORY, memory) == native_memory);

  uintptr_t native_event = UINT64_C(0xabcdef00);
  uintptr_t event = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_EVENT, native_event);
  assert(event && event != native_event);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_EVENT, event) == native_event);
  assert(eom_opencl_handle_refcount(EOM_OPENCL_HANDLE_EVENT, event) == 1);
  assert(eom_opencl_handle_retain(EOM_OPENCL_HANDLE_EVENT, event) == native_event);
  assert(eom_opencl_handle_refcount(EOM_OPENCL_HANDLE_EVENT, event) == 2);
  uintptr_t released = 0;
  assert(eom_opencl_handle_release(EOM_OPENCL_HANDLE_EVENT, event, &released) == 1);
  assert(released == native_event);
  assert(eom_opencl_handle_refcount(EOM_OPENCL_HANDLE_EVENT, event) == 1);
  assert(eom_opencl_handle_release(EOM_OPENCL_HANDLE_EVENT, event, &released) == 0);
  assert(released == native_event);
  assert(eom_opencl_handle_release(EOM_OPENCL_HANDLE_EVENT, event, &released) == -1);
  assert(eom_opencl_handle_lookup(EOM_OPENCL_HANDLE_EVENT, event) == 0);

  uintptr_t native_queue = UINT64_C(0x55aa55aa);
  uintptr_t queue = eom_opencl_handle_insert(EOM_OPENCL_HANDLE_QUEUE, native_queue);
  assert(queue);
  assert(eom_opencl_handle_find(EOM_OPENCL_HANDLE_QUEUE, native_queue) == queue);
  assert(eom_opencl_handle_find(EOM_OPENCL_HANDLE_CONTEXT, native_queue) == 0);
  assert(eom_opencl_handle_remove(EOM_OPENCL_HANDLE_QUEUE, queue, NULL));

  pthread_t threads[THREAD_COUNT];
  worker_args args[THREAD_COUNT];
  atomic_int failed = 0;
  for (uintptr_t i = 0; i < THREAD_COUNT; ++i) {
    args[i] = (worker_args){.id = i + 1, .failed = &failed};
    assert(pthread_create(&threads[i], NULL, handle_worker, &args[i]) == 0);
  }
  for (int i = 0; i < THREAD_COUNT; ++i)
    assert(pthread_join(threads[i], NULL) == 0);
  assert(atomic_load(&failed) == 0);

  puts("OpenCL opaque handle translation PASS");
  return 0;
}
