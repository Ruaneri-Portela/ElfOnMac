/* Cross-process process_vm_readv through the authorized peer channel:
 * a child (re-exec of this binary in --serve mode) publishes its memory
 * service, the parent reads a buffer from it, and an unrelated pid is
 * refused. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_shared[256];

struct handshake {
  int pid;
  unsigned long addr;
};

int main(int argc, char **argv) {
  if (argc > 3 && !strcmp(argv[1], "--serve")) {
    int rd = atoi(argv[2]), wr = atoi(argv[3]);
    snprintf(g_shared, sizeof(g_shared), "peer-secret-%d", (int)getpid());
    struct handshake m = {(int)getpid(), (unsigned long)(uintptr_t)g_shared};
    (void)!write(wr, &m, sizeof(m));
    char c;
    (void)!read(rd, &c, 1); /* stay alive while the parent reads */
    return 0;
  }
  int to_child[2], from_child[2];
  if (pipe(to_child) || pipe(from_child)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  pid_t child = fork();
  if (child == 0) {
    char rd[16], wr[16];
    snprintf(rd, sizeof(rd), "%d", to_child[0]);
    snprintf(wr, sizeof(wr), "%d", from_child[1]);
    execl("/proc/self/exe", "abs", "--serve", rd, wr, NULL);
    _exit(127);
  }
  close(to_child[0]);
  close(from_child[1]);
  struct handshake m;
  if (read(from_child[0], &m, sizeof(m)) != (ssize_t)sizeof(m)) {
    int st = 0;
    waitpid(child, &st, 0);
    printf("FAIL: handshake (child status %d)\n", st);
    return 1;
  }
  int failures = 0;
  char out[64] = {0};
  struct iovec local = {out, 32}, remote = {(void *)(uintptr_t)m.addr, 32};
  ssize_t n = process_vm_readv(m.pid, &local, 1, &remote, 1, 0);
  if (n != 32 || strncmp(out, "peer-secret-", 12)) {
    printf("FAIL: allowed peer read n=%zd '%s' errno=%d\n", n, out, errno);
    failures++;
  } else {
    printf("PASS: read from peer %d: %s\n", m.pid, out);
  }
  errno = 0;
  n = process_vm_readv(1, &local, 1, &remote, 1, 0);
  if (n != -1) {
    printf("FAIL: unrelated peer served n=%zd\n", n);
    failures++;
  } else {
    printf("PASS: unrelated peer denied (errno=%d)\n", errno);
  }
  (void)!write(to_child[1], "x", 1);
  int status = 0;
  waitpid(child, &status, 0);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
