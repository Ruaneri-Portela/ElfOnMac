#include "mom/dyld.h"

#include "i386_frameworks.h"
#include "mrc/log.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOM_INDIRECT_SYMBOL_LOCAL 0x80000000u
#define MOM_INDIRECT_SYMBOL_ABS 0x40000000u

#define MOM_CHAINED_PTR_64 2
#define MOM_CHAINED_PTR_64_OFFSET 6
#define MOM_CHAINED_IMPORT 1
#define MOM_CHAINED_IMPORT_ADDEND 2
#define MOM_CHAINED_IMPORT_ADDEND64 3

static uint16_t read16(const uint8_t *p) {
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint32_t read32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint64_t read64(const uint8_t *p) {
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

typedef struct mom_export {
    char *name;
    uint64_t address;
} mom_export_t;

#define MOM_DYLD_MAX_SHIMS 128

typedef struct mom_chained_import {
    char *name;
    int64_t addend;
} mom_chained_import_t;

struct mom_dyld {
    mom_macho_t *shim_images[MOM_DYLD_MAX_SHIMS];
    mom_process_t *shim_processes[MOM_DYLD_MAX_SHIMS];
    char *shim_paths[MOM_DYLD_MAX_SHIMS];
    uint8_t shim_state[MOM_DYLD_MAX_SHIMS];
    int shared_i386_images[MOM_DYLD_MAX_SHIMS];
    int registered_exec_ranges[MOM_DYLD_MAX_SHIMS];
    size_t shim_count;
    mom_process_t *main_process;
    mom_shared_cache_t *cache; /* borrowed, never destroyed here */
    mom_export_t *exports;
    size_t export_count;
    size_t bound;
    uint64_t *pending_initializers;
    size_t pending_initializer_count;
    size_t pending_initializer_capacity;
    size_t pending_initializer_next;
};

static mrc_status_t find_i386_slide(const mom_process_t *main_process,
                                    const mom_macho_t *image,
                                    uint64_t *slide_out);

static uint64_t to_host_prot(uint32_t guest) {
    uint64_t prot = 0;
    if (guest & MRC_PROT_READ) prot |= 1;
    if (guest & MRC_PROT_WRITE) prot |= 2;
    if (guest & MRC_PROT_EXEC) prot |= 4;
    return prot;
}

static mrc_status_t image_bounds(const mom_macho_t *image, uint64_t *min,
                                 uint64_t *max) {
    uint64_t low = UINT64_MAX;
    uint64_t high = 0;
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        if (segment->vmaddr < low) low = segment->vmaddr;
        uint64_t end = segment->vmaddr + segment->vmsize;
        if (end < segment->vmaddr) return MRC_ERR_INVALID;
        if (end > high) high = end;
    }
    if (low == UINT64_MAX || high <= low) return MRC_ERR_INVALID;
    *min = low;
    *max = high;
    return MRC_OK;
}

static mrc_status_t patch_pointer(mom_process_t *process, uint64_t address,
                                  uint64_t value, size_t size) {
    mrc_status_t status = mom_process_set_writable(process, address, size, 1);
    if (status != MRC_OK) return status;
    uint64_t host_address = mom_process_guest_to_host(process, address);
    if (host_address < address) {
        (void)mom_process_set_writable(process, address, size, 0);
        return MRC_ERR_RANGE;
    }
    memcpy((void *)(uintptr_t)host_address, &value, size);
    mrc_status_t restore = mom_process_set_writable(process, address, size, 0);
    return restore != MRC_OK ? restore : MRC_OK;
}

/* Rebase heuristic: pointers that still point inside the image's original
 * range get the slide. Chained-fixup metadata itself is not walked yet. */
static size_t rebase_image(mom_process_t *process, const mom_macho_t *image) {
    uint64_t min = 0, max = 0;
    if (image_bounds(image, &min, &max) != MRC_OK) return 0;
    uint64_t slide = mom_process_slide(process);
    size_t pointer_size = mom_macho_is_64bit(image) ? 8 : 4;
    size_t count = 0;
    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        if (!section->size || section->size < pointer_size) continue;
        uint32_t type = section->flags & SECTION_TYPE;
        if (type != S_REGULAR && type != S_THREAD_LOCAL_REGULAR) continue;
        if (section->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))
            continue;
        const mom_segment_t *segment =
            mom_macho_segment_named(image, section->segment);
        if (!segment || !(segment->initprot & 2)) continue;
        uint64_t base = section->address + slide;
        if (base < section->address) continue;
        for (uint64_t offset = 0; offset + pointer_size <= section->size;
             offset += pointer_size) {
            uint64_t value = 0;
            uint64_t guest_address = base + offset;
            if (guest_address < base) break;
            uint64_t host_address =
                mom_process_guest_to_host(process, guest_address);
            if (host_address < guest_address) break;
            memcpy(&value, (const void *)(uintptr_t)host_address, pointer_size);
            /* Chained-fixup bind entries have bit 63 set; they are resolved
             * through the indirect symbol table, not rebased. Rebase targets
             * live in the low 36 bits. */
            if (pointer_size == 8 && (value >> 63)) continue;
            uint64_t candidate =
                pointer_size == 8 ? value & UINT64_C(0xfffffffff)
                                  : (uint32_t)value;
            if (candidate < min || candidate >= max) continue;
            uint64_t rebased = candidate + slide;
            if (rebased < candidate ||
                (pointer_size == 4 && rebased > UINT32_MAX) ||
                patch_pointer(process, guest_address, rebased, pointer_size) !=
                    MRC_OK)
                break;
            count++;
        }
    }
    return count;
}

