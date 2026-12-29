#include "mom/engine.h"
#include "i386_frameworks.h"

#include "mom/dyld.h"
#include "mom/fex_backend.h"
#include "mom/fex_host.h"
#include "mom/shared_cache.h"

#include <limits.h>
#include <mach-o/loader.h>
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
    mom_shared_cache_t *cache;
    mom_dyld_t *dyld;
    mom_fex_backend_t *backend;
    int unicorn;
    uint32_t guest_cpu;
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

/* The translation core is an external Darwin port loaded at runtime. */
typedef struct mom_fex_call {
    mom_process_t *process;
    mom_personality_t *personality;
    mom_shared_cache_t *cache;
    mom_dyld_t *dyld;
} mom_fex_call_t;

static mrc_status_t fex_read_memory(void *context, uint64_t address,
                                    void *buffer, size_t size) {
    mom_fex_call_t *call = context;
    if (!call || !call->process || !buffer) return MRC_ERR_INVALID;
    if (!mom_process_check_range(call->process, address, size, 0))
        return MRC_ERR_FAULT;
    uint64_t host_address =
        mom_process_guest_to_host(call->process, address);
    if (host_address < address || host_address > UINT64_MAX - size)
        return MRC_ERR_RANGE;
    memcpy(buffer, (const void *)(uintptr_t)host_address, size);
    return MRC_OK;
}

static mrc_status_t fex_write_memory(void *context, uint64_t address,
                                     const void *buffer, size_t size) {
    mom_fex_call_t *call = context;
    if (!call || !call->process || !buffer) return MRC_ERR_INVALID;
    if (!mom_process_check_range(call->process, address, size, 1))
        return MRC_ERR_FAULT;
    uint64_t host_address =
        mom_process_guest_to_host(call->process, address);
    if (host_address < address || host_address > UINT64_MAX - size)
        return MRC_ERR_RANGE;
    memcpy((void *)(uintptr_t)host_address, buffer, size);
    return MRC_OK;
}

static int fex_macho_version(mom_fex_call_t *call, uint64_t mh_address,
                             uint32_t platform, int minos,
                             uint32_t *version_out) {
    struct mach_header_64 header;
    if (!version_out) return 0;
    if (mh_address > UINT64_MAX - sizeof(header) ||
        fex_read_memory(call, mh_address, &header, sizeof(header)) != MRC_OK ||
        header.magic != MH_MAGIC_64 ||
        header.sizeofcmds < sizeof(struct load_command) ||
        header.sizeofcmds > 16 * 1024 * 1024)
        return 0;
    if (mh_address > UINT64_MAX - sizeof(header) - header.sizeofcmds)
        return 0;

    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return 0;
    if (fex_read_memory(call, mh_address + sizeof(header), commands,
                        header.sizeofcmds) != MRC_OK) {
        free(commands);
        return 0;
    }

    int found = 0;
    uint32_t offset = 0;
    for (uint32_t i = 0;
         i < header.ncmds && offset <= header.sizeofcmds -
                                            sizeof(struct load_command);
         i++) {
        struct load_command command;
        memcpy(&command, commands + offset, sizeof(command));
        if (command.cmdsize < sizeof(command) ||
            command.cmdsize > header.sizeofcmds - offset)
            break;
        if (command.cmd == LC_BUILD_VERSION &&
            command.cmdsize >= sizeof(struct build_version_command)) {
            struct build_version_command build;
            memcpy(&build, commands + offset, sizeof(build));
            if (build.platform == platform) {
                *version_out = minos ? build.minos : build.sdk;
                found = 1;
                break;
            }
        } else if (command.cmd == LC_VERSION_MIN_MACOSX &&
                   platform == PLATFORM_MACOS &&
                   command.cmdsize >= sizeof(struct version_min_command)) {
            struct version_min_command build;
            memcpy(&build, commands + offset, sizeof(build));
            if (build.sdk != 0) {
                *version_out = minos ? build.version : build.sdk;
                found = 1;
                break;
            }
        }
        offset += command.cmdsize;
    }
    free(commands);
    return found;
}

static int fex_dyld_sdk_at_least(mom_fex_call_t *call, uint64_t mh_address,
                                 uint64_t requested) {
    uint32_t platform = (uint32_t)requested;
    uint32_t requested_version = (uint32_t)(requested >> 32);
    uint32_t sdk = 0;
    return fex_macho_version(call, mh_address, platform, 0, &sdk) &&
           sdk >= requested_version;
}

