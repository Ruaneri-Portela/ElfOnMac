#define _POSIX_C_SOURCE 200809L
#include "guest_iov.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define MAX_IOV 1024
#define LINEAR_LIMIT (1024u * 1024u)

long eom_iov_read_linear(int fd, const struct iovec *iov, int count,
                         eom_iov_reader reader)
{
    if (count < 0 || count > MAX_IOV || !reader) return -22;
    if (count && !iov) return -14;
    if (!count) return 0;
    size_t total = 0;
    int nonempty = 0, last = 0;
    for (int i = 0; i < count; i++) {
        size_t n = iov[i].iov_len;
        if (n > (size_t)SSIZE_MAX - total) return -22;
        if (n && !iov[i].iov_base) return -14;
        if (n) { nonempty++; last = i; }
        total += n;
    }
    if (!total) return 0;
    if (nonempty == 1) return reader(fd, iov[last].iov_base, total);
    /* A bounded short read is allowed; never consume more than can scatter. */
    size_t amount = total > LINEAR_LIMIT ? LINEAR_LIMIT : total;
    unsigned char *buffer = malloc(amount);
    if (!buffer) return -12;
    long r = reader(fd, buffer, amount);
    if (r > 0 && (unsigned long)r > amount) r = -5;
    if (r > 0) {
        size_t done = 0;
        for (int i = 0; i < count && done < (size_t)r; i++) {
            size_t n = iov[i].iov_len;
            if (n > (size_t)r - done) n = (size_t)r - done;
            if (n) memcpy(iov[i].iov_base, buffer + done, n);
            done += n;
        }
    }
    free(buffer);
    return r;
}
