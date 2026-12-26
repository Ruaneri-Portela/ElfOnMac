#ifndef MOM_I386_FRAMEWORKS_H
#define MOM_I386_FRAMEWORKS_H

#include "mom/process.h"

#define MOM_I386_FRAMEWORK_FIRST_OP 0x80

/* The main i386 process's return-stub page also contains the framework
 * thunks and read-only globals. Guest values never contain host pointers. */
void mom_i386_frameworks_init(uint8_t *page, uint32_t guest_base);
uint64_t mom_i386_framework_symbol(const mom_process_t *process,
                                   const char *name);
int64_t mom_i386_framework_call(mom_process_t *process, uint64_t operation,
                                const uint64_t args[8]);

#endif
