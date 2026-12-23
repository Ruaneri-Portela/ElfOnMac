/* Host test for the authorized peer channel: credentials, bounded messages,
 * timeouts and socket cleanup. */
#include "eom/peer_channel.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int fake_session(pid_t pid) { return pid == 4242; }

/* The serving side only exposes this buffer. */
static char g_shared[4096];
static int shared_range_ok(uintptr_t addr, size_t len, int write) {
  (void)write;
  uintptr_t base = (uintptr_t)g_shared, end = base + sizeof(g_shared);
  return addr >= base && len <= end - addr && addr + len >= addr;
}

int main(void) {
  char dir[] = "/tmp/eom-peer-test.XXXXXX";
  assert(mkdtemp(dir));
  char path[256];
  snprintf(path, sizeof(path), "%s/peer.sock", dir);

  int lfd = eom_peer_listen(path);
  assert(lfd >= 0);
  struct stat st;
  assert(stat(path, &st) == 0 && (st.st_mode & 077) == 0);

  pid_t parent = getpid();
  pid_t child = fork();
  assert(child >= 0);
  if (!child) {
    pid_t peer = -1;
    uid_t uid = (uid_t)-1;
    int cfd = eom_peer_accept(lfd, &peer, &uid);
    if (cfd < 0 || peer != parent || uid != getuid())
      _exit(1);
    char buf[16] = {0};
    if (eom_peer_recv(cfd, buf, sizeof(buf), 2000) != 4 || memcmp(buf, "ping", 4))
      _exit(2);
    if (eom_peer_send(cfd, "pong", 4))
      _exit(3);
    eom_peer_close(cfd);
    _exit(0);
  }

  int cfd = eom_peer_connect(path);
  assert(cfd >= 0);
  pid_t peer = -1;
  uid_t uid = (uid_t)-1;
  /* Darwin reports the listening socket's owner as the client's peer; the
   * server side (below) is the direction that authorizes callers. */
  assert(eom_peer_credentials(cfd, &peer, &uid) == 0 && peer > 0 && uid == getuid());
  assert(eom_peer_send(cfd, "ping", 4) == 0);
  char buf[16] = {0};
  assert(eom_peer_recv(cfd, buf, sizeof(buf), 2000) == 4 && !memcmp(buf, "pong", 4));

  /* Bounded messages: too large is refused, not truncated. */
  char big[EOM_PEER_MSG_MAX + 1];
  memset(big, 'x', sizeof(big));
  assert(eom_peer_send(cfd, big, sizeof(big)) == -EINVAL);
  assert(eom_peer_recv(cfd, big, 0, 0) == -EINVAL);

  /* Timeout when the peer stays silent. */
  int cfd2 = eom_peer_connect(path);
  assert(cfd2 >= 0);
  assert(eom_peer_recv(cfd2, buf, sizeof(buf), 50) == -ETIMEDOUT);

  int status = 0;
  assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);

  eom_peer_close(cfd);
  eom_peer_close(cfd2);
  eom_peer_close(lfd);
  assert(access(path, F_OK) != 0); /* listener close removed it */

  /* ---- authorization ---- */
  assert(eom_peer_authorized(4242, getuid(), getuid(), fake_session) == 1);
  assert(eom_peer_authorized(4243, getuid(), getuid(), fake_session) == 0);
  assert(eom_peer_authorized(4242, getuid() + 1, getuid(), fake_session) == 0);
  assert(eom_peer_authorized(-1, getuid(), getuid(), fake_session) == 0);

  /* ---- process_vm-style memory requests ---- */
  strcpy(g_shared, "secret-data");
  int sv[2];
  assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
  pid_t server = fork();
  assert(server >= 0);
  if (!server) {
    close(sv[0]);
    for (;;) {
      int r = eom_peer_serve_vm(sv[1], shared_range_ok, NULL);
      if (r == -EPROTO || r == -EPIPE || r == -ECONNRESET)
        break;
    }
    _exit(0);
  }
  close(sv[1]);
  char out[32] = {0};
  assert(eom_peer_vm_read(sv[0], (uintptr_t)g_shared, out, 12) == 12 &&
         !memcmp(out, "secret-data", 12));
  assert(eom_peer_vm_read(sv[0], (uintptr_t)g_shared - 0x1000, out, 8) == -EFAULT);
  assert(eom_peer_vm_write(sv[0], (uintptr_t)g_shared, "changed!", 8) == 8);
  memset(out, 0, sizeof(out));
  assert(eom_peer_vm_read(sv[0], (uintptr_t)g_shared, out, 8) == 8 && !memcmp(out, "changed!", 8));
  /* Malformed requests are refused with a status, not served. */
  struct eom_peer_vm_req bad;
  memset(&bad, 0, sizeof(bad));
  bad.iov_count = 1;
  bad.iov[0] = (struct eom_peer_vm_iov){(uintptr_t)g_shared, 8};
  assert(eom_peer_send(sv[0], &bad, sizeof(bad)) == 0);
  int32_t vstatus = 0;
  assert(eom_peer_recv(sv[0], &vstatus, sizeof(vstatus), 2000) == (long)sizeof(vstatus) &&
         vstatus == EOM_PEER_VM_EINVAL);
  bad.magic = EOM_PEER_VM_MAGIC;
  bad.version = EOM_PEER_VM_VERSION;
  bad.iov_count = EOM_PEER_IOV_MAX + 1;
  assert(eom_peer_send(sv[0], &bad, sizeof(bad)) == 0);
  assert(eom_peer_recv(sv[0], &vstatus, sizeof(vstatus), 2000) == (long)sizeof(vstatus) &&
         vstatus == EOM_PEER_VM_EINVAL);
  eom_peer_close(sv[0]);
  assert(waitpid(server, &status, 0) == server);
  rmdir(dir);
  puts("peer channel regression tests passed");
  return 0;
}
