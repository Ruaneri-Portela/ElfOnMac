#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/native_thread_reaper.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

static _Atomic int ready, allow_exit;
static _Atomic(uintptr_t) address;
static size_t page;

/* mincore() on macOS 27 reports success for an unmapped range, so ask the
 * VM region table directly there. Linux keeps the POSIX ENOMEM behaviour. */
static int range_unmapped(void *p, size_t len) {
#if defined(__APPLE__)
  mach_vm_address_t addr = (mach_vm_address_t)(uintptr_t)p;
  mach_vm_size_t size = 0;
  vm_region_basic_info_data_64_t info;
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t object = MACH_PORT_NULL;
  kern_return_t kr =
      mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                     (vm_region_info_t)&info, &count, &object);
  if (object != MACH_PORT_NULL)
    mach_port_deallocate(mach_task_self(), object);
  /* mach_vm_region returns the first region at or after the address, so a
   * successful lookup can still mean the range itself is unmapped. */
  return kr == KERN_INVALID_ADDRESS ||
         (kr == KERN_SUCCESS &&
          addr >= (mach_vm_address_t)(uintptr_t)p + len);
#else
  unsigned char vec = 0;
  return mincore(p, len, (void *)&vec) < 0 && errno == ENOMEM;
#endif
}

static void pause_ms(void) {
  struct timespec delay = {0, 1000000};
  nanosleep(&delay, NULL);
}

static void *worker(void *unused) {
  (void)unused;
  unsigned char *p = mmap(NULL, page, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(p != MAP_FAILED);
  p[0] = 42;
  eom_native_thread_track_mapping(p, page);
  atomic_store(&address, (uintptr_t)p);
  assert(eom_native_thread_schedule_reap() == 0);
  atomic_store(&ready, 1);
  while (!atomic_load(&allow_exit))
    pause_ms();
  /* The joiner must not unmap a region while its owner is alive. */
  assert(p[0] == 42);
  pthread_exit(NULL);
}

int main(void) {
  page = (size_t)sysconf(_SC_PAGESIZE);
  pthread_t thread;
  assert(pthread_create(&thread, NULL, worker, NULL) == 0);
  for (int i = 0; i < 5000 && !atomic_load(&ready); ++i)
    pause_ms();
  assert(atomic_load(&ready));
  void *p = (void *)atomic_load(&address);
  unsigned char vec = 0;
  assert(mincore(p, page, (void *)&vec) == 0);
  atomic_store(&allow_exit, 1);
  for (int i = 0; i < 5000; ++i) {
    if (range_unmapped(p, page)) {
      puts("native thread reaper waits for host thread termination");
      return 0;
    }
    pause_ms();
  }
  assert(!"reaper failed to release terminated thread mapping");
  return 1;
}
