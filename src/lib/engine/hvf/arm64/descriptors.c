#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "descriptors.h"
#include "host_compat.h"
#include "guest_fcntl.h"
#include <limits.h>
#include <pthread.h>
#include <poll.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static int err(int e) { errno = e; return -1; }

/* The descriptor table is shared by every vCPU of a guest. A recursive
 * mutex serializes mutations; the cleanup guard unlocks on every return. */
static pthread_mutex_t g_fd_lock;
static pthread_once_t g_fd_once = PTHREAD_ONCE_INIT;
static void fd_lock_init(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_fd_lock, &attr);
    pthread_mutexattr_destroy(&attr);
}
void hvf_fd_lock(void) {
    pthread_once(&g_fd_once, fd_lock_init);
    pthread_mutex_lock(&g_fd_lock);
}
void hvf_fd_unlock(void) { pthread_mutex_unlock(&g_fd_lock); }
static void fd_lock_cleanup(int *unused) { (void)unused; hvf_fd_unlock(); }
#define FD_LOCK() \
    hvf_fd_lock(); \
    __attribute__((cleanup(fd_lock_cleanup))) int fd_guard = 0; \
    (void)fd_guard

void hvf_fd_init(struct hvf_descriptors *d)
{
    FD_LOCK();
    for (int i = 0; i < HVF_FD_MAX; i++) {
        d->host[i] = -1;
        d->cloexec[i] = 0;
    }
    for (int i = 0; i < 3; i++) d->host[i] = fcntl(i, F_DUPFD_CLOEXEC, 3);
}
void hvf_fd_destroy(struct hvf_descriptors *d)
{
    FD_LOCK();
    for (int i = 0; i < HVF_FD_MAX; i++) {
        if (d->host[i] >= 0) close(d->host[i]);
        d->host[i] = -1;
        d->cloexec[i] = 0;
    }
}
int hvf_fd_get(const struct hvf_descriptors *d, unsigned long long fd)
{
    FD_LOCK();
    if (fd >= HVF_FD_MAX || d->host[fd] < 0) return err(EBADF);
    return d->host[fd];
}
int hvf_fd_close(struct hvf_descriptors *d, unsigned long long fd)
{
    FD_LOCK();
    int host = hvf_fd_get(d, fd);
    if (host < 0) return -1;
    d->host[fd] = -1;
    d->cloexec[fd] = 0;
    return close(host);
}
static int slot(const struct hvf_descriptors *d, int after)
{
    for (int i = after; i < HVF_FD_MAX; i++)
        if (d->host[i] < 0) return i;
    return err(EMFILE);
}
/* Adopt a host descriptor only on success, keeping host CLOEXEC independent. */
int hvf_fd_adopt(struct hvf_descriptors *d, int host, int cloexec)
{
    FD_LOCK();
    if (host < 0) return err(EBADF);
    int n = slot(d, 0);
    if (n < 0) return -1;
    if (eom_host_fd_flags(host, O_CLOEXEC) < 0) return -1;
    d->host[n] = host;
    d->cloexec[n] = cloexec != 0;
    return n;
}
static int duplicate_min(struct hvf_descriptors *d, int old,
                         unsigned long long minimum, int cloexec)
{
    if (minimum >= HVF_FD_MAX) return err(EINVAL);
    int n = slot(d, (int)minimum);
    if (n < 0) return -1;
    int host = fcntl(old, F_DUPFD_CLOEXEC, 3);
    if (host < 0) return -1;
    d->host[n] = host;
    d->cloexec[n] = cloexec != 0;
    return n;
}

int hvf_fd_dup(struct hvf_descriptors *d, unsigned long long fd)
{
    FD_LOCK();
    int old = hvf_fd_get(d, fd);
    if (old < 0) return -1;
    return duplicate_min(d, old, 0, 0);
}
int hvf_fd_dup3(struct hvf_descriptors *d, unsigned long long oldfd,
                unsigned long long newfd, unsigned long long flags)
{
    FD_LOCK();
    if (oldfd == newfd || (flags & ~0x80000ULL)) return err(EINVAL);
    int old = hvf_fd_get(d, oldfd);
    if (old < 0) return -1;
    if (newfd >= HVF_FD_MAX) return err(EBADF);
    /* Host descriptors always remain CLOEXEC; guest flags are independent. */
    int host = fcntl(old, F_DUPFD_CLOEXEC, 3);
    if (host < 0) return -1;
    if (d->host[newfd] >= 0) close(d->host[newfd]);
    d->host[newfd] = host;
    d->cloexec[newfd] = (flags & 0x80000ULL) != 0;
    return (int)newfd;
}
int hvf_fd_pipe(struct hvf_descriptors *d, int out[2], unsigned long long flags)
{
    FD_LOCK();
    if (!out) return err(EFAULT);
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
    d->cloexec[a] = d->cloexec[b] = (flags & 0x80000ULL) != 0;
    out[0] = a;
    out[1] = b;
    return 0;
}