static uint64_t fex_dyld_program_version_token(mom_fex_call_t *call,
                                               int minos) {
    uint32_t version = 0;
    if (!fex_macho_version(call, mom_process_base(call->process),
                           PLATFORM_MACOS, minos, &version))
        return 0;
    return ((uint64_t)version << 32) | PLATFORM_MACOS;
}

static int fex_read_guest_string(mom_fex_call_t *call, uint64_t address,
                                 char *buffer, size_t capacity) {
    if (!address || !buffer || capacity < 2) return 0;
    for (size_t i = 0; i + 1 < capacity; i++) {
        if (address > UINT64_MAX - i ||
            fex_read_memory(call, address + i, &buffer[i], 1) != MRC_OK)
            return 0;
        if (!buffer[i]) return 1;
    }
    buffer[capacity - 1] = '\0';
    return 0;
}

static int fex_library_name_matches(const char *requested,
                                    const char *install_name) {
    const char *name = strrchr(install_name, '/');
    name = name ? name + 1 : install_name;
    if (!strncmp(name, "lib", 3)) name += 3;
    size_t name_length = strcspn(name, ".");
    return strlen(requested) == name_length &&
           memcmp(requested, name, name_length) == 0;
}

static int fex_image_library_version(mom_fex_call_t *call,
                                     uint64_t image_base,
                                     const char *requested, int dependency,
                                     int32_t *version_out) {
    struct mach_header_64 header;
    if (!version_out ||
        fex_read_memory(call, image_base, &header, sizeof(header)) != MRC_OK ||
        header.magic != MH_MAGIC_64 ||
        header.sizeofcmds < sizeof(struct load_command) ||
        header.sizeofcmds > 16 * 1024 * 1024 ||
        image_base > UINT64_MAX - sizeof(header) - header.sizeofcmds)
        return 0;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return 0;
    if (fex_read_memory(call, image_base + sizeof(header), commands,
                        header.sizeofcmds) != MRC_OK) {
        free(commands);
        return 0;
    }

    int found = 0;
    uint32_t offset = 0;
    for (uint32_t i = 0;
         i < header.ncmds && offset <= header.sizeofcmds -
                                            sizeof(struct load_command);
         i++) {
        struct load_command command;
        memcpy(&command, commands + offset, sizeof(command));
        if (command.cmdsize < sizeof(command) ||
            command.cmdsize > header.sizeofcmds - offset)
            break;
        int is_dylib = command.cmd == LC_ID_DYLIB;
        if (dependency) {
            is_dylib = command.cmd == LC_LOAD_DYLIB ||
                       command.cmd == LC_LOAD_WEAK_DYLIB ||
                       command.cmd == LC_REEXPORT_DYLIB ||
                       command.cmd == LC_LOAD_UPWARD_DYLIB ||
                       command.cmd == LC_LAZY_LOAD_DYLIB;
        }
        if (is_dylib && command.cmdsize >= sizeof(struct dylib_command)) {
            struct dylib_command dylib;
            memcpy(&dylib, commands + offset, sizeof(dylib));
            if (dylib.dylib.name.offset < command.cmdsize) {
                const char *path = (const char *)commands + offset +
                                   dylib.dylib.name.offset;
                size_t available = command.cmdsize - dylib.dylib.name.offset;
                if (memchr(path, '\0', available) &&
                    fex_library_name_matches(requested, path)) {
                    *version_out = (int32_t)dylib.dylib.current_version;
                    found = 1;
                    break;
                }
            }
        }
        offset += command.cmdsize;
    }
    free(commands);
    return found;
}

static int32_t fex_dyld_library_version(mom_fex_call_t *call,
                                        uint64_t name_address,
                                        int runtime) {
    char requested[1024];
    if (!fex_read_guest_string(call, name_address, requested,
                               sizeof(requested)))
        return -1;
    int32_t version = -1;
    if (!runtime) {
        (void)fex_image_library_version(
            call, mom_process_base(call->process), requested, 1, &version);
        return version;
    }
    if (!call->cache) return -1;
    for (size_t i = 0; i < mom_shared_cache_image_count(call->cache); i++) {
        const char *path = mom_shared_cache_image_path(call->cache, i);
        if (!path || !fex_library_name_matches(requested, path)) continue;
        if (fex_image_library_version(
                call, mom_shared_cache_image_address(call->cache, i),
                requested, 0, &version))
            return version;
    }
    return -1;
}

static int fex_next_initializer(void *context, uint64_t *entry) {
    mom_fex_call_t *call = context;
    if (!call || !call->dyld || !entry) return 0;
    return mom_dyld_next_initializer(call->dyld, entry);
}

