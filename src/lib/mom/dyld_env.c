#include "mom/dyld_env.h"
#include "mom/fex_backend.h"

#include "mrc/platform.h"

#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define MOM_DYLD_PATCH_CAPACITY 15
#define MOM_DYLD_PATCH_SIZE 8
#define MOM_DYLD_APIS_INITIALIZER_OFFSET 0x428
#define MOM_DYLD_APIS_VTABLE_SIZE 0x1000
/* dyld4::APIs slots used by the macOS and Objective-C startup shims. */
#define MOM_DYLD_API_SLOT_BASE_PLATFORM 0x43
#define MOM_DYLD_API_SLOT_LIB_MSG_SEND_OFFSETS 0x8a
#define MOM_DYLD_APIS_VTABLE_COUNT \
    (MOM_DYLD_APIS_VTABLE_SIZE / sizeof(uint64_t))
#define MOM_DYLD_APIS_OBJECT_WORDS 3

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
    void *api_code_mapping;
    size_t api_code_size;
    mom_all_image_infos_t *infos;
    mom_dyld_image_info_t *info_array;
    uint64_t *api_object;
    uint64_t *api_vtable;
    uint64_t *api_key_storage;
    mom_process_t *process;
    mom_shared_cache_t *cache;
    struct {
        uint64_t address;
        size_t size;
        uint8_t original[MOM_DYLD_PATCH_SIZE];
        uint8_t replacement[MOM_DYLD_PATCH_SIZE];
    } patches[MOM_DYLD_PATCH_CAPACITY];
    size_t patch_count;
};

static mrc_status_t patch_dyld_data(mom_shared_cache_t *cache,
                                    mom_dyld_env_t *env, uint64_t address,
                                    const void *replacement, size_t size) {
    if (env->patch_count >= MOM_DYLD_PATCH_CAPACITY ||
        size > MOM_DYLD_PATCH_SIZE)
        return MRC_ERR_INVALID;

    uint8_t original[MOM_DYLD_PATCH_SIZE] = {0};
    mrc_status_t status =
        mom_shared_cache_read(cache, address, original, size);
    if (status != MRC_OK) return status;
    if (!memcmp(original, replacement, size)) return MRC_OK;

    status = mom_shared_cache_write(cache, address, replacement, size);
    if (status != MRC_OK) return status;
    size_t index = env->patch_count++;
    env->patches[index].address = address;
    env->patches[index].size = size;
    memcpy(env->patches[index].original, original, size);
    memcpy(env->patches[index].replacement, replacement, size);
    return MRC_OK;
}

