/* Linux futex emulation on host pthreads. */
#include "threading.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#if defined(__APPLE__) && defined(__aarch64__)
/* Darwin's real kernel futex for process-local addresses: an atomic
 * compare-and-wait without the user-space condvar queue. Mixed safely with
 * the queue below because every waker signals both. */
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t flags);
#define EOM_UL_COMPARE_AND_WAIT 1u
#define EOM_ULF_WAKE_ALL 0x100u
/* ulock returns 0, a positive errno or -1 with errno set depending on the
 * libsyscall build; normalize all of them. */
static int ulock_errno(int r) {
  int e = r == -1 ? errno : r;
  e = e < 0 ? -e : e;
  /* Darwin errno numbers differ from the Linux ABI the guest expects. */
  switch (e) {
  case EAGAIN: return 11;
  case ETIMEDOUT: return 110;
  case EINTR: return 4;
  case EFAULT: return 14;
  case EINVAL: return 22;
  case ENOMEM: return 12;
  default: return e;
  }
}
#endif

typedef struct waiter {
  uint64_t magic_head;
  uint32_t *addr;
  uint32_t mask;
  uintptr_t tid_hint;
  int woken;
  int interrupted;
  unsigned seq;
  pthread_cond_t cond;
  struct waiter *next;
  uint64_t magic_tail;
} waiter_t;
#define WAITER_MAGIC 0x5741495445523138ULL
static int waiter_ok(const waiter_t *w) {
  if (w->magic_head == WAITER_MAGIC && w->magic_tail == WAITER_MAGIC)
    return 1;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[WAITER] CORRUPT %p head=%#llx tail=%#llx\n", (void *)w,
            (unsigned long long)w->magic_head,
            (unsigned long long)w->magic_tail);
  return 0;
}
/* Innermost futex wait of this thread: a signal handler running nested on
 * the same thread marks it interrupted, like a Linux futex returns EINTR. */
static __thread waiter_t *current_waiter;
static __thread uintptr_t futex_caller, futex_guest_sp;
static __thread int futex_tid;
void elf_futex_set_caller(uintptr_t pc, uintptr_t sp, int tid) {
  futex_caller = pc;
  futex_guest_sp = sp;
  futex_tid = tid;
}
/* Resolve the module name at runtime: the standalone threading unit test
 * does not link the loader. */
static const char *caller_module(uintptr_t pc, uintptr_t *off) {
  typedef const char *(*modname_fn)(uintptr_t, uintptr_t *);
  modname_fn fn = (modname_fn)dlsym(RTLD_DEFAULT, "eom_module_name");
  return fn && pc ? fn(pc, off) : NULL;
}

/* A single queue lock also makes cross-address requeue atomic. The condition
 * belongs to the waiter, not to a hash bucket shared by unrelated addresses. */
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
/* Watchpoint armed on demand by the futex watchdog: shared by all threads. */
int g_hw_watch_global_on;
uintptr_t g_hw_watch_global_at;
static waiter_t *waiters;
static unsigned next_waiter_seq;
/* A guest signal handler runs on the interrupted host thread and may call
 * futex itself (fish's SIGCHLD handler posts to a condvar). queue_depth is
 * non-zero while this thread holds queue_lock: a reentrant WAIT must not
 * sleep and a reentrant WAKE only proceeds if it can take the lock with a
 * trylock (the outer frame is normally inside cond_wait, which releases
 * it). */
static __thread int queue_depth;

static pthread_once_t queue_once=PTHREAD_ONCE_INIT;
static void queue_prepare(void){pthread_mutex_lock(&queue_lock);}
static void queue_parent(void){pthread_mutex_unlock(&queue_lock);}
static void queue_child(void){
  /* Only the forking thread survives. Never traverse parent waiters. */
  waiters=NULL;
  queue_depth=0;
  pthread_mutex_unlock(&queue_lock);
}
static void queue_setup(void){pthread_atfork(queue_prepare,queue_parent,queue_child);}
void elf_threading_init(void){pthread_once(&queue_once,queue_setup);}

static int valid_time(const struct timespec *t) {
  return t->tv_sec >= 0 && t->tv_nsec >= 0 && t->tv_nsec < 1000000000L;
}

