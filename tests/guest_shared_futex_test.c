#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "eom/guest_shared_futex.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint32_t *alias_a, *alias_b;
static struct stat alias_stat;
static size_t alias_page;
static int alias_key(const void *addr, struct eom_sf_key *key) {
  uintptr_t a = (uintptr_t)addr;
  uintptr_t bases[] = {(uintptr_t)alias_a, (uintptr_t)alias_b};
  for (int i = 0; i < 2; i++) {
    if (a >= bases[i] && a - bases[i] < alias_page) {
      *key = (struct eom_sf_key){1, (uint64_t)alias_stat.st_ino,
                                (uint64_t)alias_stat.st_dev, a - bases[i]};
      return 1;
    }
  }
  return 0;
}
static void test_aliases(void) {
  char file[] = "/tmp/eom-futex-alias.XXXXXX";
  int fd = mkstemp(file);
  assert(fd >= 0);
  unlink(file);
  alias_page = (size_t)sysconf(_SC_PAGESIZE);
  assert(!ftruncate(fd, (off_t)alias_page) && !fstat(fd, &alias_stat));
  alias_a = mmap(NULL, alias_page, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
  alias_b = mmap(NULL, alias_page, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
  assert(alias_a != MAP_FAILED && alias_b != MAP_FAILED && alias_a != alias_b);
  close(fd);
  eom_sf_key_resolver = alias_key;
  pid_t child = fork();
  assert(child >= 0);
  if (!child)
    _exit(eom_shared_futex(alias_b, 0, 0, &(struct timespec){5, 0}, 0) ? 1 : 0);
  int woken = 0;
  for (int i = 0; i < 2000 && !woken; i++) {
    woken = eom_shared_futex(alias_a, 1, 1, NULL, 0);
    assert(woken >= 0);
    if (!woken) nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(woken == 1);
  int status;
  assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  eom_sf_key_resolver = NULL;
  munmap(alias_a, alias_page);
  munmap(alias_b, alias_page);
}
static void test_waitv(uint32_t *word) {
  struct eom_sf_vector v[]={{word,0},{word+1,0},{word+2,0}};
  struct timespec expired={0,0};
  v[1].val=1;
  assert(eom_shared_futex_waitv(v,3,NULL,0)==-1 && errno==EAGAIN);
  v[1].val=0;
  assert(eom_shared_futex_waitv(v,3,&expired,0)==-1 && errno==ETIMEDOUT);
  pid_t child=fork();
  assert(child>=0);
  if(!child) {
    struct timespec dl;
    clock_gettime(CLOCK_MONOTONIC,&dl);
    dl.tv_sec+=5;
    _exit(eom_shared_futex_waitv(v,3,&dl,0)==2?0:1);
  }
  int n=0;
  for(int i=0;i<2000&&!n;i++){
    n=eom_shared_futex(word+2,1,1,NULL,0);
    assert(n>=0);
    if(!n) nanosleep(&(struct timespec){0,1000000},NULL);
  }
  assert(n==1);
  assert(eom_shared_futex(word,1,1,NULL,0)==0);
  assert(eom_shared_futex(word+1,1,1,NULL,0)==0);
  int st;
  assert(waitpid(child,&st,0)==child && WIFEXITED(st) && WEXITSTATUS(st)==0);
  child=fork();
  assert(child>=0);
  if(!child) {
    struct timespec dl;
    clock_gettime(CLOCK_MONOTONIC,&dl);dl.tv_sec+=5;
    v[1].addr=word;
    int rc=eom_shared_futex_waitv(v,3,&dl,0);
    _exit(rc==0||rc==1?0:1);
  }
  n=0;
  for(int i=0;i<2000&&!n;i++){
    n=eom_shared_futex(word,1,100,NULL,0);
    assert(n>=0);
    if(!n)nanosleep(&(struct timespec){0,1000000},NULL);
  }
  assert(n==1 && eom_shared_futex(word+2,1,1,NULL,0)==0);
  assert(waitpid(child,&st,0)==child && WIFEXITED(st) && WEXITSTATUS(st)==0);
}
int main(void) {
  char dir[] = "/tmp/eom-futex-test.XXXXXX";
  assert(mkdtemp(dir));
  eom_shared_futex_set_dir(dir);
  uint32_t *word = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  assert(word != MAP_FAILED);
  uint32_t *word2 = word + 1;
  test_waitv(word);
  assert(eom_shared_futex(word, 0, 1, NULL, 0) == -1 && errno == EAGAIN);
  assert(eom_shared_futex(word, 0, 0, &(struct timespec){0, 1000000}, 0) == -1 &&
         errno == ETIMEDOUT);
  /* Broker-backed ops with no waiters succeed with a zero count. */
  struct eom_shared_futex_args rq = {word, 3, 0, (void *)1, word2, 0};
  assert(eom_shared_futex_ex(&rq) == 0);
  rq.addr2 = word;
  assert(eom_shared_futex_ex(&rq) == -1 && errno == EINVAL);
  rq.addr2 = word2;
  rq.timeout = (void *)(uintptr_t)UINT32_MAX;
  assert(eom_shared_futex_ex(&rq) == -1 && errno == EINVAL);
  assert(eom_shared_futex(word, 10, 1, NULL, 1) == 0);

  int ready[2];
  assert(!pipe(ready));
  pid_t p = fork();
  assert(p >= 0);
  if (!p) {
    close(ready[0]);
    assert(write(ready[1], "x", 1) == 1);
    int rc = eom_shared_futex(word, 0, 0, &(struct timespec){3, 0}, 0);
    _exit(rc ? 1 : 0);
  }
  close(ready[1]);
  char ch;
  assert(read(ready[0], &ch, 1) == 1);
  close(ready[0]);
  int w = 0;
  for (int i = 0; i < 2000 && !w; i++) {
    w = eom_shared_futex(word, 1, 1, NULL, 0);
    assert(w >= 0);
    if (!w)
      nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(w == 1);
  int st;
  assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  /* REQUEUE moves a waiter from word to word2 without waking it; a wake on
   * word2 then releases it. */
  int ready2[2];
  assert(!pipe(ready2));
  pid_t q = fork();
  assert(q >= 0);
  if (!q) {
    close(ready2[0]);
    assert(write(ready2[1], "x", 1) == 1);
    int rc = eom_shared_futex(word, 0, 0, &(struct timespec){5, 0}, 0);
    _exit(rc == 0 && __atomic_load_n(word2, __ATOMIC_ACQUIRE) == 1 ? 0 : 1);
  }
  close(ready2[1]);
  assert(read(ready2[0], &ch, 1) == 1);
  close(ready2[0]);
  int moved = 0;
  for (int i = 0; i < 2000 && moved != 1; i++) {
    struct eom_shared_futex_args cmp = {word, 4, 0, (void *)1, word2, 0};
    moved = eom_shared_futex_ex(&cmp);
    if (moved != 1)
      nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(moved == 1);
  __atomic_store_n(word2, 1, __ATOMIC_RELEASE);
  assert(eom_shared_futex(word2, 1, 1, NULL, 0) >= 1);
  assert(waitpid(q, &st, 0) == q && WIFEXITED(st) && WEXITSTATUS(st) == 0);

  /* WAKE_OP arguments and comparisons are signed 12-bit fields. */
  *word2 = 2;
  struct eom_shared_futex_args op = {word, 5, 0, NULL, word2,
                                    (1u << 28) | (0xfffu << 12) | 0xfffu};
  assert(eom_shared_futex_ex(&op) == 0 && *word2 == 1);
  op.val3 = (8u << 28) | (4u << 24) | (5u << 12); /* SET (1<<5), GT 0 */
  assert(eom_shared_futex_ex(&op) == 0 && *word2 == 32);
  op.val3 = (7u << 24); /* invalid compare must not change word2 */
  assert(eom_shared_futex_ex(&op) == -1 && errno == ENOSYS && *word2 == 32);
  /* WAIT_BITSET/WAKE_BITSET: a waiter whose mask does not intersect the
   * wake mask must stay parked. REQUEUE doubles as a queue probe: it moves
   * the waiter to word2 and reports it, independent of the bitset. */
  int ready4[2];
  assert(!pipe(ready4));
  pid_t r = fork();
  assert(r >= 0);
  if (!r) {
    close(ready4[0]);
    struct timespec abs;
    clock_gettime(CLOCK_MONOTONIC, &abs);
    abs.tv_sec += 10;
    assert(write(ready4[1], "x", 1) == 1);
    int rc = eom_shared_futex_ex(
        &(struct eom_shared_futex_args){word, 9, 0, &abs, NULL, 0x2});
    _exit(rc == 0 ? 0 : 1);
  }
  close(ready4[1]);
  assert(read(ready4[0], &ch, 1) == 1);
  close(ready4[0]);
  int queued = 0;
  for (int i = 0; i < 2000 && !queued; i++) {
    struct eom_shared_futex_args mv = {word, 3, 0,
                                      (void *)(uintptr_t)INT32_MAX, word2, 0};
    queued = eom_shared_futex_ex(&mv);
    if (queued < 0)
      queued = 0;
    if (!queued)
      nanosleep(&(struct timespec){0, 1000000}, NULL);
  }
  assert(queued == 1);
  assert(eom_shared_futex(word2, 10, 1, NULL, 0x1) == 0); /* disjoint mask */
  assert(eom_shared_futex(word2, 10, 1, NULL, 0x2) == 1); /* matching mask */
  assert(waitpid(r, &st, 0) == r && WIFEXITED(st) && WEXITSTATUS(st) == 0);
  struct timespec tiny = {0, 1000000};
  errno = 0;
  assert(eom_shared_futex_ex(
             &(struct eom_shared_futex_args){word, 9, 0, &tiny, NULL, 0}) == -1 &&
         errno == EINVAL);
  errno = 0;
  assert(eom_shared_futex_ex(
             &(struct eom_shared_futex_args){word, 10, 1, NULL, NULL, 0}) == -1 &&
         errno == EINVAL);
  /* WAKE_OP with concurrent waiters on both addresses: wake 1 from word and
   * 2 from word2, leaving the rest parked. The applied op is ADD 0 with
   * CMP_EQ 0, so the comparison stays true across retries. */
  int *counters = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_ANON, -1, 0);
  assert(counters != MAP_FAILED);
  int op_ready[2];
  assert(!pipe(op_ready));
  enum { OP_A = 3, OP_B = 4 };
  *word = 0;
  *word2 = 0;
  for (int i = 0; i < OP_A + OP_B; i++) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
      close(op_ready[0]);
      assert(write(op_ready[1], "x", 1) == 1);
      uint32_t *at = i < OP_A ? word : word2;
      struct timespec limit = {10, 0};
      int rc = eom_shared_futex(at, 0, 0, &limit, 0);
      if (rc == 0)
        __atomic_fetch_add(&counters[i < OP_A ? 0 : 1], 1, __ATOMIC_SEQ_CST);
      _exit(rc == 0 ? 0 : 1);
    }
  }
  close(op_ready[1]);
  for (int i = 0; i < OP_A + OP_B; i++)
    assert(read(op_ready[0], &ch, 1) == 1);
  close(op_ready[0]);
  usleep(200 * 1000); /* let every waiter park */
  struct eom_shared_futex_args wop = {word, 5, 1, (void *)(uintptr_t)2, word2,
                                     1u << 28};
  assert(eom_shared_futex_ex(&wop) == 3);
  for (int i = 0; i < 2000 &&
                  (__atomic_load_n(&counters[0], __ATOMIC_SEQ_CST) != 1 ||
                   __atomic_load_n(&counters[1], __ATOMIC_SEQ_CST) != 2);
       i++)
    nanosleep(&(struct timespec){0, 1000000}, NULL);
  assert(__atomic_load_n(&counters[0], __ATOMIC_SEQ_CST) == 1);
  assert(__atomic_load_n(&counters[1], __ATOMIC_SEQ_CST) == 2);
  /* False comparison: the memory op still runs, addr1 wakes, addr2 does not. */
  struct eom_shared_futex_args wfalse = {word, 5, 1, (void *)(uintptr_t)1, word2,
                                         (1u << 28) | 1u}; /* ADD 0, CMP_EQ 1 (false: word2==0) */
  assert(eom_shared_futex_ex(&wfalse) == 1);
  for (int i = 0; i < 2000 &&
                  (__atomic_load_n(&counters[0], __ATOMIC_SEQ_CST) != 2 ||
                   __atomic_load_n(&counters[1], __ATOMIC_SEQ_CST) != 2);
       i++)
    nanosleep(&(struct timespec){0, 1000000}, NULL);
  assert(__atomic_load_n(&counters[0], __ATOMIC_SEQ_CST) == 2);
  assert(__atomic_load_n(&counters[1], __ATOMIC_SEQ_CST) == 2);
  assert(eom_shared_futex(word, 1, OP_A + OP_B, NULL, 0) >= 0);
  assert(eom_shared_futex(word2, 1, OP_A + OP_B, NULL, 0) >= 0);
  for (int i = 0; i < OP_A + OP_B; i++) {
    int st;
    assert(waitpid(-1, &st, 0) > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
  }
  munmap(counters, 4096);
  test_aliases();
  munmap(word, 4096);
  char registry[256];
  snprintf(registry, sizeof(registry), "%s/eom-shared-futex-v3-%u.shm", dir, (unsigned)getuid());
  unlink(registry);
  rmdir(dir);
  puts("shared futex between processes passed");
}
