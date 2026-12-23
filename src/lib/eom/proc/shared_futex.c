/* Process-shared futexes.
 *
 * Darwin's __ulock_wait2/__ulock_wake can only wait on and wake one address;
 * there is no primitive to atomically move waiters from one address to
 * another (requeue) or to combine a memory operation with a wake (WAKE_OP).
 *
 * This file therefore brokers shared futexes in a file-backed MAP_SHARED
 * registry (one file per session directory and uid, so every guest process
 * of the session maps the same table):
 *
 *   - a waiter allocates a slot, enqueues it in the hash bucket of the futex
 *     address (checking the futex word under the registry lock to avoid a
 *     lost wake) and blocks in __ulock_wait2 on its own slot->wake word;
 *   - WAKE claims matching slots (bit-set masks included), unlinks them and
 *     wakes their private words;
 *   - REQUEUE/CMP_REQUEUE move slots to the target address's bucket without
 *     waking them, which is exactly what the kernel does;
 *   - WAKE_OP applies the encoded operation to the second word and wakes the
 *     two queues according to the comparison.
 *
 * A single spinlock protects the registry. It records the owner pid so a
 * crashed owner can be detected and the lock stolen. This is a correctness
 * design, not a fast path. Waits must use the same broker as wakes; a full
 * or unavailable registry returns an error rather than losing wakeups. */
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_shared_futex.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
extern int __ulock_wait2(uint32_t, void *, uint64_t, uint64_t, uint64_t)
    __attribute__((weak_import));
extern int __ulock_wake(uint32_t, void *, uint64_t);
#define EOM_UL_SHARED 3u
#elif defined(__linux__)
#include <sys/syscall.h>
#endif

#define EOM_SF_MAGIC 0x454f4d53u /* "EOMS" */
#define EOM_SF_VERSION 3u
#define EOM_SF_BUCKETS 256
#define EOM_SF_SLOTS 512

/* Linux futex op codes used here. */
#define EOM_FUTEX_WAIT 0
#define EOM_FUTEX_WAKE 1
#define EOM_FUTEX_REQUEUE 3
#define EOM_FUTEX_CMP_REQUEUE 4
#define EOM_FUTEX_WAIT_BITSET 9
#define EOM_FUTEX_WAKE_BITSET 10
#define EOM_FUTEX_WAKE_OP 5
#define EOM_FUTEX_CLOCK_REALTIME 256

enum { EOM_SF_FREE = 0, EOM_SF_QUEUED = 1, EOM_SF_CLAIMED = 2 };

typedef struct {
  struct eom_sf_key key; /* protected by registry lock */
  _Atomic uint32_t next; /* next slot + 1, 0 = end */
  _Atomic uint32_t state;
  _Atomic uint32_t wake; /* __ulock word for this waiter */
  _Atomic uint32_t bitset;
  _Atomic int32_t pid;
  _Atomic uint32_t bucket;
  uint32_t leader; /* slot index + 1 for a vector, zero for a scalar */
  uint32_t vector_index;
  uint32_t selected; /* valid on the leader after claim */
} eom_sf_slot;

typedef struct {
  _Atomic uint32_t head; /* slot + 1, 0 = empty */
} eom_sf_bucket;

typedef struct {
  _Atomic uint32_t magic;
  _Atomic uint32_t version;
  _Atomic uint32_t lock; /* owner pid + 1 */
  _Atomic uint32_t free_head;
  eom_sf_bucket buckets[EOM_SF_BUCKETS];
  eom_sf_slot slots[EOM_SF_SLOTS];
} eom_sf_registry;

