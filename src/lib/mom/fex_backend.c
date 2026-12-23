#include "mom/fex_backend.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t (*abi_fn)(void);
typedef const char *(*version_fn)(void);
typedef int (*run_fn)(const mom_fex_config_t *);

struct mom_fex_backend {
    void *handle;
    abi_fn abi;
    version_fn version;
    run_fn run;
};

mrc_status_t mom_fex_backend_open(const char *path, mom_fex_backend_t **out) {
    if (!out) return MRC_ERR_INVALID;
    *out = NULL;
    if (!path || !*path) path = getenv("MOM_FEXCORE_PATH");
    if (!path || !*path) path = "@rpath/libmomfex.dylib";

    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) return MRC_ERR_NOT_FOUND;
    mom_fex_backend_t *backend = calloc(1, sizeof(*backend));
    if (!backend) {
        dlclose(handle);
        return MRC_ERR_NOMEM;
    }
    backend->handle = handle;
    backend->abi = (abi_fn)dlsym(handle, "mom_fex_abi_version");
    backend->version = (version_fn)dlsym(handle, "mom_fex_version_string");
    backend->run = (run_fn)dlsym(handle, "mom_fex_run");
    if (!backend->abi || !backend->version || !backend->run) {
        mom_fex_backend_close(backend);
        return MRC_ERR_UNSUPPORTED;
    }
    *out = backend;
    return MRC_OK;
}

void mom_fex_backend_close(mom_fex_backend_t *backend) {
    if (!backend) return;
    if (backend->handle) dlclose(backend->handle);
    free(backend);
}

uint32_t mom_fex_backend_abi(const mom_fex_backend_t *backend) {
    return backend && backend->abi ? backend->abi() : 0;
}

const char *mom_fex_backend_version(const mom_fex_backend_t *backend) {
    return backend && backend->version ? backend->version() : "?";
}

int mom_fex_backend_run(mom_fex_backend_t *backend,
                        const mom_fex_config_t *config) {
    if (!backend || !backend->run || !config) return -1;
    if (config->abi_version != MOM_FEX_ABI_VERSION) return -2;
    return backend->run(config);
}
