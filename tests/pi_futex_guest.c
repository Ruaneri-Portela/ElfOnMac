/* PI futex ABI: LOCK_PI/UNLOCK_PI/TRYLOCK_PI, handoff on unlock and takeover
 * after the owner exits with a robust list entry. Raw syscalls, so the guest
 * libc does not matter. */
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
#define FUTEX_TRYLOCK_PI 8
#define FUTEX_OWNER_DIED 0x40000000u
#define FUTEX_WAITERS 0x80000000u

struct robust_list {
  struct robust_list *next;
};
struct robust_list_head {
  struct robust_list list;
  long futex_offset;
  struct robust_list *list_op_pending;
};

static uint32_t pi_word;
static struct {
  struct robust_list_head head;
  struct robust_list node;
} robust;

struct phase {
  int ready[2], go[2], release[2], result[2];
  int death;
};

/* musl's syscall() wrapper turns a negative kernel return into -1 + errno;
 * normalize back to the Linux-style negative code (-130 is EOWNERDEAD). */
static int futex_pi(int op, const struct timespec *timeout) {
  int r = (int)syscall(SYS_futex, &pi_word, op, 0, timeout, NULL, 0);
  return r == -1 ? -errno : r;
}

static void *owner(void *arg) {
  struct phase *p = arg;
  char c = 'a';
  if (p->death) {
    robust.head.list.next = &robust.node;
    robust.head.futex_offset = (char *)&pi_word - (char *)&robust.node;
    robust.head.list_op_pending = NULL;
    robust.node.next = &robust.head.list;
    if (syscall(SYS_set_robust_list, &robust.head, 3 * sizeof(uint64_t))) {
      (void)!write(p->result[1], "S", 1);
      return NULL;
    }
  }
  if (futex_pi(FUTEX_LOCK_PI, NULL)) {
    (void)!write(p->result[1], "L", 1);
    return NULL;
  }
  (void)!write(p->ready[1], &c, 1);
  (void)!read(p->release[0], &c, 1);
  if (p->death)
    pthread_exit(NULL);
  (void)futex_pi(FUTEX_UNLOCK_PI, NULL);
  return NULL;
}

static void *waiter(void *arg) {
  struct phase *p = arg;
  char c;
  if (read(p->go[0], &c, 1) != 1)
    return NULL;
  struct timespec limit;
  clock_gettime(CLOCK_REALTIME, &limit);
  limit.tv_sec += 8;
  int r = futex_pi(FUTEX_LOCK_PI, &limit);
  if (r == 0)
    (void)futex_pi(FUTEX_UNLOCK_PI, NULL);
  c = r == 0 ? '1' : r == -130 ? 'D' : 'F';
  (void)!write(p->result[1], &c, 1);
  return NULL;
}

static int run_phase(int death, char want) {
  struct phase p;
  memset(&p, 0, sizeof(p));
  p.death = death;
  if (pipe(p.ready) || pipe(p.go) || pipe(p.release) || pipe(p.result))
    return -1;
  pthread_t a, b;
  if (pthread_create(&a, NULL, owner, &p) || pthread_create(&b, NULL, waiter, &p))
    return -1;
  char c;
  if (read(p.ready[0], &c, 1) != 1) { /* owner holds the PI futex */
    printf("FAIL: owner never locked (death=%d)\n", death);
    return 1;
  }
  (void)!write(p.go[1], "g", 1);
  usleep(200 * 1000); /* waiter blocks in LOCK_PI */
  if (!death)
    (void)!write(p.release[1], "r", 1);
  else
    (void)!write(p.release[1], "r", 1); /* owner then exits holding it */

  struct pollfd pf = {p.result[0], POLLIN, 0};
  int rc = 1;
  if (poll(&pf, 1, 10000) == 1 && read(p.result[0], &c, 1) == 1 && c == want) {
    printf("PASS: phase death=%d waiter result '%c'\n", death, c);
    rc = 0;
  } else {
    printf("FAIL: phase death=%d waiter result '%c' (want '%c')\n", death, c, want);
  }
  pthread_join(a, NULL);
  pthread_join(b, NULL);
  return rc;
}

int main(void) {
  alarm(60);
  int rc = run_phase(0, '1'); /* unlock hands the lock to the waiter */
  rc |= run_phase(1, 'D');    /* owner exits: waiter takes over, EOWNERDEAD */
  printf("%s\n", rc ? "FAIL" : "PASS");
  return rc ? 1 : 0;
}