static void fex_dispatch_syscall(void *context, uint64_t number,
                                 const uint64_t args[8],
                                 mom_fex_syscall_result_t *out) {
    mom_fex_call_t *call = context;
    if (!call || !call->personality || !out) return;
    if (number >= MOM_FEX_SYSCALL_HOST_BASE &&
        number < MOM_FEX_SYSCALL_HOST_BASE + MOM_FEX_HOST_OP_COUNT) {
        mom_fex_host_service(call->process, call->personality,
                             number - MOM_FEX_SYSCALL_HOST_BASE, args, 6,
                             out);
        return;
    }
    if (number == MOM_FEX_SYSCALL_DLCLOSE) {
        uint32_t dso = 0;
        mrc_status_t rc = mom_dyld_close_guest(call->dyld, args[0], &dso);
        out->value = rc == MRC_OK ? dso : UINT32_MAX;
        if (mom_process_window_base(call->process))
            mom_i386_dlerror_set(call->process, rc == MRC_OK ? NULL : "dlclose handle");
        return;
    }
    if (number == MOM_FEX_SYSCALL_LAZY_BIND) {
        out->value = mom_dyld_lazy_bind(call->dyld, args[0]);
        out->exited = !out->value;
        out->exit_code = out->exited ? 127 : 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DLOPEN ||
        number == MOM_FEX_SYSCALL_DLSYM) {
        uint64_t value = 0;
        mrc_status_t status = MRC_ERR_NOT_FOUND;
        char name[PATH_MAX] = {0};
        if (call->dyld &&
            (number == MOM_FEX_SYSCALL_DLOPEN
                 ? fex_read_guest_string(call, args[0], name, sizeof(name))
                 : fex_read_guest_string(call, args[1], name, sizeof(name)))) {
            status = number == MOM_FEX_SYSCALL_DLOPEN
                         ? mom_dyld_dlopen(call->dyld, name, args[1], &value)
                         : mom_dyld_dlsym(call->dyld, args[0], name, &value);
        }
        if (mom_process_window_base(call->process))
            mom_i386_dlerror_set(call->process, status == MRC_OK ? NULL : name);
        out->value = status == MRC_OK ? value : 0;
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_SDK_AT_LEAST) {
        out->value = fex_dyld_sdk_at_least(call, args[0], args[1]);
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_PROGRAM_SDK_AT_LEAST) {
        out->value = fex_dyld_sdk_at_least(
            call, mom_process_base(call->process), args[0]);
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_GET_IMAGE_SLIDE) {
        out->value = args[0] == mom_process_base(call->process)
                         ? mom_process_slide(call->process)
                         : 0;
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_GET_IMAGE_HEADER) {
        uint64_t image = 0;
        if (args[0] == 0) {
            image = mom_process_base(call->process);
        } else if (call->cache &&
                   args[0] - 1 < mom_shared_cache_image_count(call->cache)) {
            image = mom_shared_cache_image_address(call->cache,
                                                   (size_t)(args[0] - 1));
        }
        out->value = image;
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_PROGRAM_SDK_TOKEN ||
        number == MOM_FEX_SYSCALL_DYLD_PROGRAM_MINOS_TOKEN) {
        out->value = fex_dyld_program_version_token(
            call, number == MOM_FEX_SYSCALL_DYLD_PROGRAM_MINOS_TOKEN);
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_TOKEN_PLATFORM) {
        out->value = (uint32_t)args[0];
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_TOKEN_AT_LEAST) {
        uint32_t token_platform = (uint32_t)args[0];
        uint32_t token_version = (uint32_t)(args[0] >> 32);
        uint32_t requested_platform = (uint32_t)args[1];
        uint32_t requested_version = (uint32_t)(args[1] >> 32);
        out->value = token_platform == requested_platform &&
                     token_version >= requested_version;
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_LINK_TIME_LIB_VERSION ||
        number == MOM_FEX_SYSCALL_DYLD_RUNTIME_LIB_VERSION) {
        out->value = (uint64_t)(int64_t)fex_dyld_library_version(
            call, args[0],
            number == MOM_FEX_SYSCALL_DYLD_RUNTIME_LIB_VERSION);
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
    if (number == MOM_FEX_SYSCALL_DYLD_IS_MEMORY_IMMUTABLE) {
        out->value = mom_process_check_range(call->process, args[0],
                                             (size_t)args[1], 0) &&
                     !mom_process_check_range(call->process, args[0],
                                              (size_t)args[1], 1);
        out->error = 0;
        out->is_mach = 0;
        out->exited = 0;
        out->exit_code = 0;
        return;
    }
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
    if (fex->unicorn) return MRC_OK;
#if !defined(__aarch64__) && !defined(__arm64__)
    return MRC_ERR_UNSUPPORTED;
#else
    if (fex->guest_cpu != MOM_CPU_TYPE_I386 && fex->guest_cpu != MOM_CPU_TYPE_X86_64)
        return MRC_ERR_UNSUPPORTED;
#endif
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
    if (!fex || (!fex->backend && !fex->unicorn) || !fex->process || !thread)
        return MRC_ERR_INVALID;
    mom_fex_call_t call = {
        .process = fex->process,
        .personality = thread->personality,
        .cache = fex->cache,
        .dyld = fex->dyld,
    };
    mom_fex_host_t host = {
        .abi_version = MOM_FEX_ABI_VERSION,
        .guest_cpu_type = mom_process_cpu_type(fex->process),
        .context = &call,
        .read_memory = fex_read_memory,
        .write_memory = fex_write_memory,
        .dispatch_syscall = fex_dispatch_syscall,
        .next_initializer = fex_next_initializer,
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
    int result;
#ifdef MOM_UNICORN
    extern int mom_rosetta_i386_run(const mom_fex_config_t *);
    extern int mom_unicorn_ppc_run(const mom_fex_config_t *);
    if (fex->unicorn) result = (fex->guest_cpu == MOM_CPU_TYPE_POWERPC || fex->guest_cpu == MOM_CPU_TYPE_POWERPC64)
        ? mom_unicorn_ppc_run(&config) : mom_rosetta_i386_run(&config);
    else
#endif
        result = mom_fex_backend_run(fex->backend, &config);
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
    /* interrupt/invalidate_code are currently stubs: do not advertise them. */
    return MRC_ENGINE_CAP_JIT | MRC_ENGINE_CAP_32BIT_GUEST;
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

static const mrc_engine_ops_t g_unicorn_ops = {
    .name = "unicorn",
    .kind = MRC_ENGINE_UNICORN,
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
        fex->guest_cpu = guest_cpu_type;
        engine->ops = &g_fex_ops;
        engine->context = fex;
    }
    return engine;
}

int mom_engine_use_unicorn(mrc_execution_engine_t *engine) {
#ifdef MOM_UNICORN
    if (!engine || (engine->ops != &g_fex_ops && engine->ops != &g_unicorn_ops)) return 0;
    mom_fex_engine_t *ctx = engine->context;
    if (ctx->guest_cpu != MOM_CPU_TYPE_I386 && ctx->guest_cpu != MOM_CPU_TYPE_POWERPC && ctx->guest_cpu != MOM_CPU_TYPE_POWERPC64) return 0;
    ctx->unicorn = 1;
    engine->ops = &g_unicorn_ops;
    return 1;
#else
    (void)engine;
    return 0;
#endif
}

int mom_engine_use_rosetta_i386(mrc_execution_engine_t *engine) {
    if (!engine || engine->ops != &g_fex_ops) return 0;
    mom_fex_engine_t *ctx = engine->context;
    return ctx->guest_cpu == MOM_CPU_TYPE_I386 && mom_engine_use_unicorn(engine);
}

void mom_engine_destroy(mrc_execution_engine_t *engine) {
    if (!engine) return;
    if (engine->ops && engine->ops->destroy) engine->ops->destroy(engine->context);
    free(engine);
}

void mom_engine_set_initializers(mrc_execution_engine_t *engine,
                                 const uint64_t *entries, size_t count) {
    if (!engine || !engine->ops || (engine->ops->kind != MRC_ENGINE_FEX && engine->ops->kind != MRC_ENGINE_UNICORN))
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

void mom_engine_set_shared_cache(mrc_execution_engine_t *engine,
                                 mom_shared_cache_t *cache) {
    if (!engine || !engine->ops || (engine->ops->kind != MRC_ENGINE_FEX && engine->ops->kind != MRC_ENGINE_UNICORN))
        return;
    mom_fex_engine_t *fex = engine->context;
    if (fex) fex->cache = cache;
}

void mom_engine_set_dyld(mrc_execution_engine_t *engine, mom_dyld_t *dyld) {
    if (!engine || !engine->ops || (engine->ops->kind != MRC_ENGINE_FEX && engine->ops->kind != MRC_ENGINE_UNICORN))
        return;
    mom_fex_engine_t *fex = engine->context;
    if (fex) fex->dyld = dyld;
}
