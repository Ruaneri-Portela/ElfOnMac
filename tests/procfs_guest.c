/* /proc/self/auxv must expose the same pairs the guest stack carries. */
#define _GNU_SOURCE
#include <elf.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

static int failures;

static volatile int peer_tid, peer_stop;
static int peer_status_ok;
static void *peer_thread(void *arg) {
  (void)arg;
  int tid = (int)syscall(SYS_gettid);
  char buf[4096] = {0}, expected[64];
  int fd = open("/proc/thread-self/status", O_RDONLY);
  ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf)-1) : -1;
  if (fd >= 0) close(fd);
  snprintf(expected, sizeof(expected), "\nPid:\t%d\n", tid);
  peer_status_ok = n > 0 && strstr(buf, expected) != NULL;
  peer_tid = tid;
  while (!peer_stop) {
  }
  return NULL;
}

#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                 \
      fputc('\n', stderr);                                                                          \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

static uint64_t auxv_lookup(const uint64_t *v, size_t n, uint64_t type) {
  for (size_t i = 0; i + 1 < n; i += 2)
    if (v[i] == type)
      return v[i + 1];
  return 0;
}

int main(void) {
  int fd = open("/proc/self/auxv", O_RDONLY);
  CHECK(fd >= 0, "open /proc/self/auxv: %s", strerror(errno));
  if (fd < 0)
    return 1;
  uint64_t v[512];
  ssize_t n = read(fd, v, sizeof(v));
  close(fd);
  CHECK(n > 0 && n % (ssize_t)sizeof(uint64_t) == 0 &&
            n / (ssize_t)sizeof(uint64_t) % 2 == 0,
        "auxv read returned %zd", n);
  if (n <= 0)
    return 1;
  size_t words = (size_t)n / sizeof(uint64_t);
  CHECK(auxv_lookup(v, words, AT_NULL) == 0 || v[words - 2] == AT_NULL,
        "AT_NULL terminator missing");
  CHECK(auxv_lookup(v, words, AT_PAGESZ) == getauxval(AT_PAGESZ),
        "AT_PAGESZ %llu != getauxval %lu",
        (unsigned long long)auxv_lookup(v, words, AT_PAGESZ),
        (unsigned long)getauxval(AT_PAGESZ));
  CHECK(auxv_lookup(v, words, AT_PHENT) == getauxval(AT_PHENT), "AT_PHENT mismatch");
  CHECK(auxv_lookup(v, words, AT_PHNUM) == getauxval(AT_PHNUM), "AT_PHNUM mismatch");
  CHECK(auxv_lookup(v, words, AT_ENTRY) == getauxval(AT_ENTRY), "AT_ENTRY mismatch");

  fd = open("/proc/self/maps", O_RDONLY);
  char maps[4096] = {0};
  ssize_t m = fd >= 0 ? read(fd, maps, sizeof(maps) - 1) : -1;
  if (fd >= 0)
    close(fd);
  CHECK(m > 0 && strstr(maps, "r-xp"), "/proc/self/maps has no executable mapping");

  fd = open("/proc/self/status", O_RDONLY);
  char st[1024] = {0};
  ssize_t sn = fd >= 0 ? read(fd, st, sizeof(st) - 1) : -1;
  if (fd >= 0)
    close(fd);
  CHECK(sn > 0 && strstr(st, "Name:") && strstr(st, "Pid:"), "/proc/self/status incomplete");

  /* fdinfo describes an open descriptor and disappears with it. */
  int p[2] = {-1, -1};
  CHECK(pipe(p) == 0, "pipe: %s", strerror(errno));
  if (p[0] >= 0 && p[1] >= 0) {
    char want[40];
    snprintf(want, sizeof(want), "/proc/self/fdinfo/%d", p[1]);
    fd = open(want, O_RDONLY);
    char fi[512] = {0};
    ssize_t fn = fd >= 0 ? read(fd, fi, sizeof(fi) - 1) : -1;
    if (fd >= 0)
      close(fd);
    CHECK(fn > 0 && strstr(fi, "pos:") && strstr(fi, "flags:"), "fdinfo %s incomplete",
          want);

    char one[16], two[16];
    snprintf(one, sizeof(one), "%d", p[0]);
    snprintf(two, sizeof(two), "%d", p[1]);
    DIR *d = opendir("/proc/self/fdinfo");
    int saw0 = 0, saw1 = 0;
    if (d) {
      struct dirent *de;
      while ((de = readdir(d))) {
        if (!strcmp(de->d_name, one))
          saw0 = 1;
        if (!strcmp(de->d_name, two))
          saw1 = 1;
      }
      closedir(d);
    }
    CHECK(d && saw0 && saw1, "fdinfo directory misses the pipe fds %s/%s", one, two);

    close(p[0]);
    close(p[1]);
  }

  /* /proc/self/task must list every live guest thread, not just the main one. */
  pthread_t th;
  peer_tid = 0;
  peer_stop = 0;
  CHECK(pthread_create(&th, NULL, peer_thread, NULL) == 0, "pthread_create: %s",
        strerror(errno));
  while (!peer_tid) {
  }
  DIR *td = opendir("/proc/self/task");
  char main_tid[16], peer_name[16];
  snprintf(main_tid, sizeof(main_tid), "%d", (int)getpid());
  snprintf(peer_name, sizeof(peer_name), "%d", peer_tid);
  int saw_main = 0, saw_peer = 0;
  if (td) {
    struct dirent *de;
    while ((de = readdir(td))) {
      if (!strcmp(de->d_name, main_tid))
        saw_main = 1;
      if (!strcmp(de->d_name, peer_name))
        saw_peer = 1;
    }
    closedir(td);
  }
  CHECK(td && saw_main && saw_peer, "task list misses main=%s peer=%s", main_tid,
        peer_name);
  peer_stop = 1;
  pthread_join(th, NULL);
  CHECK(peer_status_ok, "/proc/thread-self/status does not report the calling thread");

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