static mrc_status_t initialize_dyld_api_dispatch(mom_shared_cache_t *cache,
                                                 mom_dyld_env_t *env) {
    uint64_t initializer = 0;
    uint64_t pthread_key_create = 0;
    mrc_status_t status =
        mom_shared_cache_resolve(cache, "__dyld_initializer", &initializer,
                                 NULL);
    if (status != MRC_OK) return status;
    status =
        mom_shared_cache_resolve(cache, "_pthread_key_create",
                                 &pthread_key_create, NULL);
    if (status != MRC_OK) return status;

    uint8_t prologue[11];
    status = mom_shared_cache_read(cache, initializer, prologue,
                                   sizeof(prologue));
    if (status != MRC_OK) return status;
    static const uint8_t expected[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x3d,
    };
    if (memcmp(prologue, expected, sizeof(expected)) != 0)
        return MRC_ERR_UNSUPPORTED;

    int32_t displacement;
    memcpy(&displacement, prologue + sizeof(expected), sizeof(displacement));
    if (initializer > INT64_MAX - sizeof(prologue))
        return MRC_ERR_RANGE;
    int64_t global_address =
        (int64_t)(initializer + sizeof(prologue)) + displacement;
    if (global_address <= 0) return MRC_ERR_RANGE;

    static const uint8_t return_zero[] = {0x31, 0xc0, 0xc3};
    static const uint8_t return_macos_platform[] = {
        0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3,
    };
    static const uint8_t return_empty_msg_send_offsets[] = {
        0x31, 0xc0, 0x31, 0xd2, 0xc3,
    };
    static const uint8_t invoke_callback[] = {
        0x48, 0x83, 0xec, 0x08, /* align the stack for the nested call */
        0x48, 0x89, 0xf0,       /* mov rax, rsi */
        0x48, 0x89, 0xd7,       /* mov rdi, rdx */
        0xff, 0xd0,             /* call rax */
        0x48, 0x83, 0xc4, 0x08, 0xc3,
    };
    static const uint8_t libdyld_initialize[] = {
        0x48, 0x8b, 0x47, 0x08,             /* load libSystem initialized flag */
        0xc6, 0x00, 0x01,                   /* mark it initialized */
        0x48, 0x83, 0xec, 0x08,             /* align the stack */
        0x48, 0x8b, 0x47, 0x10,             /* load pthread key storage */
        0x48, 0x89, 0xc7, 0x31, 0xf6,       /* key output, no destructor */
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* pthread_key_create */
        0xff, 0xd0, 0x48, 0x83, 0xc4, 0x08, 0xc3,
    };
    uint8_t *code = env->api_code_mapping;
    memcpy(code, return_zero, sizeof(return_zero));
    memcpy(code + 16, invoke_callback, sizeof(invoke_callback));
    memcpy(code + 64, libdyld_initialize, sizeof(libdyld_initialize));
    memcpy(code + 64 + 22, &pthread_key_create, sizeof(pthread_key_create));
    int trace_api_fallbacks = getenv("MOMFEX_DEBUG") != NULL;
    for (size_t i = 0; i < MOM_DYLD_APIS_VTABLE_COUNT; i++) {
        if (!trace_api_fallbacks) {
            env->api_vtable[i] = (uint64_t)(uintptr_t)code;
            continue;
        }
        size_t stub_offset = 128 + i * 12;
        uint32_t syscall_number =
            (uint32_t)(MOM_FEX_SYSCALL_DYLD_API_BASE + i);
        code[stub_offset] = 0xb8;
        memcpy(code + stub_offset + 1, &syscall_number,
               sizeof(syscall_number));
        code[stub_offset + 5] = 0x0f;
        code[stub_offset + 6] = 0x05;
        code[stub_offset + 7] = 0xc3;
        env->api_vtable[i] = (uint64_t)(uintptr_t)(code + stub_offset);
    }
    if (!trace_api_fallbacks) {
        memcpy(code + 112, return_macos_platform,
               sizeof(return_macos_platform));
        memcpy(code + 120, return_empty_msg_send_offsets,
               sizeof(return_empty_msg_send_offsets));
        env->api_vtable[MOM_DYLD_API_SLOT_BASE_PLATFORM] =
            (uint64_t)(uintptr_t)(code + 112);
        env->api_vtable[MOM_DYLD_API_SLOT_LIB_MSG_SEND_OFFSETS] =
            (uint64_t)(uintptr_t)(code + 120);
    } else {
        size_t msg_send_stub_offset =
            128 + MOM_DYLD_API_SLOT_LIB_MSG_SEND_OFFSETS * 8;
        code[msg_send_stub_offset + 8] = 0x31;
        code[msg_send_stub_offset + 9] = 0xd2;
        code[msg_send_stub_offset + 10] = 0xc3;
    }
    env->api_vtable[MOM_DYLD_APIS_INITIALIZER_OFFSET / sizeof(uint64_t)] =
        (uint64_t)(uintptr_t)(code + 16);
    env->api_vtable[1] = (uint64_t)(uintptr_t)(code + 64);
    env->api_object[0] = (uint64_t)(uintptr_t)env->api_vtable;
    env->api_object[1] =
        (uint64_t)(uintptr_t)&env->infos->libsystem_initialized;
    env->api_object[2] = (uint64_t)(uintptr_t)env->api_key_storage;

    uint64_t object_address = (uint64_t)(uintptr_t)env->api_object;
    status = patch_dyld_data(cache, env, (uint64_t)global_address,
                             &object_address, sizeof(object_address));
    if (status == MRC_OK && getenv("MOMFEX_DEBUG"))
        fprintf(stderr,
                "[mom] dyld API table global=%#llx object=%#llx "
                "vtable=%#llx init=%#llx libdyld-init=%#llx\n",
                (unsigned long long)global_address,
                (unsigned long long)object_address,
                (unsigned long long)env->api_vtable[0],
                (unsigned long long)env->api_vtable[
                    MOM_DYLD_APIS_INITIALIZER_OFFSET / sizeof(uint64_t)],
                (unsigned long long)env->api_vtable[1]);
    return status;
}

