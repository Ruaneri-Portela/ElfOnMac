#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "descriptors.h"
#include "host_compat.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static int err(int e) { errno = e; return -1; }

void hvf_fd_init(struct hvf_descriptors *d)
{
    for (int i = 0; i < HVF_FD_MAX; i++) d->host[i] = -1;
    for (int i = 0; i < 3; i++) d->host[i] = fcntl(i, F_DUPFD_CLOEXEC, 3);
}
void hvf_fd_destroy(struct hvf_descriptors *d)
{
    for (int i = 0; i < HVF_FD_MAX; i++) {
        if (d->host[i] >= 0) close(d->host[i]);
        d->host[i] = -1;
    }
}
int hvf_fd_get(const struct hvf_descriptors *d, unsigned long long fd)
{
    if (fd >= HVF_FD_MAX || d->host[fd] < 0) return err(EBADF);
    return d->host[fd];
}
int hvf_fd_close(struct hvf_descriptors *d, unsigned long long fd)
{
    int host = hvf_fd_get(d, fd);
    if (host < 0) return -1;
    d->host[fd] = -1;
    return close(host);
}
static int slot(const struct hvf_descriptors *d, int after)
{
    for (int i = after; i < HVF_FD_MAX; i++)
        if (d->host[i] < 0) return i;
    return err(EMFILE);
}
int hvf_fd_adopt(struct hvf_descriptors *d, int host)
{
    if (host < 0) return err(EBADF);
    int n = slot(d, 0);
    if (n < 0) return -1;
    d->host[n] = host;
    return n;
}
int hvf_fd_dup(struct hvf_descriptors *d, unsigned long long fd)
{
    int old = hvf_fd_get(d, fd);
    if (old < 0) return -1;
    int n = slot(d, 0);
    if (n < 0) return -1;
    int host = fcntl(old, F_DUPFD_CLOEXEC, 3);
    if (host < 0) return -1;
    d->host[n] = host;
    return n;
}
int hvf_fd_dup3(struct hvf_descriptors *d, unsigned long long oldfd,
                unsigned long long newfd, unsigned long long flags)
{
    if (oldfd == newfd || (flags & ~0x80000ULL)) return err(EINVAL);
    int old = hvf_fd_get(d, oldfd);
    if (old < 0) return -1;
    if (newfd >= HVF_FD_MAX) return err(EBADF);
    /* Always CLOEXEC on the host: guest exec semantics are not implemented. */
    int host = fcntl(old, F_DUPFD_CLOEXEC, 3);
    if (host < 0) return -1;
    if (d->host[newfd] >= 0) close(d->host[newfd]);
    d->host[newfd] = host;
    return (int)newfd;
}
int hvf_fd_pipe(struct hvf_descriptors *d, int out[2], unsigned long long flags)
{
    if (flags & ~(0x80000ULL | 0x800ULL)) return err(EINVAL);
    int a = slot(d, 0);
    if (a < 0) return -1;
    int b = slot(d, a + 1);
    if (b < 0) return -1;
    int p[2];
    if (eom_host_pipe2(p, O_CLOEXEC | (flags & 0x800 ? O_NONBLOCK : 0)))
        return -1;
    d->host[a] = p[0];
    d->host[b] = p[1];
    out[0] = a;
    out[1] = b;
    return 0;
}
