/* Thread churn for JIT stack slice recycling: each joined worker forces a
 * trampoline entry (getpid, usleep), exits, and its slice must be reused by
 * the next worker instead of leaking one 1 MiB mapping per thread. */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static void *worker(void *arg) {
  (void)arg;
  getpid();
  usleep(1000);
  return NULL;
}

int main(void) {
  for (int i = 0; i < 64; i++) {
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL))
      return 1;
    pthread_join(t, NULL);
  }
  puts("thread churn ok");
  return 0;
}