#if defined(__APPLE__)
extern int eom_vm_futex_key(const void *, struct eom_sf_key *) __attribute__((weak_import));
#else
extern int eom_vm_futex_key(const void *, struct eom_sf_key *) __attribute__((weak));
#endif
int (*eom_sf_key_resolver)(const void *, struct eom_sf_key *);
static eom_sf_registry *g_reg;
static int g_reg_state; /* 0 unknown, 1 mapped, -1 unavailable */
static char g_dir[1024] = "/tmp";
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t reg_once = PTHREAD_ONCE_INIT;
static void reg_fork_prepare(void) { pthread_mutex_lock(&reg_lock); }
static void reg_fork_parent(void) { pthread_mutex_unlock(&reg_lock); }
static void reg_fork_child(void) {
  pthread_mutex_t fresh = PTHREAD_MUTEX_INITIALIZER;
  reg_lock = fresh;
}
static void reg_init(void) {
  pthread_atfork(reg_fork_prepare, reg_fork_parent, reg_fork_child);
}

void eom_shared_futex_set_dir(const char *dir) {
  if (!dir || !*dir || strlen(dir) >= sizeof(g_dir))
    return;
  pthread_once(&reg_once, reg_init);
  pthread_mutex_lock(&reg_lock);
  if (!strcmp(g_dir, dir)) {
    pthread_mutex_unlock(&reg_lock);
    return;
  }
  snprintf(g_dir, sizeof(g_dir), "%s", dir);
  /* A different session directory means a different registry. */
  g_reg = NULL;
  g_reg_state = 0;
  pthread_mutex_unlock(&reg_lock);
}

static int fail(int e) {
  errno = e;
  return -1;
}

/* ---- registry lock (owner-checked spinlock) ------------------------- */
static void sf_lock(eom_sf_registry *r) {
  uint32_t self = (uint32_t)getpid() + 1;
  for (;;) {
    uint32_t expected = 0;
    if (atomic_compare_exchange_weak_explicit(&r->lock, &expected, self,
                                             memory_order_acquire,
                                             memory_order_relaxed))
      return;
    if (expected) {
      pid_t owner = (pid_t)(expected - 1);
      if ((kill(owner, 0) < 0 && errno == ESRCH) &&
          atomic_compare_exchange_strong_explicit(&r->lock, &expected, self,
                                                 memory_order_acquire,
                                                 memory_order_relaxed))
        return;
    }
    sched_yield();
  }
}
static void sf_unlock(eom_sf_registry *r) {
  atomic_store_explicit(&r->lock, 0, memory_order_release);
}

/* ---- mapping ------------------------------------------------------- */
static eom_sf_registry *sf_registry_locked(void) {
  if (g_reg_state)
    return g_reg_state > 0 ? g_reg : NULL;
  char path[1200];
  snprintf(path, sizeof(path), "%s/eom-shared-futex-v3-%u.shm", g_dir,
           (unsigned)getuid());
  int fd = open(path, O_RDWR | O_CREAT, 0600);
  if (fd < 0) {
    g_reg_state = -1;
    return NULL;
  }
  if (flock(fd, LOCK_EX) < 0) {
    close(fd);
    g_reg_state = -1;
    return NULL;
  }
  struct stat st;
  void *m = MAP_FAILED;
  if (fstat(fd, &st) == 0) {
    if (st.st_size != (off_t)sizeof(eom_sf_registry) &&
        ftruncate(fd, (off_t)sizeof(eom_sf_registry)) < 0) {
      flock(fd, LOCK_UN);
      close(fd);
      g_reg_state = -1;
      return NULL;
    }
    m = mmap(NULL, sizeof(eom_sf_registry), PROT_READ | PROT_WRITE, MAP_SHARED,
             fd, 0);
  }
  if (m == MAP_FAILED) {
    flock(fd, LOCK_UN);
    close(fd);
    g_reg_state = -1;
    return NULL;
  }
  eom_sf_registry *r = m;
  if (atomic_load_explicit(&r->magic, memory_order_acquire) != EOM_SF_MAGIC ||
      atomic_load_explicit(&r->version, memory_order_relaxed) != EOM_SF_VERSION) {
    memset(r, 0, sizeof(*r));
    for (int i = 0; i < EOM_SF_SLOTS; i++)
      atomic_store_explicit(&r->slots[i].next,
                            i + 1 < EOM_SF_SLOTS ? (uint32_t)(i + 2) : 0,
                            memory_order_relaxed);
    atomic_store_explicit(&r->free_head, 1, memory_order_relaxed);
    atomic_store_explicit(&r->version, EOM_SF_VERSION, memory_order_relaxed);
    atomic_store_explicit(&r->magic, EOM_SF_MAGIC, memory_order_release);
  }
  /* Publish the initialized table before releasing the file lock. */
  flock(fd, LOCK_UN);
  close(fd);
  g_reg = r;
  g_reg_state = 1;
  return r;
}