static uint64_t lookup_export_exact(const mom_dyld_t *dyld, const char *name) {
    for (size_t i = 0; i < dyld->export_count; i++)
        if (!strcmp(dyld->exports[i].name, name))
            return dyld->exports[i].address;
    if (dyld->cache) {
        uint64_t address = 0;
        if (mom_shared_cache_resolve(dyld->cache, name, &address, NULL) ==
            MRC_OK)
            return address;
    }
    return 0;
}

static uint64_t lookup_export(const mom_dyld_t *dyld, const char *name) {
    uint64_t address = lookup_export_exact(dyld, name);
    if (address) return address;

    static const char legacy_suffix[] = "$UNIX2003";
    size_t name_length = strlen(name);
    size_t suffix_length = sizeof(legacy_suffix) - 1;
    if (name_length <= suffix_length ||
        strcmp(name + name_length - suffix_length, legacy_suffix) != 0)
        return 0;

    char canonical[PATH_MAX];
    size_t canonical_length = name_length - suffix_length;
    if (canonical_length >= sizeof(canonical)) return 0;
    memcpy(canonical, name, canonical_length);
    canonical[canonical_length] = '\0';
    return lookup_export_exact(dyld, canonical);
}

static int add_export(mom_dyld_t *dyld, const char *name, uint64_t address) {
    if (lookup_export(dyld, name)) return 1;
    mom_export_t *grown = realloc(
        dyld->exports, (dyld->export_count + 1) * sizeof(*dyld->exports));
    if (!grown) return 0;
    dyld->exports = grown;
    dyld->exports[dyld->export_count].name = strdup(name);
    if (!dyld->exports[dyld->export_count].name) return 0;
    dyld->exports[dyld->export_count].address = address;
    dyld->export_count++;
    return 1;
}

static mrc_status_t collect_exports(mom_dyld_t *dyld, mom_macho_t *image,
                                    mom_process_t *process) {
    uint64_t slide = mom_process_slide(process);
    for (size_t i = 0; i < mom_macho_symbol_count(image); i++) {
        mom_symbol_t symbol;
        if (mom_macho_symbol_at(image, i, &symbol) != MRC_OK)
            continue;
        if (symbol.type & N_STAB) continue;
        if ((symbol.type & N_TYPE) != N_SECT) continue;
        if (!(symbol.type & N_EXT) || !symbol.name[0] || !symbol.value) continue;
        if (!add_export(dyld, symbol.name, symbol.value + slide))
            return MRC_ERR_NOMEM;
        MRC_LOGD("dyld", "export %s = %#llx (value %#llx slide %#llx)",
                 symbol.name, (unsigned long long)(symbol.value + slide),
                 (unsigned long long)symbol.value,
                 (unsigned long long)slide);
    }
    return MRC_OK;
}

static mrc_status_t bind_image(mom_dyld_t *dyld, mom_process_t *process,
                               const mom_macho_t *image, int lazy_only) {
    uint64_t slide = mom_process_slide(process);
    size_t pointer_size = mom_macho_is_64bit(image) ? 8 : 4;
    mrc_status_t unresolved_status = MRC_OK;
    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        uint32_t type = section->flags & SECTION_TYPE;
        if (type != S_NON_LAZY_SYMBOL_POINTERS && type != S_LAZY_SYMBOL_POINTERS)
            continue;
        if (lazy_only && type != S_LAZY_SYMBOL_POINTERS) continue;
        size_t count = (size_t)(section->size / pointer_size);
        for (size_t entry = 0; entry < count; entry++) {
            uint32_t index = 0;
            if (mom_macho_indirect_symbol_at(image,
                                             section->reserved1 + entry,
                                             &index) != MRC_OK)
                continue;
            if (index == MOM_INDIRECT_SYMBOL_LOCAL ||
                index == MOM_INDIRECT_SYMBOL_ABS)
                continue;
            mom_symbol_t symbol;
            if (mom_macho_symbol_at(image, index, &symbol) != MRC_OK) continue;
            uint64_t target = lookup_export(dyld, symbol.name);
            if (!target && pointer_size == 4)
                target = mom_i386_framework_symbol(dyld->main_process,
                                                    symbol.name);
            if (!target) {
                /* The lazy-binding entry is only reached if a lazy pointer
                 * was missed; MOM binds every pointer eagerly. */
                if (!strcmp(symbol.name, "dyld_stub_binder")) continue;
                MRC_LOGE("dyld", "unresolved import %s in %s", symbol.name,
                         mom_macho_path(image));
                unresolved_status = MRC_ERR_NOT_FOUND;
                continue;
            }
            uint64_t slot = section->address + slide + entry * pointer_size;
            MRC_LOGD("dyld", "bind %s -> %#llx at %#llx", symbol.name,
                     (unsigned long long)target, (unsigned long long)slot);
            mrc_status_t status =
                patch_pointer(process, slot, target, pointer_size);
            if (status != MRC_OK) return status;
            dyld->bound++;
        }
    }
    return unresolved_status;
}

