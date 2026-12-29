#ifndef EOM_FEX_BACKEND_H
#define EOM_FEX_BACKEND_H

#include <stdint.h>

#define EOM_FEX_ABI_VERSION 4u

typedef struct eom_fex_syscall_result {
  uint64_t value;
  int32_t error;
  int32_t exited;
  int32_t exit_code;
} eom_fex_syscall_result_t;

typedef struct eom_fex_config {
  uint32_t abi_version;
  int guest_32bit;
  uint64_t entry;
  uint64_t guest_entry;
  uint64_t stack_pointer;
  uint64_t stack_base;
  uint64_t stack_size;
  uint64_t image_base;
  uint64_t image_guest_base;
  uint64_t image_size;
  uint64_t interp_base;
  uint64_t interp_size;
  int needs_rebase;
  uint64_t rebase;
  uint64_t tls_base;
  int guest_argc;
  const char *const *guest_argv;
  int guest_envc;
  const char *const *guest_envp;
  const uint64_t *guest_auxv;
  uint32_t guest_auxv_words;
  int *exit_status;
  uint64_t (*dispatch_syscall)(void *context, uint64_t number,
                               const uint64_t args[6],
                               eom_fex_syscall_result_t *out);
  void *syscall_context;
  int (*read_memory)(void *context, uint64_t address, void *buffer,
                     uint64_t size);
  void *memory_context;
} eom_fex_config_t;

typedef struct eom_fex_backend eom_fex_backend_t;

int eom_fex_enabled(void);
int eom_fex_backend_open(const char *path, eom_fex_backend_t **out);
void eom_fex_backend_close(eom_fex_backend_t *backend);
uint32_t eom_fex_backend_abi(const eom_fex_backend_t *backend);
const char *eom_fex_backend_version(const eom_fex_backend_t *backend);
int eom_fex_backend_run(eom_fex_backend_t *backend,
                        const eom_fex_config_t *config);

#endif
