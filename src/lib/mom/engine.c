#include "mom/engine.h"

#include "mom/fex_backend.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* MOM's concrete implementation of the opaque MRC thread handle. */
struct mrc_guest_thread {
    mom_personality_t *personality;
    int argc;
    char **argv;
    int exit_status;
};

typedef struct mom_native_engine {
    mom_process_t *process;
} mom_native_engine_t;

typedef struct mom_fex_engine {
    mom_process_t *process;
    mom_fex_backend_t *backend;
    uint64_t *initializers;
    size_t initializer_count;
} mom_fex_engine_t;

mrc_guest_thread_t *mom_guest_thread_create(mom_personality_t *personality) {
    mrc_guest_thread_t *thread = calloc(1, sizeof(*thread));
    if (!thread) return NULL;
    thread->personality = personality;
    return thread;
}

void mom_guest_thread_destroy(mrc_guest_thread_t *thread) { free(thread); }

void mom_guest_thread_set_arguments(mrc_guest_thread_t *thread, int argc,
                                    char *const *argv) {
    if (!thread) return;
    thread->argc = argc;
    thread->argv = (char **)argv;
}

int mom_guest_thread_exit_status(const mrc_guest_thread_t *thread) {
    return thread ? thread->exit_status : -1;
}

static mrc_status_t native_initialize(void *context) {
    return context ? MRC_OK : MRC_ERR_INVALID;
}

static mrc_status_t native_create_thread(void *context,
                                         mrc_guest_thread_t *thread) {
    (void)context;
    return thread ? MRC_OK : MRC_ERR_INVALID;
}

static mrc_status_t native_run(void *context, mrc_guest_thread_t *thread) {
    mom_native_engine_t *native = context;
    if (!native || !native->process || !thread) return MRC_ERR_INVALID;
    int status = 0;
    mrc_status_t result =
        mom_process_run(native->process, thread->personality, &status);
    thread->exit_status = status;
    return result;
}

static void native_interrupt(void *context, mrc_guest_thread_t *thread) {
    (void)context;
    (void)thread;
}

static void native_invalidate_code(void *context, uint64_t address,
                                   uint64_t size) {
    (void)context;
    (void)address;
    (void)size;
}

static uint32_t native_capabilities(void *context) {
    (void)context;
    return MRC_ENGINE_CAP_SIGNALS | MRC_ENGINE_CAP_THREADS;
}

static void native_destroy(void *context) { free(context); }

static const mrc_engine_ops_t g_native_ops = {
    .name = "native",
    .kind = MRC_ENGINE_NATIVE,
    .initialize = native_initialize,
    .create_thread = native_create_thread,
    .run = native_run,
    .interrupt = native_interrupt,
    .invalidate_code = native_invalidate_code,
    .capabilities = native_capabilities,
    .destroy = native_destroy,
};

/* FEX backend slot. The translation core is an external Darwin port loaded
 * at runtime; until it is available the engine fails explicitly. */
typedef struct mom_fex_call {
    mom_process_t *process;
    mom_personality_t *personality;
} mom_fex_call_t;

static mrc_status_t fex_read_memory(void *context, uint64_t address,
                                    void *buffer, size_t size) {
    mom_fex_call_t *call = context;
    if (!call || !call->process || !buffer) return MRC_ERR_INVALID;
    if (!mom_process_check_range(call->process, address, size, 0))
        return MRC_ERR_FAULT;
    memcpy(buffer, (const void *)(uintptr_t)address, size);
    return MRC_OK;
}

static mrc_status_t fex_write_memory(void *context, uint64_t address,
                                     const void *buffer, size_t size) {
    mom_fex_call_t *call = context;
    if (!call || !call->process || !buffer) return MRC_ERR_INVALID;
    if (!mom_process_check_range(call->process, address, size, 1))
        return MRC_ERR_FAULT;
    memcpy((void *)(uintptr_t)address, buffer, size);
    return MRC_OK;
}

static void fex_dispatch_syscall(void *context, uint64_t number,
                                 const uint64_t args[8],
                                 mom_fex_syscall_result_t *out) {
    mom_fex_call_t *call = context;
    if (!call || !call->personality || !out) return;
    mom_syscall_result_t result;
    memset(&result, 0, sizeof(result));
    mom_personality_dispatch(call->personality, number, args, &result);
    out->value = (uint64_t)result.value;
    out->error = result.error;
    out->is_mach = result.is_mach;
    out->exited = result.exited;
    out->exit_code = result.exit_code;
}

static mrc_status_t fex_initialize(void *context) {
    mom_fex_engine_t *fex = context;
    if (!fex) return MRC_ERR_INVALID;
    mrc_status_t status = mom_fex_backend_open(NULL, &fex->backend);
    if (status != MRC_OK) return MRC_ERR_UNSUPPORTED;
    if (mom_fex_backend_abi(fex->backend) != MOM_FEX_ABI_VERSION) {
        mom_fex_backend_close(fex->backend);
        fex->backend = NULL;
        return MRC_ERR_UNSUPPORTED;
    }
    return MRC_OK;
}

static mrc_status_t fex_create_thread(void *context,
                                      mrc_guest_thread_t *thread) {
    (void)context;
    return thread ? MRC_OK : MRC_ERR_INVALID;
}

