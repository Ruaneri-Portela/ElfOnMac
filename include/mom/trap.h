#ifndef MOM_TRAP_H
#define MOM_TRAP_H

#include "mom/darwin.h"
#include "mrc/status.h"

/* Install the SIGTRAP bridge that services syscall sites patched to BRK/INT3.
 * Must run in the process that will execute the guest, before entering it. */
mrc_status_t mom_trap_install(mom_personality_t *personality);
void mom_trap_uninstall(void);

#endif
