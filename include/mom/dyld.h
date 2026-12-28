#ifndef MOM_DYLD_H
#define MOM_DYLD_H

#include <stddef.h>
#include <stdint.h>

#include "mom/macho.h"
#include "mom/process.h"
#include "mom/shared_cache.h"
#include "mrc/status.h"

/* Minimal dyld: loads optional guest shims, resolves imports and applies the
 * address slide to internal data pointers. The returned state keeps the
 * shims mapped and must outlive guest execution. */
typedef struct mom_dyld mom_dyld_t;

/* shim_path can be NULL for i386 guests using only built-in framework imports. */
mrc_status_t mom_dyld_link(mom_process_t *main_process,
                           const mom_macho_t *main_image, const char *shim_path,
                           mom_dyld_t **out);
/* Link against the natively mapped shared cache instead of guest shim files.
 * The cache stays owned by the caller. */
mrc_status_t mom_dyld_create_from_cache(mom_process_t *main_process,
                                        const mom_macho_t *main_image,
                                        mom_shared_cache_t *cache,
                                        mom_dyld_t **out);
void mom_dyld_destroy(mom_dyld_t *dyld);
/* Enable the signed host Steamworks SDK for a selected Steam game. */
int mom_dyld_enable_steam(mom_dyld_t *dyld, const char *directory);
uint64_t mom_dyld_lazy_bind(mom_dyld_t *dyld, uint64_t index);
mrc_status_t mom_dyld_dlopen(mom_dyld_t *dyld, const char *path,
                             uint64_t flags, uint64_t *handle);
mrc_status_t mom_dyld_dlclose(mom_dyld_t *dyld, uint64_t handle);
/* Nonzero DSO to finalize on the guest CPU after closing the last handle. */
mrc_status_t mom_dyld_close_guest(mom_dyld_t *dyld, uint64_t handle, uint32_t *dso);
mrc_status_t mom_dyld_dlsym(mom_dyld_t *dyld, uint64_t handle,
                            const char *name, uint64_t *address);
/* Pop the next deferred initializer loaded by dlopen, in dependency order. */
int mom_dyld_next_initializer(mom_dyld_t *dyld, uint64_t *entry);

size_t mom_dyld_bound_symbols(const mom_dyld_t *dyld);
size_t mom_dyld_shim_count(const mom_dyld_t *dyld);
uint64_t mom_dyld_shim_base(const mom_dyld_t *dyld);

#endif
