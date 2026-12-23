#ifndef EOM_GUEST_SHARED_FUTEX_H
#define EOM_GUEST_SHARED_FUTEX_H
#include <stdint.h>
#include <time.h>
/* Process-shared futex operations: WAIT/WAKE, WAIT/WAKE_BITSET with masks,
 * REQUEUE/CMP_REQUEUE and WAKE_OP. Waiters are brokered through a shared
 * registry (see src/lib/eom/proc/shared_futex.c); return -1 with host errno. */
struct eom_shared_futex_args {
  uint32_t *addr;
  int op;
  uint32_t val;                 /* futex value or wake count */
  const struct timespec *timeout; /* timespec for waits, count otherwise */
  uint32_t *addr2;              /* requeue/wake_op target */
  uint32_t val3;                /* bitset mask, compare value or wake op */
};
/* A backing-object identity, independent of the mapping's virtual address.
 * kind=1: device/inode; kind=2: inherited anonymous mapping nonce;
 * kind=0: legacy caller without a VM registry. */
struct eom_sf_key { uint64_t kind, object, device, offset; };
/* Optional resolver installed by the guest VM. 1=known, 0=unknown. */
extern int (*eom_sf_key_resolver)(const void *, struct eom_sf_key *);
int eom_vm_futex_key(const void *, struct eom_sf_key *);
/* Session directory for the shared registry (default /tmp). */
void eom_shared_futex_set_dir(const char *dir);
int eom_shared_futex_ex(const struct eom_shared_futex_args *a);
/* Atomic wait on shared backing-object keys, returning selected index
 * or -1 with host errno. The caller validates guest memory. */
struct eom_sf_vector { uint32_t *addr; uint32_t val; };
int eom_shared_futex_waitv(const struct eom_sf_vector *vec,unsigned nr,
                           const struct timespec *deadline,int realtime);
/* Compatibility entry point for plain WAIT/WAKE/BITSET. */
int eom_shared_futex(uint32_t *addr, int op, uint32_t val,
                     const struct timespec *timeout, int mask);
#endif
