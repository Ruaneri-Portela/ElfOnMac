#ifndef ELFONMAC_HOST_COMPAT_H
#define ELFONMAC_HOST_COMPAT_H

/* Native pipe2 when available; pipe + fcntl on older Darwin SDKs. */
int eom_host_pipe2(int fds[2], int flags);

#endif
