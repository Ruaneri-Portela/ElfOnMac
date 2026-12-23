#ifndef MOM_DYLD_ENV_H
#define MOM_DYLD_ENV_H

#include <stddef.h>
#include <stdint.h>

#include "mom/process.h"
#include "mom/shared_cache.h"
#include "mrc/status.h"

/* dyld environment structures that libSystem reads during initialization.
 *
 * v0 publishes dyld_all_image_infos (version 18) with one dyld_image_info per
 * mapped shared-cache image. The page is registered read/write in the guest
 * process so initializer code can update the fields. */

typedef struct mom_dyld_env mom_dyld_env_t;

mrc_status_t mom_dyld_env_create(mom_process_t *process,
                                 mom_shared_cache_t *cache,
                                 mom_dyld_env_t **out);
void mom_dyld_env_destroy(mom_dyld_env_t *env);

uint64_t mom_dyld_env_all_image_infos(const mom_dyld_env_t *env);
size_t mom_dyld_env_image_count(const mom_dyld_env_t *env);

#endif