static int fex_exec_range(void *context, uint64_t address, uint64_t *base,
                          uint64_t *size) {
    return mom_process_executable_range(context, address, base, size);
}

static mrc_status_t fex_run(void *context, mrc_guest_thread_t *thread) {
    mom_fex_engine_t *fex = context;
    if (!fex || !fex->backend || !fex->process || !thread)
        return MRC_ERR_INVALID;
    mom_fex_call_t call = {
        .process = fex->process,
        .personality = thread->personality,
    };
    mom_fex_host_t host = {
        .abi_version = MOM_FEX_ABI_VERSION,
        .guest_cpu_type = mom_process_cpu_type(fex->process),
        .context = &call,
        .read_memory = fex_read_memory,
        .write_memory = fex_write_memory,
        .dispatch_syscall = fex_dispatch_syscall,
    };
    int exit_status = 0;
    mom_fex_config_t config = {
        .abi_version = MOM_FEX_ABI_VERSION,
        .guest_cpu_type = mom_process_cpu_type(fex->process),
        .entry = mom_process_entry(fex->process),
        .stack_pointer = mom_process_stack_top(fex->process),
        .image_base = mom_process_base(fex->process),
        .image_size = mom_process_image_size(fex->process),
        .tls_base = mom_process_tls_base(fex->process),
        .exec_range = fex_exec_range,
        .exec_context = fex->process,
        .return_stub = mom_process_return_stub(fex->process),
        .main_entry = mom_process_main_entry(fex->process),
        .kernel_entry = mom_process_kernel_entry(fex->process),
        .guest_argc = thread->argc,
        .guest_argv = thread->argv,
        .initializer_stub = mom_process_initializer_stub(fex->process),
        .initializers = fex->initializers,
        .initializer_count = fex->initializer_count,
        .needs_rebase = mom_process_window_base(fex->process) != 0,
        .rebase = mom_process_window_base(fex->process),
        .exit_status = &exit_status,
        .host = &host,
    };
    int result = mom_fex_backend_run(fex->backend, &config);
    if (thread) thread->exit_status = exit_status;
    return result == 0 ? MRC_OK : MRC_ERR_INTERNAL;
}

static void fex_interrupt(void *context, mrc_guest_thread_t *thread) {
    (void)context;
    (void)thread;
}

static void fex_invalidate_code(void *context, uint64_t address, uint64_t size) {
    (void)context;
    (void)address;
    (void)size;
}

static uint32_t fex_capabilities(void *context) {
    (void)context;
    return MRC_ENGINE_CAP_JIT | MRC_ENGINE_CAP_32BIT_GUEST |
           MRC_ENGINE_CAP_CODE_INVALIDATION;
}

static void fex_destroy(void *context) {
    mom_fex_engine_t *fex = context;
    if (!fex) return;
    mom_fex_backend_close(fex->backend);
    free(fex->initializers);
    free(fex);
}

static const mrc_engine_ops_t g_fex_ops = {
    .name = "fex-darwin",
    .kind = MRC_ENGINE_FEX,
    .initialize = fex_initialize,
    .create_thread = fex_create_thread,
    .run = fex_run,
    .interrupt = fex_interrupt,
    .invalidate_code = fex_invalidate_code,
    .capabilities = fex_capabilities,
    .destroy = fex_destroy,
};

static uint32_t host_cpu_type(void) {
#if defined(__aarch64__) || defined(__arm64__)
    return MOM_CPU_TYPE_ARM64;
#elif defined(__x86_64__)
    return MOM_CPU_TYPE_X86_64;
#else
    return MOM_CPU_TYPE_I386;
#endif
}

mrc_execution_engine_t *mom_engine_create(uint32_t guest_cpu_type,
                                          mom_process_t *process) {
    mrc_execution_engine_t *engine = calloc(1, sizeof(*engine));
    if (!engine) return NULL;
    if (guest_cpu_type == host_cpu_type()) {
        mom_native_engine_t *native = calloc(1, sizeof(*native));
        if (!native) {
            free(engine);
            return NULL;
        }
        native->process = process;
        engine->ops = &g_native_ops;
        engine->context = native;
    } else {
        mom_fex_engine_t *fex = calloc(1, sizeof(*fex));
        if (!fex) {
            free(engine);
            return NULL;
        }
        fex->process = process;
        engine->ops = &g_fex_ops;
        engine->context = fex;
    }
    return engine;
}

void mom_engine_destroy(mrc_execution_engine_t *engine) {
    if (!engine) return;
    if (engine->ops && engine->ops->destroy) engine->ops->destroy(engine->context);
    free(engine);
}

void mom_engine_set_initializers(mrc_execution_engine_t *engine,
                                 const uint64_t *entries, size_t count) {
    if (!engine || !engine->ops || engine->ops->kind != MRC_ENGINE_FEX)
        return;
    mom_fex_engine_t *fex = engine->context;
    if (!fex) return;
    free(fex->initializers);
    fex->initializers = NULL;
    fex->initializer_count = 0;
    if (!entries || !count) return;
    fex->initializers = malloc(count * sizeof(*fex->initializers));
    if (!fex->initializers) return;
    memcpy(fex->initializers, entries, count * sizeof(*fex->initializers));
    fex->initializer_count = count;
}
