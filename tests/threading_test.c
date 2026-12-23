/* Host regression tests for the x86-64 futex compatibility layer. */
#include "eom/threading.h"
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

static void *cancel_waiter(void *arg) {
  struct timespec timeout = {5, 0};
  elf_futex(arg, FUTEX_WAIT_PRIVATE, 0, &timeout, 0, 0);
  return NULL;
}

static void *futex_waiter(void *arg) {
  struct timespec timeout = {5, 0};
  assert(elf_futex(arg, FUTEX_WAIT_PRIVATE, 0, &timeout, 0, 0) == 0);
  return NULL;
}

/* FUTEX_WAKE_OP: value waiters with the value they expect at entry. */
struct value_waiter {
  uint32_t *addr;
  uint32_t expect;
};
static _Atomic int value_waiters_ready;

static void *value_waiter(void *arg) {
  struct value_waiter *w = arg;
  struct timespec timeout = {5, 0};
  atomic_fetch_add(&value_waiters_ready, 1);
  assert(elf_futex(w->addr, FUTEX_WAIT_PRIVATE, w->expect, &timeout, 0, 0) == 0);
  return NULL;
}

#define FUTEX_OP(op, oparg, cmp, cmparg) \
  ((((op) & 0xf) << 28) | (((cmp) & 0xf) << 24) | (((oparg) & 0xfff) << 12) | ((cmparg) & 0xfff))

/* PI futex emulation: LOCK_PI/UNLOCK_PI/TRYLOCK_PI share one word. */
static uint32_t pi_word;
static int pi_holder_result, pi_waiter_result;

static void *pi_holder(void *arg) {
  (void)arg;
  pi_holder_result = elf_futex_pi(&pi_word, FUTEX_LOCK_PI, NULL, 0x1111);
  return NULL;
}
static void *pi_waiter(void *arg) {
  (void)arg;
  struct timespec limit;
  clock_gettime(CLOCK_REALTIME, &limit);
  limit.tv_sec += 5;
  pi_waiter_result = elf_futex_pi(&pi_word, FUTEX_LOCK_PI, &limit, 0x2222);
  if (!pi_waiter_result)
    assert(elf_futex_pi(&pi_word, FUTEX_UNLOCK_PI, NULL, 0x2222) == 0);
  return NULL;
}

/* Um LOCK_PI que dorme nao pode ficar preso para sempre se o wake do unlock
 * se perder entre marcar FUTEX_WAITERS e enfileirar o waiter. */
static int pi_retry_result;
static void *pi_retry_waiter(void *arg) {
  (void)arg;
  struct timespec limit;
  clock_gettime(CLOCK_REALTIME, &limit);
  limit.tv_sec += 5;
  int r = elf_futex_pi(&pi_word, FUTEX_LOCK_PI, &limit, 0x5000);
  pi_retry_result = r;
  if (!r)
    assert(elf_futex_pi(&pi_word, FUTEX_UNLOCK_PI, NULL, 0x5000) == 0);
  return NULL;
}

static void pause_briefly(void);

/* PI deadlock chain: t1 owns A and blocks on B; t2 owns B and asking for A
 * must see the cycle and get EDEADLK instead of blocking forever. */
static uint32_t pi_dead_a, pi_dead_b;
static _Atomic int pi_dead_ready1, pi_dead_ready2, pi_dead_r1, pi_dead_r2;

static void *pi_dead_first(void *arg) {
  (void)arg;
  pi_dead_r1 = elf_futex_pi(&pi_dead_a, FUTEX_LOCK_PI, NULL, 0x1111);
  atomic_store(&pi_dead_ready1, 1);
  while (!atomic_load(&pi_dead_ready2))
    pause_briefly();
  struct timespec limit;
  clock_gettime(CLOCK_REALTIME, &limit);
  limit.tv_sec += 5;
  pi_dead_r1 = elf_futex_pi(&pi_dead_b, FUTEX_LOCK_PI, &limit, 0x1111);
  return NULL;
}
static void *pi_dead_second(void *arg) {
  (void)arg;
  pi_dead_r2 = elf_futex_pi(&pi_dead_b, FUTEX_LOCK_PI, NULL, 0x2222);
  atomic_store(&pi_dead_ready2, 1);
  while (!atomic_load(&pi_dead_ready1))
    pause_briefly();
  pause_briefly();
  pause_briefly();
  pi_dead_r2 = elf_futex_pi(&pi_dead_a, FUTEX_LOCK_PI, NULL, 0x2222);
  (void)elf_futex_pi(&pi_dead_b, FUTEX_UNLOCK_PI, NULL, 0x2222);
  return NULL;
}

