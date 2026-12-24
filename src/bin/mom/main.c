#include "mom/commpage.h"
#include "mom/darwin.h"
#include "mom/dyld.h"
#include "mom/engine.h"
#include "mom/macho.h"
#include "mom/process.h"
#include "mom/shared_cache.h"
#include "mrc/hardware.h"
#include "mrc/log.h"
#include "mrc/platform.h"
#include "mrc/version.h"

#include <CoreFoundation/CoreFoundation.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE *out) {
    fprintf(out,
            "mom %s - MachOnMac Mach-O compatibility layer (seed)\n"
            "usage:\n"
            "  mom inspect [--cpu CPU] <macho>\n"
            "  mom run     [--cpu CPU] [--slide N] [--dry-run] <macho|app.app>\n"
            "  mom version\n"
            "CPU: x86_64, i386, arm64 (default: x86_64 slice when present)\n",
            MRC_VERSION_STRING);
}

static const char *file_type_name(uint32_t type) {
    switch (type) {
    case 1: return "object";
    case 2: return "execute";
    case 3: return "fvmlib";
    case 4: return "core";
    case 5: return "preload";
    case 6: return "dylib";
    case 7: return "dylinker";
    case 8: return "bundle";
    case 9: return "dylib-stub";
    case 10: return "dSYM";
    case 11: return "kext-bundle";
    case 12: return "fileset";
    default: return "?";
    }
}

static int parse_cpu(const char *name, uint32_t *out) {
    if (!strcmp(name, "x86_64") || !strcmp(name, "amd64")) *out = MOM_CPU_TYPE_X86_64;
    else if (!strcmp(name, "i386") || !strcmp(name, "x86")) *out = MOM_CPU_TYPE_I386;
    else if (!strcmp(name, "arm64") || !strcmp(name, "aarch64")) *out = MOM_CPU_TYPE_ARM64;
    else return -1;
    return 0;
}

static int resolve_app_executable(const char *path, char *executable_path,
                                  size_t executable_path_size) {
    size_t path_length = strlen(path);
    while (path_length > 1 && path[path_length - 1] == '/') path_length--;
    if (path_length < 4 || memcmp(path + path_length - 4, ".app", 4) != 0)
        return 0;

    CFURLRef bundle_url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, (const UInt8 *)path, (CFIndex)strlen(path), true);
    if (!bundle_url) {
        fprintf(stderr, "mom: cannot read app bundle path '%s'\n", path);
        return -1;
    }
    CFBundleRef bundle = CFBundleCreate(kCFAllocatorDefault, bundle_url);
    CFRelease(bundle_url);
    if (!bundle) {
        fprintf(stderr, "mom: invalid app bundle '%s'\n", path);
        return -1;
    }

    CFURLRef executable_url = CFBundleCopyExecutableURL(bundle);
    CFRelease(bundle);
    if (!executable_url) {
        fprintf(stderr, "mom: app bundle has no CFBundleExecutable: '%s'\n",
                path);
        return -1;
    }
    Boolean resolved = CFURLGetFileSystemRepresentation(
        executable_url, true, (UInt8 *)executable_path,
        (CFIndex)executable_path_size);
    CFRelease(executable_url);
    if (!resolved) {
        fprintf(stderr, "mom: app executable path is too long: '%s'\n", path);
        return -1;
    }
    return 1;
}

static int open_image(const char *path, const char *cpu,
                      mom_macho_t **image) {
    mom_macho_options_t options = {0};
    if (cpu && parse_cpu(cpu, &options.required_cpu_type) != 0) {
        fprintf(stderr, "mom: unknown cpu '%s'\n", cpu);
        return 2;
    }
    mrc_status_t status = mom_macho_open_with(path, &options, image);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: cannot load %s: %s\n", path, mrc_status_name(status));
        return 1;
    }
    return 0;
}