static mrc_status_t patch_dyld_wrapper(
    mom_shared_cache_t *cache, mom_dyld_env_t *env, const char *symbol,
    const uint8_t replacement[MOM_DYLD_PATCH_SIZE], size_t patch_size,
    int required) {
    uint64_t address = 0;
    int image_index = -1;
    mrc_status_t status =
        mom_shared_cache_resolve(cache, symbol, &address, &image_index);
    if (status == MRC_ERR_NOT_FOUND && !required) return MRC_OK;
    if (status != MRC_OK) return status;
    if (image_index < 0 ||
        env->patch_count >= MOM_DYLD_PATCH_CAPACITY ||
        patch_size > MOM_DYLD_PATCH_SIZE)
        return MRC_ERR_INVALID;

    uint8_t original[MOM_DYLD_PATCH_SIZE] = {0};
    status = mom_shared_cache_read(cache, address, original, patch_size);
    if (status != MRC_OK) return status;
    if (!memcmp(original, replacement, patch_size)) return MRC_OK;
    static const uint8_t x86_64_frame_prologue[] = {0x55, 0x48, 0x89, 0xe5};
    if (patch_size < sizeof(x86_64_frame_prologue) ||
        memcmp(original, x86_64_frame_prologue,
               sizeof(x86_64_frame_prologue)) != 0)
        return MRC_ERR_INVALID;

    status = mom_shared_cache_write(cache, address, replacement, patch_size);
    if (status != MRC_OK) return status;
    size_t index = env->patch_count++;
    env->patches[index].address = address;
    env->patches[index].size = patch_size;
    memcpy(env->patches[index].original, original, patch_size);
    memcpy(env->patches[index].replacement, replacement, patch_size);
    return MRC_OK;
}

