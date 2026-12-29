#ifndef MOM_ENGINE_H
#define MOM_ENGINE_H

#include "mom/darwin.h"
#include "mom/process.h"
#include "mrc/engine.h"

typedef struct mom_shared_cache mom_shared_cache_t;
typedef struct mom_dyld mom_dyld_t;

/* Execution engine selection for a guest ISA.
 *
 * The native engine wraps the same-ISA process runner. The FEX engine loads
 * the external FEXCore-Darwin backend for x86-64/i386 translation. */
mrc_execution_engine_t *mom_engine_create(uint32_t guest_cpu_type,
                                          mom_process_t *process);
void mom_engine_destroy(mrc_execution_engine_t *engine);
int mom_engine_use_rosetta_i386(mrc_execution_engine_t *engine);
/* Select the native-host Unicorn engine for i386 or PPC32. */
int mom_engine_use_unicorn(mrc_execution_engine_t *engine);

/* Provide a list of guest initializer entry points to run in order on the
 * engine's thread. Only the FEX engine implements it today. */
void mom_engine_set_initializers(mrc_execution_engine_t *engine,
                                 const uint64_t *entries, size_t count);
void mom_engine_set_shared_cache(mrc_execution_engine_t *engine,
                                 mom_shared_cache_t *cache);
void mom_engine_set_dyld(mrc_execution_engine_t *engine, mom_dyld_t *dyld);

/* Guest thread handle used by the MRC engine ABI. */
mrc_guest_thread_t *mom_guest_thread_create(mom_personality_t *personality);
void mom_guest_thread_destroy(mrc_guest_thread_t *thread);
void mom_guest_thread_set_arguments(mrc_guest_thread_t *thread, int argc,
                                    char *const *argv);
int mom_guest_thread_exit_status(const mrc_guest_thread_t *thread);

#endif