static int command_inspect(int argc, char **argv) {
    const char *cpu = NULL;
    const char *path = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--cpu") && i + 1 < argc) cpu = argv[++i];
        else if (!path) path = argv[i];
        else {
            fprintf(stderr, "mom: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (!path) {
        usage(stderr);
        return 2;
    }
    mom_macho_t *image = NULL;
    int rc = open_image(path, cpu, &image);
    if (rc) return rc;

    printf("file:      %s\n", mom_macho_path(image));
    printf("container: %s\n", mom_macho_is_fat(image) ? "universal" : "thin");
    printf("cpu:       %s (0x%x, subtype 0x%x)\n",
           mom_macho_cpu_name(mom_macho_cpu_type(image)),
           mom_macho_cpu_type(image), mom_macho_cpu_subtype(image));
    printf("bits:      %d\n", mom_macho_is_64bit(image) ? 64 : 32);
    printf("type:      %s (%u)\n", file_type_name(mom_macho_file_type(image)),
           mom_macho_file_type(image));
    if (mom_macho_platform(image))
        printf("platform:  %u\n", mom_macho_platform(image));

    uint64_t entry_offset = mom_macho_entry_offset(image);
    printf("entry:     ");
    if (entry_offset == UINT64_MAX) printf("(none)\n");
    else printf("fileoff 0x%" PRIx64 "\n", entry_offset);
    printf("symbols:   %u undefined\n",
           mom_macho_undefined_symbol_count(image));
    uint64_t entry_address = 0;
    if (mom_macho_entry_address(image, 0, &entry_address) == MRC_OK)
        printf("entry va:  0x%" PRIx64 "\n", entry_address);

    printf("segments:  %zu\n", mom_macho_segment_count(image));
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        printf("  %-16s vm=0x%-12" PRIx64 " size=0x%-10" PRIx64
               " file=0x%-10" PRIx64 "+0x%-8" PRIx64 " prot=%u/%u sects=%u\n",
               segment->name, segment->vmaddr, segment->vmsize,
               segment->fileoff, segment->filesize, segment->initprot,
               segment->maxprot, segment->nsects);
    }

    printf("dylibs:    %zu\n", mom_macho_dylib_count(image));
    for (size_t i = 0; i < mom_macho_dylib_count(image); i++)
        printf("  %s\n", mom_macho_dylib_at(image, i));
    if (mom_macho_dylinker(image))
        printf("dylinker:  %s\n", mom_macho_dylinker(image));

    mom_macho_close(image);
    return 0;
}

static uint64_t translate_guest_address(void *context, uint64_t address) {
    return mom_process_guest_to_host((const mom_process_t *)context, address);
}

static mrc_status_t register_guest_range(void *context, uint64_t address,
                                         uint64_t size, uint32_t prot) {
    return mom_process_add_aux_range((mom_process_t *)context, address, size,
                                     prot);
}

static void unregister_guest_range(void *context, uint64_t address,
                                   uint64_t size) {
    mom_process_remove_aux_range((mom_process_t *)context, address, size);
}

static int command_cache(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mom cache <shared-cache> <symbol>\n");
        return 2;
    }
    mom_shared_cache_t *cache = NULL;
    mrc_status_t status = mom_shared_cache_open(argv[0], &cache);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: cannot open cache: %s\n", mrc_status_name(status));
        return 1;
    }
    uint64_t address = 0;
    int image = -1;
    status = mom_shared_cache_resolve(cache, argv[1], &address, &image);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: symbol %s: %s\n", argv[1],
                mrc_status_name(status));
        mom_shared_cache_close(cache);
        return 1;
    }
    printf("0x%" PRIx64 "\n", address);
    mom_shared_cache_close(cache);
    return 0;
}

