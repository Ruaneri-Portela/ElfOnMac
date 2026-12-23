#include "mom/dyld_env.h"

#include "mom/macho.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROSETTA_CACHE \
    "/System/Volumes/Preboot/Cryptexes/Rosetta/System/Library/dyld/dyld_shared_cache_x86_64"

int main(int argc, char **argv) {
    assert(argc > 0 && argv[0]);
    if (access(ROSETTA_CACHE, R_OK) != 0) {
        printf("mom_dyld_env: skip (no x86_64 Rosetta cache)\n");
        return 77;
    }
    mom_macho_t *image = NULL;
    assert(mom_macho_open(argv[0], &image) == MRC_OK);
    mom_process_options_t options = {.apply_protections = 1};
    mom_process_t *process = NULL;
    assert(mom_process_create(image, &options, &process) == MRC_OK);
    mom_macho_close(image);

    mom_shared_cache_t *cache = NULL;
    assert(mom_shared_cache_open(ROSETTA_CACHE, &cache) == MRC_OK);
    mom_dyld_env_t *env = NULL;
    assert(mom_dyld_env_create(process, cache, &env) == MRC_OK);
    assert(env != NULL);

    uint64_t infos = mom_dyld_env_all_image_infos(env);
    assert(infos != 0);
    size_t image_count = mom_shared_cache_image_count(cache);
    assert(mom_dyld_env_image_count(env) == image_count);

    uint32_t header[2] = {0, 0};
    memcpy(header, (const void *)(uintptr_t)infos, sizeof(header));
    assert(header[0] == 18); /* dyld_all_image_infos version */
    assert(header[1] == image_count);

    uint64_t array = 0;
    memcpy(&array, (const void *)(uintptr_t)(infos + 8), sizeof(array));
    assert(array != 0);
    struct {
        uint64_t address;
        uint64_t path;
        uint64_t mod_date;
    } first;
    memcpy(&first, (const void *)(uintptr_t)array, sizeof(first));
    assert(first.address == mom_shared_cache_image_address(cache, 0));
    assert(!strcmp((const char *)(uintptr_t)first.path,
                   mom_shared_cache_image_path(cache, 0)));

    assert(mom_process_check_range(process, infos, 32, 0) == 1);
    assert(mom_process_check_range(process, infos, 32, 1) == 1);

    mom_dyld_env_destroy(env);
    mom_shared_cache_close(cache);
    mom_process_destroy(process);
    printf("mom_dyld_env: ok (%zu images)\n", image_count);
    return 0;
}
