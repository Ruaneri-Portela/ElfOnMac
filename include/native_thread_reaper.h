#ifndef EOM_NATIVE_THREAD_REAPER_H
#define EOM_NATIVE_THREAD_REAPER_H
#include <stddef.h>
/* Register a private mmap allocation owned by the current native guest
 * thread. Ownership is transferred to its reaper only on thread exit. */
void eom_native_thread_track_mapping(void *base, size_t length);
/* Called exactly once by a joinable native guest worker immediately before
 * pthread_exit. On failure the thread is detached and its allocations are
 * deliberately retained rather than unmapping an active stack. */
int eom_native_thread_schedule_reap(void);
#endif
