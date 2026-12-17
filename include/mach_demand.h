#ifndef EOM_MACH_DEMAND_H
#define EOM_MACH_DEMAND_H

#include <stddef.h>

/* User-space demand paging driven by Mach exceptions.
 *
 * Darwin restores x18 (the platform register) from the thread's platform
 * state on some exception returns, which silently corrupts Linux guest code
 * that uses x18 as a general register. When this server owns the fault, the
 * interrupted register state is preserved and the page is made resident
 * before resuming the thread. */

/* Install the task exception port and start the handler thread. */
int eom_demand_start(void);

/* Mark [addr, addr+len) as demand-paged with final protection @prot.
 * Accesses fault to the handler, which maps the touched page. */
int eom_demand_guard(void *addr, size_t len, int prot);

#endif
