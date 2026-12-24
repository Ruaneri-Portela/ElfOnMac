#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_LOCK_PI 6
#define FUTEX_UNLOCK_PI 7

static uint32_t pi_word;
static uint32_t ready;
static uint32_t waiter_started;
static uint32_t release_owner;
static int owner_result;
static int waiter_result;

static int futex(uint32_t *address, int op, uint32_t value, const struct timespec *timeout) {
  int result = (int)syscall(SYS_futex, address, op, value, timeout, NULL, 0);
  return result == -1 ? -errno : result;
}

static void *owner(void *unused) {
  (void)unused;
  owner_result = futex(&pi_word, FUTEX_LOCK_PI, 0, NULL);
  __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
  (void)futex(&ready, FUTEX_WAKE, 1, NULL);
  if (owner_result)
    return NULL;
  while (!__atomic_load_n(&release_owner, __ATOMIC_ACQUIRE)) {
    if (futex(&release_owner, FUTEX_WAIT, 0, NULL) < 0 && errno != EAGAIN && errno != EINTR)
      break;
  }
  owner_result = futex(&pi_word, FUTEX_UNLOCK_PI, 0, NULL);
  return NULL;
}

static void *waiter(void *unused) {
  (void)unused;
  while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE))
    (void)futex(&ready, FUTEX_WAIT, 0, NULL);
  __atomic_store_n(&waiter_started, 1, __ATOMIC_RELEASE);
  (void)futex(&waiter_started, FUTEX_WAKE, 1, NULL);

  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 10;
  waiter_result = futex(&pi_word, FUTEX_LOCK_PI, 0, &deadline);
  if (!waiter_result)
    waiter_result = futex(&pi_word, FUTEX_UNLOCK_PI, 0, NULL);
  return NULL;
}

int main(void) {
  pthread_t holder, contender;
  if (pthread_create(&holder, NULL, owner, NULL) || pthread_create(&contender, NULL, waiter, NULL))
    return 1;
  while (!__atomic_load_n(&waiter_started, __ATOMIC_ACQUIRE))
    (void)futex(&waiter_started, FUTEX_WAIT, 0, NULL);
  usleep(100000);
  __atomic_store_n(&release_owner, 1, __ATOMIC_RELEASE);
  (void)futex(&release_owner, FUTEX_WAKE, 1, NULL);
  pthread_join(holder, NULL);
  pthread_join(contender, NULL);

  if (owner_result || waiter_result) {
    fprintf(stderr, "PI futex handoff failed: owner=%d waiter=%d\n", owner_result, waiter_result);
    return 1;
  }
  puts("PASS: HVF PI futex handoff");
  return 0;
}
