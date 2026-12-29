#ifndef MRC_ENGINE_H
#define MRC_ENGINE_H

#include <stdint.h>

#include "mrc/status.h"

/* Execution engine interface.
 *
 * An engine owns instruction execution for one guest ISA; a personality
 * owns the operating-system ABI on top. Keeping them separate lets the
 * same Linux or Darwin personality run on the native backend, FEX or HVF.
 */

typedef enum mrc_engine_kind {
    MRC_ENGINE_NATIVE = 0,
    MRC_ENGINE_FEX,
    MRC_ENGINE_HVF,
    MRC_ENGINE_UNICORN
} mrc_engine_kind_t;

typedef enum mrc_engine_capability {
    MRC_ENGINE_CAP_NONE = 0,
    MRC_ENGINE_CAP_JIT = 1u << 0,
    MRC_ENGINE_CAP_SIGNALS = 1u << 1,
    MRC_ENGINE_CAP_THREADS = 1u << 2,
    MRC_ENGINE_CAP_32BIT_GUEST = 1u << 3,
    MRC_ENGINE_CAP_CODE_INVALIDATION = 1u << 4,
    MRC_ENGINE_CAP_HYPERVISOR = 1u << 5
} mrc_engine_capability_t;

typedef struct mrc_guest_thread mrc_guest_thread_t;

typedef struct mrc_engine_ops {
    const char *name;
    mrc_engine_kind_t kind;
    mrc_status_t (*initialize)(void *context);
    mrc_status_t (*create_thread)(void *context, mrc_guest_thread_t *thread);
    mrc_status_t (*run)(void *context, mrc_guest_thread_t *thread);
    void (*interrupt)(void *context, mrc_guest_thread_t *thread);
    void (*invalidate_code)(void *context, uint64_t address, uint64_t size);
    uint32_t (*capabilities)(void *context);
    void (*destroy)(void *context);
} mrc_engine_ops_t;

typedef struct mrc_execution_engine {
    const mrc_engine_ops_t *ops;
    void *context;
} mrc_execution_engine_t;

static inline const char *mrc_engine_name(const mrc_execution_engine_t *engine) {
    return engine && engine->ops && engine->ops->name ? engine->ops->name : "?";
}

static inline uint32_t mrc_engine_capabilities(
    const mrc_execution_engine_t *engine) {
    return engine && engine->ops && engine->ops->capabilities
               ? engine->ops->capabilities(engine->context)
               : 0;
}

#endif
