#include "mom/engine.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t host_cpu(void) {
#if defined(__aarch64__) || defined(__arm64__)
    return MOM_CPU_TYPE_ARM64;
#elif defined(__x86_64__)
    return MOM_CPU_TYPE_X86_64;
#else
    return MOM_CPU_TYPE_I386;
#endif
}

int main(void) {
    uint32_t host = host_cpu();
    mrc_execution_engine_t *native = mom_engine_create(host, NULL);
    assert(native != NULL);
    assert(strcmp(mrc_engine_name(native), "native") == 0);
    assert(native->ops->kind == MRC_ENGINE_NATIVE);
    assert(native->ops->initialize(native->context) == MRC_OK);
    assert(mrc_engine_capabilities(native) & MRC_ENGINE_CAP_THREADS);
    mom_engine_destroy(native);

    uint32_t other = host == MOM_CPU_TYPE_ARM64 ? MOM_CPU_TYPE_X86_64
                                                : MOM_CPU_TYPE_ARM64;
    /* Force the absent-backend path even when libmomfex exists in build/lib. */
    assert(setenv("MOM_FEXCORE_PATH", "/nonexistent/libmomfex.dylib", 1) == 0);
    mrc_execution_engine_t *fex = mom_engine_create(other, NULL);
    assert(fex != NULL);
    assert(strcmp(mrc_engine_name(fex), "fex-darwin") == 0);
    assert(fex->ops->kind == MRC_ENGINE_FEX);
    assert(fex->ops->initialize(fex->context) == MRC_ERR_UNSUPPORTED);
    assert(mrc_engine_capabilities(fex) & MRC_ENGINE_CAP_JIT);
    mom_engine_destroy(fex);
    assert(unsetenv("MOM_FEXCORE_PATH") == 0);

    mrc_guest_thread_t *thread = mom_guest_thread_create(NULL);
    assert(thread != NULL);
    assert(mom_guest_thread_exit_status(thread) == 0);
    mom_guest_thread_destroy(thread);

    printf("mom_engine: ok\n");
    return 0;
}