static int command_run(int argc, char **argv) {
    mom_process_options_t options = {0};
    options.apply_protections = 1;
    int dry_run = 0;
    const char *cpu = NULL;
    const char *path = NULL;
    const char *guest_argv[256];
    int guest_argc = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--dry-run")) dry_run = 1;
        else if (!strcmp(argv[i], "--cpu")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mom: --cpu requires a CPU name\n");
                return 2;
            }
            cpu = argv[++i];
        } else if (!strcmp(argv[i], "--slide") && i + 1 < argc)
            options.slide = strtoull(argv[++i], NULL, 0);
        else if (!path) {
            path = argv[i];
            guest_argv[guest_argc++] = argv[i];
        } else if (guest_argc < (int)(sizeof(guest_argv) / sizeof(guest_argv[0]))) {
            guest_argv[guest_argc++] = argv[i];
        } else {
            fprintf(stderr, "mom: too many guest arguments\n");
            return 2;
        }
    }
    if (!path) {
        usage(stderr);
        return 2;
    }
    char bundle_executable[PATH_MAX];
    int bundle_path = resolve_app_executable(
        path, bundle_executable, sizeof(bundle_executable));
    if (bundle_path < 0) return 1;
    const char *image_path = bundle_path ? bundle_executable : path;
    if (bundle_path && guest_argc > 0) guest_argv[0] = image_path;

    mom_macho_t *image = NULL;
    int rc = open_image(image_path, cpu, &image);
    if (rc) return rc;
    options.patch_syscalls = !dry_run;
    options.use_window = mom_macho_cpu_type(image) == MOM_CPU_TYPE_I386;
    const char *entry_override = getenv("MOM_ENTRY_OVERRIDE");
    if (entry_override && *entry_override)
        options.entry_override = strtoull(entry_override, NULL, 0);
    if (getenv("MOM_KERNEL_ENTRY")) options.kernel_entry = 1;
    mom_process_t *process = NULL;
    mrc_status_t status = mom_process_create(image, &options, &process);
    if (status != MRC_OK) {
        mom_macho_close(image);
        fprintf(stderr, "mom: cannot map image: %s\n", mrc_status_name(status));
        return 1;
    }
    mom_shared_cache_t *shared_cache = NULL;
    const char *cache_path = getenv("MOM_MAP_CACHE");
    if (cache_path && *cache_path) {
        mrc_status_t cache_status =
            mom_shared_cache_open(cache_path, &shared_cache);
        if (cache_status == MRC_OK)
            cache_status = mom_shared_cache_map(shared_cache);
        if (cache_status == MRC_OK)
            cache_status = mom_shared_cache_add_ranges(shared_cache, process);
        if (cache_status == MRC_OK)
            cache_status = mom_shared_cache_apply_slide_fixups(shared_cache);
        if (cache_status != MRC_OK) {
            fprintf(stderr, "mom: cannot map shared cache: %s\n",
                    mrc_status_name(cache_status));
            mom_shared_cache_close(shared_cache);
            mom_macho_close(image);
            mom_process_destroy(process);
            return 1;
        }
        if (getenv("MOM_APPLY_CACHE_FIXUPS") &&
            mom_shared_cache_is_mapped(shared_cache)) {
            const char *fix_image = getenv("MOM_FIXUP_IMAGE");
            if (!fix_image || !*fix_image) fix_image = "/usr/lib/dyld";
            int fix_index =
                mom_shared_cache_find_image(shared_cache, fix_image);
            if (fix_index >= 0) {
                size_t rebased = 0, bound = 0;
                mrc_status_t fix = mom_shared_cache_apply_fixups(
                    shared_cache, fix_index, &rebased, &bound);
                fprintf(stderr, "fixups %s: %s rebased=%zu bound=%zu\n",
                        fix_image, mrc_status_name(fix), rebased, bound);
            }
        }
        /* Experiment: provide a consistent pthread munge token before the
         * initializer phase. These are the two runtime globals used by the
         * pthread signature validation in the Rosetta cache. */
        const char *munge = getenv("MOM_PTHREAD_MUNGE");
        if (munge && *munge && mom_shared_cache_is_mapped(shared_cache)) {
            uint64_t token = strtoull(munge, NULL, 0);
            const uint64_t token_addresses[] = {UINT64_C(0x7ff843387e70),
                                                UINT64_C(0x7ff84362a628)};
            for (size_t i = 0;
                 i < sizeof(token_addresses) / sizeof(token_addresses[0]); i++)
                (void)mom_shared_cache_write(shared_cache, token_addresses[i],
                                             &token, sizeof(token));
        }
    }
    mom_personality_t *personality = NULL;
    mom_dyld_t *dyld = NULL;
    mom_commpage_t *commpage = NULL;
    uint32_t guest_cpu = 0;
    if (!dry_run) {
        guest_cpu = mom_macho_cpu_type(image);
        uint64_t cache_base = shared_cache
                                  ? mom_shared_cache_base_address(shared_cache)
                                  : 0;
        if (guest_cpu == MOM_CPU_TYPE_X86_64) {
            if (mom_commpage_create(&commpage) != MRC_OK)
                (void)mom_commpage_create_at(MOM_COMMPAGE_WINDOW_DEFAULT,
                                             &commpage);
            if (commpage) {
                (void)mom_commpage_register(commpage, process);
                if (mom_commpage_base(commpage) != MOM_COMMPAGE_X86_64_BASE) {
                    (void)mom_commpage_patch(process, image,
                                             mom_commpage_base(commpage));
                    if (shared_cache && mom_shared_cache_is_mapped(shared_cache)) {
                        const char *mode = getenv("MOM_PATCH_CACHE_COMMPAGE");
                        if (mode && !strcmp(mode, "all"))
                            (void)mom_shared_cache_patch_commpage(
                                shared_cache, mom_commpage_base(commpage));
                        else
                            (void)mom_shared_cache_patch_commpage_image(
                                shared_cache, "/usr/lib/dyld",
                                mom_commpage_base(commpage));
                    }
                }
            }
        }
        mom_personality_config_t config = {
            .guest_cpu_type = guest_cpu,
            .install_stdio = 1,
            .virtual_pid = (int)getpid(),
            .shared_cache_base = cache_base,
            .check_range = mom_process_check_range,
            .translate_address = translate_guest_address,
            .register_range = register_guest_range,
            .unregister_range = unregister_guest_range,
            .range_context = process,
        };
        status = mom_personality_create(&config, &personality);
        if (status == MRC_OK && !options.kernel_entry &&
            mom_process_requires_dyld(process)) {
            const char *shim = getenv("MOM_LIBSYSTEM_SHIM");
            if (shim && *shim) {
                status = mom_dyld_link(process, image, shim, &dyld);
            } else if (shared_cache) {
                status = mom_dyld_create_from_cache(process, image,
                                                    shared_cache, &dyld);
            } else {
                fprintf(stderr,
                        "mom: dynamic image needs dyld/libSystem; set "
                        "MOM_LIBSYSTEM_SHIM=<guest dylib> or MOM_MAP_CACHE\n");
                mom_macho_close(image);
                mom_shared_cache_close(shared_cache);
                mom_commpage_destroy(commpage);
                mom_personality_destroy(personality);
                mom_process_destroy(process);
                return 1;
            }
        }
    }
    mom_macho_close(image);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: cannot prepare image: %s\n",
                mrc_status_name(status));
        mom_dyld_destroy(dyld);
        mom_shared_cache_close(shared_cache);
        mom_commpage_destroy(commpage);
        mom_personality_destroy(personality);
        mom_process_destroy(process);
        return 1;
    }
    printf("mapped: base=0x%" PRIx64 " slide=0x%" PRIx64
           " entry=0x%" PRIx64 " engine=%s patched=%" PRIu64 "\n",
           mom_process_base(process), mom_process_slide(process),
           mom_process_entry(process), mom_process_engine(process),
           mom_process_patched_syscalls(process));
    if (dyld)
        printf("dyld:   shim=0x%" PRIx64 " bound=%zu\n", mom_dyld_shim_base(dyld),
               mom_dyld_bound_symbols(dyld));
    if (commpage)
        printf("commpage: window=0x%" PRIx64 " abi=0x%" PRIx64 "\n",
               mom_commpage_base(commpage),
               (uint64_t)MOM_COMMPAGE_X86_64_BASE);
    if (dry_run) {
        mom_shared_cache_close(shared_cache);
        mom_process_destroy(process);
        return 0;
    }
    int exit_status = 0;
    mrc_execution_engine_t *engine = mom_engine_create(guest_cpu, process);
    mrc_guest_thread_t *thread = mom_guest_thread_create(personality);
    if (thread)
        mom_guest_thread_set_arguments(thread, guest_argc, (char *const *)guest_argv);
    if (!engine || !thread) {
        mom_guest_thread_destroy(thread);
        mom_engine_destroy(engine);
        mom_dyld_destroy(dyld);
        mom_shared_cache_close(shared_cache);
        mom_commpage_destroy(commpage);
        mom_personality_destroy(personality);
        mom_process_destroy(process);
        fprintf(stderr, "mom: cannot create engine\n");
        return 1;
    }
    /* Prototype: run the initializers of one mapped cache image. */
    const char *init_image = getenv("MOM_INIT_IMAGE");
    if (init_image && *init_image && shared_cache) {
        int init_index = mom_shared_cache_find_image(shared_cache, init_image);
        if (init_index < 0) {
            fprintf(stderr, "mom: init image not found: %s\n", init_image);
        } else {
            size_t count = 0;
            if (mom_shared_cache_initializers(shared_cache, init_index, NULL, 0,
                                              &count) == MRC_OK &&
                count) {
                uint64_t *entries = malloc(count * sizeof(*entries));
                if (entries &&
                    mom_shared_cache_initializers(shared_cache, init_index,
                                                  entries, count, &count) ==
                        MRC_OK)
                    mom_engine_set_initializers(engine, entries, count);
                free(entries);
                printf("initializers: %zu from %s\n", count, init_image);
                fflush(stdout);
            }
        }
    }
    const char *init_closure = getenv("MOM_INIT_CLOSURE");
    if (init_closure && *init_closure && shared_cache) {
        int root = mom_shared_cache_find_image(shared_cache, init_closure);
        if (root < 0) {
            fprintf(stderr, "mom: closure root not found: %s\n", init_closure);
        } else {
            size_t tls_modules = 0;
            if (mom_shared_cache_setup_tls(shared_cache, process, root,
                                           &tls_modules) == MRC_OK)
                fprintf(stderr, "tls: %zu modules\n", tls_modules);
            size_t count = 0;
            if (mom_shared_cache_initializer_closure(shared_cache, root, NULL,
                                                     0, &count) == MRC_OK &&
                count) {
                uint64_t *entries = malloc(count * sizeof(*entries));
                if (entries &&
                    mom_shared_cache_initializer_closure(shared_cache, root,
                                                          entries, count,
                                                          &count) == MRC_OK)
                    mom_engine_set_initializers(engine, entries, count);
                for (size_t i = 0; entries && i < count && i < 8; i++)
                    fprintf(stderr, "init[%zu]=%#llx\n", i,
                            (unsigned long long)entries[i]);
                free(entries);
                printf("initializers: %zu from closure of %s\n", count,
                       init_closure);
                fflush(stdout);
            }
        }
    }
    status = engine->ops->initialize ? engine->ops->initialize(engine->context)
                                     : MRC_OK;
    if (status == MRC_OK && engine->ops->create_thread)
        status = engine->ops->create_thread(engine->context, thread);
    if (status == MRC_OK)
        status = engine->ops->run(engine->context, thread);
    exit_status = mom_guest_thread_exit_status(thread);
    mom_guest_thread_destroy(thread);
    mom_engine_destroy(engine);
    mom_dyld_destroy(dyld);
    mom_shared_cache_close(shared_cache);
    mom_commpage_destroy(commpage);
    mom_personality_destroy(personality);
    mom_process_destroy(process);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: cannot execute image: %s\n", mrc_status_name(status));
        return 1;
    }
    printf("exit: %d\n", exit_status);
    return exit_status;
}

