#ifndef MOM_SHARED_CACHE_H
#define MOM_SHARED_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "mrc/status.h"

/* Read-only view of a dyld shared cache (main file plus .NN subcaches).
 *
 * This is the addressing layer a dylib extractor/loader needs: it maps the
 * cache files, resolves an address to the right file and mapping, and
 * exposes the image table. */

typedef struct mom_shared_cache mom_shared_cache_t;
typedef struct mom_process mom_process_t;

mrc_status_t mom_shared_cache_open(const char *path, mom_shared_cache_t **out);
void mom_shared_cache_close(mom_shared_cache_t *cache);

size_t mom_shared_cache_image_count(const mom_shared_cache_t *cache);
const char *mom_shared_cache_image_path(const mom_shared_cache_t *cache,
                                        size_t index);
uint64_t mom_shared_cache_image_address(const mom_shared_cache_t *cache,
                                        size_t index);
/* Returns the image index or -1. */
int mom_shared_cache_find_image(const mom_shared_cache_t *cache,
                                const char *path);

/* Copy bytes from the cache address space, crossing mappings if needed. */
mrc_status_t mom_shared_cache_read(const mom_shared_cache_t *cache,
                                   uint64_t address, void *buffer,
                                   size_t size);

/* Map every cache mapping at its native (unslid) address. The region stays
 * owned by the cache object and is released by mom_shared_cache_unmap or
 * mom_shared_cache_close. */
mrc_status_t mom_shared_cache_map(mom_shared_cache_t *cache);
void mom_shared_cache_unmap(mom_shared_cache_t *cache);
int mom_shared_cache_is_mapped(const mom_shared_cache_t *cache);
/* Publish the cache's executable mappings as guest executable ranges. */
mrc_status_t mom_shared_cache_add_exec_ranges(mom_shared_cache_t *cache,
                                              mom_process_t *process);
/* Publish every cache mapping with its read/write/execute protection. */
mrc_status_t mom_shared_cache_add_ranges(mom_shared_cache_t *cache,
                                         mom_process_t *process);
/* Rewrite commpage references in the cache's executable mappings. */
size_t mom_shared_cache_patch_commpage(mom_shared_cache_t *cache,
                                       uint64_t window);
/* Same, restricted to one image's executable segments (e.g. /usr/lib/dyld). */
mrc_status_t mom_shared_cache_patch_commpage_image(mom_shared_cache_t *cache,
                                                   const char *image_path,
                                                   uint64_t window);

/* Lowest mapping address of the cache (shared region start). */
uint64_t mom_shared_cache_base_address(const mom_shared_cache_t *cache);

/* Write one cache image as a standalone Mach-O file (segments copied and
 * load-command file offsets retargeted). */
mrc_status_t mom_shared_cache_extract(const mom_shared_cache_t *cache,
                                      int image_index, const char *output_path);

/* Resolve an exported Mach-O symbol (e.g. "_getenv") across the cache images.
 * image_index is optional. */
mrc_status_t mom_shared_cache_resolve(const mom_shared_cache_t *cache,
                                      const char *symbol, uint64_t *address,
                                      int *image_index);

/* Enumerate initializers of one cache image (__mod_init_func,
 * __init_offsets and LC_ROUTINES_64). entries may be NULL to only count. */
mrc_status_t mom_shared_cache_initializers(const mom_shared_cache_t *cache,
                                           int image_index, uint64_t *entries,
                                           size_t capacity, size_t *count);
/* Dependency-ordered (post-order) initializers of the image's closure. */
mrc_status_t mom_shared_cache_initializer_closure(
    const mom_shared_cache_t *cache, int root_image, uint64_t *entries,
    size_t capacity, size_t *count);
/* Write into the natively mapped cache (temporarily adjusting protection). */
mrc_status_t mom_shared_cache_write(mom_shared_cache_t *cache,
                                    uint64_t address, const void *buffer,
                                    size_t size);
/* Materialize the slide-info encoded pointers of every mapped cache mapping
 * (the kernel normally does this while mapping the cache). */
mrc_status_t mom_shared_cache_apply_slide_fixups(mom_shared_cache_t *cache);
/* Find a literal string in the mapped cache files. */
mrc_status_t mom_shared_cache_find_string(const mom_shared_cache_t *cache,
                                          const char *needle,
                                          uint64_t *address);
/* RIP-relative/movabs references to target in executable mappings. */
size_t mom_shared_cache_xrefs(const mom_shared_cache_t *cache,
                              uint64_t target, uint64_t *hits,
                              size_t capacity);
/* Best-effort symbolication: nearest exported symbol and function start. */
mrc_status_t mom_shared_cache_symbolize(const mom_shared_cache_t *cache,
                                        uint64_t address, char *name,
                                        size_t name_capacity,
                                        uint64_t *symbol_address,
                                        uint64_t *function_start);
/* Decode and apply LC_DYLD_CHAINED_FIXUPS of one mapped cache image. */
mrc_status_t mom_shared_cache_apply_fixups(mom_shared_cache_t *cache,
                                           int image_index,
                                           size_t *out_rebased,
                                           size_t *out_bound);
/* Allocate TLS/TLV blocks for the closure's images in the guest process. */
mrc_status_t mom_shared_cache_setup_tls(mom_shared_cache_t *cache,
                                        mom_process_t *process,
                                        int root_image, size_t *module_count);

#endif
