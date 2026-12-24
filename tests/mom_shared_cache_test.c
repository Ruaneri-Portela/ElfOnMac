#include "mom/shared_cache.h"

#include "mom/macho.h"

#include <assert.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROSETTA_CACHE \
    "/System/Volumes/Preboot/Cryptexes/Rosetta/System/Library/dyld/dyld_shared_cache_x86_64"

int main(void) {
    if (access(ROSETTA_CACHE, R_OK) != 0) {
        printf("mom_shared_cache: skip (no x86_64 Rosetta cache)\n");
        return 77;
    }
    mom_shared_cache_t *cache = NULL;
    assert(mom_shared_cache_open(ROSETTA_CACHE, &cache) == MRC_OK);
    assert(cache != NULL);
    assert(mom_shared_cache_image_count(cache) > 100);

    int index = mom_shared_cache_find_image(cache, "/usr/lib/libSystem.B.dylib");
    assert(index >= 0);
    uint64_t address = mom_shared_cache_image_address(cache, (size_t)index);
    assert(address != 0);

    struct mach_header_64 header;
    assert(mom_shared_cache_read(cache, address, &header, sizeof(header)) ==
           MRC_OK);
    assert(header.magic == MH_MAGIC_64);
    assert(header.cputype == CPU_TYPE_X86_64);

    uint8_t *commands = malloc(header.sizeofcmds);
    assert(commands);
    assert(mom_shared_cache_read(cache, address + sizeof(header), commands,
                                 header.sizeofcmds) == MRC_OK);
    uint32_t offset = 0;
    int dylibs = 0;
    while (offset + 8 <= header.sizeofcmds) {
        const struct load_command *command =
            (const struct load_command *)(void *)(commands + offset);
        assert(command->cmdsize >= 8);
        if (command->cmd == LC_LOAD_DYLIB || command->cmd == LC_LOAD_WEAK_DYLIB ||
            command->cmd == LC_REEXPORT_DYLIB) {
            const struct dylib_command *dylib =
                (const struct dylib_command *)(const void *)command;
            const char *name =
                (const char *)command + dylib->dylib.name.offset;
            if (dylibs < 8) printf("dep: %s\n", name);
            dylibs++;
        }
        offset += command->cmdsize;
    }
    free(commands);
    assert(dylibs > 0);

    /* The whole cache can be mapped at its native addresses, making libSystem
     * directly addressable where the guest ABI expects it. */
    mrc_status_t map_status = mom_shared_cache_map(cache);
    if (map_status == MRC_OK) {
        assert(mom_shared_cache_is_mapped(cache));
        const struct mach_header_64 *direct =
            (const struct mach_header_64 *)(uintptr_t)address;
        assert(direct->magic == MH_MAGIC_64);
        assert(direct->cputype == CPU_TYPE_X86_64);
        mom_shared_cache_unmap(cache);
    } else {
#if defined(__x86_64__)
        /* An x86_64 macOS process already has the Rosetta cache mapped by
         * dyld, so MOM cannot claim those native addresses a second time. */
        assert(map_status == MRC_ERR_EXISTS);
        puts("direct map: skipped (native x86_64 cache addresses are occupied)");
#else
        assert(map_status == MRC_OK);
#endif
    }

    /* Cache images are registered at the symbol level: real libSystem
     * exports resolve to their native addresses. */
    uint64_t symbol_address = 0;
    int symbol_image = -1;
    assert(mom_shared_cache_resolve(cache, "_getenv", &symbol_address,
                                    &symbol_image) == MRC_OK);
    assert(symbol_address != 0 && symbol_image >= 0);
    printf("resolve: _getenv -> %#llx in %s\n",
           (unsigned long long)symbol_address,
           mom_shared_cache_image_path(cache, (size_t)symbol_image));
    assert(mom_shared_cache_resolve(cache, "_putchar", &symbol_address,
                                    &symbol_image) == MRC_OK);
    printf("resolve: _putchar -> %#llx in %s\n",
           (unsigned long long)symbol_address,
           mom_shared_cache_image_path(cache, (size_t)symbol_image));
    if (mom_shared_cache_resolve(cache, "_dyld_program_sdk_at_least",
                                  &symbol_address, &symbol_image) == MRC_OK) {
        printf("resolve: _dyld_program_sdk_at_least -> %#llx in %s\n",
               (unsigned long long)symbol_address,
               mom_shared_cache_image_path(cache, (size_t)symbol_image));
    }
    assert(mom_shared_cache_resolve(cache, "_not_a_real_symbol_xyz", NULL,
                                    NULL) == MRC_ERR_INVALID);
    assert(mom_shared_cache_resolve(cache, "_not_a_real_symbol_xyz",
                                    &symbol_address, &symbol_image) ==
           MRC_ERR_NOT_FOUND);

    /* The initializer inventory is a prerequisite for bootstrapping the real
     * libSystem: modern images use __init_offsets, not only __mod_init_func. */
    size_t initializer_count = 0;
    int initializer_image = -1;
    for (size_t i = 0; i < mom_shared_cache_image_count(cache) &&
                       !initializer_count; i++) {
        size_t count = 0;
        if (mom_shared_cache_initializers(cache, (int)i, NULL, 0, &count) ==
                MRC_OK &&
            count) {
            initializer_count = count;
            initializer_image = (int)i;
        }
    }
    assert(initializer_count > 0);
    printf("initializers: %zu in %s\n", initializer_count,
           mom_shared_cache_image_path(cache, (size_t)initializer_image));

    int appkit = mom_shared_cache_find_image(
        cache, "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit");
    int libsystem = mom_shared_cache_find_image(cache, "/usr/lib/libSystem.B.dylib");
    if (appkit >= 0 && libsystem >= 0) {
        uint64_t closure[2048];
        uint64_t libsystem_initializers[128];
        size_t closure_count = 0;
        size_t libsystem_count = 0;
        assert(mom_shared_cache_initializer_closure(
                   cache, appkit, closure, 2048, &closure_count) == MRC_OK);
        assert(mom_shared_cache_initializers(cache, libsystem,
                                             libsystem_initializers, 128,
                                             &libsystem_count) == MRC_OK);
        if (libsystem_count && closure_count) {
            size_t libsystem_position = closure_count;
            for (size_t i = 0; i < closure_count; i++) {
                for (size_t j = 0; j < libsystem_count; j++) {
                    if (closure[i] == libsystem_initializers[j] &&
                        i < libsystem_position)
                        libsystem_position = i;
                }
            }
            assert(libsystem_position < closure_count);
            assert(closure_count >= libsystem_count);
            for (size_t i = 0; i < libsystem_count; i++)
                assert(closure[i] == libsystem_initializers[i]);
        }
    }

    /* Extract a real cache dylib and parse it back as a standalone Mach-O. */
    int small = mom_shared_cache_find_image(cache, "/usr/lib/system/libcache.dylib");
    assert(small >= 0);
    char extracted_path[] = "/tmp/mom_extract_XXXXXX";
    int fd = mkstemp(extracted_path);
    assert(fd >= 0);
    close(fd);
    assert(mom_shared_cache_extract(cache, small, extracted_path) == MRC_OK);
    mom_macho_t *extracted = NULL;
    assert(mom_macho_open(extracted_path, &extracted) == MRC_OK);
    assert(mom_macho_cpu_type(extracted) == MOM_CPU_TYPE_X86_64);
    assert(mom_macho_segment_count(extracted) > 0);
    assert(mom_macho_dylib_count(extracted) > 0);
    mom_macho_close(extracted);
    unlink(extracted_path);

    printf("mom_shared_cache: ok (%d libSystem dependencies)\n", dylibs);
    mom_shared_cache_close(cache);
    return 0;
}
