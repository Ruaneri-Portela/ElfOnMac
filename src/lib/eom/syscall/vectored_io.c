#define _POSIX_C_SOURCE 200809L
#include "eom/guest_iov.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define MAX_IOV 1024
#define LINEAR_LIMIT (1024u * 1024u)

int eom_iov_validate(const struct iovec *iov,int count,size_t *total)
{
    if (count < 0 || count > MAX_IOV) return -22;
    if (count && !iov) return -14;
    size_t sum = 0;
    for (int i = 0; i < count; i++) {
        size_t n = iov[i].iov_len;
        if (n > (size_t)SSIZE_MAX - sum) return -22;
        if (n && !iov[i].iov_base) return -14;
        sum += n;
    }
    if (total) *total = sum;
    return 0;
}

long eom_iov_read_linear(int fd, const struct iovec *iov, int count,
                         eom_iov_reader reader)
{
    if (!reader) return -22;
    size_t total;
    int rc = eom_iov_validate(iov, count, &total);
    if (rc < 0) return rc;
    int nonempty = 0, last = 0;
    for (int i = 0; i < count; i++)
        if (iov[i].iov_len) { nonempty++; last = i; }
    if (!total) return 0;
    if (nonempty == 1) {
        long r = reader(fd, iov[last].iov_base, total);
        return r > 0 && (unsigned long)r > total ? -5 : r;
    }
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