static mrc_status_t apply_chained_fixups(mom_dyld_t *dyld,
                                        mom_process_t *process,
                                        const mom_macho_t *image,
                                        size_t *out_rebased,
                                        size_t *out_bound) {
    uint64_t offset = 0;
    uint32_t size = 0;
    if (mom_macho_chained_fixups(image, &offset, &size) != MRC_OK) return MRC_OK;
    if (size < 28) return MRC_ERR_INVALID;

    uint8_t *blob = malloc(size);
    if (!blob) return MRC_ERR_NOMEM;
    mrc_status_t status = mom_macho_read(image, offset, blob, size);
    if (status != MRC_OK) {
        free(blob);
        return status;
    }

    uint32_t starts_offset = read32(blob + 4);
    uint32_t imports_offset = read32(blob + 8);
    uint32_t symbols_offset = read32(blob + 12);
    uint32_t imports_count = read32(blob + 16);
    uint32_t imports_format = read32(blob + 20);
    uint32_t symbols_format = read32(blob + 24);
    if (symbols_format != 0 || starts_offset >= size || imports_offset >= size ||
        symbols_offset >= size) {
        free(blob);
        return MRC_ERR_UNSUPPORTED;
    }

    size_t stride = imports_format == MOM_CHAINED_IMPORT        ? 4
                    : imports_format == MOM_CHAINED_IMPORT_ADDEND ? 8
                    : imports_format == MOM_CHAINED_IMPORT_ADDEND64 ? 16
                                                                   : 0;
    if (!stride ||
        (uint64_t)imports_offset + (uint64_t)imports_count * stride > size) {
        free(blob);
        return MRC_ERR_UNSUPPORTED;
    }

    mom_chained_import_t *imports =
        calloc(imports_count ? imports_count : 1, sizeof(*imports));
    if (!imports) {
        free(blob);
        return MRC_ERR_NOMEM;
    }
    status = MRC_OK;
    for (uint32_t i = 0; i < imports_count; i++) {
        const uint8_t *entry = blob + imports_offset + (size_t)i * stride;
        uint32_t name_offset = 0;
        int64_t addend = 0;
        if (imports_format == MOM_CHAINED_IMPORT) {
            uint32_t raw = read32(entry);
            name_offset = raw >> 9;
        } else if (imports_format == MOM_CHAINED_IMPORT_ADDEND) {
            uint32_t raw = read32(entry);
            name_offset = (raw >> 9) & 0x7fffff;
            addend = (int32_t)read32(entry + 4);
        } else {
            uint64_t raw = read64(entry);
            name_offset = (uint32_t)(raw >> 32);
            addend = (int64_t)read64(entry + 8);
        }
        uint64_t name_at = (uint64_t)symbols_offset + name_offset;
        if (name_at >= size || !memchr(blob + name_at, '\0', size - name_at)) {
            status = MRC_ERR_INVALID;
            break;
        }
        imports[i].name = strdup((const char *)(blob + name_at));
        imports[i].addend = addend;
        if (!imports[i].name) {
            status = MRC_ERR_NOMEM;
            break;
        }
    }

    uint32_t segment_count = 0;
    if (status == MRC_OK) {
        segment_count = read32(blob + starts_offset);
        if ((uint64_t)starts_offset + 4 + (uint64_t)segment_count * 4 > size)
            status = MRC_ERR_INVALID;
    }
    MRC_LOGD("dyld", "chained segs=%u imports=%u format=%u size=%u",
             segment_count, imports_count, imports_format, size);

    const uint64_t slide = mom_process_slide(process);
    const uint64_t preferred_base = mom_macho_preferred_base(image);
    for (uint32_t segment = 0;
         status == MRC_OK && segment < segment_count; segment++) {
        uint32_t info_offset =
            read32(blob + starts_offset + 4 + (size_t)segment * 4);
        if (!info_offset) continue;
        uint64_t info_at = (uint64_t)starts_offset + info_offset;
        if (info_at + 22 > size) {
            status = MRC_ERR_INVALID;
            break;
        }
        const uint8_t *info = blob + info_at;
        uint16_t page_size = read16(info + 4);
        uint16_t pointer_format = read16(info + 6);
        uint64_t segment_offset = read64(info + 8);
        uint16_t page_count = read16(info + 20);
        if (info_at + 22 + (uint64_t)page_count * 2 > size) {
            status = MRC_ERR_INVALID;
            break;
        }
        MRC_LOGD("dyld", "segment %u format=%u pages=%u offset=%#llx", segment,
                 pointer_format, page_count,
                 (unsigned long long)segment_offset);
        if (pointer_format != MOM_CHAINED_PTR_64 &&
            pointer_format != MOM_CHAINED_PTR_64_OFFSET)
            continue;
        for (uint16_t page = 0; page < page_count && status == MRC_OK; page++) {
            uint16_t page_start = read16(info + 22 + (size_t)page * 2);
            MRC_LOGD("dyld", "  page %u start=%#x", page, page_start);
            if (page_start == 0xffff) continue;
            uint64_t chain = page_start;
            for (;;) {
                uint64_t address = preferred_base + slide +
                                   segment_offset +
                                   (uint64_t)page * page_size + chain;
                uint64_t raw = 0;
                if (mom_process_read(process, address, &raw, 8) != MRC_OK) {
                    status = MRC_ERR_FAULT;
                    break;
                }
                int is_bind = (int)(raw >> 63);
                uint32_t next = (uint32_t)((raw >> 51) & 0xfff);
                if (is_bind) {
                    uint32_t ordinal = (uint32_t)(raw & 0xffffff);
                    int8_t pointer_addend = (int8_t)((raw >> 24) & 0xff);
                    if (ordinal >= imports_count) {
                        status = MRC_ERR_INVALID;
                        break;
                    }
                    uint64_t target = lookup_export(dyld, imports[ordinal].name);
                    if (!target && !strcmp(imports[ordinal].name,
                                           "dyld_stub_binder"))
                        target = lookup_export(dyld, "_dyld_stub_binder");
                    if (!target) {
                        MRC_LOGE("dyld", "unresolved chained import %s",
                                 imports[ordinal].name);
                        status = MRC_ERR_NOT_FOUND;
                        break;
                    }
                    target += (uint64_t)(imports[ordinal].addend +
                                         pointer_addend);
                    status = patch_pointer(process, address, target, 8);
                    if (status == MRC_OK) (*out_bound)++;
                } else {
                    uint64_t target = raw & UINT64_C(0xfffffffff);
                    uint64_t high8 = (raw >> 36) & 0xff;
                    if (pointer_format == MOM_CHAINED_PTR_64)
                        target |= high8 << 56;
                    else
                        target += preferred_base;
                    status = patch_pointer(process, address, target + slide, 8);
                    if (status == MRC_OK) (*out_rebased)++;
                }
                if (status != MRC_OK || !next) break;
                chain += (uint64_t)next * 4;
            }
        }
    }

    for (uint32_t i = 0; i < imports_count; i++) free(imports[i].name);
    free(imports);
    free(blob);
    return status;
}

