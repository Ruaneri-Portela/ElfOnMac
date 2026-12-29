#include "mom/darwin.h"
#include "mom/engine.h"
#include "mom/fex_backend.h"
#include "mom/macho.h"
#include "mom/process.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    assert(argc > 1 && argv[0] && argv[1]);

    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[0], &image) == MRC_OK);
    uint32_t guest_cpu = mom_macho_cpu_type(image);
    mom_process_options_t options = {.apply_protections = 1};
    mom_process_t *process = NULL;
    assert(mom_process_create(image, &options, &process) == MRC_OK);
    mom_personality_config_t personality_config = {
        .guest_cpu_type = guest_cpu,
        .install_stdio = 1,
        .virtual_pid = (int)getpid(),
        .check_range = mom_process_check_range,
        .range_context = process,
    };
    mom_personality_t *personality = NULL;
    assert(mom_personality_create(&personality_config, &personality) == MRC_OK);
    mom_macho_close(image);

    mom_fex_backend_t *backend = NULL;
    assert(mom_fex_backend_open(argv[1], &backend) == MRC_OK);
    assert(mom_fex_backend_abi(backend) == MOM_FEX_ABI_VERSION);
    assert(strcmp(mom_fex_backend_version(backend), "mock-fex 0.1") == 0);
    mom_fex_backend_close(backend);

    /* The FEX engine loads the backend from the environment and drives it
     * through mrc/engine.h with MOM's memory/syscall callbacks. */
    assert(setenv("MOM_FEXCORE_PATH", argv[1], 1) == 0);
    uint32_t other = guest_cpu == MOM_CPU_TYPE_ARM64 ? MOM_CPU_TYPE_X86_64
                                                    : MOM_CPU_TYPE_ARM64;
    mrc_execution_engine_t *engine = mom_engine_create(other, process);
    assert(engine != NULL);
    assert(strcmp(mrc_engine_name(engine), "fex-darwin") == 0);
    #if defined(__arm64__) || defined(__aarch64__)
    assert(engine->ops->initialize(engine->context) == MRC_OK);
    mrc_guest_thread_t *thread = mom_guest_thread_create(personality);
    assert(thread != NULL);
    assert(engine->ops->create_thread(engine->context, thread) == MRC_OK);
    assert(engine->ops->run(engine->context, thread) == MRC_OK);
    mom_guest_thread_destroy(thread);
    #else
    assert(engine->ops->initialize(engine->context) == MRC_ERR_UNSUPPORTED);
    #endif
    mom_engine_destroy(engine);

    /* Without a FEXCore-Darwin library the backend stays explicitly absent. */
    assert(setenv("MOM_FEXCORE_PATH", "/nonexistent/libmomfex.dylib", 1) == 0);
    engine = mom_engine_create(other, process);
    assert(engine != NULL);
    assert(engine->ops->initialize(engine->context) == MRC_ERR_UNSUPPORTED);
    mom_engine_destroy(engine);
    assert(unsetenv("MOM_FEXCORE_PATH") == 0);

    mom_personality_destroy(personality);
    mom_process_destroy(process);
    printf("mom_fex_backend: ok\n");
    return 0;
}