static int before(const struct timespec *a, const struct timespec *b) {
  return a->tv_sec < b->tv_sec ||
         (a->tv_sec == b->tv_sec && a->tv_nsec < b->tv_nsec);
}

static int add_time(struct timespec *a, const struct timespec *b) {
  time_t seconds;
  if (__builtin_add_overflow(a->tv_sec, b->tv_sec, &seconds))
    return -22;
  long nanos = a->tv_nsec + b->tv_nsec;
  if (nanos >= 1000000000L) {
    if (__builtin_add_overflow(seconds, (time_t)1, &seconds))
      return -22;
    nanos -= 1000000000L;
  }
  a->tv_sec = seconds;
  a->tv_nsec = nanos;
  return 0;
}

static struct timespec subtract_time(struct timespec a, struct timespec b) {
  a.tv_sec -= b.tv_sec;
  a.tv_nsec -= b.tv_nsec;
  if (a.tv_nsec < 0) {
    a.tv_sec--;
    a.tv_nsec += 1000000000L;
  }
  return a;
}

/* Convert guest timeouts into a deadline on the selected Linux clock. */
static int futex_deadline(int base, int op, const struct timespec *timeout,
                          clockid_t *clock, struct timespec *deadline) {
  if (!valid_time(timeout))
    return -22;
  *clock = (op & FUTEX_CLOCK_REALTIME) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
  *deadline = *timeout;
  if (base == FUTEX_WAIT) {
    if (clock_gettime(*clock, deadline) != 0)
      return -22;
    return add_time(deadline, timeout);
  }
  return 0;
}

static int wait_on_deadline(waiter_t *w, clockid_t clock,
                            const struct timespec *deadline) {
  if (!deadline)
    return pthread_cond_wait(&w->cond, &queue_lock);
  struct timespec now;
  if (clock_gettime(clock, &now) != 0)
    return EINVAL;
  if (!before(&now, deadline))
    return ETIMEDOUT;
#if defined(__APPLE__)
  if (clock == CLOCK_MONOTONIC) {
    struct timespec remaining = subtract_time(*deadline, now);
    return pthread_cond_timedwait_relative_np(&w->cond, &queue_lock, &remaining);
  }
  return pthread_cond_timedwait(&w->cond, &queue_lock, deadline);
#else
  /* The condition uses CLOCK_REALTIME by default on non-Darwin hosts. */
  if (clock == CLOCK_MONOTONIC) {
    struct timespec remaining = subtract_time(*deadline, now), abs;
    if (clock_gettime(CLOCK_REALTIME, &abs) || add_time(&abs, &remaining))
      return EINVAL;
    return pthread_cond_timedwait(&w->cond, &queue_lock, &abs);
  }
  return pthread_cond_timedwait(&w->cond, &queue_lock, deadline);
#endif
}

void eom_futex_interrupt(void) {
  /* Runs on the waiter's own thread, nested in its signal handler, so the
   * interrupted code cannot run concurrently with us: the flag needs no
   * lock. Only the condvar signal needs queue_lock, and if it is held we
   * interrupted elf_futex itself - its loop re-checks the flag before
   * sleeping. */
  waiter_t *w = current_waiter;
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[INT] interrupt waiter=%p\n", (void *)w);
  if (!w || !waiter_ok(w))
    return;
  w->interrupted = 1;
  int tl = pthread_mutex_trylock(&queue_lock);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[INT] waiter=%p trylock=%d\n", (void *)w, tl);
  if (tl == 0) {
    int sr = pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&queue_lock);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[INT] signal=%d\n", sr);
  }
}

static int wake_locked(uint32_t *addr, int count, uint32_t mask) {
  int n = 0;
  if (getenv("EOM_FUTEX_DEBUG"))
    fprintf(stderr, "[WF] wake addr=%p count=%d mask=%#x word=%u\n",
            (void *)addr, count, mask, addr ? *addr : 0);
  for (waiter_t *w = waiters; w && n < count; w = w->next) {
    if (getenv("EOM_FUTEX_DEBUG"))
      fprintf(stderr, "[WF]   waiter %p addr=%p mask=%#x woken=%d\n",
              (void *)w, (void *)w->addr, w->mask, w->woken);
    if (!w->woken && w->addr == addr && (w->mask & mask)) {
      w->woken = 1;
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[FW] wake addr=%p -> seq=%u th=%p\n", (void *)addr,
                w->seq, (void *)w->tid_hint);
      pthread_cond_signal(&w->cond);
      n++;
    }
  }
  return n;
}