static mrc_status_t prepare_tls(mom_dyld_t *dyld, mom_process_t *main_process,
                                mom_macho_t *image,
                                mom_process_t *image_process) {
    uint64_t module_size = 0;
    if (!mom_macho_is_64bit(image)) {
        for (size_t i = 0; i < mom_macho_section_count(image); i++) {
            const mom_section_t *section = mom_macho_section_at(image, i);
            uint32_t type = section->flags & SECTION_TYPE;
            if (type == S_THREAD_LOCAL_REGULAR ||
                type == S_THREAD_LOCAL_ZEROFILL ||
                type == S_THREAD_LOCAL_VARIABLES)
                return MRC_ERR_UNSUPPORTED;
        }
        return MRC_OK;
    }
    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        uint32_t type = section->flags & SECTION_TYPE;
        if (type != S_THREAD_LOCAL_REGULAR && type != S_THREAD_LOCAL_ZEROFILL)
            continue;
        module_size = (module_size + 15) & ~(uint64_t)15;
        module_size += section->size;
    }
    if (!module_size) return MRC_OK;
    module_size = (module_size + 15) & ~(uint64_t)15;

    uint64_t offset = 0;
    if (!mom_process_tls_alloc(main_process, module_size, 16, &offset))
        return MRC_ERR_NOMEM;
    uint64_t tls_base = mom_process_tls_base(main_process);
    uint64_t slide = mom_process_slide(image_process);
    uint64_t tls_get_addr = lookup_export(dyld, "___tls_get_addr");

    /* Copy this module's initialized TLS data and zero its bss. */
    uint64_t cursor = 0;
    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        uint32_t type = section->flags & SECTION_TYPE;
        if (type != S_THREAD_LOCAL_REGULAR && type != S_THREAD_LOCAL_ZEROFILL)
            continue;
        cursor = (cursor + 15) & ~(uint64_t)15;
        void *destination = (void *)(uintptr_t)(tls_base + offset + cursor);
        if (type == S_THREAD_LOCAL_REGULAR) {
            if (mom_process_read(image_process, section->address + slide,
                                 destination, (size_t)section->size) != MRC_OK)
                return MRC_ERR_FAULT;
        } else {
            memset(destination, 0, (size_t)section->size);
        }
        cursor += section->size;
    }

    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        if ((section->flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES)
            continue;
        size_t descriptors = (size_t)(section->size / 24);
        for (size_t d = 0; d < descriptors; d++) {
            uint64_t descriptor = section->address + slide + d * 24;
            uint64_t thunk = 0;
            if (mom_process_read(image_process, descriptor, &thunk, 8) ==
                MRC_OK)
                MRC_LOGD("dyld", "tls desc %#llx thunk=%#llx tga=%#llx",
                         (unsigned long long)descriptor,
                         (unsigned long long)thunk,
                         (unsigned long long)tls_get_addr);
            if (mom_process_read(image_process, descriptor, &thunk, 8) ==
                    MRC_OK &&
                !thunk && tls_get_addr) {
                mrc_status_t status = patch_pointer(image_process, descriptor,
                                                    tls_get_addr, 8);
                if (status != MRC_OK) return status;
                MRC_LOGD("dyld", "tls thunk %#llx = %#llx",
                         (unsigned long long)descriptor,
                         (unsigned long long)tls_get_addr);
            }
            uint64_t slot = descriptor + 16;
            uint64_t current = 0;
            if (mom_process_read(image_process, slot, &current, 8) != MRC_OK)
                continue;
            mrc_status_t status =
                patch_pointer(image_process, slot, current + offset, 8);
            if (status != MRC_OK) return status;
        }
    }
    MRC_LOGD("dyld", "tls module size=%llu offset=%llu",
             (unsigned long long)module_size, (unsigned long long)offset);
    return MRC_OK;
}

static int has_chained(const mom_macho_t *image) {
    uint64_t offset = 0;
    uint32_t size = 0;
    return mom_macho_chained_fixups(image, &offset, &size) == MRC_OK;
}

