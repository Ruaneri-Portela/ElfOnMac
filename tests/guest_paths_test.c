#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#include "guest_paths.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(void) {
  char temp[] = "/tmp/eom-paths-XXXXXX";
  assert(mkdtemp(temp));
  char *base = realpath(temp, NULL);
  assert(base);
  char root[EOM_PATH_CAP], src[EOM_PATH_CAP], nested[EOM_PATH_CAP];
  char mount[EOM_PATH_CAP], link[EOM_PATH_CAP], out[EOM_PATH_CAP], spec[2*EOM_PATH_CAP+2];
  snprintf(root, sizeof(root), "%s/root", base);
  snprintf(src, sizeof(src), "%s/src", base);
  snprintf(nested, sizeof(nested), "%s/nested", base);
  assert(!mkdir(root, 0700) && !mkdir(src, 0700) && !mkdir(nested, 0700));
  snprintf(mount, sizeof(mount), "%s/mnt", root);
  assert(!mkdir(mount, 0700));
  snprintf(link, sizeof(link), "%s/to-mount", root);
  assert(!symlink("/mnt", link));
  snprintf(spec, sizeof(spec), "%s:/mnt", src);
  assert(!eom_bind_add(spec));
  assert(eom_bind_add(spec) == -1 && errno == EEXIST);
  snprintf(spec, sizeof(spec), "%s:/mnt/deep", nested);
  assert(!eom_bind_add(spec));
  assert(eom_bind_count() == 2);
  assert(!eom_path_map(root, NULL, -100, "/mnt", 1, out, sizeof(out)) && !strcmp(out, src));
  assert(!eom_path_map(root, NULL, -100, "/mnt/deep", 1, out, sizeof(out)) && !strcmp(out, nested));
  assert(!eom_path_map(root, NULL, -100, "/mnt/..", 1, out, sizeof(out)) && !strcmp(out, root));
  assert(!eom_path_map(root, NULL, -100, "/to-mount", 1, out, sizeof(out)) && !strcmp(out, src));
  assert(!eom_path_map(root, NULL, -100, "/to-mount", 0, out, sizeof(out)) && !strcmp(out, link));
  assert(!eom_path_map(root, NULL, -100, "/mnt2", 1, out, sizeof(out)) && strcmp(out, src));
  assert(!eom_path_reverse(root, NULL, nested, out, sizeof(out)) && !strcmp(out, "/mnt/deep"));
#ifdef __APPLE__
  assert(!eom_path_reverse(NULL, NULL, base, out, sizeof(out)) &&
         !strcmp(out, temp));
#endif
  char probe[EOM_PATH_CAP];
  snprintf(probe, sizeof(probe), "%s/probe", src);
  FILE *fixture = fopen(probe, "w");
  assert(fixture);
  fputs("bind-data\n", fixture);
  fclose(fixture);
  snprintf(spec, sizeof(spec), "%s:/mnt/eom-paths-bind", src);
  assert(!eom_bind_add(spec));
  assert(!eom_path_map(NULL, NULL, -100, "/mnt/eom-paths-bind/probe", 1,
                       out, sizeof(out)));
  assert(!strcmp(out, probe));
  int fd = open(src, O_RDONLY);
  assert(fd >= 0);
  assert(!eom_path_map(root, NULL, fd, "..", 1, out, sizeof(out)) && !strcmp(out, root));
  close(fd);
  assert(eom_path_map(root, NULL, -100, "/mnt/child", 1, out, 2) == -1 && errno == ENAMETOOLONG);
  /* --chroot-hard: parsing de modos e recusa sem root */
  assert(eom_hard_mode() == EOM_HARD_NONE);
  assert(!eom_hard_mode_set("one-shot") && eom_hard_mode() == EOM_HARD_ONESHOT);
  assert(!strcmp(eom_hard_mode_name(), "one-shot"));
  assert(!eom_hard_mode_set("userland") && eom_hard_mode() == EOM_HARD_USERLAND);
  assert(!eom_hard_mode_set("macos") && eom_hard_mode() == EOM_HARD_MACOS);
  assert(eom_hard_mode_set("bogus") == -1 && errno == EINVAL);
  assert(!eom_hard_mode_set("none") && eom_hard_mode() == EOM_HARD_NONE);
  if (geteuid() != 0) {
    assert(eom_hard_prepare(root, EOM_HARD_ONESHOT) == -1 && errno == EPERM);
    assert(!eom_hard_entered());
    errno = 0;
    assert(eom_hard_enter(root) == -1 && errno == EPERM);
    assert(!eom_hard_entered());
  }
  unlink(probe); unlink(link); rmdir(mount); rmdir(root); rmdir(src);
  rmdir(nested); rmdir(base); free(base);
  puts("guest path and bind regression tests passed");
  return 0;
}
