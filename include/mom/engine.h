#ifndef MOM_ENGINE_H
#define MOM_ENGINE_H

#include "mom/darwin.h"
#include "mom/process.h"
#include "mrc/engine.h"

/* Execution engine selection for a guest ISA.
 *
 * The native engine wraps the same-ISA process runner. The FEX engine is the
 * slot for the x86-64/i386 translator: its ops exist and report
 * MRC_ERR_UNSUPPORTED until FEXCore is ported to Darwin. */
mrc_execution_engine_t *mom_engine_create(uint32_t guest_cpu_type,
                                          mom_process_t *process);
void mom_engine_destroy(mrc_execution_engine_t *engine);

/* Provide a list of guest initializer entry points to run in order on the
 * engine's thread. Only the FEX engine implements it today. */
void mom_engine_set_initializers(mrc_execution_engine_t *engine,
                                 const uint64_t *entries, size_t count);

/* Guest thread handle used by the MRC engine ABI. */
mrc_guest_thread_t *mom_guest_thread_create(mom_personality_t *personality);
void mom_guest_thread_destroy(mrc_guest_thread_t *thread);
void mom_guest_thread_set_arguments(mrc_guest_thread_t *thread, int argc,
                                    char *const *argv);
int mom_guest_thread_exit_status(const mrc_guest_thread_t *thread);

#endif
