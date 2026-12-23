#include "mom/dyld_env.h"

#include "mrc/platform.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* Layout mirrored from dyld's <mach-o/dyld_images.h> (APSL header, field
 * order/ABI only). Kept local so the runtime does not depend on dyld headers. */
typedef struct mom_all_image_infos {
    uint32_t version;
    uint32_t info_array_count;
    uintptr_t info_array;
    uintptr_t notification;
    uint8_t process_detached_from_shared_region;
    uint8_t libsystem_initialized;
    uint8_t pad1[6];
    uintptr_t dyld_image_load_address;
    uintptr_t jit_info;
    uintptr_t dyld_version;
    uintptr_t error_message;
    uintptr_t termination_flags;
    uintptr_t core_symbolication_shm_page;
    uintptr_t system_order_flag;
    uintptr_t uuid_array_count;
    uintptr_t uuid_array;
    uintptr_t dyld_all_image_infos_address;
    uintptr_t initial_image_count;
    uintptr_t error_kind;
    uintptr_t error_client_of_dylib_path;
    uintptr_t error_target_dylib_path;
    uintptr_t error_symbol;
    uintptr_t shared_cache_slide;
    uint8_t shared_cache_uuid[16];
    uintptr_t shared_cache_base_address;
    uint64_t info_array_change_timestamp;
    uintptr_t dyld_path;
    uint32_t notify_ports[8];
    uintptr_t reserved[7];
    uint64_t shared_cache_fsid;
    uint64_t shared_cache_fsobjid;
    uintptr_t compact_dyld_image_info_addr;
    uintptr_t compact_dyld_image_info_size;
    uint32_t platform;
    uint32_t aot_info_count;
    uintptr_t aot_info_array;
    uint64_t aot_info_array_change_timestamp;
    uintptr_t aot_shared_cache_base_address;
    uint8_t aot_shared_cache_uuid[16];
} __attribute__((aligned(16))) mom_all_image_infos_t;

typedef struct mom_dyld_image_info {
    uintptr_t image_load_address;
    uintptr_t image_file_path;
    uintptr_t image_file_mod_date;
} mom_dyld_image_info_t;

_Static_assert(sizeof(mom_all_image_infos_t) == 368, "dyld_all_image_infos ABI");
_Static_assert(sizeof(mom_dyld_image_info_t) == 24, "dyld_image_info ABI");

struct mom_dyld_env {
    void *mapping;
    size_t size;
    mom_all_image_infos_t *infos;
    mom_dyld_image_info_t *info_array;
};

mrc_status_t mom_dyld_env_create(mom_process_t *process,
                                 mom_shared_cache_t *cache,
                                 mom_dyld_env_t **out) {
    if (!process || !cache || !out) return MRC_ERR_INVALID;
    *out = NULL;
    size_t count = mom_shared_cache_image_count(cache);
    if (!count) return MRC_ERR_INVALID;

    size_t paths_size = 0;
    for (size_t i = 0; i < count; i++) {
        const char *path = mom_shared_cache_image_path(cache, i);
        if (!path) return MRC_ERR_INVALID;
        paths_size += strlen(path) + 1;
    }
    size_t needed = sizeof(mom_all_image_infos_t) +
                    count * sizeof(mom_dyld_image_info_t) + paths_size;
    size_t page = mrc_host_page_size();
    size_t size = (needed + page - 1) & ~(page - 1);

    void *mapping = mmap(NULL, size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return MRC_ERR_NOMEM;

    mom_dyld_env_t *env = calloc(1, sizeof(*env));
    if (!env) {
        munmap(mapping, size);
        return MRC_ERR_NOMEM;
    }
    env->mapping = mapping;
    env->size = size;
    env->infos = mapping;
    env->info_array = (mom_dyld_image_info_t *)((uint8_t *)mapping +
                                                sizeof(mom_all_image_infos_t));
    uint8_t *paths = (uint8_t *)env->info_array +
                     count * sizeof(mom_dyld_image_info_t);

    uint64_t self = (uint64_t)(uintptr_t)env->infos;
    env->infos->version = 18;
    env->infos->info_array_count = (uint32_t)count;
    env->infos->info_array = (uintptr_t)env->info_array;
    env->infos->process_detached_from_shared_region = 1;
    env->infos->dyld_version = (uintptr_t)paths; /* placeholder, fixed below */
    env->infos->dyld_all_image_infos_address = (uintptr_t)self;
    env->infos->initial_image_count = count;
    env->infos->shared_cache_base_address =
        mom_shared_cache_base_address(cache);
    env->infos->info_array_change_timestamp = 1;
    env->infos->platform = 1; /* PLATFORM_MACOS */

    const char *dyld_path = "/usr/lib/dyld";
    size_t dyld_len = strlen(dyld_path) + 1;
    memcpy(paths, dyld_path, dyld_len);
    env->infos->dyld_path = (uintptr_t)paths;
    paths += dyld_len;
    const char *dyld_version = "MOM 0.1";
    size_t version_len = strlen(dyld_version) + 1;
    memcpy(paths, dyld_version, version_len);
    env->infos->dyld_version = (uintptr_t)paths;
    paths += version_len;

    for (size_t i = 0; i < count; i++) {
        const char *path = mom_shared_cache_image_path(cache, i);
        size_t length = strlen(path) + 1;
        memcpy(paths, path, length);
        env->info_array[i].image_load_address =
            (uintptr_t)mom_shared_cache_image_address(cache, i);
        env->info_array[i].image_file_path = (uintptr_t)paths;
        env->info_array[i].image_file_mod_date = 0;
        paths += length;
    }

    mrc_status_t status = mom_process_add_aux_range(
        process, self, size, MRC_PROT_READ | MRC_PROT_WRITE);
    if (status != MRC_OK) {
        mom_dyld_env_destroy(env);
        return status;
    }
    *out = env;
    return MRC_OK;
}

void mom_dyld_env_destroy(mom_dyld_env_t *env) {
    if (!env) return;
    if (env->mapping) munmap(env->mapping, env->size);
    free(env);
}

uint64_t mom_dyld_env_all_image_infos(const mom_dyld_env_t *env) {
    return env ? (uint64_t)(uintptr_t)env->infos : 0;
}

size_t mom_dyld_env_image_count(const mom_dyld_env_t *env) {
    return env && env->infos ? env->infos->info_array_count : 0;
}
