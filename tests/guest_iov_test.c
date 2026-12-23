#define _POSIX_C_SOURCE 200809L
#include "eom/guest_iov.h"
#include <assert.h>
#include <limits.h>
#include <string.h>
static int calls;
static long reader(int fd, void *p, size_t n)
{
    assert(fd == 7);
    calls++;
    if (n > 19) n = 19;
    memset(p, 'x', n);
    return (long)n;
}
int main(void)
{
    char bytes[32] = {0};
    struct iovec v[32];
    for (int i = 0; i < 32; i++) v[i] = (struct iovec){bytes+i, 1};
    assert(eom_iov_read_linear(7, v, 32, reader) == 19);
    assert(calls == 1 && bytes[18] == 'x' && bytes[19] == 0);
    assert(eom_iov_read_linear(7, NULL, 1, reader) == -14);
    assert(eom_iov_read_linear(7, v, 1025, reader) == -22);
    v[0].iov_len = (size_t)SSIZE_MAX;
    assert(eom_iov_read_linear(7, v, 2, reader) == -22);
    v[0] = (struct iovec){NULL, 1};
    assert(eom_iov_read_linear(7, v, 1, reader) == -14);
    v[0] = (struct iovec){NULL, 0};
    assert(eom_iov_read_linear(7, v, 1, reader) == 0);
    assert(calls == 1);
    size_t total = 99;
    assert(eom_iov_validate(NULL, 0, &total) == 0 && total == 0);
    assert(eom_iov_validate(NULL, -1, NULL) == -22);
    assert(eom_iov_validate(NULL, 1, NULL) == -14);
    v[0] = (struct iovec){bytes, 3};
    v[1] = (struct iovec){bytes+3, 2};
    assert(eom_iov_validate(v, 2, &total) == 0 && total == 5);
    return 0;
}
