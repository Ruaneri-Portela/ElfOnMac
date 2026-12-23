/* Host regression: a signal handler that calls eom_futex_interrupt() must
 * never lose the wake between the waiter's last flag check and the moment it
 * sleeps. The signal storm makes that window likely; a lost wake leaves the
 * waiter parked forever and the alarm kills the test. Only the Darwin ulock
 * wait is race-free, so other hosts skip (77). */
#define _GNU_SOURCE
#include "eom/threading.h"
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ITERATIONS 20000

static _Atomic int stop;
static _Atomic long completed;
static uint32_t word;
static pthread_t target;

static void interrupt_handler(int sig) {
  (void)sig;
  eom_futex_interrupt();
}

static void *waiter(void *arg) {
  (void)arg;
  while (!atomic_load(&stop)) {
    int r = elf_futex(&word, FUTEX_WAIT_PRIVATE, 0, NULL, 0, 0);
    /* EINTR (interrupted), EAGAIN (value or pending race) and 0 (spurious)
     * are all legal: the wait must return, that is the whole point. */
    if (r != 0 && r != -4 && r != -11) {
      fprintf(stderr, "unexpected futex result %d\n", r);
      _exit(2);
    }
    atomic_fetch_add(&completed, 1);
  }
  return NULL;
}

int main(void) {
#if !(defined(__APPLE__) && defined(__aarch64__))
  puts("SKIP: lost-wake regression needs the Darwin ulock wait");
  return 77;
#else
  alarm(20); /* a lost wake hangs here: fail instead of blocking ctest */
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = interrupt_handler;
  sa.sa_flags = SA_RESTART;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGUSR1, &sa, NULL) != 0)
    return 2;
  elf_threading_init();
  if (pthread_create(&target, NULL, waiter, NULL) != 0)
    return 2;
  while (atomic_load(&completed) < ITERATIONS) {
    pthread_kill(target, SIGUSR1);
    if ((atomic_load(&completed) & 0x3ff) == 0)
      sched_yield();
  }
  atomic_store(&stop, 1);
  pthread_kill(target, SIGUSR1);
  pthread_join(target, NULL);
  printf("futex interrupt regression passed (%ld waits)\n", atomic_load(&completed));
  return 0;
#endif
}