/* No pointer-taking commands here: host fcntl must never receive a guest VA.
 * Status flags are shared by aliases through the native open description. */
long hvf_fd_fcntl(struct hvf_descriptors *d, unsigned long long fd,
                  unsigned long long cmd, unsigned long long arg)
{
    FD_LOCK();
    int host = hvf_fd_get(d, fd);
    if (host < 0) return -1;
    switch (cmd) {
    case 0: return duplicate_min(d, host, arg, 0);       /* F_DUPFD */
    case 1: return d->cloexec[fd];                      /* F_GETFD */
    case 2: d->cloexec[fd] = arg & 1; return 0;         /* F_SETFD */
    case 3: return eom_fcntl(host, 3, 0);               /* F_GETFL */
    case 4: return eom_fcntl(host, 4, (long)arg);        /* F_SETFL */
    case 1030: return duplicate_min(d, host, arg, 1);    /* F_DUPFD_CLOEXEC */
    default: return err(EINVAL);
    }
}

_Static_assert(sizeof(struct hvf_pollfd) == 8, "Linux pollfd layout");
static short native_poll_events(unsigned short f)
{
    short out = 0;
    if (f & 0x1) out |= POLLIN;
    if (f & 0x2) out |= POLLPRI;
    if (f & 0x4) out |= POLLOUT;
    if (f & 0x40) out |= POLLRDNORM;
    if (f & 0x80) out |= POLLRDBAND;
    if (f & 0x100) out |= POLLWRNORM;
    if (f & 0x200) out |= POLLWRBAND;
    return out;
}
static short guest_poll_events(short f, short requested)
{
    short out = 0;
    if ((f & POLLIN) && (requested & 0x1)) out |= 0x1;
    if ((f & POLLPRI) && (requested & 0x2)) out |= 0x2;
    if ((f & POLLOUT) && (requested & 0x4)) out |= 0x4;
    if (f & POLLERR) out |= 0x8;
    if (f & POLLHUP) out |= 0x10;
    if (f & POLLNVAL) out |= 0x20;
    if ((f & POLLRDNORM) && (requested & 0x40)) out |= 0x40;
    if ((f & POLLRDBAND) && (requested & 0x80)) out |= 0x80;
    if ((f & POLLWRNORM) && (requested & 0x100)) out |= 0x100;
    if ((f & POLLWRBAND) && (requested & 0x200)) out |= 0x200;
    return out;
}

int hvf_fd_poll(struct hvf_descriptors *d, struct hvf_pollfd *fds,
                unsigned count, const struct timespec *timeout)
{
    if (count > HVF_FD_MAX) return err(EINVAL);
    if (count && !fds) return err(EFAULT);
    uint64_t deadline = 0;
    if (timeout && eom_deadline_start(timeout, &deadline) < 0) return -1;
    struct pollfd native[HVF_FD_MAX];
    unsigned char invalid[HVF_FD_MAX] = {0};
    int immediate = 0;
    for (unsigned i = 0; i < count; i++) {
        int host = fds[i].fd < 0 ? -1 : hvf_fd_get(d, fds[i].fd);
        if (host < 0 && fds[i].fd >= 0) invalid[i] = immediate = 1;
        native[i] = (struct pollfd){host, native_poll_events(fds[i].events), 0};
    }
    for (;;) {
        uint64_t rem = 0;
        if (timeout && eom_deadline_remaining(deadline, &rem) < 0) return -1;
        int ms = immediate ? 0 : timeout ? eom_poll_milliseconds(rem) : -1;
        int r = poll(native, count, ms);
        if (r < 0) return -1;
        if (!r && !immediate && timeout) {
            if (eom_deadline_remaining(deadline, &rem) < 0) return -1;
            if (rem) continue;
        }
        int ready = 0;
        for (unsigned i = 0; i < count; i++) {
            fds[i].revents = invalid[i] ? 0x20 :
                guest_poll_events(native[i].revents, fds[i].events);
            if (fds[i].revents) ready++;
        }
        return ready;
    }
}
