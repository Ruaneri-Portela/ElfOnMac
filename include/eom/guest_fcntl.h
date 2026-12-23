#ifndef EOM_GUEST_FCNTL_H
#define EOM_GUEST_FCNTL_H
#include <stdint.h>
/* Linux ELF64 record-lock ABI; not the host struct flock. */
typedef struct {
  int16_t type,whence;
  int64_t start,len;
  int32_t pid;
} eom_flock;
long eom_fcntl(int fd,int cmd,long arg);
#endif