int elf_futex(uint32_t *uaddr, int op, uint32_t val,
              const struct timespec *timeout, uintptr_t val2, int bitset) {
  elf_threading_init();
  if (!uaddr)
    return -14;
  if ((uintptr_t)uaddr & 3)
    return -22;
  int base = op & ~(FUTEX_CLOCK_REALTIME | FUTEX_WAIT_PRIVATE);
  if ((op & FUTEX_CLOCK_REALTIME) && base != FUTEX_WAIT_BITSET)
    return -38;
  uint32_t mask = (base == FUTEX_WAIT_BITSET || base == FUTEX_WAKE_BITSET)
                    ? (uint32_t)bitset : UINT32_MAX;
  if (!mask)
    return -22;
  if (base == FUTEX_WAIT || base == FUTEX_WAIT_BITSET) {
#if defined(__APPLE__) && defined(__aarch64__)
    /* Full-mask waits have plain wait semantics and map onto the kernel's
     * ulock, which cannot lose a wakeup. This is the default;
     * EOM_FUTEX_LEGACY restores the queue. Bitset masks stay on the queue.
     * Wakers signal both, so mixing is safe. */
    if (mask == UINT32_MAX && !timeout && getenv("EOM_FUTEX_ULOCK") &&
        !getenv("EOM_FUTEX_LEGACY")) {
      if (atomic_load((_Atomic uint32_t *)uaddr) != val)
        return -11; /* ulock's mismatch return is not EAGAIN */
      int r = __ulock_wait(EOM_UL_COMPARE_AND_WAIT, uaddr, val, 0);
      if (r == 0)
        return 0;
      return -ulock_errno(r);
    }
#endif
    clockid_t clock = CLOCK_MONOTONIC;
    struct timespec deadline, poll_deadline;
    int poll_ms = 0;
    {
      const char *pm = getenv("EOM_COND_POLL_MS");
      if (pm && base == FUTEX_WAIT_BITSET && !timeout)
        poll_ms = atoi(pm);
    }
    if (poll_ms > 0) {
      clock_gettime(CLOCK_MONOTONIC, &poll_deadline);
      poll_deadline.tv_sec += poll_ms / 1000;
      poll_deadline.tv_nsec += (long)(poll_ms % 1000) * 1000000L;
      if (poll_deadline.tv_nsec >= 1000000000L) {
        poll_deadline.tv_sec++;
        poll_deadline.tv_nsec -= 1000000000L;
      }
    }
    if (timeout) {
      int r = futex_deadline(base, op, timeout, &clock, &deadline);
      if (r)
        return r;
    }
    if (getenv("EOM_LOCK_REPAIR") && val == 0x80000000u) {
      /* INT_MIN alone is an impossible musl lock state: a holder always
       * stores at least INT_MIN+1. Release it and report a spurious wake. */
      uint32_t expect = (uint32_t)INT32_MIN;
      uint32_t before = __atomic_load_n(uaddr, __ATOMIC_RELAXED);
      int changed = __atomic_compare_exchange_n(uaddr, &expect, 0, 0,
                                                __ATOMIC_RELEASE,
                                                __ATOMIC_RELAXED);
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[REPAIR] before=%#x changed=%d after=%#x expect=%#x\n",
                before, changed, __atomic_load_n(uaddr, __ATOMIC_RELAXED),
                expect);
      return -11;
    }
    waiter_t w = { .magic_head = WAITER_MAGIC, .addr = uaddr,
                   .mask = mask, .magic_tail = WAITER_MAGIC };
    if (pthread_cond_init(&w.cond, NULL))
      return -12;
    if (queue_depth) {
      /* Reentrant wait from a signal handler: sleeping would need the
       * outer frame's lock. Report a spurious wakeup instead. */
      pthread_cond_destroy(&w.cond);
      return -11;
    }
    pthread_mutex_lock(&queue_lock);
    queue_depth = 1;
    int r = 0;
    if (atomic_load((_Atomic uint32_t *)uaddr) != val) {
      r = -11;
    } else {
      w.next = waiters;
      waiters = &w;
      w.seq = ++next_waiter_seq;
      w.tid_hint = (uintptr_t)pthread_self();
      current_waiter = &w;
      if (getenv("EOM_FUTEX_DEBUG")) {
        char tname[32] = {0};
        pthread_getname_np(pthread_self(), tname, sizeof(tname));
        fprintf(stderr,
                "[FW] wait tid=%d mtid=%u name=%s seq=%u addr=%p val=%u mem32=%u mem64=%#llx stk=%p\n",
                futex_tid, (unsigned)pthread_mach_thread_np(pthread_self()), tname,
                w.seq, (void *)uaddr, val, *(volatile uint32_t *)uaddr,
                (unsigned long long)*(volatile uint64_t *)((uintptr_t)uaddr & ~7ULL),
                (void *)pthread_get_stackaddr_np(pthread_self()));
      }
      int rechecked = 0;
      /* Optional watchdog: report a wait that stays queued, with the guest
       * call site, so a lock cycle can be identified. */
      struct timespec wd_deadline;
      int wd_armed = 0, wd_reported = 0;
      {
        const char *wds = getenv("EOM_FUTEX_WATCHDOG");
        if (wds && *wds > '0' && *wds <= '9') {
          clock_gettime(CLOCK_MONOTONIC, &wd_deadline);
          wd_deadline.tv_sec += atol(wds);
          wd_armed = 1;
        }
      }
      while (!w.woken) {
        if (w.interrupted) {
          r = -4; /* EINTR */
          break;
        }
        /* A reentrant signal handler may have consumed the wake between
         * our value check and this sleep; the kernel's wait is atomic
         * against that, so re-check the word once before blocking. */
        if (!rechecked) {
          rechecked = 1;
          if (atomic_load((_Atomic uint32_t *)uaddr) != val) {
            r = -11;
            break;
          }
        }
        if (getenv("EOM_FUTEX_DEBUG"))
          fprintf(stderr, "[WF] sleep tid=%d th=%#lx addr=%p val=%u mask=%#x\n", futex_tid,
                  (unsigned long)pthread_self(), (void *)uaddr, val, mask);
        int err;
        if (wd_armed && !wd_reported) {
          err = wait_on_deadline(&w, CLOCK_MONOTONIC, &wd_deadline);
          if (!w.woken && err == ETIMEDOUT) {
            uintptr_t off = 0;
            const char *mod = caller_module(futex_caller, &off);
            fprintf(stderr,
                    "[FUTEX-WD] th=%#lx addr=%p val=%u mask=%#x caller=%s+%#llx\n",
                    (unsigned long)pthread_self(), (void *)uaddr, val, mask,
                    mod ? mod : "?", (unsigned long long)off);
            /* Memory around the lock word, clamped to its own page. */
            uintptr_t pg = (uintptr_t)uaddr & ~(uintptr_t)0xfff;
            uintptr_t start = (uintptr_t)uaddr > pg + 32 ? (uintptr_t)uaddr - 32 : pg;
            uintptr_t end = (uintptr_t)uaddr + 64;
            if (end > pg + 0x1000)
              end = pg + 0x1000;
            fprintf(stderr, "[FUTEX-WD]   mem %#lx:", (unsigned long)start);
            for (uintptr_t a = start; a + 8 <= end; a += 8)
              fprintf(stderr, " %016llx", (unsigned long long)*(volatile uint64_t *)a);
            fprintf(stderr, "\n");
            /* TP points at musl's __pthread: addr - TP names the field. */
            typedef uintptr_t (*shadow_tp_fn)(uint64_t *);
            shadow_tp_fn stp = (shadow_tp_fn)dlsym(RTLD_DEFAULT, "eom_shadow_tp");
            uintptr_t tp = stp ? stp(NULL) : 0;
            fprintf(stderr, "[FUTEX-WD]   tp=%#lx delta=%#lx", (unsigned long)tp,
                    (unsigned long)(tp ? (uintptr_t)uaddr - tp : 0));
            for (uintptr_t a = start; a + 8 <= end; a += 8) {
              uint64_t q = *(volatile uint64_t *)a;
              for (int half = 0; half < 2; half++) {
                uintptr_t v = (uintptr_t)(half ? q >> 32 : q & 0xffffffffu);
                uintptr_t moff = 0;
                const char *m = v > 0x10000 ? caller_module(v, &moff) : NULL;
                if (m)
                  fprintf(stderr, " [%+#lx]=%s+%#llx", (long)(a - (uintptr_t)uaddr) + half * 4,
                          m, (unsigned long long)moff);
              }
            }
            fprintf(stderr, "\n");
            /* Guest return addresses on the waiting thread's stack. */
            if (futex_guest_sp > 0x10000) {
              fprintf(stderr, "[FUTEX-WD]   guest stack:");
              int hits = 0;
              for (int k = 0; k < 1024 && hits < 14; k++) {
                uintptr_t v = *(volatile uintptr_t *)(futex_guest_sp + (uintptr_t)k * 8);
                uintptr_t moff = 0;
                const char *m = v > 0x10000 ? caller_module(v, &moff) : NULL;
                if (m) {
                  fprintf(stderr, " %s+%#llx", m, (unsigned long long)moff);
                  hits++;
                }
              }
              fprintf(stderr, "\n");
            }
#if defined(__aarch64__) || defined(__arm64__)
            /* On-demand hardware watchpoint: the next writer of this lock
             * word (any thread) is caught with pc/module by the SIGTRAP
             * handler. This is how the origin of a corrupted lock is found. */
            if (getenv("EOM_HW_WATCH_WD")) {
              typedef int (*hw_watch_all_fn)(uintptr_t);
              hw_watch_all_fn hwa =
                  (hw_watch_all_fn)dlsym(RTLD_DEFAULT, "eom_hw_watch_all");
              extern int g_hw_watch_global_on;
              extern uintptr_t g_hw_watch_global_at;
              /* Optional floor on the lock word: target a heavily contended
               * lock instead of the first stuck waiter. */
              const char *mn = getenv("EOM_HW_WATCH_WD_MIN");
              unsigned minv = mn ? (unsigned)strtoul(mn, NULL, 0) : 0;
              if (hwa && !g_hw_watch_global_on && val >= minv &&
                  hwa((uintptr_t)uaddr) == 0) {
                g_hw_watch_global_at = (uintptr_t)uaddr;
                g_hw_watch_global_on = 1;
                fprintf(stderr, "[FUTEX-WD]   hw watchpoint armed at %p (val=%u)\n",
                        (void *)uaddr, val);
              }
            }
#endif
            wd_reported = 1;
          }
        } else {
          err = wait_on_deadline(
              &w, clock, timeout ? &deadline : poll_ms > 0 ? &poll_deadline : NULL);
        }
        if (!w.woken && err == ETIMEDOUT && poll_ms > 0) {
          /* Condvar waits are idempotent loops: report a spurious wakeup so
           * a lost notification cannot block the guest forever. */
          r = 0;
          break;
        }
        if (getenv("EOM_FUTEX_DEBUG") && !w.woken)
          fprintf(stderr, "[WF] wait th=%#lx addr=%p val=%u mask=%#x err=%d\n",
                  (unsigned long)pthread_self(), (void *)uaddr, val, mask, err);
        waiter_ok(&w);
        if (w.interrupted && !w.woken) {
          r = -4; /* EINTR: a signal handler ran during the wait */
          break;
        }
        if (!w.woken && err) {
          r = err == ETIMEDOUT ? -110 : -22;
          break;
        }
      }
      current_waiter = NULL;
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[FW] done seq=%u r=%d woken=%d intr=%d\n", w.seq, r,
                w.woken, w.interrupted);
      waiter_t **p = &waiters;
      while (*p && *p != &w)
        p = &(*p)->next;
      if (*p == &w)
        *p = w.next;
    }
    queue_depth = 0;
    pthread_mutex_unlock(&queue_lock);
    pthread_cond_destroy(&w.cond);
    return r;
  }
  if (base == FUTEX_WAKE || base == FUTEX_WAKE_BITSET) {
    /* The kernel takes an int: a negative count wakes everyone (musl's
     * __wake passes -1 for "all"). */
    int wake_count = (int32_t)val;
    if (wake_count < 0)
      wake_count = INT32_MAX;
    if (getenv("EOM_SKIP_FUTEX_WAKE"))
      return 0; /* diagnostic: wake without touching the queue */
    int ulock_woken = 0;
#if defined(__APPLE__) && defined(__aarch64__)
    /* Any nonzero bitset mask matches a full-mask ulock waiter, so always
     * signal the kernel waiters too. */
    if (!getenv("EOM_FUTEX_LEGACY")) {
      if (wake_count >= INT32_MAX) {
        if (__ulock_wake(EOM_UL_COMPARE_AND_WAIT, uaddr, EOM_ULF_WAKE_ALL) == 0)
          ulock_woken = 1;
      } else {
        while (ulock_woken < wake_count &&
               __ulock_wake(EOM_UL_COMPARE_AND_WAIT, uaddr, 0) == 0)
          ulock_woken++;
      }
      wake_count -= ulock_woken;
      if (wake_count <= 0)
        return ulock_woken;
    }
#endif
    if (queue_depth) {
      /* Reentrant wake: only possible from the outer wait's cond_wait,
       * where the lock is free. If it is not free, skip the wake instead
       * of deadlocking. */
      if (pthread_mutex_trylock(&queue_lock))
        return 0;
      int n = wake_locked(uaddr, wake_count, mask);
      pthread_mutex_unlock(&queue_lock);
      return n + ulock_woken;
    }
    pthread_mutex_lock(&queue_lock);
    queue_depth = 1;
    int n = wake_locked(uaddr, wake_count, mask);
    queue_depth = 0;
    pthread_mutex_unlock(&queue_lock);
    return n + ulock_woken;
  }
  if (base == FUTEX_REQUEUE || base == FUTEX_CMP_REQUEUE) {
    uint32_t *dst = (uint32_t *)val2;
    uintptr_t count = (uintptr_t)timeout;
    if (!dst)
      return -14;
    if (((uintptr_t)dst & 3) || dst == uaddr ||
        val > INT32_MAX || count > INT32_MAX)
      return -22;
    pthread_mutex_lock(&queue_lock);
    if (base == FUTEX_CMP_REQUEUE &&
        atomic_load((_Atomic uint32_t *)uaddr) != (uint32_t)bitset) {
      pthread_mutex_unlock(&queue_lock);
      return -11;
    }
    int n = wake_locked(uaddr, (int)val, UINT32_MAX);
    for (waiter_t *w = waiters; w && count && n < INT32_MAX; w = w->next) {
      if (!w->woken && w->addr == uaddr) {
        w->addr = dst;
        count--;
        n++;
      }
    }
    pthread_mutex_unlock(&queue_lock);
#if defined(__APPLE__) && defined(__aarch64__)
    /* ulock waiters cannot be requeued: wake them spuriously; condvar
     * waits re-check their predicate and wait again. */
    if (!getenv("EOM_FUTEX_LEGACY") &&
        __ulock_wake(EOM_UL_COMPARE_AND_WAIT, uaddr, EOM_ULF_WAKE_ALL) == 0)
      n++;
#endif
    return n;
  }
  return -38;
}