static eom_sf_registry *sf_registry(void) {
  pthread_once(&reg_once, reg_init);
  pthread_mutex_lock(&reg_lock);
  eom_sf_registry *r = sf_registry_locked();
  pthread_mutex_unlock(&reg_lock);
  return r;
}

/* VM-backed callers use an exact object identity and byte offset.
 * Standalone callers retain virtual-address matching for inherited maps. */
static void sf_key(uint32_t *addr, struct eom_sf_key *out) {
  *out = (struct eom_sf_key){0, (uint64_t)(uintptr_t)addr, 0, 0};
  if (eom_sf_key_resolver)
    (void)eom_sf_key_resolver(addr, out);
  else if (eom_vm_futex_key)
    (void)eom_vm_futex_key(addr, out);
}
static int sf_key_eq(const struct eom_sf_key *a, const struct eom_sf_key *b) {
  return a->kind==b->kind && a->object==b->object &&
         a->device==b->device && a->offset==b->offset;
}
static uint32_t sf_hash(struct eom_sf_key key) {
  uint64_t h = key.object ^ (key.device * 0x9e3779b97f4a7c15ull) ^
               (key.offset * 0xbf58476d1ce4e5b9ull) ^ key.kind;
  h ^= h >> 32;
  return (uint32_t)(h % EOM_SF_BUCKETS);
}

/* The registry lock must be held. */
static int sf_alloc(eom_sf_registry *r) {
  uint32_t head = atomic_load_explicit(&r->free_head, memory_order_relaxed);
  if (!head)
    return -1;
  int idx = (int)head - 1;
  eom_sf_slot *s = &r->slots[idx];
  atomic_store_explicit(&r->free_head,
                        atomic_load_explicit(&s->next, memory_order_relaxed),
                        memory_order_relaxed);
  atomic_store_explicit(&s->next, 0, memory_order_relaxed);
  atomic_store_explicit(&s->wake, 0, memory_order_relaxed);
  s->leader = s->vector_index = s->selected = 0;
  atomic_store_explicit(&s->state, EOM_SF_QUEUED, memory_order_relaxed);
  atomic_store_explicit(&s->pid, (int32_t)getpid(), memory_order_relaxed);
  return idx;
}
static void sf_free(eom_sf_registry *r, int idx) {
  eom_sf_slot *s = &r->slots[idx];
  s->leader = 0;
  atomic_store_explicit(&s->state, EOM_SF_FREE, memory_order_relaxed);
  atomic_store_explicit(&s->next,
                        atomic_load_explicit(&r->free_head, memory_order_relaxed),
                        memory_order_relaxed);
  atomic_store_explicit(&r->free_head, (uint32_t)(idx + 1), memory_order_release);
}
static void sf_push(eom_sf_registry *r, int bucket, int idx) {
  eom_sf_slot *s = &r->slots[idx];
  s->bucket = (uint32_t)bucket;
  atomic_store_explicit(&s->next,
                        atomic_load_explicit(&r->buckets[bucket].head,
                                             memory_order_relaxed),
                        memory_order_relaxed);
  atomic_store_explicit(&r->buckets[bucket].head, (uint32_t)(idx + 1),
                        memory_order_release);
}
static void sf_unlink(eom_sf_registry *r, int bucket, int idx) {
  _Atomic uint32_t *link = &r->buckets[bucket].head;
  for (;;) {
    uint32_t cur = atomic_load_explicit(link, memory_order_relaxed);
    if (!cur)
      return;
    if ((int)cur - 1 == idx) {
      atomic_store_explicit(link,
                            atomic_load_explicit(&r->slots[cur - 1].next,
                                                 memory_order_relaxed),
                            memory_order_release);
      return;
    }
    link = &r->slots[cur - 1].next;
  }
}

