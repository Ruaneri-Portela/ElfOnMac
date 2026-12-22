/* Guest regression: pthread_cancel must interrupt the blocking points a
 * library uses at teardown. Each phase blocks a thread and cancels it; a
 * lost wake or a non-interruptible wait leaves the join hanging until the
 * alarm fires (SIGALRM = failure). */
#define _GNU_SOURCE
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static sem_t sem;
static int pipefd[2];

static void unlock_m(void *arg) {
  (void)arg;
  pthread_mutex_unlock(&m);
}
static void *waiter_cond(void *arg) {
  (void)arg;
  pthread_mutex_lock(&m);
  /* Cancellation during pthread_cond_wait re-acquires the mutex before the
   * thread exits, so a cleanup handler must release it. */
  pthread_cleanup_push(unlock_m, NULL);
  pthread_cond_wait(&c, &m);
  pthread_cleanup_pop(0);
  pthread_mutex_unlock(&m);
  return NULL;
}
static void *waiter_sem(void *arg) {
  (void)arg;
  sem_wait(&sem);
  return NULL;
}
static void *waiter_read(void *arg) {
  (void)arg;
  char buf[16];
  read(pipefd[0], buf, sizeof buf);
  return NULL;
}

static void nap(long ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

int main(void) {
  alarm(20); /* a hang becomes a failure instead of a stuck test */
  for (int i = 0; i < 3; i++) {
    pthread_t th;
    printf("cond %d\n", i);
    fflush(stdout);
    if (pthread_create(&th, NULL, waiter_cond, NULL))
      return 2;
    nap(100);
    pthread_cancel(th);
    pthread_join(th, NULL);
    pthread_cond_destroy(&c);
    pthread_cond_init(&c, NULL);
  }
  for (int i = 0; i < 3; i++) {
    pthread_t th;
    printf("sem %d\n", i);
    fflush(stdout);
    sem_init(&sem, 0, 0);
    if (pthread_create(&th, NULL, waiter_sem, NULL))
      return 2;
    nap(100);
    pthread_cancel(th);
    pthread_join(th, NULL);
    sem_destroy(&sem);
  }
  for (int i = 0; i < 3; i++) {
    pthread_t th;
    printf("read %d\n", i);
    fflush(stdout);
    if (pipe(pipefd))
      return 2;
    if (pthread_create(&th, NULL, waiter_read, NULL))
      return 2;
    nap(100);
    pthread_cancel(th);
    pthread_join(th, NULL);
    close(pipefd[0]);
    close(pipefd[1]);
  }
  printf("PASS\n");
  return 0;
}
