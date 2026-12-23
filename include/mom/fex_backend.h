#ifndef MOM_FEX_BACKEND_H
#define MOM_FEX_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include "mrc/status.h"

/* FEXCore backend ABI.
 *
 * The Darwin port of FEXCore is an external component. When it exists it
 * provides a dynamic library exporting:
 *
 *   uint32_t    mom_fex_abi_version(void);
 *   const char *mom_fex_version_string(void);
 *   int         mom_fex_run(const mom_fex_config_t *config);
 *
 * MOM loads it at runtime (MOM_FEXCORE_PATH, default "libFEXCore.dylib"),
 * so the port can be developed and replaced without relinking libmom.
 * The host callbacks are the only way translated code may touch guest
 * memory or syscalls. */

#define MOM_FEX_ABI_VERSION 3u

typedef struct mom_fex_syscall_result {
    uint64_t value;
    int32_t error;  /* BSD errno, 0 on success */
    int32_t is_mach;
    int32_t exited;
    int32_t exit_code;
} mom_fex_syscall_result_t;

typedef struct mom_fex_host {
    uint32_t abi_version;
    uint32_t guest_cpu_type;
    void *context; /* owned by MOM for the duration of one run */
    mrc_status_t (*read_memory)(void *context, uint64_t address, void *buffer,
                                size_t size);
    mrc_status_t (*write_memory)(void *context, uint64_t address,
                                 const void *buffer, size_t size);
    void (*dispatch_syscall)(void *context, uint64_t number,
                             const uint64_t args[8],
                             mom_fex_syscall_result_t *result);
} mom_fex_host_t;

typedef struct mom_fex_config {
    uint32_t abi_version;
    uint32_t guest_cpu_type;
    uint64_t entry;
    uint64_t stack_pointer;
    uint64_t image_base;
    uint64_t image_size;
    uint64_t tls_base; /* guest FS block */
    /* Returns the executable range containing address (image, return stub,
     * shim libraries). */
    int (*exec_range)(void *context, uint64_t address, uint64_t *base,
                      uint64_t *size);
    void *exec_context;
    int kernel_entry; /* entry expects the raw kernel stack layout */
    uint64_t return_stub;
    int main_entry; /* entry is main(argc, argv, envp) */
    int guest_argc;
    char *const *guest_argv;
    uint64_t initializer_stub; /* guest stub that stops the thread */
    const uint64_t *initializers;
    size_t initializer_count;
    int needs_rebase; /* 32-bit guest backed by a host window */
    uint64_t rebase;
    int *exit_status; /* optional: guest exit code */
    const mom_fex_host_t *host;
} mom_fex_config_t;

typedef struct mom_fex_backend mom_fex_backend_t;

/* path NULL uses MOM_FEXCORE_PATH or "libFEXCore.dylib". */
mrc_status_t mom_fex_backend_open(const char *path, mom_fex_backend_t **out);
void mom_fex_backend_close(mom_fex_backend_t *backend);
uint32_t mom_fex_backend_abi(const mom_fex_backend_t *backend);
const char *mom_fex_backend_version(const mom_fex_backend_t *backend);
/* Returns 0 on success, non-zero as reported by FEXCore. */
int mom_fex_backend_run(mom_fex_backend_t *backend,
                        const mom_fex_config_t *config);

#endif
