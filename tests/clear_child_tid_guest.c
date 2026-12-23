/* CLONE_CHILD_CLEARTID on thread cancellation.
 *
 * pthread_create gives the child a clear_child_tid address. If cancellation
 * unwinds through the normal exit path, the tid word is cleared and woken, so
 * pthread_join returns PTHREAD_CANCELED instead of hanging.
 *
 * Build/run (AArch64 Linux guest):
 *   zig cc -target aarch64-linux-musl -static -o clear_child_tid_guest \
 *       tests/clear_child_tid_guest.c
 *   ./build/ElfOnMac ./clear_child_tid_guest
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static void *thr(void *a) {
  (void)a;
  for (;;)
    pause();
  return NULL;
}

int main(void) {
  pthread_t t;
  if (pthread_create(&t, NULL, thr, NULL)) {
    perror("pthread_create");
    return 2;
  }
  usleep(100000);
  pthread_cancel(t);
  void *r = NULL;
  int j = pthread_join(t, &r);
  fprintf(stderr, "join=%d canceled=%d\n", j, r == PTHREAD_CANCELED);
  return j == 0 && r == PTHREAD_CANCELED ? 0 : 1;
}
