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

#define MOM_DYLD_MAX_SHIMS 512

typedef struct mom_chained_import {
    char *name;
    int64_t addend;
} mom_chained_import_t;

struct mom_dyld {
    char executable_path[PATH_MAX];
    mom_macho_t *shim_images[MOM_DYLD_MAX_SHIMS];
    mom_process_t *shim_processes[MOM_DYLD_MAX_SHIMS];
    char *shim_paths[MOM_DYLD_MAX_SHIMS];
    uint8_t shim_state[MOM_DYLD_MAX_SHIMS];
    size_t open_count[MOM_DYLD_MAX_SHIMS];
    uint8_t pinned[MOM_DYLD_MAX_SHIMS];
    int shared_i386_images[MOM_DYLD_MAX_SHIMS];
    int registered_exec_ranges[MOM_DYLD_MAX_SHIMS];
    size_t shim_count;
    mom_process_t *main_process;
    mom_shared_cache_t *cache; /* borrowed, never destroyed here */
    mom_export_t *exports;
    size_t export_count;
    size_t bound;
    size_t lazy_count;
    int host_steam;
    /* Lazy entries copy the symbol name/path: the main image is closed by
     * the caller right after linking, so image pointers would dangle. */
    struct {
        char *name;
        char *path;
    } lazy[MOM_I386_LAZY_COUNT];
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

static int read_uleb32(const uint8_t **cursor, const uint8_t *end, uint64_t *out) {
    *out = 0;
    for (unsigned shift = 0; shift <= 28 && *cursor < end; shift += 7) {
        uint8_t byte = *(*cursor)++;
        if (shift == 28 && byte > 15) return 0;
        *out |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) return 1;
    }
    return 0;
}

/* Compressed dyld rebases include local non-lazy pointers, and unlike
 * scanning __data they never relocate ordinary integers or null fields. */
static mrc_status_t rebase_dynamic(mom_process_t *process, const mom_macho_t *image,
                                   size_t *rebased) {
    size_t length = 0;
    const uint8_t *p = mom_macho_rebase_info(image, &length);
    if (!p && mom_macho_cpu_type(image) == MOM_CPU_TYPE_I386) {
        size_t count;
        const uint8_t *rel = mom_macho_local_relocations(image, &count);
        uint64_t slide = mom_process_slide(process);
        for (size_t i = 0; i < count; ++i, rel += 8) {
            uint32_t address, bits;
            memcpy(&address, rel, 4);
            memcpy(&bits, rel + 4, 4);
            /* Non-PC-relative i386 VANILLA pointer, regular or scattered. */
            if (address & 0x80000000u) {
                if ((address >> 24) != 0xa0) continue;
                address &= 0xffffff;
            } else if ((bits >> 24) != 4) continue;
            for (size_t j = 0; j < mom_macho_section_count(image); ++j) {
                const mom_section_t *s = mom_macho_section_at(image, j);
                if (address < s->address || address + 4ULL > s->address + s->size)
                    continue;
                uint32_t value;
                if (mom_macho_read(image, s->offset + (address - s->address), &value, 4) ||
                    value + slide > UINT32_MAX || address + slide > UINT32_MAX)
                    return MRC_ERR_RANGE;
                mrc_status_t rc = patch_pointer(process, address + slide, value + slide, 4);
                if (rc != MRC_OK) return rc;
                ++*rebased;
                break;
            }
        }
        if (count) return MRC_OK;
    }
    if (!p || mom_macho_cpu_type(image) != MOM_CPU_TYPE_I386) {
        *rebased += rebase_image(process, image);
        return MRC_OK;
    }
    if (!length) return MRC_OK;
    const uint8_t *end = p + length;
    const mom_segment_t *segment = NULL;
    uint64_t offset = 0, slide = mom_process_slide(process);
    while (p < end) {
        uint8_t byte = *p++, imm = byte & REBASE_IMMEDIATE_MASK;
        uint64_t count = 0, skip = 0;
        switch (byte & REBASE_OPCODE_MASK) {
        case REBASE_OPCODE_DONE:
            return MRC_OK;
        case REBASE_OPCODE_SET_TYPE_IMM:
            if (imm != REBASE_TYPE_POINTER && imm != REBASE_TYPE_TEXT_ABSOLUTE32)
                return MRC_ERR_INVALID;
            continue;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            segment = mom_macho_segment_at(image, imm);
            if (!segment || !read_uleb32(&p, end, &offset)) return MRC_ERR_INVALID;
            break;
        case REBASE_OPCODE_ADD_ADDR_ULEB:
            if (!read_uleb32(&p, end, &skip)) return MRC_ERR_INVALID;
            offset += skip;
            break;
        case REBASE_OPCODE_ADD_ADDR_IMM_SCALED:
            offset += 4 * imm;
            break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES:
            count = imm;
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES:
            if (!read_uleb32(&p, end, &count)) return MRC_ERR_INVALID;
            break;
        case REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB:
            count = 1;
            if (!read_uleb32(&p, end, &skip)) return MRC_ERR_INVALID;
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB:
            if (!read_uleb32(&p, end, &count) || !read_uleb32(&p, end, &skip))
                return MRC_ERR_INVALID;
            break;
        default:
            return MRC_ERR_INVALID;
        }
        if (!segment || offset > segment->vmsize) return MRC_ERR_RANGE;
        for (uint64_t i = 0; i < count; i++) {
            if (offset + 4 > segment->vmsize) return MRC_ERR_RANGE;
            uint64_t address = segment->vmaddr + slide + offset;
            uint32_t target;
            /* Read the unmodified file: process creation already slides
             * absolute ff 25 operands in the i386 symbol stubs. */
            if (address > UINT32_MAX || offset + 4 > segment->filesize ||
                mom_macho_read(image, segment->fileoff + offset, &target, 4) != MRC_OK ||
                target + slide > UINT32_MAX)
                return MRC_ERR_RANGE;
            mrc_status_t status = patch_pointer(process, address, target + slide, 4);
            if (status != MRC_OK) return status;
            (*rebased)++;
            offset += 4 + skip;
        }
    }
    /* A stream ending exactly on its last opcode has no DONE padding. */
    return MRC_OK;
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
    if (dyld->host_steam && mom_i386_steam_import(name))
        return mom_i386_framework_symbol(dyld->main_process, name);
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

/* ld64 encodes backward bind deltas as unsigned 64-bit wrapping additions. */
static int read_bind_delta(const uint8_t **cursor, const uint8_t *end, uint64_t *out) {
    *out = 0;
    for (unsigned shift = 0; shift <= 63 && *cursor < end; shift += 7) {
        uint8_t byte = *(*cursor)++;
        if (shift == 63 && byte > 1) return 0;
        *out |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) return 1;
    }
    return 0;
}

