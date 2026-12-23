// Mock FEXCore-Darwin backend used by the host tests. It implements the
// minimal ABI from mom/fex_backend.h and exercises every host callback.
#include "mom/fex_backend.h"

#include <stdint.h>
#include <string.h>

uint32_t mom_fex_abi_version(void) { return MOM_FEX_ABI_VERSION; }

const char *mom_fex_version_string(void) { return "mock-fex 0.1"; }

int mom_fex_run(const mom_fex_config_t *config) {
    if (!config || !config->host) return -1;
    if (config->host->abi_version != MOM_FEX_ABI_VERSION) return -2;
    if (!config->entry || !config->stack_pointer) return -3;

    uint64_t args[8] = {0};
    mom_fex_syscall_result_t result;
    memset(&result, 0, sizeof(result));
    config->host->dispatch_syscall(config->host->context, 20 /* getpid */, args,
                                   &result);
    if (result.is_mach || result.error || result.value == 0) return -4;

    uint32_t word = 0;
    if (config->host->read_memory(config->host->context, config->entry, &word,
                                  sizeof(word)) != MRC_OK)
        return -5;

    uint8_t byte = 0x5a;
    if (config->host->write_memory(config->host->context, config->stack_pointer,
                                   &byte, 1) != MRC_OK)
        return -6;
    byte = 0;
    if (config->host->read_memory(config->host->context, config->stack_pointer,
                                  &byte, 1) != MRC_OK ||
        byte != 0x5a)
        return -7;
    return 0;
}
