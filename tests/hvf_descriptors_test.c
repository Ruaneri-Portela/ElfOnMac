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
    char c = 0;
    assert(read(a, &c, 1) == -1 && errno == EAGAIN);
    int n = hvf_fd_dup(&d, p[1]);
    assert(n >= 0 && n != p[1]);
    assert(hvf_fd_close(&d, p[1]) == 0);
    assert(write(hvf_fd_get(&d, n), "x", 1) == 1);
    assert(read(a, &c, 1) == 1 && c == 'x');
    assert(hvf_fd_dup3(&d, n, n, 0) == -1 && errno == EINVAL);
    assert(hvf_fd_dup3(&d, n, 200, 0x80000) == 200);
    assert(hvf_fd_close(&d, n) == 0);
    assert(hvf_fd_close(&d, 200) == 0);
    assert(read(a, &c, 1) == 0);
    assert(hvf_fd_get(&d, 256) == -1 && errno == EBADF);
    assert(hvf_fd_pipe(&d, p, 1) == -1 && errno == EINVAL);
    int stdout_before = fcntl(STDOUT_FILENO, F_GETFD);
    hvf_fd_destroy(&d);
    assert(fcntl(STDOUT_FILENO, F_GETFD) == stdout_before);
    return 0;
}