/* External references in i386 C++ vtables are not indirect symbol pointers.
 * Resolve the ordinary bind stream against the same flat export namespace. */
static mrc_status_t bind_i386_data(mom_dyld_t *dyld, mom_process_t *process,
                                   const mom_macho_t *image) {
    size_t size = 0;
    const uint8_t *p = mom_macho_bind_info(image, &size);
    if (!p || !size) return MRC_OK;
    const uint8_t *end = p + size;
    const mom_segment_t *segment = NULL;
    const char *name = NULL;
    uint64_t offset = 0, target = 0;
    int64_t addend = 0;
    while (p < end) {
        uint8_t byte = *p++, imm = byte & BIND_IMMEDIATE_MASK;
        uint64_t count = 1, skip = 0;
        switch (byte & BIND_OPCODE_MASK) {
        case BIND_OPCODE_DONE:
            return MRC_OK;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM:
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:
            continue;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB:
            if (!read_uleb32(&p, end, &skip)) return MRC_ERR_INVALID;
            continue;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM: {
            const uint8_t *nul = memchr(p, 0, end - p);
            if (!nul) return MRC_ERR_INVALID;
            name = (const char *)p;
            p = nul + 1;
            target = lookup_export(dyld, name);
            if (!target) target = mom_i386_framework_symbol(dyld->main_process, name);
            if (!target) MRC_LOGD("dyld", "unresolved data bind %s", name);
            continue;
        }
        case BIND_OPCODE_SET_TYPE_IMM:
            if (imm != BIND_TYPE_POINTER && imm != BIND_TYPE_TEXT_ABSOLUTE32)
                return MRC_ERR_UNSUPPORTED;
            continue;
        case BIND_OPCODE_SET_ADDEND_SLEB: {
            unsigned shift = 0;
            uint8_t part;
            addend = 0;
            do {
                if (p == end || shift > 28) return MRC_ERR_INVALID;
                part = *p++;
                addend |= (int64_t)(part & 127) << shift;
                shift += 7;
            } while (part & 128);
            if (part & 64) addend -= INT64_C(1) << shift;
            continue;
        }
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            segment = mom_macho_segment_at(image, imm);
            if (!segment || !read_uleb32(&p, end, &offset)) return MRC_ERR_INVALID;
            continue;
        case BIND_OPCODE_ADD_ADDR_ULEB:
            if (!read_bind_delta(&p, end, &skip)) return MRC_ERR_INVALID;
            offset += skip;
            continue;
        case BIND_OPCODE_DO_BIND:
            break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB:
            if (!read_bind_delta(&p, end, &skip)) return MRC_ERR_INVALID;
            break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
            skip = imm * 4;
            break;
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB:
            if (!read_uleb32(&p, end, &count) || !read_uleb32(&p, end, &skip))
                return MRC_ERR_INVALID;
            break;
        default:
            return MRC_ERR_INVALID;
        }
        if (!segment || !name || offset > segment->vmsize ||
            count > (segment->vmsize - offset) / 4) return MRC_ERR_RANGE;
        for (uint64_t i = 0; i < count; i++, offset += 4 + skip) {
            if (offset + 4 > segment->vmsize) return MRC_ERR_RANGE;
            if (!target) continue;
            uint64_t address = segment->vmaddr + mom_process_slide(process) + offset;
            if (target + addend > UINT32_MAX) return MRC_ERR_RANGE;
            mrc_status_t status = patch_pointer(process, address, target + addend, 4);
            if (status != MRC_OK) return status;
        }
    }
    return MRC_OK;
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

/* This i386 Source build appends NULL on a font cache miss. Only redirect
 * the matching factory in memory; other versions keep their own backend. */
static mrc_status_t source_font_factory(mom_process_t *process, uint64_t entry,
                                        const mom_process_t *main_process) {
    static const uint8_t miss[] = {0x8b, 0x4a, 0x18, 0x39, 0xcb, 0x89, 0xd8};
    static const uint8_t append_null[] = {0xc7, 0x04, 0x99, 0, 0, 0, 0,
                                          0x31, 0xc0, 0x83, 0xc4, 0x1c, 0x5e, 0x5f, 0x5b, 0x5d, 0xc3};
    uint8_t code[0xd6];
    if (mom_process_read(process, entry, code, sizeof(code)) != MRC_OK) return MRC_OK;
    /* TF2's COSXFont has a shorter vtable and a direct kerning call. */
    static const uint8_t osx[] = {0x55,0x89,0xe5,0x53,0x57,0x56,0x83,0xec,0x2c,
                                  0x8b,0x75,8,0x83,0x7e,0x20,0,0x8d,0x5e,0x14};
    if (!memcmp(code, osx, sizeof(osx))) {
        static const uint8_t direct[] = {0x89,0x34,0x24,0xe8,0x96,0x11,0,0};
        uint64_t site = entry + (0x9cdc2 - 0x9c5d0);
        uint8_t bytes[sizeof(direct)];
        if (mom_process_read(process, site, bytes, sizeof(bytes)) ||
            memcmp(bytes, direct, sizeof(bytes))) return MRC_OK;
        uint64_t create = mom_i386_framework_symbol(main_process, "_mom_osx_font");
        uint64_t kern = mom_i386_framework_symbol(main_process, "_mom_osx_font_kern");
        if (!create || !kern) return MRC_ERR_UNSUPPORTED;
        MRC_LOGD("dyld", "Source i386: use CoreText COSXFont factory");
        mrc_status_t rc = patch_pointer(process, site + 4, (uint32_t)(kern - site - 8), 4);
        if (rc) return rc;
        uint32_t rel = (uint32_t)(create - entry - 5);
        return patch_pointer(process, entry, ((uint64_t)rel << 8) | 0xe9, 5);
    }
    if (memcmp(code + 0x77, miss, sizeof(miss)) ||
        memcmp(code + 0xc5, append_null, sizeof(append_null))) return MRC_OK;
    uint64_t factory = mom_i386_framework_symbol(main_process, "_mom_source_font");
    if (!factory) return MRC_ERR_UNSUPPORTED;
    MRC_LOGD("dyld", "Source i386: use CoreText font factory");
    uint32_t rel = (uint32_t)(factory - entry - 5);
    return patch_pointer(process, entry, ((uint64_t)rel << 8) | 0xe9, 5);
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
        if (dyld->host_steam && mom_macho_cpu_type(image) == MOM_CPU_TYPE_I386 &&
            !strcmp(symbol.name, "__ZN12CFontManager21CreateOrFindWin32FontEPKciiiii")) {
            mrc_status_t rc = source_font_factory(process, symbol.value + slide, dyld->main_process);
            if (rc != MRC_OK) return rc;
        }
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

static mrc_status_t remember_lazy(mom_dyld_t *dyld, const mom_macho_t *image,
                                  const char *name) {
    if (dyld->lazy_count >= MOM_I386_LAZY_COUNT) return MRC_ERR_RANGE;
    size_t id = dyld->lazy_count;
    const char *path = mom_macho_path(image);
    dyld->lazy[id].name = strdup(name);
    dyld->lazy[id].path = strdup(path ? path : "<memory>");
    if (!dyld->lazy[id].name || !dyld->lazy[id].path) {
        free(dyld->lazy[id].name);
        free(dyld->lazy[id].path);
        return MRC_ERR_NOMEM;
    }
    dyld->lazy_count++;
    return MRC_OK;
}

uint64_t mom_dyld_lazy_bind(mom_dyld_t *dyld, uint64_t index) {
    if (!dyld || index >= dyld->lazy_count) {
        MRC_LOGE("dyld", "lazy bind index %llu out of range (count %zu)",
                 (unsigned long long)index, dyld ? dyld->lazy_count : 0);
        return 0;
    }
    const char *name = dyld->lazy[index].name;
    uint64_t target = lookup_export(dyld, name);
    if (!target) target = mom_i386_framework_symbol(dyld->main_process, name);
    if (!target && dyld->main_process && mom_process_window_base(dyld->main_process)) {
        /* Return noErr deterministically instead of jumping to 0. */
        MRC_LOGD("dyld", "lazy fallback %s in %s", name, dyld->lazy[index].path);
        uint64_t fallback = mom_i386_framework_symbol(dyld->main_process,
                                                      "_mom_stub_fallback");
        if (fallback) return fallback;
        return mom_process_return_stub(dyld->main_process) -
                   mom_process_window_base(dyld->main_process) +
               MOM_I386_STUB_RET_OFFSET;
    }
    if (!target)
        MRC_LOGE("dyld", "called unresolved import %s in %s", name, dyld->lazy[index].path);
    return target;
}

/* Old __IMPORT images ship the jump table as 0xf4 filler; dyld synthesizes
 * direct jmp rel32 stubs at load time. Mimic that for i386 images. */
static mrc_status_t synthesize_stubs(mom_dyld_t *dyld, mom_process_t *process,
                                     const mom_macho_t *image, uint64_t slide,
                                     size_t pointer_size) {
    if (pointer_size != 4) return MRC_OK;
    mrc_status_t unresolved = MRC_OK;
    for (size_t s = 0; s < mom_macho_section_count(image); s++) {
        const mom_section_t *section = mom_macho_section_at(image, s);
        if ((section->flags & SECTION_TYPE) != S_SYMBOL_STUBS ||
            section->reserved2 != 5 || !section->size)
            continue;
        uint8_t first = 0;
        if (mom_process_read(process, section->address + slide, &first, 1) != MRC_OK ||
            first != 0xf4)
            continue;
        size_t count = (size_t)(section->size / 5);
        for (size_t i = 0; i < count; i++) {
            uint32_t index = 0;
            if (mom_macho_indirect_symbol_at(image, section->reserved1 + i,
                                             &index) != MRC_OK ||
                index == MOM_INDIRECT_SYMBOL_LOCAL ||
                index == MOM_INDIRECT_SYMBOL_ABS)
                continue;
            mom_symbol_t symbol;
            if (mom_macho_symbol_at(image, index, &symbol) != MRC_OK ||
                !symbol.name)
                continue;
            uint64_t target = lookup_export(dyld, symbol.name);
            if (!target)
                target = mom_i386_framework_symbol(dyld->main_process, symbol.name);
            if (!target && (symbol.type & 0x0e) != 0 && symbol.value)
                target = symbol.value + slide;
            uint64_t stub = section->address + slide + i * 5;
            if (!target && dyld->main_process &&
                mom_process_window_base(dyld->main_process)) {
                /* Route through the lazy binder so the first call logs the
                 * symbol and lands on the return-immediately stub. */
                uint64_t stub_base = mom_process_return_stub(dyld->main_process) -
                                         mom_process_window_base(dyld->main_process);
                if (dyld->lazy_count < MOM_I386_LAZY_COUNT) {
                    size_t id = dyld->lazy_count;
                    mrc_status_t rc = remember_lazy(dyld, image, symbol.name);
                    if (rc != MRC_OK) return rc;
                    target = stub_base + MOM_I386_LAZY_OFFSET +
                             id * MOM_I386_LAZY_STRIDE;
                } else {
                    target = mom_i386_framework_symbol(dyld->main_process,
                                                       "_mom_stub_fallback");
                    if (!target) target = stub_base + MOM_I386_STUB_RET_OFFSET;
                }
            }
            if (!target || target > UINT32_MAX || stub > UINT32_MAX - 4) {
                MRC_LOGE("dyld", "unresolved stub import %s in %s", symbol.name,
                         mom_macho_path(image));
                unresolved = MRC_ERR_NOT_FOUND;
                continue;
            }
            uint8_t code[5];
            /* i386 adds rel32 to EIP modulo 2^32, even across the sign boundary. */
            uint32_t delta = (uint32_t)target - ((uint32_t)stub + 5u);
            code[0] = 0xe9;
            memcpy(code + 1, &delta, 4);
            uint64_t value = 0;
            memcpy(&value, code, sizeof(code));
            mrc_status_t rc = patch_pointer(process, stub, value, sizeof(code));
            if (rc != MRC_OK) return rc;
        }
    }
    return unresolved;
}

static mrc_status_t bind_image(mom_dyld_t *dyld, mom_process_t *process,
                               const mom_macho_t *image, int lazy_only) {
    uint64_t slide = mom_process_slide(process);
    size_t pointer_size = mom_macho_is_64bit(image) ? 8 : 4;
    mrc_status_t unresolved_status = MRC_OK;
    if (!lazy_only && pointer_size == 4) {
        /* Pre-dyld-info i386 executables relocate the class hierarchy via
         * external VANILLA records, not indirect symbol pointers. */
        size_t count;
        const uint8_t *rel = mom_macho_external_relocations(image, &count);
        for (size_t i = 0; i < count; ++i, rel += 8) {
            uint32_t address, bits;
            memcpy(&address, rel, 4);
            memcpy(&bits, rel + 4, 4);
            if ((bits >> 24) != 0x0c || (address & 0x80000000u)) continue;
            mom_symbol_t sym;
            if (mom_macho_symbol_at(image, bits & 0xffffff, &sym) != MRC_OK ||
                !sym.name || !*sym.name) continue;
            uint64_t target = lookup_export(dyld, sym.name);
            if (!target && (sym.type & N_TYPE) == N_SECT) target = sym.value + slide;
            if (!target) target = mom_i386_framework_symbol(dyld->main_process, sym.name);
            if (!target) continue;
            for (size_t j = 0; j < mom_macho_section_count(image); ++j) {
                const mom_section_t *s = mom_macho_section_at(image, j);
                if (address < s->address || address + 4ULL > s->address + s->size ||
                    strcmp(s->segment, "__DATA")) continue;
                uint32_t addend;
                if (mom_macho_read(image, s->offset + (address - s->address), &addend, 4) ||
                    target + addend > UINT32_MAX) return MRC_ERR_INVALID;
                mrc_status_t rc = patch_pointer(process, address + slide, target + addend, 4);
                if (rc != MRC_OK) return rc;
                break;
            }
        }
    }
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
            if (index == MOM_INDIRECT_SYMBOL_LOCAL && pointer_size == 4 &&
                type == S_NON_LAZY_SYMBOL_POINTERS && slide) {
                /* Classic LC_DYSYMTAB images may lack LC_DYLD_INFO.
                 * Always start from the file to avoid double relocation. */
                uint32_t raw;
                uint64_t offset = (uint64_t)section->offset + entry * 4;
                if (mom_macho_read(image, offset, &raw, 4) != MRC_OK ||
                    raw + slide > UINT32_MAX) return MRC_ERR_INVALID;
                uint64_t address = section->address + slide + entry * 4;
                mrc_status_t rc = patch_pointer(process, address, raw + slide, 4);
                if (rc != MRC_OK) return rc;
                continue;
            }
            if (index == MOM_INDIRECT_SYMBOL_LOCAL ||
                index == MOM_INDIRECT_SYMBOL_ABS)
                continue;
            mom_symbol_t symbol;
            if (mom_macho_symbol_at(image, index, &symbol) != MRC_OK) continue;
            uint64_t target = lookup_export(dyld, symbol.name);
            /* Coalesced RTTI can be defined in the executable itself. */
            if (!target && pointer_size == 4 && (symbol.type & N_TYPE) == N_SECT &&
                symbol.value && symbol.value + slide <= UINT32_MAX)
                target = symbol.value + slide;
            if (!target && pointer_size == 4)
                target = mom_i386_framework_symbol(dyld->main_process,
                                                    symbol.name);
            /* Only dylibs stay mapped in dyld after the main image closes. */
            int deferred = 0;
            /* The unwind personality is a function in a non-lazy slot. */
            if (!target && pointer_size == 4 &&
                (type == S_LAZY_SYMBOL_POINTERS ||
                 !strcmp(symbol.name, "___gxx_personality_v0")) &&
                process != dyld->main_process && dyld->lazy_count < MOM_I386_LAZY_COUNT &&
                mom_process_window_base(dyld->main_process)) {
                size_t id = dyld->lazy_count;
                mrc_status_t rc = remember_lazy(dyld, image, symbol.name);
                if (rc != MRC_OK) return rc;
                target = mom_process_return_stub(dyld->main_process) -
                         mom_process_window_base(dyld->main_process) +
                         MOM_I386_LAZY_OFFSET + id * MOM_I386_LAZY_STRIDE;
                deferred = 1;
            }
            if (!target) {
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
            if (!deferred) dyld->bound++;
        }
    }
    if (unresolved_status == MRC_OK) {
        mrc_status_t rc = synthesize_stubs(dyld, process, image, slide, pointer_size);
        if (rc != MRC_OK) unresolved_status = rc;
    }
    if (unresolved_status == MRC_OK && pointer_size == 4) {
        /* Legacy __dyld section (DATAdyld): word 1 is _dyld_func_lookup,
         * jumped to by the image's PIC stub. crt1 resolves
         * __dyld_make_delayed_module_initializer_calls and
         * __dyld_mod_term_funcs through it; point word 1 at the bridge
         * lookup. Word 0 (dyldLazyBinder) is unused: MOM synthesizes
         * jump-table stubs directly. */
        for (size_t s = 0; s < mom_macho_section_count(image); s++) {
            const mom_section_t *section = mom_macho_section_at(image, s);
            if (strcmp(section->name, "__dyld") || strcmp(section->segment, "__DATA") ||
                section->size < 8)
                continue;
            uint64_t helper = mom_i386_framework_symbol(dyld->main_process,
                                                        "_mom_dyld_func_lookup");
            if (!helper) break;
            mrc_status_t rc = patch_pointer(process, section->address + slide + 4,
                                            helper, 4);
            if (rc != MRC_OK) unresolved_status = rc;
            break;
        }
        /* Queue the main image's __mod_init_func/__mod_term_func entries
         * for the guest runner that crt1 invokes via the lookup above.
         * Shim/dlopen images keep the existing pending-initializer path. */
        if (process == dyld->main_process) {
            for (size_t s = 0; s < mom_macho_section_count(image); s++) {
                const mom_section_t *section = mom_macho_section_at(image, s);
                uint32_t type = section->flags & SECTION_TYPE;
                if (type != S_MOD_INIT_FUNC_POINTERS &&
                    type != S_MOD_TERM_FUNC_POINTERS)
                    continue;
                for (uint64_t offset = 0; offset + 4 <= section->size; offset += 4) {
                    uint32_t func = 0;
                    if (mom_macho_read(image, (uint64_t)section->offset + offset,
                                       &func, 4) != MRC_OK)
                        return MRC_ERR_INVALID;
                    if (!func || func + slide > UINT32_MAX) continue;
                    mom_i386_register_module_initializer(
                        dyld->main_process, func + (uint32_t)slide,
                        type == S_MOD_TERM_FUNC_POINTERS);
                }
            }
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
        uint64_t bss = 0, size = 0;
        for (size_t i = 0; i < mom_macho_section_count(image); i++) {
            const mom_section_t *section = mom_macho_section_at(image, i);
            uint32_t type = section->flags & SECTION_TYPE;
            if (type == S_THREAD_LOCAL_REGULAR) return MRC_ERR_UNSUPPORTED;
            if (type == S_THREAD_LOCAL_ZEROFILL) {
                bss = section->address + mom_process_slide(image_process);
                size = section->size;
            }
        }
        for (size_t i = 0; i < mom_macho_section_count(image); ++i) {
            const mom_section_t *section = mom_macho_section_at(image, i);
            if ((section->flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES) continue;
            if (!size || size > UINT32_MAX || section->size % 12) return MRC_ERR_INVALID;
            uint64_t thunk = mom_i386_framework_symbol(main_process, "__tlv_bootstrap");
            if (!thunk) return MRC_ERR_UNSUPPORTED;
            for (uint64_t off = 0; off < section->size; off += 12) {
                uint64_t desc = section->address + mom_process_slide(image_process) + off;
                if (patch_pointer(image_process, desc, thunk, 4) ||
                    patch_pointer(image_process, desc + 4, bss, 4)) return MRC_ERR_FAULT;
            }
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
        if (depth) dyld->pinned[existing] = 1;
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
    dyld->pinned[index] = depth != 0;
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
#ifdef MOM_HOST_SDL2
        /* Keep SDL window/context handles in one ABI for the full process. */
        const char *leaf = strrchr(dependency, '/');
        if (mom_macho_cpu_type(dyld->shim_images[index]) == MOM_CPU_TYPE_I386 &&
            !strcmp(leaf ? leaf + 1 : dependency, "libSDL2-2.0.0.dylib"))
            continue;
#endif
        char dependency_path[PATH_MAX];
        const char *origin = !strncmp(dependency, "@executable_path/", 17) &&
                             dyld->executable_path[0] ? dyld->executable_path : path;
        if (!resolve_library_path(origin, dependency, dependency_path,
                                  sizeof(dependency_path))) {
            /* Plugins may share an already loaded dependency whose install
             * name is relative to the original loader's directory. */
            size_t j = 0;
            for (; j < dyld->shim_count; j++) {
                const char *id = mom_macho_install_name(dyld->shim_images[j]);
                if (dyld->shim_state[j] == 2 && id && !strcmp(id, dependency)) break;
            }
            if (j < dyld->shim_count) {
                dyld->pinned[j] = 1;
                continue;
            }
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

    /* This TF2 launcher builds its hidden window only with -vulkan, but
     * expects one on the OpenGL path too. Match the exact i386 site. */
    if (!status && strstr(path, "/Team Fortress 2/bin/launcher.dylib") &&
        mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        static const uint8_t site[] = {
            0x85,0xc0,0x74,0x39,0x8b,0x45,0x0c,0x89,0x74,0x24,0x10,0x89,
            0x7c,0x24,0x0c,0x89,0x04,0x24,0xc7,0x44,0x24,0x14,8,0,0,0
        };
        uint8_t bytes[sizeof(site)];
        mom_process_t *launcher = dyld->shim_processes[index];
        uint64_t pc = mom_process_slide(launcher) + 0x13721;
        if (!mom_process_read(launcher, pc, bytes, sizeof(bytes)) &&
            !memcmp(bytes, site, sizeof(site))) {
            status = patch_pointer(launcher, pc + 2, 0x9090, 2);
            if (!status) status = patch_pointer(launcher, pc + 22, 10, 1);
        }
    }
    if (!status && strstr(path, "/Team Fortress 2/bin/shaderapidx9.dylib") &&
        mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        /* Version guard from 32Silicon (MIT, docs/licenses/32Silicon.md). */
        mom_process_t *shader = dyld->shim_processes[index];
        uint64_t slide = mom_process_slide(shader);
        uint8_t setter[0x12b], call[5], symbol[10], loader[12];
        if (!mom_process_read(shader, slide + 0x42f20, setter, sizeof(setter)) &&
            !mom_process_read(shader, slide + 0x42c37, call, sizeof(call)) &&
            !mom_process_read(shader, slide + 0x52a10, symbol, sizeof(symbol)) &&
            !mom_process_read(shader, slide + 0x41430, loader, sizeof(loader)) &&
            !memcmp(call, "\xe8\xf4\xe7\xff\xff", sizeof(call)) &&
            !memcmp(symbol, "\x55\x89\xe5\x56\x8b\x45\x0c\x0f\xb7\x00", sizeof(symbol)) &&
            !memcmp(loader, "\x55\x89\xe5\x53\x57\x56\x81\xec\xfc\x01\x00\x00", sizeof(loader))) {
            uint32_t hash = 2166136261u;
            for (size_t k = 0; k < sizeof(setter); ++k) hash = (hash ^ setter[k]) * 16777619u;
            uint64_t wrapper = mom_i386_framework_symbol(dyld->main_process, "_mom_tf2_shader");
            if (hash == 0x476e3561u && wrapper) {
                uint32_t rel = wrapper - (slide + 0x42c3c);
                status = patch_pointer(shader, slide + 0x42c38, rel, 4);
                if (!status) MRC_LOGD("dyld", "TF2: adapt pixel shader variants");
            }
        }
    }
    /* TF2's map-stamp description calls SteamUser even when offline.
     * Keep the normal virtual call, but return through the existing epilogue
     * if steamapicontext has no user. Verify the local GOT entry as well. */
    if (!status && strstr(path, "/Team Fortress 2/tf/bin/client.dylib") &&
        mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        static const uint8_t site[] = {
            0x81,0xc4,0x3c,0x24,0,0,0x5e,0x5f,0x5b,0x5d,0xc3,
            0x8b,0xbd,0xdc,0xdb,0xff,0xff,0x8b,0x87,0x0f,0x13,0xeb,0,
            0x8b,0,0x8b,0x40,4,0x8b,8,0x89,4,0x24,0xff,0x51,8
        };
        mom_process_t *client = dyld->shim_processes[index];
        uint64_t slide = mom_process_slide(client);
        uint8_t bytes[sizeof(site)];
        uint32_t context;
        if (!mom_process_read(client, slide + 0xe33e4, bytes, sizeof(bytes)) &&
            !memcmp(bytes, site, sizeof(site)) &&
            !mom_process_read(client, slide + 0xf940a0, &context, 4) && context == 0x121a9bc) {
            uint8_t guard[] = {
                0xa1,0,0,0,0,       /* eax = steamapicontext */
                0x8b,0x48,4,        /* ecx = SteamUser */
                0xe3,0xe5,          /* jecxz 0xe33e4 */
                0x89,0x0c,0x24,0x8b,1,0xff,0x50,8,0x90
            };
            context += slide;
            memcpy(guard + 1, &context, 4);
            for (size_t i = 0; !status && i < sizeof(guard); ++i)
                status = patch_pointer(client, slide + 0xe33f5 + i, guard[i], 1);
            if (!status) MRC_LOGD("dyld", "TF2: guard offline map-stamp description");
        }
    }
    /* MOM has no guest C++ EH unwinder: in this server.dylib build,
     * protobuf LogMessage::Finish throws FatalException on LOG(FATAL)
     * via __cxa_throw, which would fall through into the next function.
     * NOP the severity==FATAL jump so the handler call still runs and
     * Finish simply returns. Exact i386 bytes verified before patching. */
    if (!status && strstr(path, "/Team Fortress 2/tf/bin/server.dylib") &&
        mom_process_cpu_type(dyld->main_process) == MOM_CPU_TYPE_I386) {
        static const uint8_t site[] = {0x83,0x3b,0x03,0x74,0x08};
        uint8_t bytes[sizeof(site)];
        mom_process_t *server = dyld->shim_processes[index];
        uint64_t pc = mom_process_slide(server) + 0xb1d9e8;
        if (!mom_process_read(server, pc, bytes, sizeof(bytes)) &&
            !memcmp(bytes, site, sizeof(site)))
            status = patch_pointer(server, pc + 3, 0x9090, 2);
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
        status = rebase_dynamic(dyld->shim_processes[index],
                                dyld->shim_images[index], &rebased);
    if (status == MRC_OK && mom_macho_cpu_type(dyld->shim_images[index]) == MOM_CPU_TYPE_I386)
        status = bind_i386_data(dyld, dyld->shim_processes[index], dyld->shim_images[index]);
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
    if (!dyld || !path || !*path || !handle) return MRC_ERR_INVALID;
    *handle = 0;
    char resolved[PATH_MAX];
    const char *origin = !strncmp(path, "@executable_path/", 17) ? dyld->executable_path : NULL;
    if (!resolve_library_path(origin, path, resolved, sizeof(resolved)) &&
        !(dyld->host_steam && !strchr(path, '/') &&
          resolve_library_path("bin/launcher.dylib", path, resolved, sizeof(resolved)))) {
        MRC_LOGE("dyld", "cannot resolve dlopen path %s", path);
        return MRC_ERR_NOT_FOUND;
    }
    size_t pending = dyld->pending_initializer_count;
    mrc_status_t status = load_dynamic_image(dyld, resolved, 0, handle);
    if (status != MRC_OK) dyld->pending_initializer_count = pending;
    else {
        int index = find_loaded_path(dyld, resolved);
        if (index >= 0) {
            dyld->open_count[index]++;
            if (flags & 0x80) dyld->pinned[index] = 1; /* Darwin RTLD_NODELETE */
        }
    }
    return status;
}

mrc_status_t mom_dyld_dlclose(mom_dyld_t *dyld, uint64_t handle) {
    return mom_dyld_close_guest(dyld, handle, NULL);
}

mrc_status_t mom_dyld_close_guest(mom_dyld_t *dyld, uint64_t handle, uint32_t *dso) {
    if (dso) *dso = 0;
    if (!dyld || !handle) return MRC_ERR_INVALID;
    /* Keep mappings resident for eager imports. Standalone plug-ins must
     * release resources before their providers shut down. */
    for (size_t i = 0; i < dyld->shim_count; i++) {
        if (dyld->open_count[i] && mom_process_base(dyld->shim_processes[i]) == handle) {
            dyld->open_count[i]--;
            if (dso && !dyld->open_count[i] && !dyld->pinned[i] &&
                dyld->shared_i386_images[i])
                *dso = (uint32_t)handle;
            MRC_LOGD("dyld", "dlclose %#llx remaining=%zu path=%s",
                     (unsigned long long)handle, dyld->open_count[i], dyld->shim_paths[i]);
            return MRC_OK;
        }
    }
    return MRC_ERR_NOT_FOUND;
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

    /* A plugin directory may contain hundreds of small dylibs. Check every
     * segment even when an image spans several placement intervals. */
    const uint64_t step = UINT64_C(0x400000);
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
    if (mom_macho_path(main_image))
        snprintf(dyld->executable_path, sizeof(dyld->executable_path), "%s",
                 mom_macho_path(main_image));
    if (mom_process_window_base(main_process))
        mom_i386_set_executable(mom_macho_path(main_image));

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
                else {
                    dyld->shim_state[index] = 1;
                    dyld->pinned[index] = 1;
                }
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

    /* Bundle-local launchers (e.g. Firefox) call into sibling libraries
     * before main can dlopen anything. Dynamic images apply their own fixups. */
    size_t explicit_shims = dyld->shim_count;
    if (!shim_path && mom_process_cpu_type(main_process) == MOM_CPU_TYPE_I386) {
        for (size_t i = 0; i < mom_macho_dylib_count(main_image); ++i) {
            const char *name = mom_macho_dylib_at(main_image, i);
            if (!name || (strncmp(name, "@executable_path/", 17) &&
                          strncmp(name, "@loader_path/", 13))) continue;
#ifdef MOM_HOST_SDL2
            if (!strcmp(strrchr(name, '/') + 1, "libSDL2-2.0.0.dylib")) continue;
#endif
            char path[PATH_MAX];
            if (!resolve_library_path(mom_macho_path(main_image), name, path, sizeof(path)))
                continue;
            uint64_t handle;
            status = load_dynamic_image(dyld, path, 1, &handle);
            if (status != MRC_OK) {
                MRC_LOGE("dyld", "cannot load %s: %s", name, mrc_status_name(status));
                goto fail;
            }
        }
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
    for (size_t i = 0; i < explicit_shims; i++) {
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

int mom_dyld_enable_steam(mom_dyld_t *dyld, const char *directory) {
    if (!dyld || !directory || !mom_process_window_base(dyld->main_process)) return 0;
    dyld->host_steam = mom_i386_steam_load(directory);
    return dyld->host_steam;
}

void mom_dyld_destroy(mom_dyld_t *dyld) {
    if (!dyld) return;
    for (size_t i = 0; i < dyld->export_count; i++) free(dyld->exports[i].name);
    free(dyld->exports);
    for (size_t i = 0; i < dyld->lazy_count; i++) {
        free(dyld->lazy[i].name);
        free(dyld->lazy[i].path);
    }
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
