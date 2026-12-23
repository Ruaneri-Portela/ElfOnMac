#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "native_thread_reaper.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static _Atomic int ready, allow_exit;
static _Atomic(uintptr_t) address;
static size_t page;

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
    if (mincore(p, page, (void *)&vec) < 0 && errno == ENOMEM) {
      puts("native thread reaper waits for host thread termination");
      return 0;
    }
    pause_ms();
  }
  assert(!"reaper failed to release terminated thread mapping");
  return 1;
}