int elf_mutex_lock(uint32_t *m) {
  uint32_t c = 0;
  if (atomic_compare_exchange_strong((_Atomic uint32_t *)m, &c, 1))
    return 0;
  while (atomic_exchange((_Atomic uint32_t *)m, 2) != 0) {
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
  return -16;
}

int elf_mutex_unlock(uint32_t *m) {
  if (atomic_exchange((_Atomic uint32_t *)m, 0) == 2)
    elf_futex(m, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0);
  return 0;
}

int elf_cond_wait(uint32_t *cond, uint32_t *mutex,
                  const struct timespec *abstime) {
  uint32_t seq = atomic_load((_Atomic uint32_t *)cond);
  elf_mutex_unlock(mutex);
  int op = FUTEX_WAIT_BITSET | FUTEX_WAIT_PRIVATE | FUTEX_CLOCK_REALTIME;
  int r = elf_futex(cond, op, seq, abstime, 0, -1);
  int lock_r = elf_mutex_lock(mutex);
  return lock_r ? lock_r : (r == -11 ? 0 : r);
}

int elf_cond_signal(uint32_t *cond) {
  atomic_fetch_add((_Atomic uint32_t *)cond, 1);
  return elf_futex(cond, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0);
}

int elf_cond_broadcast(uint32_t *cond) {
  atomic_fetch_add((_Atomic uint32_t *)cond, 1);
  return elf_futex(cond, FUTEX_WAKE_PRIVATE, INT32_MAX, NULL, 0, 0);
}
