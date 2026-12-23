/* Nested chroot keeps the previous cwd usable.
 *
 * chroot(2) does not change the cwd. After a nested chroot the cwd can be
 * outside the new root; Linux still resolves relative paths from it while
 * absolute paths use the new root. This guest chroots twice and checks both
 * halves, cleaning up through directory fds opened before the chroot.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int put(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    return -1;
  ssize_t n = write(fd, text, strlen(text));
  close(fd);
  return n == (ssize_t)strlen(text) ? 0 : -1;
}

static int get(const char *path, char *buf, size_t cap) {
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    return -1;
  ssize_t n = read(fd, buf, cap - 1);
  close(fd);
  if (n < 0)
    return -1;
  buf[n] = 0;
  return 0;
}

int main(void) {
  char base[128], subdir[160], sub[160], name[64];
  snprintf(name, sizeof(name), "eom-nested-cwd.%d", (int)getpid());
  snprintf(base, sizeof(base), "/tmp/%s", name);
  snprintf(subdir, sizeof(subdir), "%s/subdir", base);
  snprintf(sub, sizeof(sub), "%s/sub", base);
  if ((mkdir(base, 0700) && errno != EEXIST) || mkdir(subdir, 0700) || mkdir(sub, 0700)) {
    perror("mkdir");
    return 1;
  }
  char p[192];
  snprintf(p, sizeof(p), "%s/relfile", subdir);
  if (put(p, "relative"))
    return 1;
  snprintf(p, sizeof(p), "%s/inside", sub);
  if (put(p, "inside"))
    return 1;
  int basefd = open(base, O_RDONLY | O_DIRECTORY);
  int parentfd = open("/tmp", O_RDONLY | O_DIRECTORY);
  if (basefd < 0 || parentfd < 0 || chdir(subdir)) {
    perror("setup");
    return 1;
  }
  if (chroot(base) || chroot("/sub")) { /* second call is the nested one */
    perror("chroot");
    return 1;
  }
  char buf[64];
  if (get("relfile", buf, sizeof(buf)) || strcmp(buf, "relative")) {
    fprintf(stderr, "relative path after nested chroot: %s\n",
            buf[0] ? buf : strerror(errno));
    return 1;
  }
  if (get("/inside", buf, sizeof(buf)) || strcmp(buf, "inside")) {
    fprintf(stderr, "absolute path after nested chroot: %s\n",
            buf[0] ? buf : strerror(errno));
    return 1;
  }
  /* cwd is outside the current root: go back to the pre-chroot directory
   * through the saved fds and remove the fixture. */
  if (fchdir(basefd) || unlink("subdir/relfile") || unlink("sub/inside") ||
      rmdir("subdir") || rmdir("sub") || fchdir(parentfd) || rmdir(name)) {
    perror("cleanup");
    return 1;
  }
  close(basefd);
  close(parentfd);
  puts("nested chroot cwd: relative and absolute paths both resolved");
  return 0;
}
