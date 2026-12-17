/* Host regression tests for the x86-64 futex compatibility layer. */
#include "threading.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

static uint32_t mux, cond;
static int shared;
static _Alignas(4096) uint32_t words[1025];

static void *counter(void *arg) {
  (void)arg;
  for (int i = 0; i < 20000; i++) {
    assert(elf_mutex_lock(&mux) == 0);
    shared++;
    assert(elf_mutex_unlock(&mux) == 0);
  }
  return NULL;
}

static void *condition_waiter(void *arg) {
  (void)arg;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += 5;
  assert(elf_mutex_lock(&mux) == 0);
  while (!shared)
    assert(elf_cond_wait(&cond, &mux, &ts) == 0);
  assert(elf_mutex_unlock(&mux) == 0);
  return NULL;
}

static void *futex_waiter(void *arg) {
  struct timespec timeout = {5, 0};
  assert(elf_futex(arg, FUTEX_WAIT_PRIVATE, 0, &timeout, 0, 0) == 0);
  return NULL;
}

static void pause_briefly(void) {
  struct timespec ts = {0, 1000000};
  nanosleep(&ts, NULL);
}

int main(void) {
  elf_threading_init();
  assert(elf_futex(words, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0) == 0);
  assert(elf_futex(words, FUTEX_WAIT_PRIVATE, 1, NULL, 0, 0) == -11);
  assert(elf_futex(words, FUTEX_WAIT_PRIVATE, 0,
                   &(struct timespec){0, 1000000000L}, 0, 0) == -22);
  struct timespec start, end, timeout = {0, 30000000};
  clock_gettime(CLOCK_MONOTONIC, &start);
  assert(elf_futex(words, FUTEX_WAIT_PRIVATE, 0, &timeout, 0, 0) == -110);
  clock_gettime(CLOCK_MONOTONIC, &end);
  assert((end.tv_sec - start.tv_sec) * 1000000000LL +
         end.tv_nsec - start.tv_nsec >= 20000000LL);

  pthread_t threads[4];
  for (int i = 0; i < 4; i++)
    assert(pthread_create(&threads[i], NULL, counter, NULL) == 0);
  for (int i = 0; i < 4; i++)
    assert(pthread_join(threads[i], NULL) == 0);
  assert(shared == 80000);
  assert(elf_mutex_trylock(&mux) == 0);
  assert(elf_mutex_trylock(&mux) == -16);
  assert(elf_mutex_unlock(&mux) == 0);

  shared = 0;
  assert(pthread_create(&threads[0], NULL, condition_waiter, NULL) == 0);
  assert(elf_mutex_lock(&mux) == 0);
  shared = 1;
  elf_cond_signal(&cond);
  assert(elf_mutex_unlock(&mux) == 0);
  assert(pthread_join(threads[0], NULL) == 0);

  /* These addresses collided in the old hash table. Requeue must move the
   * exact waiter without waking it; retry until it has entered the queue. */
  assert(pthread_create(&threads[0], NULL, futex_waiter, words) == 0);
  int moved = 0;
  for (int i = 0; i < 2000 && !moved; i++) {
    assert(elf_futex(words + 1024, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0) == 0);
    moved = elf_futex(words, FUTEX_CMP_REQUEUE | FUTEX_WAIT_PRIVATE, 0,
                       (const struct timespec *)(uintptr_t)1,
                       (uintptr_t)(words + 1), 0);
    assert(moved >= 0);
    if (!moved) pause_briefly();
  }
  assert(moved == 1);
  assert(elf_futex(words, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0) == 0);
  assert(elf_futex(words + 1, FUTEX_WAKE_BITSET | FUTEX_WAIT_PRIVATE,
                   1, NULL, 0, 0) == -22);
  assert(elf_futex(words + 1, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0) == 1);
  assert(pthread_join(threads[0], NULL) == 0);
  /* Fork while a waiter exists; child queue must be empty, parent intact. */
  assert(pthread_create(&threads[0],NULL,futex_waiter,words)==0);
  moved=0;
  for(int i=0;i<2000&&!moved;i++){
    moved=elf_futex(words,FUTEX_CMP_REQUEUE|FUTEX_WAIT_PRIVATE,0,
                    (const struct timespec *)(uintptr_t)1,(uintptr_t)(words+1),0);
    if(!moved)pause_briefly();
  }
  assert(moved==1);
  pid_t child=fork();
  assert(child>=0);
  if(!child){
    alarm(3);
    int wrc=elf_futex(words+1,FUTEX_WAKE_PRIVATE,1,NULL,0,0);
    if(getenv("EOM_DEBUG_THR"))fprintf(stderr,"[child] wake rc=%d\n",wrc);
    _exit(wrc==0?0:1);
  }
  int status;
  assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
  assert(elf_futex(words+1,FUTEX_WAKE_PRIVATE,1,NULL,0,0)==1);
  assert(!pthread_join(threads[0],NULL));
  puts("threading regression tests passed");
  return 0;
}
