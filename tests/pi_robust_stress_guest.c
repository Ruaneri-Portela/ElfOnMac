/* PI/robust futex stress, raw ABI:
 *  A) one PI owner and several waiters: unlock hands the futex to one waiter,
 *     which unlocks and hands it on until every waiter acquired once;
 *  B) robust list with two linked entries plus an unlinked list_op_pending
 *     entry: all three waiters must observe FUTEX_OWNER_DIED when the owner
 *     exits without unlocking. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FUTEX_WAIT 0
#define FUTEX_LOCK_PI 6
#define FUTEX_UNLOCK_PI 7
#define FUTEX_OWNER_DIED 0x40000000u
#define FUTEX_WAITERS 0x80000000u
#define FUTEX_TID_MASK 0x3fffffffu

struct robust_list {
  struct robust_list *next;
};
struct robust_list_head {
  struct robust_list list;
  long futex_offset;
  struct robust_list *list_op_pending;
};

static int futex(uint32_t *uaddr, int op, uint32_t val,
                 const struct timespec *timeout) {
  int r = (int)syscall(SYS_futex, uaddr, op, val, timeout, NULL, 0);
  return r == -1 ? -errno : r;
}

/* ---- A: PI handoff across many waiters ---- */
static uint32_t pi_word;
static int pi_ready[2], pi_result[2];
enum { PI_WAITERS = 4 };

static void *pi_owner(void *arg) {
  (void)arg;
  if (futex(&pi_word, FUTEX_LOCK_PI, 0, NULL))
    return (void *)1;
  char c = 'r';
  (void)!write(pi_ready[1], &c, 1);
  usleep(500 * 1000); /* let every waiter queue on LOCK_PI */
  (void)futex(&pi_word, FUTEX_UNLOCK_PI, 0, NULL);
  return NULL;
}

static void *pi_waiter(void *arg) {
  (void)arg;
  struct timespec limit;
  clock_gettime(CLOCK_REALTIME, &limit);
  limit.tv_sec += 8;
  int r = futex(&pi_word, FUTEX_LOCK_PI, 0, &limit);
  if (r == 0)
    (void)futex(&pi_word, FUTEX_UNLOCK_PI, 0, NULL);
  char c = r == 0 ? '1' : 'F';
  (void)!write(pi_result[1], &c, 1);
  return NULL;
}

static int pi_stress(void) {
  if (pipe(pi_ready) || pipe(pi_result))
    return -1;
  pthread_t owner, waiters[PI_WAITERS];
  if (pthread_create(&owner, NULL, pi_owner, NULL))
    return -1;
  char c;
  if (read(pi_ready[0], &c, 1) != 1) {
    printf("FAIL: PI owner never locked\n");
    return 1;
  }
  for (int i = 0; i < PI_WAITERS; i++)
    if (pthread_create(&waiters[i], NULL, pi_waiter, NULL))
      return -1;
  int ok = 0;
  for (int i = 0; i < PI_WAITERS; i++) {
    struct pollfd pf = {pi_result[0], POLLIN, 0};
    if (poll(&pf, 1, 10000) == 1 && read(pi_result[0], &c, 1) == 1 && c == '1')
      ok++;
  }
  pthread_join(owner, NULL);
  for (int i = 0; i < PI_WAITERS; i++)
    pthread_join(waiters[i], NULL);
  printf("%s: PI handoff %d/%d waiters\n", ok == PI_WAITERS ? "PASS" : "FAIL", ok,
         PI_WAITERS);
  return ok == PI_WAITERS ? 0 : 1;
}

/* ---- B: robust list, two linked entries + list_op_pending ---- */
struct rl_entry {
  struct robust_list node;
  uint32_t lock;
};
static struct {
  struct robust_list_head head;
  struct rl_entry entries[3]; /* 0,1 in the list; 2 is list_op_pending */
} rbl;
static int rob_ready[2], rob_go[2], rob_result[2];

static void *rob_owner(void *arg) {
  (void)arg;
  rbl.head.list.next = &rbl.entries[0].node;
  rbl.entries[0].node.next = &rbl.entries[1].node;
  rbl.entries[1].node.next = &rbl.head.list;
  rbl.head.futex_offset =
      (char *)&rbl.entries[0].lock - (char *)&rbl.entries[0].node;
  rbl.head.list_op_pending = &rbl.entries[2].node;
  if (syscall(SYS_set_robust_list, &rbl.head, 3 * sizeof(uint64_t))) {
    char s = 'S';
    (void)!write(rob_result[1], &s, 1);
    return NULL;
  }
  uint32_t tid = (uint32_t)syscall(SYS_gettid);
  for (int i = 0; i < 3; i++)
    __atomic_store_n(&rbl.entries[i].lock, tid, __ATOMIC_RELEASE);
  char c = 'r';
  (void)!write(rob_ready[1], &c, 1);
  (void)!read(rob_go[0], &c, 1);
  pthread_exit(NULL); /* kernel walks pending + list */
}

static void *rob_waiter(void *arg) {
  int i = (int)(intptr_t)arg;
  uint32_t *lock = &rbl.entries[i].lock;
  uint32_t v = __atomic_load_n(lock, __ATOMIC_ACQUIRE);
  while (!(v & FUTEX_OWNER_DIED)) {
    uint32_t expect = v;
    if (!(v & FUTEX_WAITERS)) {
      if (!__atomic_compare_exchange_n(lock, &expect, v | FUTEX_WAITERS, 0,
                                      __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        v = expect;
        continue;
      }
      v |= FUTEX_WAITERS;
    }
    struct timespec limit = {5, 0};
    if (futex(lock, FUTEX_WAIT, v, &limit) && errno != EAGAIN && errno != EINTR)
      break;
    v = __atomic_load_n(lock, __ATOMIC_ACQUIRE);
  }
  char c = (v & FUTEX_OWNER_DIED) ? (i == 2 ? 'p' : 'P') : 'F';
  (void)!write(rob_result[1], &c, 1);
  return NULL;
}

static int robust_stress(void) {
  if (pipe(rob_ready) || pipe(rob_go) || pipe(rob_result))
    return -1;
  pthread_t owner, waiters[3];
  if (pthread_create(&owner, NULL, rob_owner, NULL))
    return -1;
  char c;
  if (read(rob_ready[0], &c, 1) != 1) {
    printf("FAIL: robust owner never registered\n");
    return 1;
  }
  for (int i = 0; i < 3; i++)
    if (pthread_create(&waiters[i], NULL, rob_waiter, (void *)(intptr_t)i))
      return -1;
  usleep(300 * 1000); /* waiters set FUTEX_WAITERS and sleep */
  (void)!write(rob_go[1], "g", 1);
  int list_ok = 0, pending_ok = 0;
  for (int i = 0; i < 3; i++) {
    struct pollfd pf = {rob_result[0], POLLIN, 0};
    if (poll(&pf, 1, 10000) == 1 && read(rob_result[0], &c, 1) == 1) {
      if (c == 'P') list_ok++;
      else if (c == 'p') pending_ok++;
    }
  }
  pthread_join(owner, NULL);
  for (int i = 0; i < 3; i++)
    pthread_join(waiters[i], NULL);
  printf("%s: robust list entries %d/2, list_op_pending %d/1\n",
         list_ok == 2 && pending_ok == 1 ? "PASS" : "FAIL", list_ok, pending_ok);
  return list_ok == 2 && pending_ok == 1 ? 0 : 1;
}

int main(void) {
  alarm(60);
  int rc = pi_stress();
  rc |= robust_stress();
  printf("%s\n", rc ? "FAIL" : "PASS");
  return rc ? 1 : 0;
}
