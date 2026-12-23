#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_limits.h"
#include "eom/guest_root_session.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void write_byte(int fd, char c) {
  assert(write(fd, &c, 1) == 1);
}

static char read_byte(int fd) {
  char c;
  assert(read(fd, &c, 1) == 1);
  return c;
}

static int run_child(const char *self, const char *root, pid_t parent,
                     int expected) {
  int ready[2], release[2], result[2];
  assert(pipe(ready) == 0 && pipe(release) == 0 && pipe(result) == 0);
  pid_t pid = fork();
  assert(pid >= 0);
  if (!pid) {
    close(ready[0]);
    close(release[1]);
    close(result[0]);
    char parent_buf[32], expected_buf[16];
    char ready_buf[16], release_buf[16], result_buf[16];
    snprintf(parent_buf, sizeof(parent_buf), "%d", parent);
    snprintf(expected_buf, sizeof(expected_buf), "%d", expected);
    snprintf(ready_buf, sizeof(ready_buf), "%d", ready[1]);
    snprintf(release_buf, sizeof(release_buf), "%d", release[0]);
    snprintf(result_buf, sizeof(result_buf), "%d", result[1]);
    char *args[] = {(char *)self, "--child", (char *)root, parent_buf,
                    expected_buf, ready_buf, release_buf, result_buf, NULL};
    execv(self, args);
    _exit(111);
  }
  close(ready[1]);
  close(release[0]);
  close(result[1]);
  assert(read_byte(ready[0]) == 'R');
  assert(eom_guest_pid_visible(pid) == expected);
  write_byte(release[1], 'G');
  assert(read_byte(result[0]) == (expected ? 'Y' : 'N'));
  int status;
  assert(waitpid(pid, &status, 0) == pid);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  assert(!eom_guest_pid_visible(pid));
  close(ready[0]);
  close(release[1]);
  close(result[0]);
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 8 && !strcmp(argv[1], "--child")) {
    pid_t parent = (pid_t)strtol(argv[3], NULL, 10);
    int expected = atoi(argv[4]);
    int ready_fd = atoi(argv[5]);
    int release_fd = atoi(argv[6]);
    int result_fd = atoi(argv[7]);
    const char *session_fd = getenv("EOM_SESSION_FD");
    if (session_fd) close(atoi(session_fd));
    unsetenv("EOM_SESSION_FD");
    assert(!eom_session_init());
    assert(!eom_root_session_open(argv[2]));
    write_byte(ready_fd, 'R');
    assert(read_byte(release_fd) == 'G');
    write_byte(result_fd, eom_guest_pid_visible(parent) ? 'Y' : 'N');
    return 0;
  }

  assert(argc == 1);
  char root_a[] = "/tmp/eom-root-session-a-XXXXXX";
  char root_b[] = "/tmp/eom-root-session-b-XXXXXX";
  assert(mkdtemp(root_a) && mkdtemp(root_b));
  assert(!setenv("EOM_NICE", "0", 1));
  assert(!setenv("EOM_MAX_FORKS", "16", 1));
  assert(!eom_session_init());
  assert(!eom_root_session_open(root_a));
  char *self = realpath(argv[0], NULL);
  assert(self);
  run_child(self, root_a, getpid(), 1);
  run_child(self, root_b, getpid(), 0);
  free(self);

  /* --kill reaches registered processes of one root, never the caller. */
  int ready[2];
  assert(pipe(ready) == 0);
  pid_t victim = fork();
  assert(victim >= 0);
  if (!victim) {
    close(ready[0]);
    assert(!eom_root_session_open(root_a));
    write_byte(ready[1], 'R');
    pause();
    _exit(0);
  }
  close(ready[1]);
  assert(read_byte(ready[0]) == 'R');
  assert(eom_root_session_kill(root_a, 0) >= 1);
  assert(eom_root_session_kill(root_a, SIGKILL) >= 1);
  int status;
  assert(waitpid(victim, &status, 0) == victim);
  assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  close(ready[0]);
  eom_root_session_close();
  assert(rmdir(root_a) == 0 && rmdir(root_b) == 0);
  puts("same-root processes visible across independent sessions; other roots hidden; --kill reaps one root");
  return 0;
}
