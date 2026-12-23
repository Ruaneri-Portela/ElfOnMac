/* Host unit test for the abstract AF_UNIX name mapping. */
#include "eom/abstract_unix.h"
#include "eom/guest_paths.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* abstract_unix.c only calls these without a test root; keep the link happy
 * without pulling in the whole path resolver. */
const char *eom_tmp_root(void) { return ""; }
int eom_tmp_init(const char *force) {
  (void)force;
  return -1;
}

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

static void roundtrip(const uint8_t *name, size_t len, const char *what) {
  char path[EOM_PATH_CAP];
  uint8_t back[256];
  int r = eom_abstract_path(name, len, path, sizeof(path));
  CHECK(r == 0, "%s: path failed", what);
  if (r)
    return;
  CHECK(eom_abstract_is_path(path), "%s: %s not recognized", what, path);
  int bl = eom_abstract_name(path, back, sizeof(back));
  CHECK(bl == (int)len && !memcmp(back, name, len), "%s: roundtrip len %d != %zu", what, bl, len);
}

int main(void) {
  char tmpl[] = "/tmp/eom-abs-test.XXXXXX";
  if (!mkdtemp(tmpl)) {
    perror("mkdtemp");
    return 1;
  }
  eom_abstract_set_root(tmpl);

  roundtrip((const uint8_t *)"eom.test", 8, "short");
  const uint8_t binary[] = {'a', 0, 'b', 0xff, 1};
  roundtrip(binary, sizeof(binary), "binary");
  uint8_t longname[100];
  for (size_t i = 0; i < sizeof(longname); i++)
    longname[i] = (uint8_t)(i * 7 + 1);
  longname[3] = 0; /* embedded NUL in a hashed name */
  roundtrip(longname, sizeof(longname), "long");

  char path[EOM_PATH_CAP];
  CHECK(eom_abstract_path((const uint8_t *)"eom.test", 8, path, sizeof(path)) == 0, "path");
  CHECK(!eom_abstract_is_path("/tmp/not-ours"), "foreign path accepted");
  CHECK(!eom_abstract_is_path(tmpl), "the namespace directory itself accepted");

  /* Ownership: a dup keeps the socket file alive until the last fd closes. */
  char sock[EOM_PATH_CAP];
  snprintf(sock, sizeof(sock), "%s/socket", tmpl);
  int a = open(sock, O_CREAT | O_RDWR, 0600);
  int b = dup(a);
  CHECK(a >= 0 && b >= 0, "open/dup");
  eom_abstract_owner_add(a, sock);
  eom_abstract_owner_dup(a, b);
  eom_abstract_owner_close(a);
  CHECK(access(sock, F_OK) == 0, "socket file removed while a dup was open");
  eom_abstract_owner_close(b);
  CHECK(access(sock, F_OK) != 0 && errno == ENOENT, "socket file left after the last close");
  close(a);
  close(b);

  unlink(path);
  CHECK(eom_abstract_path(longname, sizeof(longname), path, sizeof(path)) == 0, "long path");
  unlink(path);
  char side[EOM_PATH_CAP];
  snprintf(side, sizeof(side), "%s.name", path);
  unlink(side);
  rmdir(tmpl);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