mrc_status_t mom_dyld_create_from_cache(mom_process_t *main_process,
                                        const mom_macho_t *main_image,
                                        mom_shared_cache_t *cache,
                                        mom_dyld_t **out) {
    if (!main_process || !main_image || !cache || !out)
        return MRC_ERR_INVALID;
    *out = NULL;
    mom_dyld_t *dyld = calloc(1, sizeof(*dyld));
    if (!dyld) return MRC_ERR_NOMEM;
    dyld->cache = cache;

    size_t rebased = 0;
    size_t chained_bound = 0;
    mrc_status_t status;
    if (has_chained(main_image))
        status = apply_chained_fixups(dyld, main_process, main_image, &rebased,
                                      &chained_bound);
    else {
        rebased += rebase_image(main_process, main_image);
        status = MRC_OK;
    }
    if (status == MRC_OK)
        status = bind_image(dyld, main_process, main_image,
                            has_chained(main_image));
    if (status != MRC_OK) {
        mom_dyld_destroy(dyld);
        return status;
    }
    dyld->bound += chained_bound;
    MRC_LOGD("dyld", "cache-backed link bound=%zu rebased=%zu", dyld->bound,
             rebased);
    *out = dyld;
    return MRC_OK;
}

static char *duplicate_range(const char *text, size_t length) {
    char *copy = malloc(length + 1);
    if (!copy) return NULL;
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static int is_system_dependency(const char *path) {
    return !strncmp(path, "/usr/lib/", 9) ||
           !strncmp(path, "/System/Library/", 16);
}

static int join_loader_directory(const char *loader_path, const char *name,
                                 char *out, size_t capacity) {
    const char *slash = strrchr(loader_path, '/');
    size_t directory_length = slash ? (size_t)(slash - loader_path) : 0;
    if (directory_length == 0)
        return snprintf(out, capacity, "%s", name) > 0;
    int length = snprintf(out, capacity, "%.*s/%s", (int)directory_length,
                          loader_path, name);
    return length > 0 && (size_t)length < capacity;
}

static int resolve_library_path(const char *loader_path, const char *requested,
                                char *out, size_t capacity) {
    char candidates[3][PATH_MAX];
    size_t candidate_count = 0;
    const char *suffix = requested;
    if (!strncmp(requested, "@loader_path/", 13)) {
        suffix = requested + 13;
        if (!loader_path ||
            !join_loader_directory(loader_path, suffix, candidates[0],
                                   sizeof(candidates[0])))
            return 0;
        candidate_count = 1;
    } else if (!strncmp(requested, "@executable_path/", 17)) {
        suffix = requested + 17;
        if (!loader_path ||
            !join_loader_directory(loader_path, suffix, candidates[0],
                                   sizeof(candidates[0])))
            return 0;
        candidate_count = 1;
    } else if (!strncmp(requested, "@rpath/", 7)) {
        suffix = requested + 7;
        if (loader_path &&
            join_loader_directory(loader_path, suffix, candidates[0],
                                  sizeof(candidates[0])))
            candidate_count = 1;
        if (candidate_count < 3)
            snprintf(candidates[candidate_count++], sizeof(candidates[0]),
                     "%s", suffix);
    } else if (requested[0] == '/') {
        snprintf(candidates[candidate_count++], sizeof(candidates[0]), "%s",
                 requested);
    } else {
        snprintf(candidates[candidate_count++], sizeof(candidates[0]), "%s",
                 requested);
        if (loader_path &&
            join_loader_directory(loader_path, requested,
                                  candidates[candidate_count],
                                  sizeof(candidates[0])))
            candidate_count++;
    }

    for (size_t i = 0; i < candidate_count; i++) {
        char resolved[PATH_MAX];
        if (!realpath(candidates[i], resolved)) continue;
        size_t length = strlen(resolved);
        if (length >= capacity) return 0;
        memcpy(out, resolved, length + 1);
        return 1;
    }
    return 0;
}

static int find_loaded_path(const mom_dyld_t *dyld, const char *path) {
    for (size_t i = 0; i < dyld->shim_count; i++)
        if (dyld->shim_paths[i] &&
            strcmp(dyld->shim_paths[i], path) == 0)
            return (int)i;
    return -1;
}

static mrc_status_t push_pending_initializer(mom_dyld_t *dyld,
                                             uint64_t entry) {
    if (dyld->pending_initializer_count ==
        dyld->pending_initializer_capacity) {
        size_t capacity = dyld->pending_initializer_capacity
                              ? dyld->pending_initializer_capacity * 2
                              : 16;
        uint64_t *grown =
            realloc(dyld->pending_initializers, capacity * sizeof(*grown));
        if (!grown) return MRC_ERR_NOMEM;
        dyld->pending_initializers = grown;
        dyld->pending_initializer_capacity = capacity;
    }
    dyld->pending_initializers[dyld->pending_initializer_count++] = entry;
    return MRC_OK;
}

static mrc_status_t collect_initializers(mom_dyld_t *dyld,
                                         const mom_macho_t *image,
                                         const mom_process_t *process) {
    uint64_t slide = mom_process_slide(process);
    size_t pointer_size = mom_macho_is_64bit(image) ? 8 : 4;
    for (size_t i = 0; i < mom_macho_section_count(image); i++) {
        const mom_section_t *section = mom_macho_section_at(image, i);
        if ((section->flags & SECTION_TYPE) != S_MOD_INIT_FUNC_POINTERS ||
            section->size < pointer_size)
            continue;
        for (uint64_t offset = 0; offset + pointer_size <= section->size;
             offset += pointer_size) {
            uint8_t raw[8] = {};
            if (mom_macho_read(image, (uint64_t)section->offset + offset, raw,
                               pointer_size) != MRC_OK)
                return MRC_ERR_INVALID;
            uint64_t value = 0;
            if (pointer_size == 8) {
                memcpy(&value, raw, 8);
            } else {
                uint32_t value32 = 0;
                memcpy(&value32, raw, 4);
                value = value32;
            }
            if (!value) continue;
            uint64_t entry = value + slide;
            if (entry < value ||
                (pointer_size == 4 && entry > UINT32_MAX))
                return MRC_ERR_RANGE;
            mrc_status_t status = push_pending_initializer(dyld, entry);
            if (status != MRC_OK) return status;
        }
    }
    return MRC_OK;
}

static mrc_status_t load_dynamic_image(mom_dyld_t *dyld, const char *path,
                                      size_t depth, uint64_t *handle) {
    if (depth >= MOM_DYLD_MAX_SHIMS) return MRC_ERR_RANGE;
    int existing = find_loaded_path(dyld, path);
    if (existing >= 0) {
        if (dyld->shim_state[existing] == 3) return MRC_ERR_NOT_FOUND;
        *handle = mom_process_base(dyld->shim_processes[existing]);
        return MRC_OK;
    }
    if (dyld->shim_count >= MOM_DYLD_MAX_SHIMS) return MRC_ERR_NOMEM;

    size_t index = dyld->shim_count;
    mom_macho_options_t open_options = {
        .required_cpu_type = mom_process_cpu_type(dyld->main_process),
    };
    mrc_status_t status =
        mom_macho_open_with(path, &open_options, &dyld->shim_images[index]);
    if (status != MRC_OK) return status;
    dyld->shim_paths[index] = strdup(path);
    if (!dyld->shim_paths[index]) {
        mom_macho_close(dyld->shim_images[index]);
        dyld->shim_images[index] = NULL;
        return MRC_ERR_NOMEM;
    }
    dyld->shim_count++;
    dyld->shim_state[index] = 1;
    if (mom_macho_cpu_type(dyld->shim_images[index]) !=
        mom_process_cpu_type(dyld->main_process))
        return MRC_ERR_UNSUPPORTED;

    mom_process_options_t options = {.apply_protections = 1};
    if (mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        status = find_i386_slide(dyld->main_process,
                                 dyld->shim_images[index], &options.slide);
        options.shared_window_base =
            mom_process_window_base(dyld->main_process);
    }
    if (status == MRC_OK)
        status = mom_process_create(dyld->shim_images[index], &options,
                                    &dyld->shim_processes[index]);
    if (status != MRC_OK) {
        dyld->shim_state[index] = 3;
        return status;
    }
    if (mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        status = mom_process_register_aux_image(
            dyld->main_process, dyld->shim_processes[index]);
        dyld->shared_i386_images[index] = status == MRC_OK;
    } else {
        status = mom_process_add_exec_range(
            dyld->main_process,
            mom_process_base(dyld->shim_processes[index]),
            mom_process_image_size(dyld->shim_processes[index]));
        dyld->registered_exec_ranges[index] = status == MRC_OK;
    }
    if (status == MRC_OK)
        status = collect_exports(dyld, dyld->shim_images[index],
                                 dyld->shim_processes[index]);
    if (status != MRC_OK) {
        dyld->shim_state[index] = 3;
        return status;
    }

    for (size_t i = 0; i < mom_macho_dylib_count(dyld->shim_images[index]);
         i++) {
        const char *dependency =
            mom_macho_dylib_at(dyld->shim_images[index], i);
        if (!dependency || is_system_dependency(dependency)) continue;
        char dependency_path[PATH_MAX];
        if (!resolve_library_path(path, dependency, dependency_path,
                                  sizeof(dependency_path))) {
            MRC_LOGE("dyld", "cannot resolve dependency %s for %s",
                     dependency, path);
            status = MRC_ERR_NOT_FOUND;
            break;
        }
        uint64_t dependency_handle = 0;
        status = load_dynamic_image(dyld, dependency_path, depth + 1,
                                    &dependency_handle);
        if (status != MRC_OK) break;
    }

    size_t rebased = 0;
    size_t chained_bound = 0;
    if (status == MRC_OK)
        status = prepare_tls(dyld, dyld->main_process,
                             dyld->shim_images[index],
                             dyld->shim_processes[index]);
    if (status == MRC_OK && has_chained(dyld->shim_images[index]))
        status = apply_chained_fixups(
            dyld, dyld->shim_processes[index], dyld->shim_images[index],
            &rebased, &chained_bound);
    else if (status == MRC_OK)
        rebased += rebase_image(dyld->shim_processes[index],
                                dyld->shim_images[index]);
    if (status == MRC_OK)
        status = bind_image(dyld, dyld->shim_processes[index],
                            dyld->shim_images[index],
                            has_chained(dyld->shim_images[index]));
    if (status == MRC_OK)
        status = collect_initializers(dyld, dyld->shim_images[index],
                                      dyld->shim_processes[index]);
    if (status == MRC_OK) {
        dyld->bound += chained_bound;
        dyld->shim_state[index] = 2;
        *handle = mom_process_base(dyld->shim_processes[index]);
        MRC_LOGD("dyld", "loaded %s at %#llx rebased=%zu bound=%zu", path,
                 (unsigned long long)*handle, rebased, chained_bound);
    } else {
        dyld->shim_state[index] = 3;
    }
    return status;
}

mrc_status_t mom_dyld_dlopen(mom_dyld_t *dyld, const char *path,
                             uint64_t flags, uint64_t *handle) {
    (void)flags;
    if (!dyld || !path || !*path || !handle) return MRC_ERR_INVALID;
    *handle = 0;
    char resolved[PATH_MAX];
    if (!resolve_library_path(NULL, path, resolved, sizeof(resolved))) {
        MRC_LOGE("dyld", "cannot resolve dlopen path %s", path);
        return MRC_ERR_NOT_FOUND;
    }
    return load_dynamic_image(dyld, resolved, 0, handle);
}

static uint64_t find_image_symbol(const mom_dyld_t *dyld, size_t image_index,
                                  const char *name) {
    const mom_macho_t *image = dyld->shim_images[image_index];
    uint64_t slide = mom_process_slide(dyld->shim_processes[image_index]);
    for (size_t i = 0; i < mom_macho_symbol_count(image); i++) {
        mom_symbol_t symbol;
        if (mom_macho_symbol_at(image, i, &symbol) != MRC_OK ||
            (symbol.type & N_STAB) || (symbol.type & N_TYPE) != N_SECT ||
            !(symbol.type & N_EXT) || !symbol.name[0])
            continue;
        if (!strcmp(symbol.name, name)) return symbol.value + slide;
    }
    return 0;
}

mrc_status_t mom_dyld_dlsym(mom_dyld_t *dyld, uint64_t handle,
                            const char *name, uint64_t *address) {
    if (!dyld || !name || !*name || !address) return MRC_ERR_INVALID;
    *address = 0;
    char decorated[PATH_MAX];
    const char *symbol_name = name;
    if (!lookup_export(dyld, symbol_name)) {
        int length = snprintf(decorated, sizeof(decorated), "_%s", name);
        if (length <= 0 || (size_t)length >= sizeof(decorated))
            return MRC_ERR_RANGE;
        symbol_name = decorated;
    }
    int global = handle == 0 || (uint32_t)handle == UINT32_C(0xfffffffe) ||
                 handle == UINT64_MAX - 1;
    if (!global) {
        for (size_t i = 0; i < dyld->shim_count; i++) {
            if (mom_process_base(dyld->shim_processes[i]) != handle) continue;
            *address = find_image_symbol(dyld, i, symbol_name);
            if (!*address) *address = lookup_export(dyld, symbol_name);
            return *address ? MRC_OK : MRC_ERR_NOT_FOUND;
        }
        return MRC_ERR_INVALID;
    }
    *address = lookup_export(dyld, symbol_name);
    return *address ? MRC_OK : MRC_ERR_NOT_FOUND;
}

static mrc_status_t find_i386_slide(const mom_process_t *main_process,
                                    const mom_macho_t *image,
                                    uint64_t *slide_out) {
    if (!main_process || !image || !slide_out ||
        mom_process_cpu_type(main_process) != MOM_CPU_TYPE_I386 ||
        mom_process_window_base(main_process) == 0)
        return MRC_ERR_UNSUPPORTED;

    /* Place each image in the shared 4 GiB guest window on a 16 MiB boundary.
     * Fixed 0x10000000 slots ran out after a handful of dylibs because the
     * guest stack and return stub occupy the 0x70000000/0x71000000 area. */
    const uint64_t step = UINT64_C(0x1000000);
    for (uint64_t candidate = 0; candidate < UINT64_C(0x100000000);
         candidate += step) {
        int available = 1;
        for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
            const mom_segment_t *segment = mom_macho_segment_at(image, i);
            if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO"))
                continue;
            if (segment->vmaddr > UINT64_MAX - candidate) {
                available = 0;
                break;
            }
            uint64_t base = segment->vmaddr + candidate;
            int range_ok =
                base <= UINT64_C(0x100000000) &&
                segment->vmsize <= UINT64_C(0x100000000) - base &&
                mom_process_range_available(main_process, base,
                                            segment->vmsize);
            if (!range_ok) {
                MRC_LOGD("dyld",
                         "i386 slide %#llx conflicts %s base=%#llx size=%#llx",
                         (unsigned long long)candidate, segment->name,
                         (unsigned long long)base,
                         (unsigned long long)segment->vmsize);
                available = 0;
                break;
            }
        }
        if (available) {
            *slide_out = candidate;
            return MRC_OK;
        }
    }
    return MRC_ERR_NOMEM;
}

