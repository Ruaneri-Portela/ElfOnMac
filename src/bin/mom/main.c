#include "mom/commpage.h"
#include "mom/darwin.h"
#include "mom/dyld.h"
#include "mom/dyld_env.h"
#include "mom/engine.h"
#include "mom/macho.h"
#include "mom/process.h"
#include "mom/shared_cache.h"
#include "mrc/hardware.h"
#include "mrc/log.h"
#include "mrc/platform.h"
#include "mrc/version.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int running_under_rosetta(void) {
#if defined(__x86_64__)
    int translated = 0;
    size_t size = sizeof(translated);
    return sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0) ==
               0 &&
           translated == 1;
#else
    return 0;
#endif
}

static int is_rosetta_shared_cache(const char *path) {
    static const char rosetta_cache[] =
        "/System/Volumes/Preboot/Cryptexes/Rosetta/System/Library/dyld/"
        "dyld_shared_cache_x86_64";
    return path && running_under_rosetta() && strcmp(path, rosetta_cache) == 0;
}

static void usage(FILE *out) {
    fprintf(out,
            "mom %s - MachOnMac Mach-O compatibility layer (seed)\n"
            "usage:\n"
            "  mom inspect [--cpu CPU] <macho>\n"
            "  mom run     [--cpu CPU] [--engine auto|fex|unicorn|rosetta] [--slide N] "
            "[--dry-run] [--] <macho|app.app|steam-dir> [args...]\n"
            "  mom version\n"
            "CPU: x86_64, i386, arm64, ppc, ppc64 (default: x86_64 slice when present)\n",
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
    else if (!strcmp(name, "ppc") || !strcmp(name, "powerpc")) *out = MOM_CPU_TYPE_POWERPC;
    else if (!strcmp(name, "ppc64") || !strcmp(name, "powerpc64")) *out = MOM_CPU_TYPE_POWERPC64;
    else if (!strcmp(name, "arm64") || !strcmp(name, "aarch64")) *out = MOM_CPU_TYPE_ARM64;
    else return -1;
    return 0;
}

static int run_rosetta(const char *executable, int argc,
                       const char *const guest_argv[]) {
#if defined(__x86_64__)
    if (!running_under_rosetta()) {
        fprintf(stderr, "mom: Rosetta engine is available only on Apple Silicon\n");
        return 1;
    }
#endif
    char **arch_argv = calloc((size_t)argc + 3, sizeof(*arch_argv));
    if (!arch_argv) {
        fprintf(stderr, "mom: cannot allocate Rosetta arguments\n");
        return 1;
    }
    arch_argv[0] = "/usr/bin/arch";
    arch_argv[1] = "-x86_64";
    arch_argv[2] = (char *)executable;
    for (int i = 1; i < argc; i++) arch_argv[i + 2] = (char *)guest_argv[i];
    execv(arch_argv[0], arch_argv);
    perror("mom: starting x86_64 image with Rosetta");
    free(arch_argv);
    return 1;
}

static int run_rosetta_i386(int argc, char **argv) {
    const char *launcher = getenv("MOM_X86_64_PATH");
    char path[PATH_MAX];
    if (!launcher || !*launcher) {
        uint32_t size = sizeof(path);
        if (_NSGetExecutablePath(path, &size)) return 1;
        char *slash = strrchr(path, '/');
        if (!slash) return 1;
        slash[1] = 0;
        if (strlcat(path, "mom-x86_64", sizeof(path)) >= sizeof(path)) return 1;
        launcher = path;
    }
    if (access(launcher, X_OK)) {
        fprintf(stderr, "mom: set MOM_X86_64_PATH to an x86_64 MOM built with MOM_UNICORN_ROOT\n");
        return 1;
    }
    char **args = calloc((size_t)argc + 5, sizeof(*args));
    if (!args) return 1;
    size_t n = 0;
    args[n++] = "/usr/bin/arch";
    args[n++] = "-x86_64";
    args[n++] = (char *)launcher;
    args[n++] = "run";
    for (int i = 0; i < argc; i++) args[n++] = argv[i];
    execv(args[0], args);
    perror("mom: starting x86_64 MOM under Rosetta");
    free(args);
    return 1;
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

static const char *resolve_steam_source(const char *path, char *game_path,
                                        char *executable) {
    const char *home = getenv("HOME");
    if (!home || !*home || !realpath(path, game_path)) return NULL;

    char common[PATH_MAX];
    int length = snprintf(common, sizeof(common),
                          "%s/Library/Application Support/Steam/steamapps/common",
                          home);
    char canonical_common[PATH_MAX];
    if (length < 0 || (size_t)length >= sizeof(common) ||
        !realpath(common, canonical_common))
        return NULL;
    size_t prefix = strlen(canonical_common);
    if (strncmp(game_path, canonical_common, prefix) ||
        game_path[prefix] != '/')
        return NULL;
    const char *name = game_path + prefix + 1;
    if (!*name || strchr(name, '/')) return NULL;

    length = snprintf(executable, PATH_MAX, "%s/hl2_osx", game_path);
    if (length < 0 || length >= PATH_MAX || access(executable, X_OK) != 0)
        return NULL;
    return name;
}

static int open_image(const char *path, const char *cpu, int prefer_intel,
                      mom_macho_t **image) {
    mom_macho_options_t options = {0};
    if (cpu && parse_cpu(cpu, &options.required_cpu_type) != 0) {
        fprintf(stderr, "mom: unknown cpu '%s'\n", cpu);
        return 2;
    }
    if (prefer_intel && !cpu) options.required_cpu_type = MOM_CPU_TYPE_X86_64;
    mrc_status_t status = mom_macho_open_with(path, &options, image);
    if (status == MRC_ERR_NOT_FOUND && prefer_intel && !cpu) {
        options.required_cpu_type = MOM_CPU_TYPE_I386;
        status = mom_macho_open_with(path, &options, image);
    }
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
    int rc = open_image(path, cpu, 0, &image);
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
    const char *engine_name = "auto";
    const char *path = NULL;
    const char *guest_argv[256];
    int guest_argc = 0;
    int parse_options = 1;
    for (int i = 0; i < argc; i++) {
        if (parse_options && !strcmp(argv[i], "--")) {
            parse_options = 0;
            continue;
        }
        if (parse_options && !strcmp(argv[i], "--dry-run")) dry_run = 1;
        else if (parse_options && !strcmp(argv[i], "--cpu")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mom: --cpu requires a CPU name\n");
                return 2;
            }
            cpu = argv[++i];
        } else if (parse_options && !strcmp(argv[i], "--engine")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mom: --engine requires a name\n");
                return 2;
            }
            engine_name = argv[++i];
            if (strcmp(engine_name, "auto") && strcmp(engine_name, "fex") &&
                strcmp(engine_name, "unicorn") && strcmp(engine_name, "rosetta")) {
                fprintf(stderr, "mom: unknown engine '%s'\n", engine_name);
                return 2;
            }
        } else if (parse_options && !strcmp(argv[i], "--slide")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mom: --slide requires an address\n");
                return 2;
            }
            const char *value = argv[++i];
            char *end = NULL;
            errno = 0;
            unsigned long long slide = strtoull(value, &end, 0);
            if (*value < '0' || *value > '9' || end == value || *end || errno == ERANGE) {
                fprintf(stderr, "mom: invalid slide '%s'\n", value);
                return 2;
            }
            options.slide = slide;
        } else if (!path) {
            path = argv[i];
            guest_argv[guest_argc++] = argv[i];
            /* All arguments after the target belong to the guest. */
            parse_options = 0;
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
    char steam_path[PATH_MAX];
    const char *steam_name = NULL;
    if (!bundle_path)
        steam_name = resolve_steam_source(path, steam_path, bundle_executable);
    const char *image_path = bundle_path || steam_name ? bundle_executable : path;
    guest_argv[0] = image_path;

    mom_macho_t *image = NULL;
    int rosetta = !strcmp(engine_name, "rosetta");
    int rc = open_image(image_path, cpu, rosetta, &image);
    if (rc) return rc;
    uint32_t selected_cpu = mom_macho_cpu_type(image);
    int ppc = selected_cpu == MOM_CPU_TYPE_POWERPC || selected_cpu == MOM_CPU_TYPE_POWERPC64;
    int unicorn = !strcmp(engine_name, "unicorn") ||
        (!strcmp(engine_name, "auto") && ppc);
#if defined(__x86_64__)
    if (!strcmp(engine_name, "auto") && selected_cpu == MOM_CPU_TYPE_I386) unicorn = 1;
    if (!strcmp(engine_name, "fex")) {
        fprintf(stderr, "mom: FEX requires an ARM64 host\n");
        mom_macho_close(image);
        return 2;
    }
#endif
    if (unicorn && selected_cpu != MOM_CPU_TYPE_I386 && !ppc) {
        fprintf(stderr, "mom: Unicorn currently supports i386, PPC32 and PPC64\n");
        mom_macho_close(image);
        return 2;
    }
    if (!strcmp(engine_name, "fex") && selected_cpu != MOM_CPU_TYPE_I386 && selected_cpu != MOM_CPU_TYPE_X86_64) {
        fprintf(stderr, "mom: FEX supports i386 and x86_64 guests only\n");
        mom_macho_close(image);
        return 2;
    }
    if (ppc) {
        if (!unicorn || (!dry_run && (mom_macho_dylib_count(image) ||
            mom_macho_dylinker(image) || mom_macho_undefined_symbol_count(image))) ||
            (!dry_run && (getenv("MOM_MAP_CACHE") || getenv("MOM_LIBSYSTEM_SHIM")))) {
            fprintf(stderr, "mom: PPC requires Unicorn; dynamic linking/frameworks are not implemented\n");
            mom_macho_close(image);
            return 2;
        }
        if (!dry_run && mom_macho_entry_offset(image) != UINT64_MAX) {
            fprintf(stderr, "mom: PPC currently requires LC_UNIXTHREAD entry\n");
            mom_macho_close(image);
            return 2;
        }
    }
    if (rosetta) {
        uint32_t image_cpu = mom_macho_cpu_type(image);
        if (image_cpu != MOM_CPU_TYPE_X86_64 && image_cpu != MOM_CPU_TYPE_I386) {
            fprintf(stderr, "mom: Rosetta requires an Intel Mach-O image\n");
            mom_macho_close(image);
            return 2;
        }
        if (dry_run) {
            mom_macho_close(image);
            if (image_cpu == MOM_CPU_TYPE_I386)
                printf("rosetta: i386 image requires x86_64 MOM with Unicorn\n");
            else
                printf("rosetta: x86_64 image is eligible\n");
            return 0;
        }
        if (image_cpu == MOM_CPU_TYPE_X86_64) {
            mom_macho_close(image);
            return run_rosetta(image_path, guest_argc, guest_argv);
        }
        if (!running_under_rosetta()) {
            mom_macho_close(image);
#if defined(__x86_64__)
            fprintf(stderr, "mom: Rosetta requires Apple Silicon\n");
            return 1;
#else
            return run_rosetta_i386(argc, argv);
#endif
        }
    }
    const char *source_mod = !steam_name ? NULL : !strcmp(steam_name, "Portal") ? "portal"
                              : !strcmp(steam_name, "Team Fortress 2") ? "tf"
                              : !strcmp(steam_name, "Half-Life 2") ? "hl2" : NULL;
    if (source_mod &&
        mom_macho_cpu_type(image) == MOM_CPU_TYPE_I386) {
        int has_game = 0;
        for (int i = 1; i < guest_argc; i++)
            if (!strcmp(guest_argv[i], "-game")) has_game = 1;
        if (!has_game) {
            if (guest_argc + 2 > (int)(sizeof(guest_argv) / sizeof(guest_argv[0]))) {
                mom_macho_close(image);
                fprintf(stderr, "mom: too many guest arguments for -game %s\n", source_mod);
                return 2;
            }
            guest_argv[guest_argc++] = "-game";
            guest_argv[guest_argc++] = source_mod;
        }
    }
    if (steam_name && !dry_run && chdir(steam_path) != 0) {
        perror("mom: entering Steam game directory");
        mom_macho_close(image);
        return 1;
    }
    options.patch_syscalls = !dry_run;
    options.use_window = selected_cpu == MOM_CPU_TYPE_I386 || ppc;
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
    int shared_cache_is_host_resident = 0;
    const char *cache_path = getenv("MOM_MAP_CACHE");
    if (cache_path && *cache_path) {
        mrc_status_t cache_status =
            mom_shared_cache_open(cache_path, &shared_cache);
        if (cache_status == MRC_OK) {
            cache_status = mom_shared_cache_map(shared_cache);
            if (cache_status == MRC_ERR_EXISTS &&
                is_rosetta_shared_cache(cache_path)) {
                /* Rosetta already maps the x86_64 cache at its native address. */
                shared_cache_is_host_resident = 1;
                cache_status = MRC_OK;
            }
        }
        if (cache_status == MRC_OK)
            cache_status = mom_shared_cache_add_ranges(shared_cache, process);
        if (cache_status == MRC_OK && !shared_cache_is_host_resident)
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
        if (!dry_run && mom_macho_cpu_type(image) == MOM_CPU_TYPE_X86_64 &&
            mom_shared_cache_is_mapped(shared_cache)) {
            const char *munge = getenv("MOM_PTHREAD_MUNGE");
            uint64_t token = 0;
            if (munge && *munge) {
                char *end = NULL;
                errno = 0;
                token = strtoull(munge, &end, 0);
                if (errno || end == munge || *end || !token) {
                    fprintf(stderr,
                            "mom: MOM_PTHREAD_MUNGE must be a nonzero integer\n");
                    mom_shared_cache_close(shared_cache);
                    mom_macho_close(image);
                    mom_process_destroy(process);
                    return 1;
                }
            } else {
                char token_text[32];
                arc4random_buf(&token, sizeof(token));
                if (!token) token = 1;
                snprintf(token_text, sizeof(token_text), "0x%llx",
                         (unsigned long long)token);
                if (setenv("MOM_PTHREAD_MUNGE", token_text, 1) != 0) {
                    perror("mom: set pointer-munge token");
                    mom_shared_cache_close(shared_cache);
                    mom_macho_close(image);
                    mom_process_destroy(process);
                    return 1;
                }
            }
            const uint64_t token_addresses[] = {UINT64_C(0x7ff843381e70)};
            for (size_t i = 0;
                 i < sizeof(token_addresses) / sizeof(token_addresses[0]); i++) {
                mrc_status_t token_status =
                    mom_shared_cache_write(shared_cache, token_addresses[i],
                                           &token, sizeof(token));
                if (token_status != MRC_OK) {
                    fprintf(stderr,
                            "mom: cannot initialize pthread token: %s\n",
                            mrc_status_name(token_status));
                    mom_shared_cache_close(shared_cache);
                    mom_macho_close(image);
                    mom_process_destroy(process);
                    return 1;
                }
            }
        }
    }
    mom_personality_t *personality = NULL;
    mom_dyld_t *dyld = NULL;
    mom_dyld_env_t *dyld_env = NULL;
    mom_commpage_t *commpage = NULL;
    uint32_t guest_cpu = 0;
    if (!dry_run) {
        guest_cpu = mom_macho_cpu_type(image);
        uint64_t cache_base = shared_cache &&
                                      (mom_shared_cache_is_mapped(shared_cache) ||
                                       shared_cache_is_host_resident)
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
            .guest_stack_top = mom_process_user_stack_top(process),
            .check_range = mom_process_check_range,
            .translate_address = translate_guest_address,
            .register_range = register_guest_range,
            .unregister_range = unregister_guest_range,
            .range_context = process,
        };
        status = mom_personality_create(&config, &personality);
        if (status == MRC_OK && mom_process_requires_dyld(process)) {
            const char *shim = getenv("MOM_LIBSYSTEM_SHIM");
            if (shim && *shim) {
                status = mom_dyld_link(process, image, shim, &dyld);
            } else if (shared_cache) {
                status = mom_dyld_create_from_cache(process, image,
                                                    shared_cache, &dyld);
            } else if (guest_cpu == MOM_CPU_TYPE_I386) {
                status = mom_dyld_link(process, image, NULL, &dyld);
                if (status == MRC_ERR_NOT_FOUND)
                    fprintf(stderr,
                            "mom: unresolved i386 imports; set "
                            "MOM_LIBSYSTEM_SHIM=<i386 guest dylib>\n");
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
        if (status == MRC_OK && steam_name && dyld && guest_cpu == MOM_CPU_TYPE_I386)
            mom_dyld_enable_steam(dyld, steam_path);
        if (status == MRC_OK && guest_cpu == MOM_CPU_TYPE_X86_64 &&
            shared_cache && mom_shared_cache_is_mapped(shared_cache)) {
            status = mom_dyld_env_create(process, shared_cache, &dyld_env);
            if (status != MRC_OK)
                fprintf(stderr, "mom: cannot bootstrap guest dyld: %s\n",
                        mrc_status_name(status));
        }
    }
    mom_macho_close(image);
    if (status != MRC_OK) {
        fprintf(stderr, "mom: cannot prepare image: %s\n",
                mrc_status_name(status));
        mom_dyld_destroy(dyld);
        mom_dyld_env_destroy(dyld_env);
        mom_shared_cache_close(shared_cache);
        mom_commpage_destroy(commpage);
        mom_personality_destroy(personality);
        mom_process_destroy(process);
        return 1;
    }
    printf("mapped: base=0x%" PRIx64 " slide=0x%" PRIx64
           " entry=0x%" PRIx64 " engine=%s patched=%" PRIu64 "\n",
           mom_process_base(process), mom_process_slide(process),
           mom_process_entry(process), rosetta ? "rosetta-unicorn" : unicorn ? "unicorn" : mom_process_engine(process),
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
    mom_engine_set_shared_cache(engine, shared_cache);
    mom_engine_set_dyld(engine, dyld);
    mrc_guest_thread_t *thread = mom_guest_thread_create(personality);
    if (thread)
        mom_guest_thread_set_arguments(thread, guest_argc, (char *const *)guest_argv);
    if (!engine || !thread) {
        mom_guest_thread_destroy(thread);
        mom_engine_destroy(engine);
        mom_dyld_destroy(dyld);
        mom_dyld_env_destroy(dyld_env);
        mom_shared_cache_close(shared_cache);
        mom_commpage_destroy(commpage);
        mom_personality_destroy(personality);
        mom_process_destroy(process);
        fprintf(stderr, "mom: cannot create engine\n");
        return 1;
    }
    /* Prototype: run the initializers of one mapped cache image. */
    const char *init_image = getenv("MOM_INIT_IMAGE");
    if (init_image && *init_image && shared_cache &&
        !shared_cache_is_host_resident) {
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
    if (init_closure && *init_closure && shared_cache &&
        !shared_cache_is_host_resident) {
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
    if (unicorn && !mom_engine_use_unicorn(engine)) {
        fprintf(stderr, "mom: rebuild with MOM_UNICORN_ROOT (Unicorn 2, host architecture)\n");
        status = MRC_ERR_UNSUPPORTED;
    } else if (rosetta && !mom_engine_use_rosetta_i386(engine)) {
        fprintf(stderr, "mom: rebuild x86_64 MOM with MOM_UNICORN_ROOT\n");
        status = MRC_ERR_UNSUPPORTED;
    } else {
        status = engine->ops->initialize ? engine->ops->initialize(engine->context)
                                          : MRC_OK;
    }
    if (status == MRC_OK && engine->ops->create_thread)
        status = engine->ops->create_thread(engine->context, thread);
    if (status == MRC_OK)
        status = engine->ops->run(engine->context, thread);
    exit_status = mom_guest_thread_exit_status(thread);
    mom_guest_thread_destroy(thread);
    mom_engine_destroy(engine);
    mom_dyld_destroy(dyld);
    mom_dyld_env_destroy(dyld_env);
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
