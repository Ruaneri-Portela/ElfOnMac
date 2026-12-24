#include "eom/fex_backend.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

struct eom_fex_backend {
  void *handle;
  uint32_t (*abi_version)(void);
  const char *(*version_string)(void);
  int (*run)(const eom_fex_config_t *config);
};

int eom_fex_enabled(void) {
  const char *selection = getenv("EOM_GUEST_ENGINE");
  if (selection && *selection) return strcmp(selection, "fex") == 0;
  const char *path = getenv("EOM_FEXCORE_PATH");
  return path && *path;
}

int eom_fex_backend_open(const char *path, eom_fex_backend_t **out) {
  if (!out) return -1;
  *out = NULL;
  if (!path || !*path)
    path = getenv("EOM_FEXCORE_PATH");
  if (!path || !*path)
    path = "@rpath/libeomfex.dylib";
  void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!handle) return -2;
  eom_fex_backend_t *backend = calloc(1, sizeof(*backend));
  if (!backend) {
    dlclose(handle);
    return -3;
  }
  backend->handle = handle;
  backend->abi_version =
      (uint32_t (*)(void))dlsym(handle, "eom_fex_abi_version");
  backend->version_string =
      (const char *(*)(void))dlsym(handle, "eom_fex_version_string");
  backend->run =
      (int (*)(const eom_fex_config_t *))dlsym(handle, "eom_fex_run");
  if (!backend->abi_version || !backend->version_string || !backend->run) {
    dlclose(handle);
    free(backend);
    return -4;
  }
  *out = backend;
  return 0;
}

void eom_fex_backend_close(eom_fex_backend_t *backend) {
  if (!backend) return;
  dlclose(backend->handle);
  free(backend);
}

uint32_t eom_fex_backend_abi(const eom_fex_backend_t *backend) {
  return backend && backend->abi_version ? backend->abi_version() : 0;
}

const char *eom_fex_backend_version(const eom_fex_backend_t *backend) {
  return backend && backend->version_string ? backend->version_string()
                                            : "?";
}

int eom_fex_backend_run(eom_fex_backend_t *backend,
                        const eom_fex_config_t *config) {
  if (!backend || !backend->run) return -1;
  return backend->run(config);
}