/* ---- time helpers -------------------------------------------------- */
static uint64_t ts_ns(const struct timespec *ts) {
  /* Saturation is preferable to turning a long timeout into a short
   * timeout by unsigned wraparound. */
  uint64_t sec = (uint64_t)ts->tv_sec, ns = (uint64_t)ts->tv_nsec;
  if (sec > (UINT64_MAX - ns) / 1000000000ull) return UINT64_MAX;
  return sec * 1000000000ull + ns;
}
static uint64_t add_ns(uint64_t a,uint64_t b) {
  return b > UINT64_MAX - a ? UINT64_MAX : a+b;
}
static uint64_t mono_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts_ns(&ts);
}
/* Absolute (or relative) timeout -> monotonic deadline. */
static int deadline_from(const struct timespec *timeout, int absolute,
                         int realtime, uint64_t *deadline) {
  if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
      timeout->tv_nsec >= 1000000000L)
    return -1;
  uint64_t now = mono_ns();
  if (absolute) {
    struct timespec src;
    clock_gettime(realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC, &src);
    uint64_t want = ts_ns(timeout), have = ts_ns(&src);
    if (want <= have) {
      *deadline = now;
      return 0;
    }
    *deadline = add_ns(now,want-have);
  } else {
    *deadline = add_ns(now,ts_ns(timeout));
  }
  return 0;
}

/* ---- wait ---------------------------------------------------------- */
/* A single registration owns all its slots until it returns, including
 * after a wake. A waker claims the whole group under the registry lock
 * and publishes a selected index before waking the leader's word. */
struct sf_wait_scope {
  eom_sf_registry *r;
  unsigned count;
  int slots[128];
};
static void sf_release_locked(struct sf_wait_scope *scope) {
  eom_sf_registry *r = scope->r;
  for (unsigned i=0;i<scope->count;i++) {
    int idx=scope->slots[i];
    eom_sf_slot *s=&r->slots[idx];
    if (atomic_load_explicit(&s->state,memory_order_relaxed)==EOM_SF_QUEUED)
      sf_unlink(r,(int)atomic_load_explicit(&s->bucket,memory_order_relaxed),idx);
    sf_free(r,idx);
  }
  scope->count=0;
}
static void sf_wait_cleanup(void *opaque) {
  struct sf_wait_scope *scope=opaque;
  sf_lock(scope->r);
  sf_release_locked(scope);
  sf_unlock(scope->r);
}

