#ifndef EOM_GUEST_IOV_H
#define EOM_GUEST_IOV_H
#include <stddef.h>
#include <sys/uio.h>
/* Structural validation, not a substitute for native guest usercopy.
 * Returns zero or negative Linux errno; total is optional. */
int eom_iov_validate(const struct iovec *iov,int count,size_t *total);
/* Reader returns bytes or negative Linux errno. */
typedef long (*eom_iov_reader)(int fd, void *buffer, size_t size);
long eom_iov_read_linear(int fd, const struct iovec *iov, int count,
                         eom_iov_reader reader);
#endif
