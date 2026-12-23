#ifndef MRC_STATUS_H
#define MRC_STATUS_H

/* Portable status codes shared by every MacRuntimeCore component. The
 * numeric values are stable and deliberately independent from host errno
 * values (Linux and Darwin disagree on several of them). */
typedef enum mrc_status {
    MRC_OK = 0,
    MRC_ERR_INVALID = 1,
    MRC_ERR_NOMEM,
    MRC_ERR_IO,
    MRC_ERR_NOT_FOUND,
    MRC_ERR_EXISTS,
    MRC_ERR_PERM,
    MRC_ERR_UNSUPPORTED,
    MRC_ERR_AGAIN,
    MRC_ERR_FAULT,
    MRC_ERR_RANGE,
    MRC_ERR_INTERNAL
} mrc_status_t;

/* Human-readable, stable name (never NULL). */
const char *mrc_status_name(mrc_status_t status);

/* Bridge to the host C error model. mrc_status_to_errno(host errno)
 * returns 0 when the status maps to success. */
int mrc_status_to_errno(mrc_status_t status);
mrc_status_t mrc_status_from_errno(int error);

#endif