static int sf_wait_group(const struct eom_sf_vector *vec,unsigned nr,
                         const struct timespec *timeout,uint32_t bitset,
                         int absolute,int realtime) {
  if (!vec || !nr || nr>128 || !bitset) return fail(EINVAL);
  for(unsigned i=0;i<nr;i++) {
    if (!vec[i].addr) return fail(EFAULT);
    if ((uintptr_t)vec[i].addr&3) return fail(EINVAL);
  }
  eom_sf_registry *r=sf_registry();
  if (!r) return fail(ENOSYS);
#if defined(__APPLE__)
  if (!__ulock_wait2) return fail(ENOSYS);
#endif
  uint64_t deadline=0;
  int has_deadline=timeout!=NULL;
  if (has_deadline && deadline_from(timeout,absolute,realtime,&deadline))
    return fail(EINVAL);
  struct eom_sf_key keys[128];
  for(unsigned i=0;i<nr;i++) sf_key(vec[i].addr,&keys[i]);
  struct sf_wait_scope scope={.r=r,.count=0};
  sf_lock(r);
  for(unsigned i=0;i<nr;i++) {
    if (atomic_load_explicit((_Atomic uint32_t *)vec[i].addr,memory_order_acquire)!=vec[i].val) {
      sf_unlock(r);
      return fail(EAGAIN);
    }
  }
  for(unsigned i=0;i<nr;i++) {
    int idx=sf_alloc(r);
    if(idx<0) {
      sf_release_locked(&scope);
      sf_unlock(r);
      return fail(EAGAIN);
    }
    scope.slots[scope.count++]=idx;
    eom_sf_slot *s=&r->slots[idx];
    s->key=keys[i];
    s->leader=nr>1?(uint32_t)scope.slots[0]+1:0;
    s->vector_index=i;
    atomic_store_explicit(&s->bitset,bitset,memory_order_relaxed);
    sf_push(r,(int)sf_hash(keys[i]),idx);
  }
  eom_sf_slot *leader=&r->slots[scope.slots[0]];
  int result=-1,error=0;
  /* No cancellation point occurs between unlock and cleanup registration. */
  sf_unlock(r);
  pthread_cleanup_push(sf_wait_cleanup,&scope);
  for (;;) {
    uint64_t rem=0;
    sf_lock(r);
    if (atomic_load_explicit(&leader->state,memory_order_acquire)==EOM_SF_CLAIMED) {
      result=(int)leader->selected;
      sf_unlock(r);
      break;
    }
    if (has_deadline) {
      uint64_t now=mono_ns();
      if(now>=deadline) {
        error=ETIMEDOUT;
        sf_release_locked(&scope);
        sf_unlock(r);
        break;
      }
      rem=deadline-now;
    }
    sf_unlock(r);
#if defined(__APPLE__)
    int rc=__ulock_wait2(EOM_UL_SHARED,(void *)&leader->wake,0,rem,0);
    int saved=rc<0?(rc==-1?errno:-rc):rc;
    /* Darwin's ulock can return EFAULT/EINTR as either negative errno
     * or -1/errno. Positive returns are successful waiter counts. */
#elif defined(__linux__)
    struct timespec rel={(time_t)(rem/1000000000ull),(long)(rem%1000000000ull)};
    int rc=(int)syscall(SYS_futex,(uint32_t *)&leader->wake,EOM_FUTEX_WAIT,
                        0,has_deadline?&rel:NULL,NULL,0);
    int saved=errno;
#else
    int rc=-1,saved=ENOSYS;
#endif
    if (rc>=0 || saved==EAGAIN || saved==ETIMEDOUT) continue;
    sf_lock(r);
    if(atomic_load_explicit(&leader->state,memory_order_acquire)==EOM_SF_CLAIMED)
      result=(int)leader->selected;
    else error=saved;
    sf_release_locked(&scope);
    sf_unlock(r);
    break;
  }
  pthread_cleanup_pop(1);
  return result>=0?result:fail(error?error:EINTR);
}

static int sf_wait(uint32_t *addr,uint32_t val,const struct timespec *timeout,
                   uint32_t bitset,int absolute,int realtime) {
  const struct eom_sf_vector v={addr,val};
  return sf_wait_group(&v,1,timeout,bitset,absolute,realtime);
}
int eom_shared_futex_waitv(const struct eom_sf_vector *vec,unsigned nr,
                           const struct timespec *deadline,int realtime) {
  return sf_wait_group(vec,nr,deadline,UINT32_MAX,1,realtime);
}

/* ---- wake / requeue ------------------------------------------------ */
typedef struct {
  int idx[EOM_SF_SLOTS];
  int n;
} eom_sf_claimed;