mrc_status_t mom_dyld_link(mom_process_t *main_process,
                           const mom_macho_t *main_image, const char *shim_path,
                           mom_dyld_t **out) {
    if (!main_process || !main_image || !out ||
        (!shim_path && !mom_process_window_base(main_process)))
        return MRC_ERR_INVALID;
    *out = NULL;
    mom_dyld_t *dyld = calloc(1, sizeof(*dyld));
    if (!dyld) return MRC_ERR_NOMEM;
    dyld->main_process = main_process;

    mrc_status_t status = MRC_OK;
    mom_process_options_t options = {.apply_protections = 1};
    const char *cursor = shim_path ? shim_path : "";
    while (*cursor && dyld->shim_count < MOM_DYLD_MAX_SHIMS) {
        const char *separator = strchr(cursor, ':');
        size_t length = separator ? (size_t)(separator - cursor) : strlen(cursor);
        if (length) {
            char *path = duplicate_range(cursor, length);
            if (!path) {
                status = MRC_ERR_NOMEM;
                goto fail;
            }
            size_t index = dyld->shim_count;
            mom_macho_options_t open_options = {
                .required_cpu_type = mom_process_cpu_type(main_process),
            };
            status = mom_macho_open_with(path, &open_options,
                                         &dyld->shim_images[index]);
            if (status == MRC_OK) dyld->shim_count++;
            if (status == MRC_OK) {
                dyld->shim_paths[index] = strdup(path);
                if (!dyld->shim_paths[index]) status = MRC_ERR_NOMEM;
                else dyld->shim_state[index] = 1;
            }
            if (status == MRC_OK &&
                mom_macho_cpu_type(dyld->shim_images[index]) !=
                    mom_process_cpu_type(main_process))
                status = MRC_ERR_UNSUPPORTED;
            if (status == MRC_OK &&
                mom_process_cpu_type(main_process) == MOM_CPU_TYPE_I386) {
                status = find_i386_slide(main_process,
                                         dyld->shim_images[index],
                                         &options.slide);
                options.shared_window_base =
                    mom_process_window_base(main_process);
            }
            if (status == MRC_OK)
                status = mom_process_create(dyld->shim_images[index], &options,
                                            &dyld->shim_processes[index]);
            if (status == MRC_OK &&
                mom_process_cpu_type(main_process) == MOM_CPU_TYPE_I386) {
                status = mom_process_register_aux_image(
                    main_process, dyld->shim_processes[index]);
                dyld->shared_i386_images[index] = status == MRC_OK;
            } else if (status == MRC_OK) {
                status = mom_process_add_exec_range(
                    main_process,
                    mom_process_base(dyld->shim_processes[index]),
                    mom_process_image_size(dyld->shim_processes[index]));
                dyld->registered_exec_ranges[index] = status == MRC_OK;
            }
            if (status == MRC_OK)
                status = collect_exports(dyld, dyld->shim_images[index],
                                         dyld->shim_processes[index]);
            if (status == MRC_OK)
                status = prepare_tls(dyld, main_process, dyld->shim_images[index],
                                     dyld->shim_processes[index]);
            if (status == MRC_OK)
                status = bind_image(dyld, dyld->shim_processes[index],
                                    dyld->shim_images[index],
                                    has_chained(dyld->shim_images[index]));
            if (status == MRC_OK) dyld->shim_state[index] = 2;
            free(path);
            if (status != MRC_OK) goto fail;
        }
        if (!separator) break;
        cursor = separator + 1;
    }
    if (shim_path && !dyld->shim_count) {
        status = MRC_ERR_INVALID;
        goto fail;
    }

    size_t rebased = 0;
    size_t chained_bound = 0;
    if (has_chained(main_image))
        status = apply_chained_fixups(dyld, main_process, main_image, &rebased,
                                      &chained_bound);
    else
        rebased += rebase_image(main_process, main_image);
    if (status != MRC_OK) goto fail;
    /* Chained fixups cover non-lazy binds; lazy pointers still come from the
     * indirect symbol table. */
    status = bind_image(dyld, main_process, main_image, has_chained(main_image));
    if (status != MRC_OK) goto fail;
    for (size_t i = 0; i < dyld->shim_count; i++) {
        if (has_chained(dyld->shim_images[i]))
            status = apply_chained_fixups(dyld, dyld->shim_processes[i],
                                          dyld->shim_images[i], &rebased,
                                          &chained_bound);
        else
            rebased += rebase_image(dyld->shim_processes[i],
                                    dyld->shim_images[i]);
        if (status != MRC_OK) goto fail;
    }
    dyld->bound += chained_bound;

    MRC_LOGD("dyld", "chained rebased=%zu bound=%zu", rebased, chained_bound);
    MRC_LOGD("dyld", "shims=%zu first-base=%#llx bound=%zu rebased=%zu",
             dyld->shim_count,
             (unsigned long long)mom_dyld_shim_base(dyld),
             dyld->bound, rebased);
    *out = dyld;
    return MRC_OK;

fail:
    mom_dyld_destroy(dyld);
    return status;
}

