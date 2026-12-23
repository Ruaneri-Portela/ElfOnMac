/* Linux futex emulation on host pthreads. */
#include "eom/threading.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#if defined(__APPLE__) && defined(__aarch64__)
/* Darwin's real kernel futex for process-local addresses: an atomic
 * compare-and-wait without the user-space condvar queue. Mixed safely with
 * the queue below because every waker signals both. */
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
/* Nanosecond timeout (measured on this host); weak so older systems fall
 * back to the condvar queue for timed waits. */
extern int __ulock_wait2(uint32_t operation, void *addr, uint64_t value, uint64_t timeout_ns,
                         uint64_t value2) __attribute__((weak_import));
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t flags);
#define EOM_UL_COMPARE_AND_WAIT 1u
#define EOM_ULF_WAKE_ALL 0x100u
/* The waiter list sleeps on a per-waiter ulock word: a wake is a value
 * stored in memory that the kernel checks atomically with the sleep, so a
 * signal handler (which can run between the last flag check and the sleep)
 * cannot lose the interrupt. The condvar below stays for other hosts. */
#define EOM_WAITER_ULOCK 1
/* ulock returns 0, a positive errno or -1 with errno set depending on the
 * libsyscall build; normalize all of them. */
static int ulock_errno(int r) {
  int e = r == -1 ? errno : r;
  e = e < 0 ? -e : e;
  /* Darwin errno numbers differ from the Linux ABI the guest expects. */
  switch (e) {
  case EAGAIN: return 11;
  /* A value mismatch (EEXIST), a raced wake (ENOENT) or a wake losing the
   * race with the kernel bookkeeping (EPERM) are all spurious futex
   * wakeups: the caller re-checks its condition. Linux futex never fails a
   * wait with them. */
  case EEXIST:
  case ENOENT:
  case EPERM: return 11;
  case ETIMEDOUT: return 110;
  case EINTR: return 4;
  case EFAULT: return 14;
  case EINVAL: return 22;
  case ENOMEM: return 12;
  default: return e;
  }
}
#endif