static mrc_status_t patch_bootstrap_wrappers(mom_shared_cache_t *cache,
                                              mom_dyld_env_t *env) {
    if (!mom_shared_cache_is_mapped(cache)) return MRC_OK;
    int libdyld = mom_shared_cache_find_image(
        cache, "/usr/lib/system/libdyld.dylib");
    if (libdyld < 0) return MRC_ERR_NOT_FOUND;

    struct mach_header_64 header;
    mrc_status_t status = mom_shared_cache_read(
        cache, mom_shared_cache_image_address(cache, (size_t)libdyld), &header,
        sizeof(header));
    if (status != MRC_OK) return status;
    if (header.magic != MH_MAGIC_64 || header.cputype != CPU_TYPE_X86_64)
        return MRC_OK;

    static const uint8_t active_platform[] = {
        0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x90, 0x90
    };
    static const uint8_t writable_tpro[] = {
        0x48, 0x89, 0xf8, 0x48, 0x89, 0xf7, 0xff, 0xe0
    };
    static const uint8_t sdk_at_least[] = {
        0xb8, 0x02, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t get_image_slide[] = {
        0xb8, 0x03, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t program_sdk_at_least[] = {
        0xb8, 0x04, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t get_image_header[] = {
        0xb8, 0x05, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t process_is_restricted[] = {
        0x31, 0xc0, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90
    };
    static const uint8_t program_sdk_token[] = {
        0xb8, 0x06, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t program_minos_token[] = {
        0xb8, 0x07, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t token_platform[] = {
        0xb8, 0x08, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t token_at_least[] = {
        0xb8, 0x09, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t link_time_lib_version[] = {
        0xb8, 0x0a, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t runtime_lib_version[] = {
        0xb8, 0x0b, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    static const uint8_t is_memory_immutable[] = {
        0xb8, 0x0c, 0x00, 0xff, 0x7f, 0x0f, 0x05, 0xc3
    };
    status = patch_dyld_wrapper(cache, env, "_dyld_get_active_platform",
                                active_platform, sizeof(active_platform), 1);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_dyld_sdk_at_least",
                                sdk_at_least, sizeof(sdk_at_least), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "__dyld_get_image_slide",
                                get_image_slide, sizeof(get_image_slide), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_dyld_program_sdk_at_least",
                                program_sdk_at_least,
                                sizeof(program_sdk_at_least), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "__dyld_get_image_header",
                                get_image_header,
                                sizeof(get_image_header), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_dyld_process_is_restricted",
                                process_is_restricted,
                                sizeof(process_is_restricted), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env,
                                "_dyld_get_program_sdk_version_token",
                                program_sdk_token,
                                sizeof(program_sdk_token), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env,
                                "_dyld_get_program_minos_version_token",
                                program_minos_token,
                                sizeof(program_minos_token), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_dyld_version_token_get_platform",
                                token_platform, sizeof(token_platform), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_dyld_version_token_at_least",
                                token_at_least, sizeof(token_at_least), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_NSVersionOfLinkTimeLibrary",
                                link_time_lib_version,
                                sizeof(link_time_lib_version), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "_NSVersionOfRunTimeLibrary",
                                runtime_lib_version,
                                sizeof(runtime_lib_version), 0);
    if (status != MRC_OK) return status;
    status = patch_dyld_wrapper(cache, env, "__dyld_is_memory_immutable",
                                is_memory_immutable,
                                sizeof(is_memory_immutable), 0);
    if (status != MRC_OK) return status;
    return patch_dyld_wrapper(cache, env,
                              "__dyld_call_with_writable_tpro_memory",
                              writable_tpro, sizeof(writable_tpro), 0);
}

mrc_status_t mom_dyld_env_create(mom_process_t *process,
                                 mom_shared_cache_t *cache,
                                 mom_dyld_env_t **out) {
    if (!process || !cache || !out) return MRC_ERR_INVALID;
    *out = NULL;
    size_t count = mom_shared_cache_image_count(cache);
    if (!count) return MRC_ERR_INVALID;

    size_t paths_size = sizeof("/usr/lib/dyld") + sizeof("MOM 0.1");
    for (size_t i = 0; i < count; i++) {
        const char *path = mom_shared_cache_image_path(cache, i);
        if (!path) return MRC_ERR_INVALID;
        paths_size += strlen(path) + 1;
    }
    size_t api_offset = sizeof(mom_all_image_infos_t) +
                        count * sizeof(mom_dyld_image_info_t) + paths_size;
    api_offset = (api_offset + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1);
    size_t needed =
        api_offset +
        (MOM_DYLD_APIS_VTABLE_COUNT + MOM_DYLD_APIS_OBJECT_WORDS + 1) *
            sizeof(uint64_t);
    size_t page = mrc_host_page_size();
    if (!page || page > SIZE_MAX / 2) return MRC_ERR_RANGE;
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
    env->api_code_size = page * 2;
    env->infos = mapping;
    env->process = process;
    env->cache = cache;
    env->api_object = (uint64_t *)((uint8_t *)mapping + api_offset);
    env->api_vtable = env->api_object + MOM_DYLD_APIS_OBJECT_WORDS;
    env->api_key_storage = env->api_vtable + MOM_DYLD_APIS_VTABLE_COUNT;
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

    env->api_code_mapping = mmap(NULL, env->api_code_size,
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (env->api_code_mapping == MAP_FAILED) {
        env->api_code_mapping = NULL;
        mom_dyld_env_destroy(env);
        return MRC_ERR_NOMEM;
    }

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
    status = mom_process_add_exec_range(
        process, (uint64_t)(uintptr_t)env->api_code_mapping,
        env->api_code_size);
    if (status != MRC_OK) {
        mom_dyld_env_destroy(env);
        return status;
    }
    if (mom_shared_cache_is_mapped(cache)) {
        status = initialize_dyld_api_dispatch(cache, env);
        if (status != MRC_OK) {
            mom_dyld_env_destroy(env);
            return status;
        }
    }
    status = patch_bootstrap_wrappers(cache, env);
    if (status != MRC_OK) {
        mom_dyld_env_destroy(env);
        return status;
    }
    *out = env;
    return MRC_OK;
}

void mom_dyld_env_destroy(mom_dyld_env_t *env) {
    if (!env) return;
    if (env->cache && mom_shared_cache_is_mapped(env->cache)) {
        while (env->patch_count) {
            size_t index = --env->patch_count;
            const uint64_t address = env->patches[index].address;
            const size_t size = env->patches[index].size;
            uint8_t current[MOM_DYLD_PATCH_SIZE] = {0};
            memcpy(current, (const void *)(uintptr_t)address, size);
            if (!memcmp(current, env->patches[index].replacement, size))
                (void)mom_shared_cache_write(env->cache, address,
                                             env->patches[index].original,
                                             size);
        }
    }
    if (env->process && env->mapping)
        mom_process_remove_aux_range(
            env->process, (uint64_t)(uintptr_t)env->mapping, env->size);
    if (env->process && env->api_code_mapping)
        mom_process_remove_aux_range(
            env->process, (uint64_t)(uintptr_t)env->api_code_mapping,
            env->api_code_size);
    if (env->api_code_mapping)
        munmap(env->api_code_mapping, env->api_code_size);
    if (env->mapping) munmap(env->mapping, env->size);
    free(env);
}

uint64_t mom_dyld_env_all_image_infos(const mom_dyld_env_t *env) {
    return env ? (uint64_t)(uintptr_t)env->infos : 0;
}

size_t mom_dyld_env_image_count(const mom_dyld_env_t *env) {
    return env && env->infos ? env->infos->info_array_count : 0;
}
