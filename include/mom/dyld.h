#ifndef MOM_DYLD_H
#define MOM_DYLD_H

#include <stddef.h>
#include <stdint.h>

#include "mom/macho.h"
#include "mom/process.h"
#include "mom/shared_cache.h"
#include "mrc/status.h"

/* Minimal dyld: loads one guest dylib (the libSystem shim), resolves the main
 * image's indirect symbol pointers against its exports and applies the
 * address slide to internal data pointers. The returned state keeps the shim
 * mapped and must outlive guest execution. */
typedef struct mom_dyld mom_dyld_t;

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

size_t mom_dyld_bound_symbols(const mom_dyld_t *dyld);
size_t mom_dyld_shim_count(const mom_dyld_t *dyld);
uint64_t mom_dyld_shim_base(const mom_dyld_t *dyld);

#endif