static double eom_dbg_t(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

typedef struct waiter {
  uint64_t magic_head;
  uint32_t *addr;
  uint32_t mask;
  uintptr_t tid_hint;
  int guest_tid; /* Linux tid of the waiting thread */
  int woken;
  int interrupted;
  uint64_t sleep_start; /* monotonic ns when the host wait begins (diagnostic) */
  uint64_t intr_at;     /* monotonic ns of the interrupt wake (diagnostic) */
  unsigned seq;
  pthread_cond_t cond;
  uint32_t wake; /* ulock wake word (EOM_WAITER_ULOCK) */
  struct waiter *next;
  struct waiter *group; /* leader of an atomic waitv registration, or NULL */
  unsigned vector_index;
  int selected; /* leader: selected vector index, protected by queue_lock */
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
/* A guest signal handler ran while no futex wait was queued yet (the syscall
 * hook was still setting up). On Linux that signal would have redirected the
 * cp-asm to __cp_cancel; here the interrupted hook has no waiter to mark, so
 * remember the interrupt for the wait that is about to be queued. */
static __thread int futex_interrupt_pending;
static __thread uintptr_t futex_caller, futex_guest_sp, futex_guest_fp;
static __thread int futex_tid;
void elf_futex_set_caller(uintptr_t pc, uintptr_t sp, int tid) {
  futex_caller = pc;
  futex_guest_sp = sp;
  futex_tid = tid;
}
void elf_futex_set_frame(uintptr_t fp) { futex_guest_fp = fp; }
void elf_futex_set_tid(int tid) { futex_tid = tid; }
/* Resolve the module name at runtime: the standalone threading unit test
 * does not link the loader. */
static const char *caller_module(uintptr_t pc, uintptr_t *off) {
  typedef const char *(*modname_fn)(uintptr_t, uintptr_t *);
  modname_fn fn = (modname_fn)dlsym(RTLD_DEFAULT, "eom_module_name");
  return fn && pc ? fn(pc, off) : NULL;
}

/* Walk the guest x29 chain looking for module+offset `want` (diagnostic). */
static int bt_has(const char *want) {
  if (futex_guest_sp <= 0x10000 || futex_guest_fp < futex_guest_sp ||
      futex_guest_fp >= futex_guest_sp + (1ULL << 23))
    return 0;
  uintptr_t fp = futex_guest_fp;
  for (int d = 0; d < 16 && fp >= futex_guest_sp && fp < futex_guest_sp + (1ULL << 23); d++) {
    uintptr_t prev = *(volatile uintptr_t *)fp;
    uintptr_t ret = *(volatile uintptr_t *)(fp + 8);
    uintptr_t mo = 0;
    const char *m = ret > 0x10000 ? caller_module(ret - 4, &mo) : NULL;
    if (m) {
      char buf[256];
      snprintf(buf, sizeof buf, "%s+0x%llx", m, (unsigned long long)mo);
      if (!strcmp(buf, want))
        return 1;
    }
    if (prev <= fp)
      break;
    fp = prev;
  }
  return 0;
}

/* Guest backtrace of the waiting thread: the x29 chain when the saved frame
 * gives a plausible one, otherwise a scan of the guest stack. */
static void print_guest_bt(const char *tag, int max) {
  if (futex_guest_sp > 0x10000 && futex_guest_fp >= futex_guest_sp &&
      futex_guest_fp < futex_guest_sp + (1ULL << 23)) {
    fprintf(stderr, "%s fp:", tag);
    uintptr_t fp = futex_guest_fp;
    for (int d = 0; d < 16 && fp >= futex_guest_sp && fp < futex_guest_sp + (1ULL << 23); d++) {
      uintptr_t prev = *(volatile uintptr_t *)fp;
      uintptr_t ret = *(volatile uintptr_t *)(fp + 8);
      uintptr_t mo = 0;
      const char *m = ret > 0x10000 ? caller_module(ret - 4, &mo) : NULL;
      if (m)
        fprintf(stderr, " %s+%#llx", m, (unsigned long long)mo);
      if (prev <= fp)
        break;
      fp = prev;
    }
    fprintf(stderr, "\n");
    return;
  }
  if (futex_guest_sp <= 0x10000)
    return;
  fprintf(stderr, "%s stack:", tag);
  int hits = 0;
  for (int k = 0; k < 1024 && hits < max; k++) {
    uintptr_t v = *(volatile uintptr_t *)(futex_guest_sp + (uintptr_t)k * 8);
    uintptr_t mo = 0;
    const char *m = v > 0x10000 ? caller_module(v, &mo) : NULL;
    if (m) {
      fprintf(stderr, " %s+%#llx", m, (unsigned long long)mo);
      hits++;
    }
  }
  fprintf(stderr, "\n");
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
/* Physical ownership of queue_lock: 0 while the thread sleeps on its wake
 * word (the lock is released for the sleep), 1 otherwise. The cleanup
 * handler consults it because a guest thread exit can unwind the wait. */
static __thread int queue_physical;
/* A guest thread can be cancelled (Firefox cancels media threads) while it
 * waits inside elf_futex. Cancellation unwinds through the wait, so the
 * queue lock and the waiter entry must be released by a cleanup handler;
 * otherwise every later futex operation in the process deadlocks. */
static int waiter_woken(const waiter_t *w) {
  const waiter_t *leader = w->group ? w->group : w;
  return __atomic_load_n(&leader->woken, __ATOMIC_ACQUIRE);
}
static void futex_wait_cleanup(void *arg) {
  waiter_t *w = arg;
  /* On the ulock path the lock is released while sleeping, so it may or may
   * not be held when a guest thread exit unwinds this frame. */
  if (!queue_physical)
    pthread_mutex_lock(&queue_lock);
  if (w) {
    waiter_t **p = &waiters;
    while (*p && *p != w)
      p = &(*p)->next;
    if (*p == w)
      *p = w->next;
    if (current_waiter == w) current_waiter = NULL;
  }
  queue_depth = 0;
  queue_physical = 0;
  pthread_mutex_unlock(&queue_lock);
}

static pthread_once_t queue_once=PTHREAD_ONCE_INIT;
static void queue_prepare(void){pthread_mutex_lock(&queue_lock);}
static void queue_parent(void){pthread_mutex_unlock(&queue_lock);}
static void queue_child(void){
  /* Only the forking thread survives. Never traverse parent waiters. */
  waiters=NULL;
  queue_depth=0;
  queue_physical=0;
  current_waiter=NULL;
  futex_interrupt_pending=0;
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

#ifndef EOM_WAITER_ULOCK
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
#endif /* !EOM_WAITER_ULOCK */

/* Wake one waiter. The wake word is stored before the kernel wake: a sleep
 * that races with it observes the value and returns instead of parking. */
static void waiter_signal(waiter_t *w) {
  if (w->group) w = w->group;
#if defined(EOM_WAITER_ULOCK)
  __atomic_store_n(&w->wake, 1u, __ATOMIC_RELEASE);
  __ulock_wake(EOM_UL_COMPARE_AND_WAIT, &w->wake, 0);
#else
  pthread_cond_signal(&w->cond);
#endif
}

static int sleep_on(waiter_t *w, clockid_t clock, const struct timespec *deadline) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  w->sleep_start = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
#ifdef EOM_WAITER_ULOCK
  uint64_t ns = 0;
  if (deadline) {
    if (clock_gettime(clock, &now) != 0) {
      w->sleep_start = 0;
      return EINVAL;
    }
    if (!before(&now, deadline)) {
      w->sleep_start = 0;
      return ETIMEDOUT;
    }
    struct timespec rem = subtract_time(*deadline, now);
    ns = (uint64_t)rem.tv_sec * 1000000000ull + (uint64_t)rem.tv_nsec;
    if (!ns)
      ns = 1;
  }
  /* The guest-visible lock is released for the sleep; a wake stores the wake
   * word first, so the kernel either sees it before sleeping or delivers it. */
  queue_physical = 0;
  pthread_mutex_unlock(&queue_lock);
  int r;
  if (__ulock_wait2) {
    r = __ulock_wait2(EOM_UL_COMPARE_AND_WAIT, &w->wake, 0, ns, 0);
  } else {
    uint64_t us = deadline ? (ns + 999) / 1000 : 0;
    if (us > UINT32_MAX)
      us = UINT32_MAX;
    r = __ulock_wait(EOM_UL_COMPARE_AND_WAIT, &w->wake, 0, (uint32_t)us);
  }
  pthread_mutex_lock(&queue_lock);
  queue_physical = 1;
  w->sleep_start = 0;
  if (r == 0)
    return 0;
  switch (ulock_errno(r)) {
  case 110:
    return ETIMEDOUT;
  case 4:
    return EINTR;
  case 11:
    return 0; /* value changed: the wake is already recorded */
  default:
    return EINVAL;
  }
#else
  int r = wait_on_deadline(w, clock, deadline);
  w->sleep_start = 0;
  return r;
#endif
}

void eom_futex_interrupt(void) {
  /* Runs on the waiter's own thread, nested in a signal handler: everything
   * here must be async-signal-safe. No getenv/stdio (libsystem's getenv
   * takes a lock the interrupted code may hold), no queue_lock (the
   * interrupted code may hold it). The waiter's wake word is private to
   * this wait and still alive here (the handler interrupts the wait
   * itself); its store is checked atomically with the sleep, so the wake
   * cannot be lost even if it lands before the waiter sleeps. */
  waiter_t *w = current_waiter;
  if (!w || w->magic_head != WAITER_MAGIC || w->magic_tail != WAITER_MAGIC) {
    /* Signal handler ran before the futex wait queued itself: the wait is
     * about to start and would otherwise sleep through the cancellation. */
    futex_interrupt_pending = 1;
    return;
  }
  struct timespec inow;
  clock_gettime(CLOCK_MONOTONIC, &inow);
  w->intr_at = (uint64_t)inow.tv_sec * 1000000000ull + (uint64_t)inow.tv_nsec;
  __atomic_store_n(&w->interrupted, 1, __ATOMIC_RELEASE);
  waiter_signal(w);
}

int eom_futex_cancel_tid(int tid) {
  /* Called from the thread that sends musl's cancellation signal to another
   * thread. On Linux the target's futex returns EINTR on that delivery; here
   * the SIGEMT carrier can be masked (musl blocks SIGCANCEL after the first
   * delivery), so the wait is interrupted directly. Returns the number of
   * waiters marked. */
  elf_threading_init();
  int n = 0;
  pthread_mutex_lock(&queue_lock);
  for (waiter_t *w = waiters; w; w = w->next) {
    waiter_t *leader = w->group ? w->group : w;
    if (!waiter_woken(w) && !__atomic_load_n(&leader->interrupted, __ATOMIC_ACQUIRE) &&
        w->guest_tid == tid) {
      w = leader;
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      w->intr_at = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
      __atomic_store_n(&w->interrupted, 1, __ATOMIC_RELEASE);
      waiter_signal(w);
      n++;
      break; /* the innermost wait of that thread */
    }
  }
  pthread_mutex_unlock(&queue_lock);
  return n;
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
    if (!waiter_woken(w) && w->addr == addr && (w->mask & mask)) {
      waiter_t *leader = w->group ? w->group : w;
      if (w->group) leader->selected = (int)w->vector_index;
      __atomic_store_n(&leader->woken, 1, __ATOMIC_RELEASE);
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[FW] wake addr=%p -> seq=%u th=%p\n", (void *)addr,
                w->seq, (void *)w->tid_hint);
      waiter_signal(w);
      n++;
    }
  }
  return n;
}

/* Ha waiters de verdade nesta palavra? O bit FUTEX_WAITERS pode ficar
 * obsoleto: um waiter que adquire o lock o preserva enquanto houver outros. */
int elf_futex_waiters(uint32_t *addr) {
  elf_threading_init();
  if (queue_depth) {
    /* Handlers de sinal rodam no meio de um wait desta thread. */
    if (pthread_mutex_trylock(&queue_lock))
      return 1; /* conservador */
  } else {
    pthread_mutex_lock(&queue_lock);
  }
  int found = 0;
  for (waiter_t *w = waiters; w; w = w->next)
    if (w->addr == addr && !waiter_woken(w)) {
      found = 1;
      break;
    }
  pthread_mutex_unlock(&queue_lock);
  return found;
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
    /* Every waiter must be registered in the same queue: direct address
     * ulock waiters cannot be counted, selected or requeued reliably.
     * sleep_on still uses a kernel ulock on each private wake word. */
    clockid_t clock = CLOCK_MONOTONIC;
    struct timespec deadline, poll_deadline;
    int poll_ms = 0;
    {
      /* Condvar waits can miss a notification or a timeout under emulation;
       * a bounded poll turns that into a retry (spurious wakeups are legal)
       * instead of a hang. Opt-in: it wakes every waiter periodically, which
       * is only worth it while debugging a hang.
       */
      const char *pm = getenv("EOM_COND_POLL_MS");
      if (pm)
        poll_ms = atoi(pm);
      /* Diagnostic bisect: poll only the waits whose guest backtrace
       * contains this module+offset. */
      const char *pc = getenv("EOM_COND_POLL_CALLER");
      if (pc && *pc && !bt_has(pc))
        poll_ms = 0;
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
      if (poll_ms > 0) {
        /* Cap the wait so a lost timeout also recovers: the caller sees a
         * spurious wakeup and re-waits with its own deadline. */
        struct timespec now, cap;
        if (!clock_gettime(clock, &now)) {
          cap = now;
          cap.tv_sec += poll_ms / 1000;
          cap.tv_nsec += (long)(poll_ms % 1000) * 1000000L;
          if (cap.tv_nsec >= 1000000000L) {
            cap.tv_sec++;
            cap.tv_nsec -= 1000000000L;
          }
          if (before(&cap, &deadline))
            deadline = cap;
        }
      }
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
                   .mask = mask, .guest_tid = futex_tid,
                   .magic_tail = WAITER_MAGIC };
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
    queue_physical = 1;
    int r = 0;
    /* Cancellation while queued: release the lock and the waiter entry. */
    pthread_cleanup_push(futex_wait_cleanup, &w);
    if (atomic_load((_Atomic uint32_t *)uaddr) != val) {
      r = -11;
    } else {
      w.next = waiters;
      waiters = &w;
      w.seq = ++next_waiter_seq;
      w.tid_hint = (uintptr_t)pthread_self();
      current_waiter = &w;
      if (futex_interrupt_pending) {
        /* A handler ran between the guest's cancel check and this queue
         * insertion; report the wait as interrupted instead of parking. */
        futex_interrupt_pending = 0;
        __atomic_store_n(&w.interrupted, 1, __ATOMIC_RELEASE);
        if (getenv("EOM_FUTEX_DEBUG"))
          fprintf(stderr, "[FW] pending interrupt consumed seq=%u addr=%p\n", w.seq,
                  (void *)uaddr);
      }
      if (getenv("EOM_FUTEX_DEBUG")) {
        char tname[32] = {0};
        pthread_getname_np(pthread_self(), tname, sizeof(tname));
        sigset_t hmask;
        pthread_sigmask(SIG_SETMASK, NULL, &hmask);
        fprintf(stderr,
                "[FW t=%.3f] wait tid=%d mtid=%u main=%d name=%s seq=%u addr=%p val=%u mem32=%u mem64=%#llx hostmask=%#x to_ms=%lld stk=%p\n",
                eom_dbg_t(), futex_tid, (unsigned)pthread_mach_thread_np(pthread_self()),
                pthread_main_np(), tname, w.seq, (void *)uaddr, val, *(volatile uint32_t *)uaddr,
                (unsigned long long)*(volatile uint64_t *)((uintptr_t)uaddr & ~7ULL),
                (unsigned)*(unsigned int *)&hmask,
                ({ long long _tm = -1; if (timeout) { struct timespec _n; clock_gettime(clock, &_n); _tm = (long long)(deadline.tv_sec - _n.tv_sec) * 1000 + (deadline.tv_nsec - _n.tv_nsec) / 1000000; } _tm; }),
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
      while (!__atomic_load_n(&w.woken, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&w.interrupted, __ATOMIC_ACQUIRE)) {
          if (getenv("EOM_FUTEX_DEBUG"))
            fprintf(stderr,
                    "[FW t=%.3f] interrupted tid=%d seq=%u addr=%p sleep_start=%llu intr_at=%llu\n",
                    eom_dbg_t(), futex_tid, w.seq, (void *)uaddr,
                    (unsigned long long)w.sleep_start, (unsigned long long)w.intr_at);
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
          fprintf(stderr, "[WF t=%.3f] sleep tid=%d th=%#lx addr=%p val=%u mask=%#x\n", eom_dbg_t(),
                  futex_tid, (unsigned long)pthread_self(), (void *)uaddr, val, mask);
        int err;
        if (wd_armed && !wd_reported) {
          err = sleep_on(&w, CLOCK_MONOTONIC, &wd_deadline);
          if (!w.woken && err == ETIMEDOUT) {
            uintptr_t off = 0;
            const char *mod = caller_module(futex_caller, &off);
            fprintf(stderr,
                    "[FUTEX-WD] pid=%d tid=%d th=%#lx main=%d addr=%p val=%u mask=%#x seq=%u woken=%d intr=%d intr_since_sleep_ms=%lld caller=%s+%#llx pc=%#lx sp=%#lx\n",
                    (int)getpid(), futex_tid, (unsigned long)pthread_self(), pthread_main_np(), (void *)uaddr,
                    val, mask, w.seq, w.woken, w.interrupted,
                    w.sleep_start && w.intr_at
                        ? (long long)((w.intr_at - w.sleep_start) / 1000000)
                        : -1LL,
                    mod ? mod : "?", (unsigned long long)off,
                    (unsigned long)futex_caller, (unsigned long)futex_guest_sp);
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
            if (tp > 0x10000) {
              /* musl __pthread layout (TLS_ABOVE_TP, aarch64): tid at 0x20,
               * detach_state 0x28, cancel 0x2c, canceldisable 0x30. */
              const volatile int *pi = (const volatile int *)tp;
              const volatile unsigned char *pb = (const volatile unsigned char *)tp;
              fprintf(stderr, " tid=%d detach=%d cancel=%d cdisable=%d casync=%d", pi[8],
                      pi[10], pi[11], pb[0x30], pb[0x31]);
            }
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
            {
              /* If this is a join wait, addr is &t->detach_state: decode the
               * target thread (musl __pthread, TLS_ABOVE_TP aarch64). */
              const volatile int *t = (const volatile int *)((uintptr_t)uaddr - 0x28);
              const volatile unsigned char *tb = (const volatile unsigned char *)t;
              fprintf(stderr, "[FUTEX-WD]   at-0x28: tid=%d detach=%d cancel=%d cdisable=%d\n",
                      t[8], t[10], t[11], tb[0x30]);
            }
            /* Guest call chain of the waiting thread. */
            print_guest_bt("[FUTEX-WD]   guest", 14);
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
          err = sleep_on(&w, clock,
                         timeout ? &deadline : poll_ms > 0 ? &poll_deadline : NULL);
        }
        if (!w.woken && err == ETIMEDOUT && poll_ms > 0) {
          /* Condvar waits are idempotent loops: report a spurious wakeup so
           * a lost notification cannot block the guest forever. */
          if (getenv("EOM_POLL_DEBUG")) {
            uintptr_t off = 0;
            const char *mod = caller_module(futex_caller, &off);
            fprintf(stderr,
                    "[POLLDBG] tid=%d th=%#lx addr=%p val=%u now=%u to=%d caller=%s+%#llx\n",
                    futex_tid, (unsigned long)pthread_self(), (void *)uaddr, val,
                    *(volatile uint32_t *)uaddr, timeout != NULL, mod ? mod : "?",
                    (unsigned long long)off);
            print_guest_bt("[POLLDBG]  guest", 8);
          }
          r = 0;
          break;
        }
        if (getenv("EOM_FUTEX_DEBUG") && !w.woken)
          fprintf(stderr, "[WF] wait th=%#lx addr=%p val=%u mask=%#x err=%d\n",
                  (unsigned long)pthread_self(), (void *)uaddr, val, mask, err);
        waiter_ok(&w);
        if (__atomic_load_n(&w.interrupted, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&w.woken, __ATOMIC_ACQUIRE)) {
          r = -4; /* EINTR: a signal handler ran during the wait */
          break;
        }
        if (!__atomic_load_n(&w.woken, __ATOMIC_ACQUIRE) && err && err != EINTR) {
          r = err == ETIMEDOUT ? -110 : -22;
          break;
        }
      }
      current_waiter = NULL;
      if (getenv("EOM_FUTEX_DEBUG"))
        fprintf(stderr, "[FW t=%.3f] done seq=%u r=%d woken=%d intr=%d\n", eom_dbg_t(), w.seq,
                r, w.woken, w.interrupted);
    }
    /* Runs the cleanup: removes the waiter (if queued) and unlocks. */
    pthread_cleanup_pop(1);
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
    if (queue_depth) {
      /* Reentrant wake: only possible from the outer wait's cond_wait,
       * where the lock is free. If it is not free, skip the wake instead
       * of deadlocking. */
      if (pthread_mutex_trylock(&queue_lock))
        return 0;
      int n = wake_locked(uaddr, wake_count, mask);
      pthread_mutex_unlock(&queue_lock);
      return n;
    }
    pthread_mutex_lock(&queue_lock);
    queue_depth = 1;
    int n = wake_locked(uaddr, wake_count, mask);
    queue_depth = 0;
    pthread_mutex_unlock(&queue_lock);
    return n;
  }
  if (base == FUTEX_REQUEUE || base == FUTEX_CMP_REQUEUE) {
    uint32_t *dst = (uint32_t *)val2;
    uintptr_t count = (uintptr_t)timeout;
    if (!dst)
      return -14;
    if (((uintptr_t)dst & 3) || dst == uaddr ||
        val > INT32_MAX || count > INT32_MAX)
      return -22;
    if (queue_depth)
      return -11;
    pthread_mutex_lock(&queue_lock);
    queue_depth = 1;
    if (base == FUTEX_CMP_REQUEUE &&
        atomic_load((_Atomic uint32_t *)uaddr) != (uint32_t)bitset) {
      queue_depth = 0;
      pthread_mutex_unlock(&queue_lock);
      return -11;
    }
    int n = wake_locked(uaddr, (int)val, UINT32_MAX);
    for (waiter_t *w = waiters; w && count && n < INT32_MAX; w = w->next) {
      if (!waiter_woken(w) && w->addr == uaddr) {
        w->addr = dst;
        count--;
        n++;
      }
    }
    queue_depth = 0;
    pthread_mutex_unlock(&queue_lock);
    return n;
  }
  if (base == FUTEX_WAKE_OP) {
    /* futex(uaddr, WAKE_OP, nr_wake, nr_wake2, uaddr2, encoded):
     * atomically apply `encoded`'s operation to *uaddr2, wake nr_wake
     * waiters on uaddr, and - when the old *uaddr2 satisfies the encoded
     * comparison - wake nr_wake2 waiters on uaddr2. */
    uint32_t *uaddr2 = (uint32_t *)val2;
    int nr_wake2 = (int)(uintptr_t)timeout; /* the 4th argument is an int here */
    uint32_t enc = (uint32_t)bitset;
    if (!uaddr2)
      return -14;
    if ((uintptr_t)uaddr2 & 3)
      return -22;
    int fop = (int)(enc >> 28) & 7;
    int cmp = (int)(enc >> 24) & 15;
    int oparg = (int)(enc << 8) >> 20; /* sign-extended 12-bit */
    int cmparg = (int)(enc << 20) >> 20;
    if (fop > 4 || cmp > 5)
      return -38;
    if (nr_wake2 < 0)
      return -22;
    if (enc & (8U << 28)) { /* FUTEX_OP_OPARG_SHIFT: oparg is a shift */
      if (oparg < 0 || oparg > 31)
        return -22;
      oparg = (int32_t)(UINT32_C(1) << oparg);
    }
    if (queue_depth)
      return -11;
    pthread_mutex_lock(&queue_lock);
    queue_depth = 1;
    uint32_t oldval = __atomic_load_n(uaddr2, __ATOMIC_ACQUIRE);
    uint32_t newval;
    do {
    switch (fop) {
    case 0: newval = (uint32_t)oparg; break;              /* SET */
    case 1: newval = oldval + (uint32_t)oparg; break;     /* ADD */
    case 2: newval = oldval | (uint32_t)oparg; break;     /* OR */
    case 3: newval = oldval & ~(uint32_t)oparg; break;    /* ANDN */
    case 4: newval = oldval ^ (uint32_t)oparg; break;     /* XOR */
    default: queue_depth = 0; pthread_mutex_unlock(&queue_lock); return -38;
    }
    } while (!__atomic_compare_exchange_n(uaddr2, &oldval, newval, 1,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    int nr = (int32_t)val;
    if (nr < 0)
      nr = INT32_MAX;
    int n = wake_locked(uaddr, nr, UINT32_MAX);
    int cmp_ok;
    switch (cmp) {
    case 0: cmp_ok = oldval == (uint32_t)cmparg; break;           /* EQ */
    case 1: cmp_ok = oldval != (uint32_t)cmparg; break;           /* NE */
    case 2: cmp_ok = (int32_t)oldval < cmparg; break;             /* LT */
    case 3: cmp_ok = (int32_t)oldval <= cmparg; break;            /* LE */
    case 4: cmp_ok = (int32_t)oldval > cmparg; break;             /* GT */
    case 5: cmp_ok = (int32_t)oldval >= cmparg; break;            /* GE */
    default: cmp_ok = 0; break;
    }
    if (cmp_ok && nr_wake2 > 0)
      n += wake_locked(uaddr2, nr_wake2, UINT32_MAX);
    queue_depth = 0;
    pthread_mutex_unlock(&queue_lock);
    return n;
  }
  return -38;
}

/* A vector wait is one logical waiter with multiple queue registrations.
 * The first matching wake selects one index; other entries stop matching
 * immediately, even before the waiting pthread has regained queue_lock. */
struct waitv_scope { waiter_t *entries; waiter_t *previous; };
static void waitv_cleanup(void *arg) {
  struct waitv_scope *scope = arg;
  if (!queue_physical)
    pthread_mutex_lock(&queue_lock);
  waiter_t **p = &waiters;
  while (*p) {
    if ((*p)->group == scope->entries)
      *p = (*p)->next;
    else
      p = &(*p)->next;
  }
  current_waiter = scope->previous;
  queue_depth = 0;
  queue_physical = 0;
  pthread_mutex_unlock(&queue_lock);
  pthread_cond_destroy(&scope->entries[0].cond);
  free(scope->entries);
}
int elf_futex_waitv(const struct eom_futex_vector *vec, unsigned nr,
                    const struct timespec *deadline, clockid_t clock) {
  if (!vec || !nr || nr > 128 ||
      (deadline && (!valid_time(deadline) ||
                    (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME))))
    return -22;
  for (unsigned i = 0; i < nr; i++) {
    if (!vec[i].addr) return -14;
    if ((uintptr_t)vec[i].addr & 3) return -22;
  }
  elf_threading_init();
  if (queue_depth) return -11;
  waiter_t *entries = calloc(nr, sizeof(*entries));
  if (!entries) return -12;
  waiter_t *leader = entries;
  if (pthread_cond_init(&leader->cond, NULL)) { free(entries); return -12; }
  struct waitv_scope scope = {entries, current_waiter};
  int result = 0;
  pthread_mutex_lock(&queue_lock);
  queue_depth = queue_physical = 1;
  pthread_cleanup_push(waitv_cleanup, &scope);
  /* Compare all words under the same lock used by all local wakers. */
  for (unsigned i = 0; i < nr; i++) {
    if (__atomic_load_n(vec[i].addr, __ATOMIC_ACQUIRE) != vec[i].val) {
      result = -11;
      break;
    }
  }
  if (!result) {
    for (unsigned i = 0; i < nr; i++) {
      waiter_t *w = &entries[i];
      w->magic_head = w->magic_tail = WAITER_MAGIC;
      w->addr = vec[i].addr;
      w->mask = UINT32_MAX;
      w->group = leader;
      w->vector_index = i;
      w->guest_tid = futex_tid;
      w->next = waiters;
      waiters = w;
    }
    current_waiter = leader;
    if (futex_interrupt_pending) {
      futex_interrupt_pending = 0;
      __atomic_store_n(&leader->interrupted, 1, __ATOMIC_RELEASE);
    }
    while (!waiter_woken(leader)) {
      if (__atomic_load_n(&leader->interrupted, __ATOMIC_ACQUIRE)) {
        result = -4; break;
      }
      int rc = sleep_on(leader, clock, deadline);
      if (!waiter_woken(leader) && rc) {
        if (rc == EINTR) { result = -4; break; }
        result = rc == ETIMEDOUT ? -110 : -22;
        break;
      }
    }
    if (waiter_woken(leader)) result = leader->selected;
  }
  pthread_cleanup_pop(1);
  return result;
}

/* ---- futex com heranca de prioridade ------------------------------ */
/* Emulacao em espaco de usuario: a palavra guarda o tid do dono (bits 0-29),
 * FUTEX_WAITERS e FUTEX_OWNER_DIED, e os esperas usam a fila comum. A
 * prioridade real nao e elevada (o kernel do Darwin nao a expoe por esta
 * ABI), mas a semantica visivel de lock/unlock/takeover e a mesma. */
/* PI wait graph: a thread blocked in LOCK_PI is waiting on one word. The
 * chain owner -> its waiting word -> that word's owner ... detects a cycle. */
#define EOM_PI_WAITERS 64
static struct {
  int tid;
  uint32_t *addr;
} g_pi_waiters[EOM_PI_WAITERS];
static pthread_mutex_t g_pi_lock = PTHREAD_MUTEX_INITIALIZER;

static void pi_waiter_record(int tid, uint32_t *addr) {
  pthread_mutex_lock(&g_pi_lock);
  int free_slot = -1;
  for (int i = 0; i < EOM_PI_WAITERS; i++) {
    if (g_pi_waiters[i].tid == tid) { g_pi_waiters[i].addr = addr; free_slot = -2; break; }
    if (free_slot < 0 && !g_pi_waiters[i].tid) free_slot = i;
  }
  if (free_slot >= 0) { g_pi_waiters[free_slot].tid = tid; g_pi_waiters[free_slot].addr = addr; }
  pthread_mutex_unlock(&g_pi_lock);
}
static void pi_waiter_clear(int tid) {
  pthread_mutex_lock(&g_pi_lock);
  for (int i = 0; i < EOM_PI_WAITERS; i++)
    if (g_pi_waiters[i].tid == tid) { g_pi_waiters[i].tid = 0; g_pi_waiters[i].addr = NULL; }
  pthread_mutex_unlock(&g_pi_lock);
}
static uint32_t *pi_waiter_target(int tid) {
  uint32_t *a = NULL;
  pthread_mutex_lock(&g_pi_lock);
  for (int i = 0; i < EOM_PI_WAITERS; i++)
    if (g_pi_waiters[i].tid == tid) { a = g_pi_waiters[i].addr; break; }
  pthread_mutex_unlock(&g_pi_lock);
  return a;
}
void elf_pi_waiter_clear(int tid) { pi_waiter_clear(tid); }
static int pi_cycle(uint32_t *uaddr, uint32_t own) {
  uint32_t *cur = uaddr;
  for (int depth = 0; depth < 32; depth++) {
    uint32_t owner = __atomic_load_n(cur, __ATOMIC_ACQUIRE) & FUTEX_TID_MASK;
    if (!owner)
      return 0;
    if (owner == own)
      return 1;
    cur = pi_waiter_target((int)owner);
    if (!cur)
      return 0;
  }
  return 0;
}

int elf_futex_pi(uint32_t *uaddr, int op, const struct timespec *timeout, int tid) {
  int base = op & 127;
  if (!uaddr)
    return -14;
  if ((uintptr_t)uaddr & 3)
    return -22;
  uint32_t own = (uint32_t)tid & FUTEX_TID_MASK;
  if (!own)
    own = 1;
  if (base == FUTEX_UNLOCK_PI) {
    for (;;) {
      uint32_t cur = __atomic_load_n(uaddr, __ATOMIC_ACQUIRE);
      if ((cur & FUTEX_TID_MASK) != own)
        return -1; /* EPERM */
      uint32_t nv = cur & FUTEX_WAITERS; /* release, keep waiters */
      if (__atomic_compare_exchange_n(uaddr, &cur, nv, 0, __ATOMIC_RELEASE,
                                      __ATOMIC_RELAXED)) {
        if (nv & FUTEX_WAITERS &&
            elf_futex(uaddr, FUTEX_WAKE, 1, NULL, 0, 0) == 0) {
          /* Ninguem estava na fila: o bit ficou obsoleto. */
          uint32_t expect = FUTEX_WAITERS;
          (void)__atomic_compare_exchange_n(uaddr, &expect, 0, 0,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
        return 0;
      }
    }
  }
  for (;;) {
    uint32_t cur = __atomic_load_n(uaddr, __ATOMIC_ACQUIRE);
    if (getenv("EOM_DEBUG_THR"))
      fprintf(stderr, "[PI] try uaddr=%p word=%#x own=%#x op=%d\n", (void *)uaddr, cur, own, base);
    if (!(cur & FUTEX_TID_MASK) && !(cur & FUTEX_OWNER_DIED)) {
      /* Preserve FUTEX_WAITERS while other threads are queued: clearing it
       * would make the next unlock skip their wake. */
      uint32_t nv = own;
      if ((cur & FUTEX_WAITERS) && elf_futex_waiters(uaddr))
        nv |= FUTEX_WAITERS;
      if (__atomic_compare_exchange_n(uaddr, &cur, nv, 0, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE))
        return 0;
      continue;
    }
    if ((cur & FUTEX_TID_MASK) == own)
      return -35; /* EDEADLK: direct self-lock */
    if (pi_cycle(uaddr, own))
      return -35; /* EDEADLK: the owner chain comes back to us */
    if (cur & FUTEX_OWNER_DIED) {
      /* The dead owner's tid is gone: take over and report it, as the
       * kernel does (the caller gets EOWNERDEAD either way). */
      uint32_t nv = own | (cur & FUTEX_WAITERS);
      if (__atomic_compare_exchange_n(uaddr, &cur, nv, 0, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE))
        return -130; /* EOWNERDEAD: the caller now owns it */
      continue;
    }
    if (base == FUTEX_TRYLOCK_PI)
      return -11; /* EWOULDBLOCK */
    if (!(cur & FUTEX_WAITERS))
      (void)__atomic_compare_exchange_n(uaddr, &cur, cur | FUTEX_WAITERS, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    /* The kernel queues a LOCK_PI waiter atomically with the lock attempt.
     * Here the WAIT is a separate step: an unlock between setting
     * FUTEX_WAITERS and queueing would lose its wake and park this thread
     * forever. Bound the wait so a lost wake becomes a retry. */
    struct timespec slice = {0, 100 * 1000 * 1000};
    if (timeout) {
      struct timespec now, left;
      clock_gettime(CLOCK_REALTIME, &now); /* LOCK_PI timeouts are absolute */
      left = subtract_time(*timeout, now);
      if (left.tv_sec < 0 || (left.tv_sec == 0 && left.tv_nsec <= 0))
        return -110; /* ETIMEDOUT */
      if (before(&left, &slice))
        slice = left;
    }
    pi_waiter_record((int)own, uaddr);
    int w = elf_futex(uaddr, FUTEX_WAIT, __atomic_load_n(uaddr, __ATOMIC_RELAXED),
                      &slice, 0, 0);
    pi_waiter_clear((int)own);
    if (getenv("EOM_DEBUG_THR"))
      fprintf(stderr, "[PI] wait -> %d errno=%d\n", w, errno);
    (void)w; /* woken, changed, interrupted or retry slice: loop and recheck */
  }
}

int elf_futex_wait_requeue_pi(uint32_t *uaddr, uint32_t val,
                             const struct timespec *timeout, uint32_t *uaddr2, int tid) {
  if (!uaddr || !uaddr2)
    return -14;
  if (((uintptr_t)uaddr & 3) || ((uintptr_t)uaddr2 & 3) || uaddr == uaddr2)
    return -22;
  if (__atomic_load_n(uaddr, __ATOMIC_RELAXED) != val)
    return -11; /* EAGAIN: the condition is no longer the expected one */
  struct timespec deadline = {0, 0};
  int has_deadline = 0;
  if (timeout) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    deadline = now;
    add_time(&deadline, timeout);
    has_deadline = 1;
  }
  /* The requeuer moves this waiter to uaddr2 and the unlock there wakes it. */
  int w = elf_futex(uaddr, FUTEX_WAIT, val, timeout, 0, 0);
  if (w == -110)
    return -110;
  struct timespec abst, *tp = NULL;
  if (has_deadline) {
    struct timespec nowm, nowr, rem;
    clock_gettime(CLOCK_MONOTONIC, &nowm);
    if (!before(&nowm, &deadline))
      return -110;
    rem = subtract_time(deadline, nowm);
    clock_gettime(CLOCK_REALTIME, &nowr);
    abst = nowr;
    add_time(&abst, &rem);
    tp = &abst;
  }
  return elf_futex_pi(uaddr2, FUTEX_LOCK_PI, tp, tid);
}

int elf_futex_requeue_pi(uint32_t *uaddr, int nr_wake, int nr_requeue,
                        uint32_t *uaddr2, uint32_t expect, int tid) {
  if (!uaddr || !uaddr2)
    return -14;
  if (((uintptr_t)uaddr & 3) || ((uintptr_t)uaddr2 & 3) || uaddr == uaddr2 ||
      nr_wake < 0 || nr_requeue < 0)
    return -22;
  pthread_mutex_lock(&queue_lock);
  if (__atomic_load_n(uaddr, __ATOMIC_RELAXED) != expect) {
    pthread_mutex_unlock(&queue_lock);
    return -11; /* EAGAIN */
  }
  if ((__atomic_load_n(uaddr2, __ATOMIC_RELAXED) & FUTEX_TID_MASK) !=
      ((uint32_t)tid & FUTEX_TID_MASK)) {
    pthread_mutex_unlock(&queue_lock);
    return -1; /* EPERM: the caller must own the PI lock */
  }
  int n = wake_locked(uaddr, nr_wake, UINT32_MAX);
  for (waiter_t *w = waiters; w && nr_requeue; w = w->next)
    if (!waiter_woken(w) && w->addr == uaddr) {
      w->addr = uaddr2;
      /* The waiter sleeps on its private wake word, not on the futex
       * address, so moving w->addr is not enough: release it now so it runs
       * LOCK_PI on uaddr2 and becomes visible to PI handoff. */
      waiter_t *leader = w->group ? w->group : w;
      __atomic_store_n(&leader->woken, 1, __ATOMIC_RELEASE);
      waiter_signal(w);
      nr_requeue--;
      n++;
    }
  pthread_mutex_unlock(&queue_lock);
  return n;
}

/* ---- lista robusta (robust futex list) ---------------------------- */
struct eom_robust_list {
  struct eom_robust_list *next;
};
struct eom_robust_list_head {
  struct eom_robust_list list;
  long futex_offset;
  struct eom_robust_list *list_op_pending;
};
static __thread struct eom_robust_list_head *tls_robust_head;
static __thread size_t tls_robust_len;
static __thread int tls_robust_tid;

void elf_robust_list_set(void *head, size_t len, int tid) {
  tls_robust_head = head;
  tls_robust_len = len;
  tls_robust_tid = tid;
}
int elf_robust_list_get(void **head, size_t *len) {
  if (!tls_robust_head)
    return -1;
  if (head)
    *head = tls_robust_head;
  if (len)
    *len = tls_robust_len;
  return 0;
}
void elf_robust_list_clear(void) {
  tls_robust_head = NULL;
  tls_robust_len = 0;
  tls_robust_tid = 0;
}

/* Kernel-side owner death for one robust futex word. */
static void robust_handle(uint32_t *uaddr) {
  if (!uaddr)
    return;
  int tid = tls_robust_tid;
  uint32_t uval = __atomic_load_n(uaddr, __ATOMIC_RELAXED);
  if (getenv("EOM_DEBUG_THR"))
    fprintf(stderr, "[RP] handle uaddr=%p uval=%#x tid=%d\n", (void *)uaddr, uval, tid);
  if ((uval & FUTEX_TID_MASK) != (uint32_t)tid)
    return; /* not ours */
  while (!(uval & FUTEX_OWNER_DIED)) {
    uint32_t newval = (uval & FUTEX_WAITERS) | FUTEX_OWNER_DIED;
    if (__atomic_compare_exchange_n(uaddr, &uval, newval, 0, __ATOMIC_SEQ_CST,
                                   __ATOMIC_RELAXED)) {
      if (uval & FUTEX_WAITERS)
        elf_futex(uaddr, FUTEX_WAKE, 1, NULL, 0, 0);
      return;
    }
    if ((uval & FUTEX_TID_MASK) != (uint32_t)tid)
      return;
  }
}

void elf_robust_list_exit(void) {
  struct eom_robust_list_head *head = tls_robust_head;
  if (!head)
    return;
  tls_robust_head = NULL;
  tls_robust_len = 0;
  long off = head->futex_offset;
  if (getenv("EOM_DEBUG_THR"))
    fprintf(stderr, "[RP] exit head=%p off=%ld pending=%p tid=%d\n", (void *)head, off,
            (void *)head->list_op_pending, tls_robust_tid);
  if (head->list_op_pending)
    robust_handle((uint32_t *)((char *)head->list_op_pending + off));
  struct eom_robust_list *e = head->list.next;
  /* The list is guest memory: bound the walk and stop on a cycle. */
  for (int n = 0; e && e != &head->list && n < 4096; n++) {
    struct eom_robust_list *next = e->next;
    robust_handle((uint32_t *)((char *)e + off));
    e = next;
  }
  head->list_op_pending = NULL;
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
