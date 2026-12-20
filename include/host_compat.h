#ifndef ELFONMAC_HOST_COMPAT_H
#define ELFONMAC_HOST_COMPAT_H

#include <stdint.h>
#include <time.h>
#include <poll.h>

/* Native pipe2 when available; pipe + fcntl on older Darwin SDKs. */
/* Set requested native descriptor/status flags, preserving existing flags.
 * The caller owns the descriptor and must close it on failure. */
int eom_host_fd_flags(int fd, int flags);

int eom_host_pipe2(int fds[2], int flags);

/* Convert supported Linux message flags to host socket API constants. */
int eom_host_msg_flags(int flags);
int eom_guest_msg_flags(int flags);

/* Monotonic deadlines for relative Linux timeouts. UINT64_MAX saturates
 * rather than wrapping to an earlier deadline. */
int eom_deadline_from(uint64_t now, const struct timespec *timeout,
                      uint64_t *deadline);
int eom_deadline_start(const struct timespec *timeout, uint64_t *deadline);
int eom_deadline_remaining(uint64_t deadline, uint64_t *remaining);
int eom_poll_milliseconds(uint64_t ns);

/* Unlinked temporary-file approximation for Linux memfd_create.
 * Only MFD_CLOEXEC is supported; sealing/hugetlb are not emulated. */
int eom_host_memfd(const char *name, unsigned flags);
// Translate Linux poll bits without altering the caller's events/fd fields.
short eom_host_poll_events(unsigned short flags);
short eom_guest_poll_events(short flags, short requested);
int eom_host_poll_linux(struct pollfd *fds, nfds_t count, int timeout);
// Linux SEEK_* values are not necessarily the host's values.
int eom_host_seek_whence(int whence);
#endif
