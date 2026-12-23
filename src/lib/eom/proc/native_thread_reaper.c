#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/native_thread_reaper.h"
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

struct reap_record {
  pthread_t thread;
  struct eom_native_mapping_set set;
};
static _Thread_local struct eom_native_mapping_set owned;

void eom_native_thread_track_mapping(void *base, size_t length) {
  if (!base || base == MAP_FAILED || !length || owned.count >= EOM_THREAD_MAPPINGS)
    _exit(127);
  owned.mappings[owned.count++] = (struct eom_native_mapping){base, length};
}

void eom_native_thread_take_mappings(struct eom_native_mapping_set *out) {
  if(!out)return;
  *out=owned;
  owned.count=0;
}
void eom_native_thread_release_mappings(struct eom_native_mapping_set *set) {
  if(!set)return;
  for(unsigned i=0;i<set->count;i++)
    munmap(set->mappings[i].base,set->mappings[i].length);
  set->count=0;
}

static void *reap_main(void *arg) {
  struct reap_record *record = arg;
  /* The target may be executing on any of these mappings until its host
   * pthread has exited. Never release them merely on guest CLEARTID. */
  if (pthread_join(record->thread, NULL) == 0) {
    eom_native_thread_release_mappings(&record->set);
  } else {
    /* Ownership cannot be established; fail safe and retain mappings. */
    (void)pthread_detach(record->thread);
  }
  free(record);
  return NULL;
}

int eom_native_thread_schedule_reap(void) {
  pthread_t self = pthread_self();
  struct reap_record *record = malloc(sizeof(*record));
  if (!record) {
    (void)pthread_detach(self);
    return -1;
  }
  record->set = owned;
  record->thread = self;
  pthread_attr_t attr;
  if (pthread_attr_init(&attr) != 0) {
    free(record);
    (void)pthread_detach(self);
    return -1;
  }
  int rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  sigset_t all;
  sigfillset(&all);
  /* The internal reaper must not receive guest-directed signals. The
   * caller is exiting and need not restore its old signal mask. */
  if (!rc)
    rc = pthread_sigmask(SIG_BLOCK, &all, NULL);
  pthread_t reaper;
  if (!rc)
    rc = pthread_create(&reaper, &attr, reap_main, record);
  pthread_attr_destroy(&attr);
  if (rc) {
    free(record);
    (void)pthread_detach(self);
    return -1;
  }
  owned.count = 0;
  return 0;
}
