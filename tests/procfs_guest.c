/* /proc/self/auxv must expose the same pairs the guest stack carries. */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

static int failures;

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

  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