int mom_dyld_next_initializer(mom_dyld_t *dyld, uint64_t *entry) {
    if (!dyld || !entry ||
        dyld->pending_initializer_next >=
            dyld->pending_initializer_count)
        return 0;
    *entry =
        dyld->pending_initializers[dyld->pending_initializer_next++];
    return 1;
}

void mom_dyld_destroy(mom_dyld_t *dyld) {
    if (!dyld) return;
    for (size_t i = 0; i < dyld->export_count; i++) free(dyld->exports[i].name);
    free(dyld->exports);
    free(dyld->pending_initializers);
    for (size_t i = 0; i < dyld->shim_count; i++) {
        if (dyld->shared_i386_images[i])
            mom_process_unregister_aux_image(dyld->main_process,
                                             dyld->shim_processes[i]);
        else if (dyld->registered_exec_ranges[i] &&
                 dyld->shim_processes[i])
            mom_process_remove_aux_range(
                dyld->main_process,
                mom_process_base(dyld->shim_processes[i]),
                mom_process_image_size(dyld->shim_processes[i]));
        mom_process_destroy(dyld->shim_processes[i]);
        mom_macho_close(dyld->shim_images[i]);
        free(dyld->shim_paths[i]);
    }
    free(dyld);
}

size_t mom_dyld_bound_symbols(const mom_dyld_t *dyld) {
    return dyld ? dyld->bound : 0;
}

size_t mom_dyld_shim_count(const mom_dyld_t *dyld) {
    return dyld ? dyld->shim_count : 0;
}

uint64_t mom_dyld_shim_base(const mom_dyld_t *dyld) {
    return dyld && dyld->shim_count && dyld->shim_processes[0]
               ? mom_process_base(dyld->shim_processes[0])
               : 0;
}
