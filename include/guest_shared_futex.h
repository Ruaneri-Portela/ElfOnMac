#ifndef EOM_GUEST_SHARED_FUTEX_H
#define EOM_GUEST_SHARED_FUTEX_H
#include <stdint.h>
#include <time.h>
/* Subset of Linux shared futex: WAIT, WAKE(0/1/all), WAIT/WAKE_BITSET
 * with all bits. Return -1 with host errno; Darwin wake-all count is approximate. */
int eom_shared_futex(uint32_t *addr,int op,uint32_t val,const struct timespec *timeout,int mask);
#endif
