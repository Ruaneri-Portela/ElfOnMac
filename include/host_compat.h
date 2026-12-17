#ifndef ELFONMAC_HOST_COMPAT_H
#define ELFONMAC_HOST_COMPAT_H

/* Native pipe2 when available; pipe + fcntl on older Darwin SDKs. */
/* Set requested native descriptor/status flags, preserving existing flags.
 * The caller owns the descriptor and must close it on failure. */
int eom_host_fd_flags(int fd, int flags);

int eom_host_pipe2(int fds[2], int flags);

/* Convert supported Linux message flags to host socket API constants. */
int eom_host_msg_flags(int flags);
int eom_guest_msg_flags(int flags);

#endif
