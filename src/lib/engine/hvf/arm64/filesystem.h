#ifndef EOM_HVF_FILESYSTEM_H
#define EOM_HVF_FILESYSTEM_H
#include <stdint.h>
#define HVF_PATH_MAX 4096
/* The caller owns root and the returned descriptor. Paths are rooted and
 * symlinks, parent traversal, devices and write opens are unsupported. */
int hvf_fs_open(int root, const char *path, uint64_t flags);
#endif
