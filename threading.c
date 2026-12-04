/*
 * threading.c — futex, mutex e condition variables em cima dos pthreads
 * do macOS. O codigo convidado Linux usa futex; nos traduzimos para
 * mutex/cond por endereco de futex (uma tabela hash pequena).
 */
#include "threading.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define NBUCKETS 256

typedef struct bucket {
  pthread_mutex_t m;
  pthread_cond_t c;
  int waiters;
  struct bucket *next;
} bucket_t;

static bucket_t buckets[NBUCKETS];
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static int threading_ready;

void elf_threading_init(void) {
  if (threading_ready)
    return;
  for (int i = 0; i < NBUCKETS; i++) {
    pthread_mutex_init(&buckets[i].m, NULL);
    pthread_cond_init(&buckets[i].c, NULL);
  }
  threading_ready = 1;
}

static bucket_t *get_bucket(uint32_t *uaddr) {
  unsigned long key = ((unsigned long)(uintptr_t)uaddr >> 4) & (NBUCKETS - 1);
  pthread_mutex_lock(&table_lock);
  bucket_t *b = &buckets[key];
  pthread_mutex_unlock(&table_lock);
  /* mutex da bucket e inicializado estaticamente a zero (PTHREAD_MUTEX_INITIALIZER) */
  return b;
}

int elf_futex(uint32_t *uaddr, int op, uint32_t val,
              const struct timespec *timeout, uint32_t val2, int bitset) {
  (void)val2;
  (void)bitset;
  if (!uaddr)
    return -14; /* EFAULT */
  elf_threading_init();
  int base = op & 0x7f; /* remove FUTEX_PRIVATE/CLOCK_REALTIME */
  bucket_t *b = get_bucket(uaddr);

  if (base == FUTEX_WAIT) {
    int r = 0;
    pthread_mutex_lock(&b->m);
    if (atomic_load((_Atomic uint32_t *)uaddr) != val) {
      r = -11; /* EAGAIN */
    } else {
      b->waiters++;
      if (timeout) {
        struct timespec abs = *timeout;
        r = pthread_cond_timedwait(&b->c, &b->m, &abs);
        if (r == ETIMEDOUT)
          r = -110;
        else if (r != 0)
          r = -1;
      } else {
        pthread_cond_wait(&b->c, &b->m);
      }
      b->waiters--;
    }
    pthread_mutex_unlock(&b->m);
    return r;
  }
  if (base == FUTEX_WAKE) {
    int n = (int)val;
    pthread_mutex_lock(&b->m);
    if (n >= b->waiters) {
      pthread_cond_broadcast(&b->c);
      b->waiters = 0;
    } else if (n > 0) {
      for (int i = 0; i < n && b->waiters > 0; i++) {
        pthread_cond_signal(&b->c);
        b->waiters--;
      }
    }
    pthread_mutex_unlock(&b->m);
    return 0;
  }
  if (base == FUTEX_REQUEUE || base == FUTEX_CMP_REQUEUE) {
    if (base == FUTEX_CMP_REQUEUE &&
        atomic_load((_Atomic uint32_t *)uaddr) != val2)
      return -11;
    pthread_mutex_lock(&b->m);
    int wake = (int)val;
    for (int i = 0; i < wake && b->waiters > 0; i++) {
      pthread_cond_signal(&b->c);
      b->waiters--;
    }
    pthread_mutex_unlock(&b->m);
    return b->waiters;
  }
  return -38; /* ENOSYS */
}

int elf_mutex_lock(uint32_t *m) {
  uint32_t c = atomic_load((_Atomic uint32_t *)m);
  if (c == 0 && atomic_compare_exchange_strong((_Atomic uint32_t *)m, &c, 1))
    return 0;
  if (c != 2)
    atomic_store((_Atomic uint32_t *)m, 2);
  while (atomic_load((_Atomic uint32_t *)m) != 0) {
    int r = elf_futex(m, FUTEX_WAIT_PRIVATE, 2, NULL, 0, 0);
    if (r != 0 && r != -11)
      return r;
  }
  return 0;
}

int elf_mutex_trylock(uint32_t *m) {
  uint32_t c = 0;
  if (atomic_compare_exchange_strong((_Atomic uint32_t *)m, &c, 1))
    return 0;
  return -16; /* EBUSY */
}

int elf_mutex_unlock(uint32_t *m) {
  if (atomic_exchange((_Atomic uint32_t *)m, 0) == 2)
    elf_futex(m, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0);
  return 0;
}

int elf_cond_wait(uint32_t *cond, uint32_t *mutex,
                  const struct timespec *abstime) {
  /* libera o mutex externo, dorme no futex da cond, readquire */
  elf_mutex_unlock(mutex);
  int r = elf_futex(cond, FUTEX_WAIT_PRIVATE,
                    atomic_load((_Atomic uint32_t *)cond), abstime, 0, 0);
  elf_mutex_lock(mutex);
  return r;
}

int elf_cond_signal(uint32_t *cond) {
  atomic_fetch_add((_Atomic uint32_t *)cond, 1); /* gera o wait */
  return elf_futex(cond, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0);
}

int elf_cond_broadcast(uint32_t *cond) {
  atomic_fetch_add((_Atomic uint32_t *)cond, 1); /* gera o wait */
  return elf_futex(cond, FUTEX_WAKE_PRIVATE, INT32_MAX, NULL, 0, 0);
}
