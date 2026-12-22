/* Authorized peer channel for cross-process guest operations.
 *
 * Guest processes are separate host processes; reading another one's memory
 * would need task_for_pid (not required and not allowed by the brief). This
 * channel is the cooperating alternative: a per-process UNIX socket whose
 * peer is authenticated by OS credentials (uid + host pid), carrying bounded
 * request/response messages with timeouts.
 */
#ifndef EOM_PEER_CHANNEL_H
#define EOM_PEER_CHANNEL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Largest single message; bigger requests are refused, never truncated. */
#define EOM_PEER_MSG_MAX 65536
/* Cross-process memory requests (process_vm_readv/writev over the channel). */
#define EOM_PEER_VM_MAGIC 0x454f4d50u /* "EOMP" */
#define EOM_PEER_VM_VERSION 1u
#define EOM_PEER_IOV_MAX 16
struct eom_peer_vm_iov {
  uint64_t addr, len; /* address in the serving process's address space */
};
struct eom_peer_vm_req {
  uint32_t magic, version;
  uint32_t write;     /* 0: serve a read, 1: accept data to store */
  uint32_t iov_count; /* <= EOM_PEER_IOV_MAX */
  uint32_t data_len;  /* write payload bytes following the iovecs */
  uint32_t reserved;
  struct eom_peer_vm_iov iov[EOM_PEER_IOV_MAX];
};
/* Status word the server sends first: 0 or a negative Linux errno. */
#define EOM_PEER_VM_OK 0
#define EOM_PEER_VM_EPERM (-1)
#define EOM_PEER_VM_EFAULT (-14)
#define EOM_PEER_VM_EINVAL (-22)

/* Bind a listening socket at path (created 0600). Returns the fd or -1. */
int eom_peer_listen(const char *path);
/* Accept one connection; the peer's host pid/uid are returned for the
 * caller's authorization checks. Returns the fd or -1. */
int eom_peer_accept(int listen_fd, pid_t *peer_pid, uid_t *peer_uid);
/* Connect to a listening peer. Returns the fd or -1. */
int eom_peer_connect(const char *path);
/* Credentials of a connected peer. */
int eom_peer_credentials(int fd, pid_t *pid, uid_t *uid);
/* Send exactly len bytes (len <= EOM_PEER_MSG_MAX). Returns 0 or -errno. */
int eom_peer_send(int fd, const void *data, size_t len);
/* Receive up to cap bytes, waiting at most timeout_ms (<0 waits forever).
 * Returns the byte count, -ETIMEDOUT or -errno. */
long eom_peer_recv(int fd, void *data, size_t cap, int timeout_ms);
/* Close a peer fd. The listening side unlinks its socket path. */
void eom_peer_close(int fd);

/* Authorization for a memory-service caller: same uid and accepted by the
 * caller-supplied root-session check (eom_root_pid_visible in production).
 * Returns 1 when the peer may be served. */
int eom_peer_authorized(pid_t peer_pid, uid_t peer_uid, uid_t self_uid,
                        int (*in_session)(pid_t pid));

/* Serve one memory request on a connected peer fd, validating every range
 * with range_ok(addr, len, write) first (it must check the serving process's
 * own mappings and access rights). Bounded by EOM_PEER_MSG_MAX; returns 0 on
 * success or -errno. */
int eom_peer_serve_vm(int fd, int (*range_ok)(uintptr_t addr, size_t len, int write));
/* Client half: read len bytes of pid's address space into dst, or write src
 * into it. Returns bytes transferred or -errno. */
long eom_peer_vm_read(int fd, uintptr_t addr, void *dst, size_t len);
long eom_peer_vm_write(int fd, uintptr_t addr, const void *src, size_t len);

#endif
