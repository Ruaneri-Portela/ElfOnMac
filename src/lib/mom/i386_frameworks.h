#ifndef MOM_I386_FRAMEWORKS_H
#define MOM_I386_FRAMEWORKS_H

#include "mom/process.h"

#define MOM_I386_FRAMEWORK_FIRST_OP 0x80
#define MOM_I386_THREADS_DONE INT64_MIN
/* Plain `ret` in the stub page, target of synthesized fallback stubs. */
#define MOM_I386_STUB_RET_OFFSET 0x1ed0
#define MOM_I386_LAZY_OFFSET 0x14000
#define MOM_I386_HANDLE_OFFSET 0x10000
#define MOM_I386_LAZY_STRIDE 16
#define MOM_I386_LAZY_COUNT 8192
#define MOM_I386_STUB_SIZE \
    (MOM_I386_LAZY_OFFSET + MOM_I386_LAZY_STRIDE * MOM_I386_LAZY_COUNT)

/* Writable guest heap reserved by i386 window processes. The first word is
 * the guest errno slot; libc-style bridge calls allocate above it. */
#define MOM_I386_BRIDGE_HEAP_BASE UINT64_C(0x72000000)
#define MOM_I386_BRIDGE_HEAP_SIZE (2256u * 1024u * 1024u) /* 2.2 GiB: fits below 4 GiB window */
#define MOM_I386_BRIDGE_HEAP2_BASE UINT64_C(0x20000000)
#define MOM_I386_BRIDGE_HEAP2_SIZE (1280u * 1024u * 1024u) /* 1.25 GiB: low gap below stack */

/* The main i386 process's return-stub page also contains the framework
 * thunks and read-only globals. Guest values never contain host pointers. */
void mom_i386_frameworks_init(uint8_t *page, uint32_t guest_base);
void mom_i386_set_executable(const char *path);
/* Queue one legacy __mod_init_func (terminator=0) or __mod_term_func
 * (terminator=1) entry of the main i386 image, in file order. */
void mom_i386_register_module_initializer(mom_process_t *process, uint32_t func,
                                          int terminator);
void mom_i386_dlerror_set(mom_process_t *process, const char *name);
int mom_i386_steam_load(const char *directory);
int mom_i386_steam_import(const char *symbol);
uint64_t mom_i386_framework_symbol(const mom_process_t *process,
                                   const char *name);
int64_t mom_i386_framework_call(mom_process_t *process,
                                mom_personality_t *personality,
                                uint64_t operation, const uint64_t args[8]);

#endif