/* Registry lock held: claim up to nr matching waiters. */
static void sf_claim_locked(eom_sf_registry *r, int bucket, struct eom_sf_key addr,
                            uint32_t nr, uint32_t bitset, eom_sf_claimed *out) {
  _Atomic uint32_t *link = &r->buckets[bucket].head;
  int initial = out->n;
  while (*link && (nr == UINT32_MAX || (uint32_t)(out->n - initial) < nr)) {
    uint32_t cur = atomic_load_explicit(link, memory_order_relaxed);
    if (!cur)
      break;
    eom_sf_slot *s = &r->slots[cur - 1];
    int match = sf_key_eq(&s->key, &addr) &&
                (atomic_load_explicit(&s->bitset, memory_order_relaxed) & bitset) &&
                atomic_load_explicit(&s->state, memory_order_relaxed) == EOM_SF_QUEUED;
    if (!match) {
      link = &s->next;
      continue;
    }
    if (s->leader) {
      uint32_t group=s->leader;
      eom_sf_slot *leader=&r->slots[group-1];
      leader->selected=s->vector_index;
      /* Remove every registration before exposing the wake. This also
       * makes duplicate keys count as one logical waiter. */
      for(int i=0;i<EOM_SF_SLOTS;i++) {
        eom_sf_slot *member=&r->slots[i];
        if(member->leader!=group ||
           atomic_load_explicit(&member->state,memory_order_relaxed)!=EOM_SF_QUEUED)
          continue;
        sf_unlink(r,(int)atomic_load_explicit(&member->bucket,memory_order_relaxed),i);
        atomic_store_explicit(&member->state,EOM_SF_CLAIMED,memory_order_release);
      }
      atomic_store_explicit(&leader->wake,1,memory_order_release);
      out->idx[out->n++]=(int)group-1;
      link=&r->buckets[bucket].head;
    } else {
      atomic_store_explicit(link,
                            atomic_load_explicit(&s->next, memory_order_relaxed),
                            memory_order_release);
      atomic_store_explicit(&s->state, EOM_SF_CLAIMED, memory_order_release);
      atomic_store_explicit(&s->wake, 1, memory_order_release);
      out->idx[out->n++] = (int)(cur - 1);
    }
  }
}
static void sf_wake_claimed(eom_sf_registry *r, eom_sf_claimed *c) {
#if defined(__APPLE__)
  for (int i = 0; i < c->n; i++)
    (void)__ulock_wake(EOM_UL_SHARED, (void *)&r->slots[c->idx[i]].wake, 0);
#elif defined(__linux__)
  for (int i = 0; i < c->n; i++)
    (void)syscall(SYS_futex, (uint32_t *)&r->slots[c->idx[i]].wake,
                  EOM_FUTEX_WAKE, 1, NULL, NULL, 0);
#endif
  c->n = 0;
}

static int sf_wake(uint32_t *addr, uint32_t nr, uint32_t bitset) {
  eom_sf_registry *r = sf_registry();
  if (!r)
    return -2;
  if (!nr)
    return 0;
  eom_sf_claimed c = {.n = 0};
  struct eom_sf_key key;
  sf_key(addr, &key);
  int bucket = (int)sf_hash(key);
  sf_lock(r);
  sf_claim_locked(r, bucket, key, nr, bitset, &c);
  int woken = c.n;
  sf_wake_claimed(r, &c);
  sf_unlock(r);
  return woken;
}

static int sf_requeue(uint32_t *addr, uint32_t nr_wake, uint32_t nr_requeue,
                      uint32_t *addr2, int cmp, uint32_t expected) {
  eom_sf_registry *r = sf_registry();
  if (!r)
    return -2;
  if (!addr2)
    return fail(EINVAL);
  eom_sf_claimed c = {.n = 0};
  struct eom_sf_key key, key2;
  sf_key(addr, &key);
  sf_key(addr2, &key2);
  if (sf_key_eq(&key,&key2) || nr_wake > INT32_MAX || nr_requeue > INT32_MAX)
    return fail(EINVAL);
  int b1 = (int)sf_hash(key), b2 = (int)sf_hash(key2);
  int moved = 0;
  sf_lock(r);
  if (cmp && atomic_load_explicit((_Atomic uint32_t *)addr, memory_order_acquire) != expected) {
    sf_unlock(r);
    return fail(EAGAIN);
  }
  sf_claim_locked(r, b1, key, nr_wake, UINT32_MAX, &c);
  _Atomic uint32_t *link = &r->buckets[b1].head;
  while (!sf_key_eq(&key, &key2) && *link &&
         (nr_requeue == UINT32_MAX || (uint32_t)moved < nr_requeue)) {
    uint32_t cur = atomic_load_explicit(link, memory_order_relaxed);
    if (!cur)
      break;
    eom_sf_slot *s = &r->slots[cur - 1];
    if (!sf_key_eq(&s->key, &key) ||
        atomic_load_explicit(&s->state, memory_order_relaxed) != EOM_SF_QUEUED) {
      link = &s->next;
      continue;
    }
    atomic_store_explicit(link,
                          atomic_load_explicit(&s->next, memory_order_relaxed),
                          memory_order_release);
    s->key = key2;
    sf_push(r, b2, (int)(cur - 1));
    moved++;
    /* sf_push relinked this slot; restart the walk from the bucket head. */
    link = &r->buckets[b1].head;
  }
  int woken = c.n;
  sf_wake_claimed(r, &c);
  sf_unlock(r);
  return woken + moved;
}

