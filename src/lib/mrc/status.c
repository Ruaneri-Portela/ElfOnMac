#include "mrc/status.h"

#include <errno.h>

const char *mrc_status_name(mrc_status_t status) {
    switch (status) {
    case MRC_OK: return "ok";
    case MRC_ERR_INVALID: return "invalid";
    case MRC_ERR_NOMEM: return "no-memory";
    case MRC_ERR_IO: return "io";
    case MRC_ERR_NOT_FOUND: return "not-found";
    case MRC_ERR_EXISTS: return "exists";
    case MRC_ERR_PERM: return "permission";
    case MRC_ERR_UNSUPPORTED: return "unsupported";
    case MRC_ERR_AGAIN: return "again";
    case MRC_ERR_FAULT: return "fault";
    case MRC_ERR_RANGE: return "range";
    case MRC_ERR_INTERNAL: return "internal";
    }
    return "unknown";
}

int mrc_status_to_errno(mrc_status_t status) {
    switch (status) {
    case MRC_OK: return 0;
    case MRC_ERR_INVALID: return EINVAL;
    case MRC_ERR_NOMEM: return ENOMEM;
    case MRC_ERR_IO: return EIO;
    case MRC_ERR_NOT_FOUND: return ENOENT;
    case MRC_ERR_EXISTS: return EEXIST;
    case MRC_ERR_PERM: return EACCES;
    case MRC_ERR_UNSUPPORTED: return ENOTSUP;
    case MRC_ERR_AGAIN: return EAGAIN;
    case MRC_ERR_FAULT: return EFAULT;
    case MRC_ERR_RANGE: return ERANGE;
    case MRC_ERR_INTERNAL: return EIO;
    }
    return EINVAL;
}

mrc_status_t mrc_status_from_errno(int error) {
    switch (error) {
    case 0: return MRC_OK;
    case EINVAL: return MRC_ERR_INVALID;
    case ENOMEM: return MRC_ERR_NOMEM;
    case EIO: return MRC_ERR_IO;
    case ENOENT: return MRC_ERR_NOT_FOUND;
    case EEXIST: return MRC_ERR_EXISTS;
    case EACCES:
    case EPERM: return MRC_ERR_PERM;
    case EAGAIN: return MRC_ERR_AGAIN;
    case EFAULT: return MRC_ERR_FAULT;
    case ERANGE: return MRC_ERR_RANGE;
    default: break;
    }
#if defined(ENOTSUP)
    if (error == ENOTSUP) return MRC_ERR_UNSUPPORTED;
#endif
#if defined(EOPNOTSUPP) && (!defined(ENOTSUP) || EOPNOTSUPP != ENOTSUP)
    if (error == EOPNOTSUPP) return MRC_ERR_UNSUPPORTED;
#endif
    return MRC_ERR_IO;
}
