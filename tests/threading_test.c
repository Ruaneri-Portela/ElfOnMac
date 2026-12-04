/* Teste unitario da camada futex/mutex/condvar do ElfOnMac (roda no macOS). */
#include "threading.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

static uint32_t mux;
static uint32_t cond;
static int shared;
static int passed;

static void *worker(void *arg) {
  (void)arg;
  elf_mutex_lock(&mux);
  shared++;
  elf_cond_signal(&cond);
  elf_mutex_unlock(&mux);
  return NULL;
}

static void *waiter(void *arg) {
  (void)arg;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += 2;
  elf_mutex_lock(&mux);
  int r = elf_cond_wait(&cond, &mux, &ts);
  if (r == 0 && shared > 0)
    passed = 1;
  elf_mutex_unlock(&mux);
  return NULL;
}

int main(void) {
  elf_threading_init();

  /* futex wake sem espera: deve retornar 0 */
  uint32_t word = 0;
  printf("[futex] wake=%d\n", elf_futex(&word, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0));

  /* mutex: trylock, unlock, lock */
  printf("[mutex] trylock=%d\n", elf_mutex_trylock(&mux));
  elf_mutex_unlock(&mux);
  elf_mutex_lock(&mux);
  elf_mutex_unlock(&mux);
  printf("[mutex] lock/unlock ok\n");

  /* condvar: waiter acorda com signal do worker */
  pthread_t t1, t2;
  pthread_create(&t1, NULL, waiter, NULL);
  struct timespec ts = {0, 50 * 1000 * 1000};
  nanosleep(&ts, NULL);
  pthread_create(&t2, NULL, worker, NULL);
  pthread_join(t1, NULL);
  pthread_join(t2, NULL);
  printf("[cond] waiter acordou=%s shared=%d\n", passed ? "sim" : "nao", shared);

  return passed ? 0 : 1;
}
