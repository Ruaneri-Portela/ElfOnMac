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
/* Request kind (the old reserved field). */
#define EOM_PEER_KIND_VM 0u
#define EOM_PEER_KIND_MAPS 1u
#define EOM_PEER_KIND_SMAPS 2u
#define EOM_PEER_KIND_STATUS 3u
#define EOM_PEER_KIND_TASK 4u
#define EOM_PEER_KIND_STAT 5u
#define EOM_PEER_KIND_STATM 6u
#define EOM_PEER_KIND_TASK_STAT 7u
#define EOM_PEER_KIND_TASK_STATUS 8u
#define EOM_PEER_KIND_FDINFO 9u
#define EOM_PEER_KIND_FDINFO_DIR 10u
/* Upper bound for one maps/smaps/status reply (streamed in chunks). */
#define EOM_PEER_MAPS_MAX (4u * 1024 * 1024)
struct eom_peer_vm_iov {
  uint64_t addr, len; /* address in the serving process's address space */
};
struct eom_peer_vm_req {
  uint32_t magic, version;
  uint32_t write;     /* 0: serve a read, 1: accept data to store */
  uint32_t iov_count; /* <= EOM_PEER_IOV_MAX */
  uint32_t data_len;  /* write payload bytes following the iovecs */
  uint32_t kind;      /* EOM_PEER_KIND_* */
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

/* Serve one request on a connected peer fd. Memory requests validate every
 * range with range_ok(addr, len, write) first (it must check the serving
 * process's own mappings and access rights). Proc requests call
 * proc_out(kind, arg, &data, &len) (may be NULL: the request is refused) and
 * send the bounded listing. `arg` is the tid or fd for the per-task/fdinfo
 * kinds, carried in the request's write field. Returns 0 when the connection
 * can serve another request or -errno. */
int eom_peer_serve_vm(int fd, int (*range_ok)(uintptr_t addr, size_t len, int write),
                      int (*proc_out)(uint32_t kind, uint32_t arg, char **out,
                                      size_t *len));
/* Client half: read len bytes of pid's address space into dst, or write src
 * into it. Returns bytes transferred or -errno. */
long eom_peer_vm_read(int fd, uintptr_t addr, void *dst, size_t len);
long eom_peer_vm_write(int fd, uintptr_t addr, const void *src, size_t len);
/* Client half of a proc request (maps/smaps/status): allocate the target's
 * listing (NUL terminated, bounded by EOM_PEER_MAPS_MAX). Bytes or -errno. */
long eom_peer_proc(int fd, uint32_t kind, char **out, size_t *out_len);
/* Same with a request argument (tid for task entries, fd for fdinfo). */
long eom_peer_proc_arg(int fd, uint32_t kind, uint32_t arg, char **out,
                       size_t *out_len);
/* Shorthand for EOM_PEER_KIND_MAPS. */
long eom_peer_maps(int fd, char **out, size_t *out_len);

#endif
