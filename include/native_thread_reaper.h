#ifndef EOM_NATIVE_THREAD_REAPER_H
#define EOM_NATIVE_THREAD_REAPER_H
#include <stddef.h>
#define EOM_THREAD_MAPPINGS 8
struct eom_native_mapping { void *base; size_t length; };
struct eom_native_mapping_set {
  unsigned count;
  struct eom_native_mapping mappings[EOM_THREAD_MAPPINGS];
};
/* A caller that already owns pthread_join transfers the target's private
 * allocations during thread cleanup, then releases only after joining. */
void eom_native_thread_take_mappings(struct eom_native_mapping_set *out);
void eom_native_thread_release_mappings(struct eom_native_mapping_set *set);

/* Register a private mmap allocation owned by the current native guest
 * thread. Ownership is transferred to its reaper only on thread exit. */
void eom_native_thread_track_mapping(void *base, size_t length);
/* Called exactly once by a joinable native guest worker immediately before
 * pthread_exit. On failure the thread is detached and its allocations are
 * deliberately retained rather than unmapping an active stack. */
int eom_native_thread_schedule_reap(void);
#endif