#define EOM_FUTEX_OP_SET 0
#define EOM_FUTEX_OP_ADD 1
#define EOM_FUTEX_OP_OR 2
#define EOM_FUTEX_OP_ANDN 3
#define EOM_FUTEX_OP_XOR 4
#define EOM_FUTEX_OP_CMP_EQ 0
#define EOM_FUTEX_OP_CMP_NE 1
#define EOM_FUTEX_OP_CMP_LT 2
#define EOM_FUTEX_OP_CMP_LE 3
#define EOM_FUTEX_OP_CMP_GT 4
#define EOM_FUTEX_OP_CMP_GE 5
#define EOM_FUTEX_OP_ARG_SHIFT 8

static int sf_wake_op(uint32_t *addr, uint32_t nr_wake, uint32_t nr_wake2,
                      uint32_t *addr2, uint32_t encoded) {
  eom_sf_registry *r = sf_registry();
  if (!r)
    return -2;
  if (!addr2)
    return fail(EINVAL);
  unsigned op = (encoded >> 28) & 0xf;
  unsigned cmp = (encoded >> 24) & 0xf;
  int32_t signed_oparg = (int32_t)((encoded >> 12) & 0xfff);
  int32_t cmparg = (int32_t)(encoded & 0xfff);
  if (signed_oparg & 0x800) signed_oparg -= 0x1000;
  if (cmparg & 0x800) cmparg -= 0x1000;
  uint32_t oparg = (uint32_t)signed_oparg;
  if (op & EOM_FUTEX_OP_ARG_SHIFT) {
    op &= ~EOM_FUTEX_OP_ARG_SHIFT;
    if (signed_oparg < 0 || signed_oparg >= 32)
      return fail(EINVAL);
    oparg = 1u << signed_oparg;
  }
  if (op > EOM_FUTEX_OP_XOR || cmp > EOM_FUTEX_OP_CMP_GE)
    return fail(ENOSYS);
  if (nr_wake2 > INT32_MAX) return fail(EINVAL);
  struct eom_sf_key key, key2;
  sf_key(addr, &key);
  sf_key(addr2, &key2);
  int b1 = (int)sf_hash(key), b2 = (int)sf_hash(key2);
  sf_lock(r);
  uint32_t old = 0, neu = 0;
  for (;;) {
    old = atomic_load_explicit((_Atomic uint32_t *)addr2, memory_order_acquire);
    switch (op) {
    case EOM_FUTEX_OP_SET: neu = oparg; break;
    case EOM_FUTEX_OP_ADD: neu = old + oparg; break;
    case EOM_FUTEX_OP_OR: neu = old | oparg; break;
    case EOM_FUTEX_OP_ANDN: neu = old & ~oparg; break;
    case EOM_FUTEX_OP_XOR: neu = old ^ oparg; break;
    default: sf_unlock(r); return fail(ENOSYS);
    }
    if (atomic_compare_exchange_weak_explicit((_Atomic uint32_t *)addr2, &old,
                                              neu, memory_order_acq_rel,
                                              memory_order_acquire))
      break;
  }
  int cond = 0;
  switch (cmp) {
  case EOM_FUTEX_OP_CMP_EQ: cond = (int32_t)old == cmparg; break;
  case EOM_FUTEX_OP_CMP_NE: cond = (int32_t)old != cmparg; break;
  case EOM_FUTEX_OP_CMP_LT: cond = (int32_t)old < cmparg; break;
  case EOM_FUTEX_OP_CMP_LE: cond = (int32_t)old <= cmparg; break;
  case EOM_FUTEX_OP_CMP_GT: cond = (int32_t)old > cmparg; break;
  case EOM_FUTEX_OP_CMP_GE: cond = (int32_t)old >= cmparg; break;
  default: sf_unlock(r); return fail(ENOSYS);
  }
  eom_sf_claimed c = {.n = 0};
  sf_claim_locked(r, b1, key, nr_wake, UINT32_MAX, &c);
  if (cond)
    sf_claim_locked(r, b2, key2, nr_wake2, UINT32_MAX, &c);
  int woken = c.n;
  sf_wake_claimed(r, &c);
  sf_unlock(r);
  return woken;
}