static void pause_briefly(void) {
  struct timespec ts = {0, 1000000};
  nanosleep(&ts, NULL);
}

static uint32_t vector_words[3];
static void *vector_waiter(void *arg) {
  (void)arg;
  struct eom_futex_vector vec[] = {{&vector_words[0],0},
                                   {&vector_words[1],0},
                                   {&vector_words[2],0}};
  struct timespec deadline;
  clock_gettime(CLOCK_MONOTONIC, &deadline);
  deadline.tv_sec += 5;
  return (void *)(intptr_t)elf_futex_waitv(vec, 3, &deadline, CLOCK_MONOTONIC);
}
static void test_waitv(void) {
  pthread_t t;
  assert(!pthread_create(&t,NULL,vector_waiter,NULL));
  for (int i=0;i<2000&&!elf_futex_waiters(&vector_words[2]);i++)
    usleep(1000);
  for (int i=0;i<3;i++) assert(elf_futex_waiters(&vector_words[i]));
  assert(elf_futex(&vector_words[2],FUTEX_WAKE_PRIVATE,1,NULL,0,0)==1);
  assert(elf_futex(&vector_words[0],FUTEX_WAKE_PRIVATE,1,NULL,0,0)==0);
  void *result=NULL;
  assert(!pthread_join(t,&result) && (intptr_t)result==2);
  for (int i=0;i<3;i++) assert(!elf_futex_waiters(&vector_words[i]));
  struct eom_futex_vector vec[] = {{&vector_words[0],0},{&vector_words[1],1}};
  assert(elf_futex_waitv(vec,2,NULL,CLOCK_MONOTONIC)==-11);
  vec[1].val=0;
  struct timespec expired={0,0};
  assert(elf_futex_waitv(vec,2,&expired,CLOCK_MONOTONIC)==-110);
  for (int i=0;i<2;i++) assert(!elf_futex_waiters(&vector_words[i]));
  /* Duplicate addresses still represent just one logical waiter. */
  vec[1].addr=vec[0].addr;
  assert(elf_futex_waitv(vec,2,&expired,CLOCK_MONOTONIC)==-110);
}
int main(void) {
  elf_threading_init();
  test_waitv();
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

  /* A cancelled waiter must not leak the queue lock or its list entry:
   * the next wake and timed wait would otherwise block forever. */
  words[0] = 0;
  assert(pthread_create(&threads[0], NULL, cancel_waiter, words) == 0);
  pause_briefly();
  assert(pthread_cancel(threads[0]) == 0);
  assert(pthread_join(threads[0], NULL) == 0);
  assert(elf_futex(words, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0) == 0);
  assert(elf_futex(words, FUTEX_WAIT_PRIVATE, 0,
                   &(struct timespec){0, 20000000}, 0, 0) == -110);

  /* WAKE_OP applies the encoded operation to uaddr2, wakes uaddr and only
   * wakes uaddr2 when the old value satisfies the comparison. */
  words[0] = 0;
  words[1] = 0;
  struct value_waiter wa = {words + 1, 0};
  atomic_store(&value_waiters_ready, 0);
  assert(pthread_create(&threads[0], NULL, value_waiter, &wa) == 0);
  while (atomic_load(&value_waiters_ready) < 1)
    pause_briefly();
  pause_briefly();
  /* ADD 1 then compare the old value (0) with EQ 1: false. */
  int woken = elf_futex(words + 1, FUTEX_WAKE_OP | FUTEX_PRIVATE_FLAG, 1,
                        (const struct timespec *)(uintptr_t)1, (uintptr_t)words,
                        FUTEX_OP(1, 1, 0, 1));
  assert(woken == 1);
  assert(words[0] == 1);
  assert(pthread_join(threads[0], NULL) == 0);

  /* OR 2 then compare the old value (1) with LT 10: true, so the waiter on
   * uaddr2 wakes too. */
  words[0] = 1;
  words[1] = 0;
  struct value_waiter wb = {words, 1}, wc = {words + 1, 0};
  atomic_store(&value_waiters_ready, 0);
  assert(pthread_create(&threads[0], NULL, value_waiter, &wb) == 0);
  assert(pthread_create(&threads[1], NULL, value_waiter, &wc) == 0);
  while (atomic_load(&value_waiters_ready) < 2)
    pause_briefly();
  pause_briefly();
  woken = elf_futex(words + 1, FUTEX_WAKE_OP | FUTEX_PRIVATE_FLAG, 1,
                    (const struct timespec *)(uintptr_t)1, (uintptr_t)words,
                    FUTEX_OP(2, 2, 2, 10));
  assert(woken == 2);
  assert(words[0] == 3);
  assert(pthread_join(threads[0], NULL) == 0);
  assert(pthread_join(threads[1], NULL) == 0);
  /* A shift oparg outside 0..31 is EINVAL; an unknown operation ENOSYS. */
  assert(elf_futex(words, FUTEX_WAKE_OP | FUTEX_PRIVATE_FLAG, 0,
                   (const struct timespec *)(uintptr_t)0, (uintptr_t)words,
                   (8U << 28) | (32 << 12)) == -22);
  assert(elf_futex(words, FUTEX_WAKE_OP | FUTEX_PRIVATE_FLAG, 0,
                   (const struct timespec *)(uintptr_t)0, (uintptr_t)words,
                   FUTEX_OP(6, 0, 0, 0)) == -38);
  words[0] = 0;
  words[1] = 0;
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
  /* PI futex: the holder owns the word, trylock fails, a self-lock is
   * EDEADLK, a past deadline times out and unlock hands the lock over. */
  pi_word = 0;
  assert(pthread_create(&threads[0], NULL, pi_holder, NULL) == 0);
  for (int i = 0; i < 2000 && !pi_word; i++)
    pause_briefly();
  assert(pi_word == 0x1111);
  assert(elf_futex_pi(&pi_word, FUTEX_TRYLOCK_PI, NULL, 0x3333) == -11);
  assert(elf_futex_pi(&pi_word, FUTEX_LOCK_PI, NULL, 0x1111) == -35);
  struct timespec past;
  clock_gettime(CLOCK_REALTIME, &past);
  assert(elf_futex_pi(&pi_word, FUTEX_LOCK_PI, &past, 0x4444) == -110);
  assert(pthread_create(&threads[1], NULL, pi_waiter, NULL) == 0);
  pause_briefly();
  assert(elf_futex_pi(&pi_word, FUTEX_UNLOCK_PI, NULL, 0x1111) == 0);
  assert(pthread_join(threads[1], NULL) == 0);
  assert(pthread_join(threads[0], NULL) == 0);
  assert(pi_holder_result == 0 && pi_waiter_result == 0);
  pi_word = 0;
  assert(elf_futex_pi(&pi_word, FUTEX_LOCK_PI, NULL, 0x4444) == 0);
  assert(pthread_create(&threads[0], NULL, pi_retry_waiter, NULL) == 0);
  for (int i = 0; i < 2000 && elf_futex_waiters(&pi_word) < 1; i++)
    pause_briefly();
  assert(elf_futex_waiters(&pi_word) == 1);
  /* Simula o unlock cujo wake se perdeu: a palavra fica so com WAITERS. */
  __atomic_store_n(&pi_word, FUTEX_WAITERS, __ATOMIC_RELEASE);
  assert(pthread_join(threads[0], NULL) == 0);
  assert(pi_retry_result == 0);
  /* No owner may remain; a stale WAITERS bit is a benign artifact of the
   * user-space PI emulation. */
  assert((pi_word & FUTEX_TID_MASK) == 0);
  pi_dead_a = pi_dead_b = 0;
  atomic_store(&pi_dead_ready1, 0);
  atomic_store(&pi_dead_ready2, 0);
  pi_dead_r1 = pi_dead_r2 = 0;
  assert(pthread_create(&threads[0], NULL, pi_dead_first, NULL) == 0);
  assert(pthread_create(&threads[1], NULL, pi_dead_second, NULL) == 0);
  assert(pthread_join(threads[0], NULL) == 0);
  assert(pthread_join(threads[1], NULL) == 0);
  assert(atomic_load(&pi_dead_r1) == 0);   /* t1 eventually got B */
  assert(atomic_load(&pi_dead_r2) == -35); /* t2 saw the cycle: EDEADLK */
  puts("threading regression tests passed");
  return 0;
}