static int command_version(void) {
    const mrc_platform_info_t *platform = mrc_platform();
    const mrc_hardware_info_t *hardware = mrc_hardware();
    printf("mom 0.1.0 (MacRuntimeCore %s)\n", mrc_version_string());
    printf("host:  %s %s, host page %zu, guest page %zu\n",
           platform->os_name, platform->arch_name, platform->host_page_size,
           platform->guest_page_size);
    printf("cpu:   %s, %u physical / %u logical cores, %llu MiB\n",
           hardware->cpu_brand[0] ? hardware->cpu_brand : "unknown",
           hardware->physical_cores, hardware->logical_cores,
           (unsigned long long)(hardware->memory_bytes >> 20));
    printf("isa:  ");
    static const mrc_hw_feature_t features[] = {
        MRC_HW_FEATURE_NEON, MRC_HW_FEATURE_CRC32, MRC_HW_FEATURE_AES,
        MRC_HW_FEATURE_SHA1, MRC_HW_FEATURE_SHA2, MRC_HW_FEATURE_ATOMICS,
        MRC_HW_FEATURE_FP16, MRC_HW_FEATURE_DOTPROD, MRC_HW_FEATURE_LSE,
        MRC_HW_FEATURE_JSCVT, MRC_HW_FEATURE_SSE4_2, MRC_HW_FEATURE_AVX2,
        MRC_HW_FEATURE_AVX512F, MRC_HW_FEATURE_FMA, MRC_HW_FEATURE_POPCNT,
    };
    for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); i++)
        if (mrc_hardware_has(features[i]))
            printf(" %s", mrc_hardware_feature_name(features[i]));
    printf("\n");
    return 0;
}

int main(int argc, char **argv) {
    mrc_log_init();
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    const char *command = argv[1];
    if (!strcmp(command, "version") || !strcmp(command, "--version"))
        return command_version();
    if (!strcmp(command, "inspect")) return command_inspect(argc - 2, argv + 2);
    if (!strcmp(command, "run")) return command_run(argc - 2, argv + 2);
    if (!strcmp(command, "cache")) return command_cache(argc - 2, argv + 2);
    if (!strcmp(command, "--help") || !strcmp(command, "-h") || !strcmp(command, "help")) {
        usage(stdout);
        return 0;
    }
    fprintf(stderr, "mom: unknown command '%s'\n", command);
    usage(stderr);
    return 2;
}