/* ---- public entry points ------------------------------------------- */
int eom_shared_futex_ex(const struct eom_shared_futex_args *a) {
  if (!a || !a->addr)
    return fail(EFAULT);
  if ((uintptr_t)a->addr & 3)
    return fail(EINVAL);
  int base = a->op & 127;
  if ((base == EOM_FUTEX_REQUEUE || base == EOM_FUTEX_CMP_REQUEUE ||
       base == EOM_FUTEX_WAKE_OP) && (!a->addr2 || ((uintptr_t)a->addr2 & 3)))
    return fail(a->addr2 ? EINVAL : EFAULT);
  if ((a->op & EOM_FUTEX_CLOCK_REALTIME) && base != EOM_FUTEX_WAIT_BITSET)
    return fail(ENOSYS);
  switch (base) {
  case EOM_FUTEX_WAIT:
  case EOM_FUTEX_WAIT_BITSET: {
    uint32_t bitset = base == EOM_FUTEX_WAIT_BITSET ? a->val3 : UINT32_MAX;
    if (!bitset)
      return fail(EINVAL);
    int rc = sf_wait(a->addr, a->val, a->timeout, bitset,
                     base == EOM_FUTEX_WAIT_BITSET,
                     (a->op & EOM_FUTEX_CLOCK_REALTIME) != 0);
    /* Never park outside the broker: broker WAKE cannot find such waiters. */
    return rc == -2 ? fail(ENOSYS) : rc;
  }
  case EOM_FUTEX_WAKE: {
    int rc = sf_wake(a->addr, a->val, UINT32_MAX);
    return rc == -2 ? fail(ENOSYS) : rc;
  }
  case EOM_FUTEX_WAKE_BITSET: {
    if (!a->val3)
      return fail(EINVAL);
    int rc = sf_wake(a->addr, a->val, a->val3);
    return rc == -2 ? fail(ENOSYS) : rc;
  }
  case EOM_FUTEX_REQUEUE:
  case EOM_FUTEX_CMP_REQUEUE: {
    uint32_t nr_requeue = (uint32_t)(uintptr_t)a->timeout;
    int rc = sf_requeue(a->addr, a->val, nr_requeue, a->addr2,
                        base == EOM_FUTEX_CMP_REQUEUE, a->val3);
    return rc == -2 ? fail(ENOSYS) : rc;
  }
  case EOM_FUTEX_WAKE_OP: {
    uint32_t nr_wake2 = (uint32_t)(uintptr_t)a->timeout;
    int rc = sf_wake_op(a->addr, a->val, nr_wake2, a->addr2, a->val3);
    return rc == -2 ? fail(ENOSYS) : rc;
  }
  default:
    return fail(ENOSYS);
  }
}

int eom_shared_futex(uint32_t *addr, int op, uint32_t val,
                     const struct timespec *timeout, int mask) {
  struct eom_shared_futex_args a = {addr, op, val, timeout, NULL, (uint32_t)mask};
  return eom_shared_futex_ex(&a);
}
