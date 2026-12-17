#include "src/lib/engine/hvf/arm64/descriptors.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int main(void)
{
    struct hvf_descriptors d;
    hvf_fd_init(&d);
    int p[2];
    assert(hvf_fd_pipe(&d, p, 0x800) == 0);
    int a = hvf_fd_get(&d, p[0]), b = hvf_fd_get(&d, p[1]);
    assert(a >= 0 && b >= 0 && (fcntl(a, F_GETFL) & O_NONBLOCK));
    assert(hvf_fd_fcntl(&d, p[0], 1, 0) == 0);
    assert(fcntl(a, F_GETFD) & FD_CLOEXEC);
    assert(hvf_fd_fcntl(&d, p[0], 2, 1) == 0);
    assert(hvf_fd_fcntl(&d, p[0], 1, 0) == 1);
    int alias = hvf_fd_fcntl(&d, p[0], 0, 100);
    assert(alias == 100 && hvf_fd_fcntl(&d, alias, 1, 0) == 0);
    assert(hvf_fd_fcntl(&d, alias, 4, 0) == 0);
    assert(!(hvf_fd_fcntl(&d, p[0], 3, 0) & 0x800));
    assert(hvf_fd_fcntl(&d, alias, 4, 0x800) == 0);
    assert(hvf_fd_fcntl(&d, p[0], 3, 0) & 0x800);
    assert(hvf_fd_close(&d, alias) == 0);
    alias = hvf_fd_fcntl(&d, p[0], 1030, 100);
    assert(alias == 100 && hvf_fd_fcntl(&d, alias, 1, 0) == 1);
    assert(hvf_fd_close(&d, alias) == 0);
    assert(hvf_fd_fcntl(&d, p[0], 0, HVF_FD_MAX) == -1 && errno == EINVAL);
    assert(hvf_fd_fcntl(&d, p[0], 5, 1) == -1 && errno == EINVAL);
    char c = 0;
    assert(read(a, &c, 1) == -1 && errno == EAGAIN);
    struct timespec zero = {0, 0}, bad = {0, 1000000000};
    struct hvf_pollfd pollfds[3] = {{p[0], 1, 0}, {-1, 1, 99}, {256, 1, 0}};
    assert(hvf_fd_poll(&d, pollfds, 3, NULL) == 1);
    assert(pollfds[0].revents == 0 && pollfds[1].revents == 0 &&
           pollfds[2].revents == 0x20);
    assert(hvf_fd_poll(&d, pollfds, 1, &zero) == 0);
    assert(hvf_fd_poll(&d, pollfds, 1, &bad) == -1 && errno == EINVAL);
    assert(write(b, "P", 1) == 1);
    assert(hvf_fd_poll(&d, pollfds, 1, &zero) == 1 && pollfds[0].revents == 1);
    assert(read(a, &c, 1) == 1 && c == 'P');
    int n = hvf_fd_dup(&d, p[1]);
    assert(n >= 0 && n != p[1]);
    assert(hvf_fd_close(&d, p[1]) == 0);
    assert(write(hvf_fd_get(&d, n), "x", 1) == 1);
    assert(read(a, &c, 1) == 1 && c == 'x');
    assert(hvf_fd_dup3(&d, n, n, 0) == -1 && errno == EINVAL);
    assert(hvf_fd_dup3(&d, n, 200, 0x80000) == 200);
    assert(hvf_fd_fcntl(&d, 200, 1, 0) == 1);
    assert(hvf_fd_close(&d, n) == 0);
    assert(hvf_fd_close(&d, 200) == 0);
    assert(read(a, &c, 1) == 0);
    assert(hvf_fd_get(&d, 256) == -1 && errno == EBADF);
    assert(hvf_fd_pipe(&d, p, 1) == -1 && errno == EINVAL);
    assert(hvf_fd_pipe(&d, p, 0x80000) == 0);
    assert(hvf_fd_fcntl(&d, p[0], 1, 0) == 1);
    assert(hvf_fd_fcntl(&d, p[1], 1, 0) == 1);
    assert(hvf_fd_close(&d, p[0]) == 0);
    assert(hvf_fd_close(&d, p[1]) == 0);
    int adopted = open("/dev/null", O_RDONLY);
    assert(adopted >= 0);
    int guest = hvf_fd_adopt(&d, adopted, 1);
    assert(guest >= 0 && hvf_fd_fcntl(&d, guest, 1, 0) == 1);
    assert(fcntl(adopted, F_GETFD) & FD_CLOEXEC);
    assert(hvf_fd_close(&d, guest) == 0);
    int stdout_before = fcntl(STDOUT_FILENO, F_GETFD);
    hvf_fd_destroy(&d);
    assert(fcntl(STDOUT_FILENO, F_GETFD) == stdout_before);
    return 0;
}
