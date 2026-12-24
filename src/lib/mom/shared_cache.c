#include "mom/shared_cache.h"

#include "mom/commpage.h"
#include "mom/process.h"
#include "mrc/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <mach-o/loader.h>
#include <unistd.h>

/* Offsets from Apple's dyld_cache_format.h (dyld project, APSL). */
#define CACHE_MAPPING_OFFSET 16
#define CACHE_MAPPING_COUNT 20
#define CACHE_IMAGES_OFFSET 448
#define CACHE_IMAGES_COUNT 452
#define CACHE_MAPPING_WITH_SLIDE_OFFSET 312
#define CACHE_MAPPING_WITH_SLIDE_COUNT 316
#define CACHE_MAX_SUBCACHES 32

typedef struct mom_cache_mapping {
    uint64_t address;
    uint64_t size;
    uint64_t file_offset;
    uint64_t slide_file_offset;
    uint64_t slide_file_size;
    uint32_t maxprot;
    uint32_t initprot;
} mom_cache_mapping_t;

typedef struct mom_cache_file {
    char *path;
    uint8_t *data;
    size_t size;
    mom_cache_mapping_t *mappings;
    uint32_t mapping_count;
} mom_cache_file_t;

typedef struct mom_cache_image {
    uint64_t address;
    char *path;
} mom_cache_image_t;

typedef struct mom_cache_region {
    void *address;
    size_t size;
} mom_cache_region_t;

struct mom_shared_cache {
    mom_cache_file_t *files;
    size_t file_count;
    mom_cache_image_t *images;
    size_t image_count;
    mom_cache_region_t *regions;
    size_t region_count;
};

static uint32_t get32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint64_t get64(const uint8_t *p) {
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static void cache_file_destroy(mom_cache_file_t *file) {
    if (!file) return;
    if (file->data) munmap(file->data, file->size);
    free(file->mappings);
    free(file->path);
    memset(file, 0, sizeof(*file));
}

static mrc_status_t cache_file_open(mom_shared_cache_t *cache,
                                    const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return mrc_status_from_errno(errno);
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        int saved = errno;
        close(fd);
        return mrc_status_from_errno(saved);
    }
    size_t size = (size_t)st.st_size;
    uint8_t *data = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (data == MAP_FAILED) return mrc_status_from_errno(errno);
    if (size < 32 || memcmp(data, "dyld_v1", 7) != 0) {
        munmap(data, size);
        return MRC_ERR_INVALID;
    }
    uint32_t mapping_offset = get32(data + CACHE_MAPPING_OFFSET);
    uint32_t mapping_count = get32(data + CACHE_MAPPING_COUNT);
    if (mapping_count == 0 || mapping_count > 64 ||
        (uint64_t)mapping_offset + (uint64_t)mapping_count * 32 > size) {
        munmap(data, size);
        return MRC_ERR_INVALID;
    }
    mom_cache_mapping_t *mappings =
        calloc(mapping_count, sizeof(*mappings));
    if (!mappings) {
        munmap(data, size);
        return MRC_ERR_NOMEM;
    }
    for (uint32_t i = 0; i < mapping_count; i++) {
        const uint8_t *entry = data + mapping_offset + (size_t)i * 32;
        mappings[i].address = get64(entry);
        mappings[i].size = get64(entry + 8);
        mappings[i].file_offset = get64(entry + 16);
        mappings[i].maxprot = get32(entry + 24);
        mappings[i].initprot = get32(entry + 28);
        if (mappings[i].file_offset > size ||
            mappings[i].size > size - mappings[i].file_offset) {
            free(mappings);
            munmap(data, size);
            return MRC_ERR_INVALID;
        }
    }
    uint32_t slide_offset = get32(data + CACHE_MAPPING_WITH_SLIDE_OFFSET);
    uint32_t slide_count = get32(data + CACHE_MAPPING_WITH_SLIDE_COUNT);
    if (slide_count && slide_count <= 64 &&
        (uint64_t)slide_offset + (uint64_t)slide_count * 56 <= size) {
        for (uint32_t i = 0; i < slide_count; i++) {
            const uint8_t *entry = data + slide_offset + (size_t)i * 56;
            uint64_t address = get64(entry);
            uint64_t slide_file = get64(entry + 24);
            uint64_t slide_size = get64(entry + 32);
            for (uint32_t m = 0; m < mapping_count; m++) {
                if (mappings[m].address != address) continue;
                mappings[m].slide_file_offset = slide_file;
                mappings[m].slide_file_size = slide_size;
                break;
            }
        }
    }
    mom_cache_file_t *grown =
        realloc(cache->files, (cache->file_count + 1) * sizeof(*cache->files));
    if (!grown) {
        free(mappings);
        munmap(data, size);
        return MRC_ERR_NOMEM;
    }
    cache->files = grown;
    mom_cache_file_t *file = &cache->files[cache->file_count++];
    memset(file, 0, sizeof(*file));
    file->path = strdup(path);
    if (!file->path) {
        cache->file_count--;
        free(mappings);
        munmap(data, size);
        return MRC_ERR_NOMEM;
    }
    file->data = data;
    file->size = size;
    file->mappings = mappings;
    file->mapping_count = mapping_count;
    return MRC_OK;
}

mrc_status_t mom_shared_cache_open(const char *path, mom_shared_cache_t **out) {
    if (!path || !out) return MRC_ERR_INVALID;
    *out = NULL;
    mom_shared_cache_t *cache = calloc(1, sizeof(*cache));
    if (!cache) return MRC_ERR_NOMEM;
    mrc_status_t status = cache_file_open(cache, path);
    if (status != MRC_OK) {
        mom_shared_cache_close(cache);
        return status;
    }
    for (int i = 1; i <= CACHE_MAX_SUBCACHES; i++) {
        char subpath[4096];
        int written = snprintf(subpath, sizeof(subpath), "%s.%02d", path, i);
        if (written <= 0 || (size_t)written >= sizeof(subpath)) break;
        if (access(subpath, R_OK) != 0) break;
        status = cache_file_open(cache, subpath);
        if (status != MRC_OK) {
            mom_shared_cache_close(cache);
            return status;
        }
    }

    const mom_cache_file_t *main_file = &cache->files[0];
    uint32_t images_offset = get32(main_file->data + CACHE_IMAGES_OFFSET);
    uint32_t images_count = get32(main_file->data + CACHE_IMAGES_COUNT);
    if (!images_count || (uint64_t)images_offset + (uint64_t)images_count * 32 >
                             main_file->size) {
        mom_shared_cache_close(cache);
        return MRC_ERR_INVALID;
    }
    cache->images = calloc(images_count, sizeof(*cache->images));
    if (!cache->images) {
        mom_shared_cache_close(cache);
        return MRC_ERR_NOMEM;
    }
    for (uint32_t i = 0; i < images_count; i++) {
        const uint8_t *entry = main_file->data + images_offset + (size_t)i * 32;
        uint64_t address = get64(entry);
        uint32_t path_offset = get32(entry + 24);
        if (path_offset >= main_file->size) {
            mom_shared_cache_close(cache);
            return MRC_ERR_INVALID;
        }
        const char *image_path = (const char *)main_file->data + path_offset;
        size_t max_length = main_file->size - path_offset;
        if (!memchr(image_path, '\0', max_length)) {
            mom_shared_cache_close(cache);
            return MRC_ERR_INVALID;
        }
        cache->images[i].address = address;
        cache->images[i].path = strdup(image_path);
        if (!cache->images[i].path) {
            cache->image_count = i;
            mom_shared_cache_close(cache);
            return MRC_ERR_NOMEM;
        }
        cache->image_count = i + 1;
    }
    *out = cache;
    return MRC_OK;
}

void mom_shared_cache_close(mom_shared_cache_t *cache) {
    if (!cache) return;
    mom_shared_cache_unmap(cache);
    for (size_t i = 0; i < cache->image_count; i++) free(cache->images[i].path);
    free(cache->images);
    for (size_t i = 0; i < cache->file_count; i++)
        cache_file_destroy(&cache->files[i]);
    free(cache->files);
    free(cache);
}

size_t mom_shared_cache_image_count(const mom_shared_cache_t *cache) {
    return cache ? cache->image_count : 0;
}

const char *mom_shared_cache_image_path(const mom_shared_cache_t *cache,
                                        size_t index) {
    if (!cache || index >= cache->image_count) return NULL;
    return cache->images[index].path;
}

uint64_t mom_shared_cache_image_address(const mom_shared_cache_t *cache,
                                        size_t index) {
    if (!cache || index >= cache->image_count) return 0;
    return cache->images[index].address;
}

int mom_shared_cache_find_image(const mom_shared_cache_t *cache,
                                const char *path) {
    if (!cache || !path) return -1;
    for (size_t i = 0; i < cache->image_count; i++)
        if (!strcmp(cache->images[i].path, path)) return (int)i;
    return -1;
}

uint64_t mom_shared_cache_base_address(const mom_shared_cache_t *cache) {
    uint64_t base = UINT64_MAX;
    if (!cache) return 0;
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++)
            if (file->mappings[m].address < base)
                base = file->mappings[m].address;
    }
    return base == UINT64_MAX ? 0 : base;
}

static const mom_cache_file_t *find_mapping(const mom_shared_cache_t *cache,
                                           uint64_t address,
                                           const mom_cache_mapping_t **out) {
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            if (address >= mapping->address &&
                address < mapping->address + mapping->size) {
                *out = mapping;
                return file;
            }
        }
    }
    return NULL;
}

mrc_status_t mom_shared_cache_read(const mom_shared_cache_t *cache,
                                   uint64_t address, void *buffer,
                                   size_t size) {
    if (!cache || !buffer) return MRC_ERR_INVALID;
    uint8_t *out = buffer;
    while (size) {
        const mom_cache_mapping_t *mapping = NULL;
        const mom_cache_file_t *file = find_mapping(cache, address, &mapping);
        if (!file) return MRC_ERR_NOT_FOUND;
        uint64_t available = mapping->address + mapping->size - address;
        size_t chunk = available < size ? (size_t)available : size;
        memcpy(out, file->data + mapping->file_offset +
                        (address - mapping->address), chunk);
        address += chunk;
        out += chunk;
        size -= chunk;
    }
    return MRC_OK;
}

static void regions_release(mom_shared_cache_t *cache) {
    for (size_t i = cache->region_count; i > 0; i--)
        munmap(cache->regions[i - 1].address, cache->regions[i - 1].size);
    free(cache->regions);
    cache->regions = NULL;
    cache->region_count = 0;
}

mrc_status_t mom_shared_cache_map(mom_shared_cache_t *cache) {
    if (!cache) return MRC_ERR_INVALID;
    if (cache->region_count) return MRC_OK;
    for (size_t f = 0; f < cache->file_count; f++) {
        mom_cache_file_t *file = &cache->files[f];
        int fd = open(file->path, O_RDONLY);
        if (fd < 0) {
            mrc_status_t status = mrc_status_from_errno(errno);
            regions_release(cache);
            return status;
        }
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            int prot = PROT_READ;
            if (mapping->initprot & 2) prot |= PROT_WRITE;
            /* Guest x86 code is translated, not executed from this mapping. */
            void *want = (void *)(uintptr_t)mapping->address;
            void *got = mmap(want, mapping->size, prot, MAP_PRIVATE, fd,
                             (off_t)mapping->file_offset);
            if (got == MAP_FAILED) {
                int saved = errno;
                close(fd);
                regions_release(cache);
                return mrc_status_from_errno(saved);
            }
            if (got != want) {
                munmap(got, mapping->size);
                close(fd);
                regions_release(cache);
                return MRC_ERR_EXISTS;
            }
            mom_cache_region_t *grown =
                realloc(cache->regions,
                        (cache->region_count + 1) * sizeof(*cache->regions));
            if (!grown) {
                munmap(got, mapping->size);
                close(fd);
                regions_release(cache);
                return MRC_ERR_NOMEM;
            }
            cache->regions = grown;
            cache->regions[cache->region_count].address = got;
            cache->regions[cache->region_count].size = mapping->size;
            cache->region_count++;
        }
        close(fd);
    }
    return MRC_OK;
}

void mom_shared_cache_unmap(mom_shared_cache_t *cache) {
    if (!cache) return;
    regions_release(cache);
}

int mom_shared_cache_is_mapped(const mom_shared_cache_t *cache) {
    return cache && cache->region_count != 0;
}

/* Export trie resolution. Load-command file offsets are translated to cache
 * VM addresses through the containing segment (the cache stores segments at
 * their final addresses). */
static int read_uleb(const uint8_t *data, size_t size, size_t *offset,
                     uint64_t *value) {
    uint64_t result = 0;
    unsigned shift = 0;
    while (*offset < size) {
        uint8_t byte = data[(*offset)++];
        if (shift >= 64) return -1;
        result |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) {
            *value = result;
            return 0;
        }
        shift += 7;
    }
    return -1;
}

static int read_cstring(const uint8_t *data, size_t size, size_t *offset,
                        char *out, size_t capacity) {
    size_t length = 0;
    while (*offset < size) {
        char c = (char)data[(*offset)++];
        if (length + 1 < capacity) out[length] = c;
        length++;
        if (!c) {
            out[capacity - 1] = '\0';
            return 0;
        }
    }
    return -1;
}

typedef struct mom_trie_result {
    int is_reexport;
    uint64_t ordinal;
    char imported[512];
} mom_trie_result_t;

static int trie_walk(const uint8_t *trie, size_t size, size_t node,
                     const char *prefix, const char *target, uint64_t image_base,
                     uint64_t *address, mom_trie_result_t *extra, int depth) {
    if (depth > 128 || node >= size) return 0;
    size_t offset = node;
    uint64_t terminal_size = 0;
    if (read_uleb(trie, size, &offset, &terminal_size)) return 0;
    size_t terminal_start = offset;
    if (terminal_size) {
        size_t payload = offset;
        uint64_t flags = 0;
        if (read_uleb(trie, size, &payload, &flags)) return 0;
        if (flags & 0x08) { /* re-export */
            uint64_t ordinal = 0;
            char imported[512];
            if (read_uleb(trie, size, &payload, &ordinal) ||
                read_cstring(trie, size, &payload, imported, sizeof(imported)))
                return 0;
            if (!strcmp(prefix, target)) {
                extra->is_reexport = 1;
                extra->ordinal = ordinal;
                strcpy(extra->imported, imported);
                return 1;
            }
        } else {
            uint64_t value = 0;
            if (read_uleb(trie, size, &payload, &value)) return 0;
            if (!strcmp(prefix, target)) {
                *address = image_base + value;
                extra->is_reexport = 0;
                return 1;
            }
            if (flags & 0x10) {
                uint64_t resolver = 0;
                if (read_uleb(trie, size, &payload, &resolver)) return 0;
            }
        }
        offset = terminal_start + (size_t)terminal_size;
        if (offset > size) return 0;
    }
    if (offset >= size) return 0;
    uint8_t children = trie[offset++];
    for (uint8_t child = 0; child < children; child++) {
        char edge[512];
        if (read_cstring(trie, size, &offset, edge, sizeof(edge))) return 0;
        uint64_t child_node = 0;
        if (read_uleb(trie, size, &offset, &child_node)) return 0;
        char next[1024];
        int written = snprintf(next, sizeof(next), "%s%s", prefix, edge);
        if (written <= 0 || (size_t)written >= sizeof(next)) return 0;
        if (strncmp(target, next, strlen(next))) continue;
        if (trie_walk(trie, size, (size_t)child_node, next, target, image_base,
                      address, extra, depth + 1))
            return 1;
    }
    return 0;
}

static mrc_status_t image_export_trie(const mom_shared_cache_t *cache,
                                     size_t index, uint64_t *trie_address,
                                     uint32_t *trie_size) {
    uint64_t base = cache->images[index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK || header.magic != MH_MAGIC_64)
        return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }
    uint64_t linkedit_vmaddr = 0, linkedit_fileoff = 0, linkedit_filesize = 0;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment =
                (const struct segment_command_64 *)(const void *)command;
            if (!strcmp(segment->segname, "__LINKEDIT")) {
                linkedit_vmaddr = segment->vmaddr;
                linkedit_fileoff = segment->fileoff;
                linkedit_filesize = segment->filesize;
            }
        }
        offset += command->cmdsize;
    }
    offset = 0;
    mrc_status_t result = MRC_ERR_NOT_FOUND;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        uint64_t dataoff = 0;
        uint32_t datasize = 0;
        if (command->cmd == LC_DYLD_EXPORTS_TRIE) {
            const struct linkedit_data_command *data =
                (const struct linkedit_data_command *)(const void *)command;
            dataoff = data->dataoff;
            datasize = data->datasize;
        } else if (command->cmd == LC_DYLD_INFO_ONLY) {
            const struct dyld_info_command *data =
                (const struct dyld_info_command *)(const void *)command;
            dataoff = data->export_off;
            datasize = data->export_size;
        }
        if (datasize && linkedit_filesize && dataoff >= linkedit_fileoff &&
            dataoff + datasize <= linkedit_fileoff + linkedit_filesize) {
            *trie_address = linkedit_vmaddr + (dataoff - linkedit_fileoff);
            *trie_size = datasize;
            result = MRC_OK;
        }
        offset += command->cmdsize;
    }
    free(commands);
    return result;
}

static mrc_status_t image_dependency(const mom_shared_cache_t *cache,
                                     size_t image_index, uint64_t ordinal,
                                     char *out, size_t capacity) {
    uint64_t base = cache->images[image_index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK || header.magic != MH_MAGIC_64) return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }
    uint64_t seen = 0;
    mrc_status_t result = MRC_ERR_NOT_FOUND;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_LOAD_DYLIB || command->cmd == LC_LOAD_WEAK_DYLIB ||
            command->cmd == LC_REEXPORT_DYLIB || command->cmd == LC_LOAD_UPWARD_DYLIB) {
            const struct dylib_command *dylib =
                (const struct dylib_command *)(const void *)command;
            seen++;
            if (seen == ordinal) {
                const char *name = (const char *)command + dylib->dylib.name.offset;
                size_t length = command->cmdsize - dylib->dylib.name.offset;
                if (!memchr(name, '\0', length)) break;
                snprintf(out, capacity, "%s", name);
                result = MRC_OK;
                break;
            }
        }
        offset += command->cmdsize;
    }
    free(commands);
    return result;
}

static mrc_status_t resolve_in_image(const mom_shared_cache_t *cache,
                                     size_t image_index, const char *symbol,
                                     uint64_t *address, int *image_out,
                                     int depth) {
    if (depth > 8) return MRC_ERR_NOT_FOUND;
    uint64_t trie_address = 0;
    uint32_t trie_size = 0;
    if (image_export_trie(cache, image_index, &trie_address, &trie_size) != MRC_OK)
        return MRC_ERR_NOT_FOUND;
    uint8_t *trie = malloc(trie_size);
    if (!trie) return MRC_ERR_NOMEM;
    mrc_status_t status =
        mom_shared_cache_read(cache, trie_address, trie, trie_size);
    if (status != MRC_OK) {
        free(trie);
        return status;
    }
    mom_trie_result_t extra = {0};
    uint64_t image_base = cache->images[image_index].address;
    int found = trie_walk(trie, trie_size, 0, "", symbol, image_base, address,
                          &extra, 0);
    free(trie);
    if (!found) return MRC_ERR_NOT_FOUND;
    if (!extra.is_reexport) {
        if (image_out) *image_out = (int)image_index;
        return MRC_OK;
    }
    char dependency[1024];
    if (image_dependency(cache, image_index, extra.ordinal, dependency,
                         sizeof(dependency)) != MRC_OK)
        return MRC_ERR_NOT_FOUND;
    int dependency_index = mom_shared_cache_find_image(cache, dependency);
    if (dependency_index < 0) return MRC_ERR_NOT_FOUND;
    const char *next = extra.imported[0] ? extra.imported : symbol;
    return resolve_in_image(cache, (size_t)dependency_index, next, address,
                            image_out, depth + 1);
}

mrc_status_t mom_shared_cache_resolve(const mom_shared_cache_t *cache,
                                      const char *symbol, uint64_t *address,
                                      int *image_index) {
    if (!cache || !symbol || !address) return MRC_ERR_INVALID;
    for (size_t i = 0; i < cache->image_count; i++)
        if (resolve_in_image(cache, i, symbol, address, image_index, 0) == MRC_OK)
            return MRC_OK;
    return MRC_ERR_NOT_FOUND;
}

mrc_status_t mom_shared_cache_add_exec_ranges(mom_shared_cache_t *cache,
                                              mom_process_t *process) {
    if (!cache || !process) return MRC_ERR_INVALID;
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            if (!(mapping->initprot & 4)) continue;
            mrc_status_t status = mom_process_add_aux_range(
                process, mapping->address, mapping->size,
                MRC_PROT_READ | MRC_PROT_EXEC);
            if (status != MRC_OK) return status;
        }
    }
    return MRC_OK;
}

mrc_status_t mom_shared_cache_add_ranges(mom_shared_cache_t *cache,
                                         mom_process_t *process) {
    if (!cache || !process) return MRC_ERR_INVALID;
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            uint32_t prot = 0;
            if (mapping->initprot & 1) prot |= MRC_PROT_READ;
            if (mapping->initprot & 2) prot |= MRC_PROT_WRITE;
            if (mapping->initprot & 4) prot |= MRC_PROT_EXEC;
            mrc_status_t status = mom_process_add_aux_range(
                process, mapping->address, mapping->size, prot);
            if (status != MRC_OK) return status;
        }
    }
    return MRC_OK;
}

size_t mom_shared_cache_patch_commpage(mom_shared_cache_t *cache,
                                       uint64_t window) {
    if (!cache || !window) return 0;
    size_t patched = 0;
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            if (!(mapping->initprot & 4)) continue;
            patched += mom_commpage_patch_region(mapping->address,
                                                 mapping->size, window);
        }
    }
    return patched;
}

mrc_status_t mom_shared_cache_patch_commpage_image(mom_shared_cache_t *cache,
                                                   const char *image_path,
                                                   uint64_t window) {
    if (!cache || !image_path || !window) return MRC_ERR_INVALID;
    int index = mom_shared_cache_find_image(cache, image_path);
    if (index < 0) return MRC_ERR_NOT_FOUND;
    uint64_t base = cache->images[index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK || header.magic != MH_MAGIC_64) return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }
    uint64_t page = (uint64_t)getpagesize();
    uint32_t offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment =
                (const struct segment_command_64 *)(const void *)command;
            if ((segment->initprot & 4) && segment->filesize) {
                uint64_t start = segment->vmaddr & ~(page - 1);
                uint64_t end =
                    (segment->vmaddr + segment->filesize + page - 1) & ~(page - 1);
                mom_commpage_patch_region(start, end - start, window);
            }
        }
        offset += command->cmdsize;
    }
    free(commands);
    return MRC_OK;
}

#define MOM_S_INIT_FUNC_OFFSETS 0x16

mrc_status_t mom_shared_cache_initializers(const mom_shared_cache_t *cache,
                                           int image_index, uint64_t *entries,
                                           size_t capacity, size_t *count) {
    if (!cache || !count || image_index < 0 ||
        (size_t)image_index >= cache->image_count)
        return MRC_ERR_INVALID;
    *count = 0;
    uint64_t base = cache->images[image_index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK || header.magic != MH_MAGIC_64)
        return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }
    uint32_t offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment =
                (const struct segment_command_64 *)(const void *)command;
            for (uint32_t s = 0; s < segment->nsects; s++) {
                const struct section_64 *section =
                    (const struct section_64 *)(const void *)(
                        (const uint8_t *)command + 72 + (size_t)s * 80);
                uint32_t type = section->flags & 0xff;
                uint64_t entry_size = 0;
                if (type == S_MOD_INIT_FUNC_POINTERS) entry_size = 8;
                else if (type == MOM_S_INIT_FUNC_OFFSETS) entry_size = 4;
                if (!entry_size || !section->size) continue;
                size_t n = (size_t)(section->size / entry_size);
                for (size_t e = 0; e < n; e++) {
                    uint64_t raw = 0;
                    if (mom_shared_cache_read(cache,
                                              section->addr + e * entry_size,
                                              &raw, entry_size) != MRC_OK)
                        continue;
                    uint64_t address = entry_size == 8 ? raw : base + raw;
                    if (entries && *count < capacity) entries[*count] = address;
                    (*count)++;
                }
            }
        } else if (command->cmd == LC_ROUTINES_64) {
            const struct routines_command_64 *routines =
                (const struct routines_command_64 *)(const void *)command;
            if (routines->init_address) {
                if (entries && *count < capacity)
                    entries[*count] = routines->init_address;
                (*count)++;
            }
        }
        offset += command->cmdsize;
    }
    free(commands);
    return MRC_OK;
}

typedef struct mom_extract_segment {
    struct segment_command_64 *command;
    uint64_t old_fileoff;
    uint64_t new_fileoff;
    uint64_t delta;
} mom_extract_segment_t;

static uint64_t extract_translate(const mom_extract_segment_t *segments,
                                  size_t count, uint64_t offset) {
    if (!offset) return 0;
    for (size_t i = 0; i < count; i++) {
        const mom_extract_segment_t *segment = &segments[i];
        if (offset >= segment->old_fileoff &&
            offset < segment->old_fileoff + segment->command->filesize)
            return offset + segment->delta;
    }
    return offset;
}

static uint64_t extract_align(uint64_t value, uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

mrc_status_t mom_shared_cache_extract(const mom_shared_cache_t *cache,
                                      int image_index,
                                      const char *output_path) {
    if (!cache || !output_path || image_index < 0 ||
        (size_t)image_index >= cache->image_count)
        return MRC_ERR_INVALID;
    uint64_t base = cache->images[image_index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK) return status;
    if (header.magic != MH_MAGIC_64 || header.sizeofcmds > 64 * 1024 * 1024)
        return MRC_ERR_UNSUPPORTED;

    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }

    mom_extract_segment_t segments[64];
    size_t segment_count = 0;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        struct load_command *command =
            (struct load_command *)(void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_SEGMENT_64 && segment_count < 64) {
            struct segment_command_64 *segment =
                (struct segment_command_64 *)(void *)command;
            segments[segment_count].command = segment;
            segments[segment_count].old_fileoff = segment->fileoff;
            segment_count++;
        }
        offset += command->cmdsize;
    }

    uint64_t next = extract_align(sizeof(header) + header.sizeofcmds, 0x1000);
    for (size_t i = 0; i < segment_count; i++) {
        mom_extract_segment_t *segment = &segments[i];
        segment->new_fileoff = next;
        segment->delta = next - segment->old_fileoff;
        if (segment->command->filesize)
            next = extract_align(next + segment->command->filesize, 0x1000);
    }
    uint64_t file_size = next;

    offset = 0;
    for (uint32_t i = 0; i < header.ncmds && offset + 8 <= header.sizeofcmds;
         i++) {
        struct load_command *command =
            (struct load_command *)(void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        switch (command->cmd) {
        case LC_SEGMENT_64: {
            struct segment_command_64 *segment =
                (struct segment_command_64 *)(void *)command;
            for (uint32_t s = 0; s < segment->nsects; s++) {
                struct section_64 *section =
                    (struct section_64 *)(void *)((uint8_t *)command + 72 +
                                                  (size_t)s * 80);
                section->offset = (uint32_t)extract_translate(
                    segments, segment_count, section->offset);
                section->reloff = (uint32_t)extract_translate(
                    segments, segment_count, section->reloff);
            }
            for (size_t k = 0; k < segment_count; k++) {
                if (segments[k].command == segment)
                    segment->fileoff = segments[k].new_fileoff;
            }
            break;
        }
        case LC_SYMTAB: {
            struct symtab_command *symtab =
                (struct symtab_command *)(void *)command;
            symtab->symoff = (uint32_t)extract_translate(segments, segment_count,
                                                        symtab->symoff);
            symtab->stroff = (uint32_t)extract_translate(segments, segment_count,
                                                        symtab->stroff);
            break;
        }
        case LC_DYSYMTAB: {
            struct dysymtab_command *dysymtab =
                (struct dysymtab_command *)(void *)command;
            dysymtab->tocoff = (uint32_t)extract_translate(segments, segment_count, dysymtab->tocoff);
            dysymtab->modtaboff = (uint32_t)extract_translate(segments, segment_count, dysymtab->modtaboff);
            dysymtab->extrefsymoff = (uint32_t)extract_translate(segments, segment_count, dysymtab->extrefsymoff);
            dysymtab->indirectsymoff = (uint32_t)extract_translate(segments, segment_count, dysymtab->indirectsymoff);
            dysymtab->extreloff = (uint32_t)extract_translate(segments, segment_count, dysymtab->extreloff);
            dysymtab->locreloff = (uint32_t)extract_translate(segments, segment_count, dysymtab->locreloff);
            break;
        }
        case LC_DYLD_INFO:
        case LC_DYLD_INFO_ONLY: {
            struct dyld_info_command *info =
                (struct dyld_info_command *)(void *)command;
            info->rebase_off = (uint32_t)extract_translate(segments, segment_count, info->rebase_off);
            info->bind_off = (uint32_t)extract_translate(segments, segment_count, info->bind_off);
            info->weak_bind_off = (uint32_t)extract_translate(segments, segment_count, info->weak_bind_off);
            info->lazy_bind_off = (uint32_t)extract_translate(segments, segment_count, info->lazy_bind_off);
            info->export_off = (uint32_t)extract_translate(segments, segment_count, info->export_off);
            break;
        }
        case LC_DYLD_CHAINED_FIXUPS:
        case LC_DYLD_EXPORTS_TRIE:
        case LC_FUNCTION_STARTS:
        case LC_DATA_IN_CODE:
        case LC_LINKER_OPTIMIZATION_HINT:
        case LC_DYLIB_CODE_SIGN_DRS: {
            struct linkedit_data_command *data =
                (struct linkedit_data_command *)(void *)command;
            data->dataoff = (uint32_t)extract_translate(segments, segment_count,
                                                       data->dataoff);
            break;
        }
        case LC_CODE_SIGNATURE: {
            struct linkedit_data_command *data =
                (struct linkedit_data_command *)(void *)command;
            data->dataoff = 0;
            data->datasize = 0;
            break;
        }
        default: break;
        }
        offset += command->cmdsize;
    }

    int fd = open(output_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) {
        free(commands);
        return mrc_status_from_errno(errno);
    }
    uint8_t *chunk = malloc(1 * 1024 * 1024);
    if (!chunk) {
        close(fd);
        free(commands);
        return MRC_ERR_NOMEM;
    }
    status = MRC_OK;
    if (ftruncate(fd, (off_t)file_size) != 0 ||
        pwrite(fd, &header, sizeof(header), 0) != (ssize_t)sizeof(header) ||
        pwrite(fd, commands, header.sizeofcmds, sizeof(header)) !=
            (ssize_t)header.sizeofcmds)
        status = mrc_status_from_errno(errno);
    for (size_t i = 0; status == MRC_OK && i < segment_count; i++) {
        mom_extract_segment_t *segment = &segments[i];
        uint64_t done = 0;
        while (done < segment->command->filesize) {
            size_t amount = (size_t)(segment->command->filesize - done);
            if (amount > 1024 * 1024) amount = 1024 * 1024;
            status = mom_shared_cache_read(
                cache, segment->command->vmaddr + done, chunk, amount);
            if (status != MRC_OK) break;
            if (pwrite(fd, chunk, amount,
                       (off_t)(segment->new_fileoff + done)) != (ssize_t)amount) {
                status = mrc_status_from_errno(errno);
                break;
            }
            done += amount;
        }
    }
    free(chunk);
    close(fd);
    free(commands);
    return status;
}

static void closure_visit(const mom_shared_cache_t *cache, int image,
                          uint8_t *visited, uint64_t *entries,
                          size_t capacity, size_t *count) {
    if (image < 0 || (size_t)image >= cache->image_count || visited[image])
        return;
    visited[image] = 1;
    uint64_t local[128];
    size_t local_count = 0;
    int has_initializers =
        mom_shared_cache_initializers(cache, image, local, 128, &local_count) ==
        MRC_OK;
    int libsystem_bootstrap =
        strcmp(cache->images[image].path, "/usr/lib/libSystem.B.dylib") == 0;
    if (libsystem_bootstrap && has_initializers) {
        /* libSystem's LC_ROUTINES initializer must initialize atexit before
         * unrelated shared-cache constructors register handlers. */
        for (size_t i = 0; i < local_count; i++) {
            if (entries && *count < capacity) entries[*count] = local[i];
            (*count)++;
        }
    }
    for (uint64_t ordinal = 1;; ordinal++) {
        char dependency[1024];
        if (image_dependency(cache, (size_t)image, ordinal, dependency,
                             sizeof(dependency)) != MRC_OK)
            break;
        int dependency_index = mom_shared_cache_find_image(cache, dependency);
        if (dependency_index >= 0)
            closure_visit(cache, dependency_index, visited, entries, capacity,
                          count);
    }
    if (has_initializers && !libsystem_bootstrap) {
        for (size_t i = 0; i < local_count; i++) {
            if (entries && *count < capacity) entries[*count] = local[i];
            (*count)++;
        }
    }
}

mrc_status_t mom_shared_cache_initializer_closure(
    const mom_shared_cache_t *cache, int root_image, uint64_t *entries,
    size_t capacity, size_t *count) {
    if (!cache || !count || root_image < 0 ||
        (size_t)root_image >= cache->image_count)
        return MRC_ERR_INVALID;
    *count = 0;
    uint8_t *visited = calloc(cache->image_count, 1);
    if (!visited) return MRC_ERR_NOMEM;
    closure_visit(cache, root_image, visited, entries, capacity, count);
    free(visited);
    return MRC_OK;
}

mrc_status_t mom_shared_cache_write(mom_shared_cache_t *cache,
                                    uint64_t address, const void *buffer,
                                    size_t size) {
    if (!cache || !buffer || !cache->region_count) return MRC_ERR_INVALID;
    const uint8_t *input = buffer;
    while (size) {
        const mom_cache_mapping_t *mapping = NULL;
        if (!find_mapping(cache, address, &mapping)) return MRC_ERR_NOT_FOUND;
        uint64_t available = mapping->address + mapping->size - address;
        size_t chunk = available < size ? (size_t)available : size;
        uint64_t page = (uint64_t)getpagesize();
        uint64_t start = address & ~(page - 1);
        uint64_t end = (address + chunk + page - 1) & ~(page - 1);
        if (mprotect((void *)(uintptr_t)start, (size_t)(end - start),
                     PROT_READ | PROT_WRITE) != 0)
            return mrc_status_from_errno(errno);
        memcpy((void *)(uintptr_t)address, input, chunk);
        int restore = 0;
        if (mapping->initprot & 1) restore |= PROT_READ;
        if (mapping->initprot & 2) restore |= PROT_WRITE;
        if (mapping->initprot & 4) restore |= PROT_EXEC;
        mprotect((void *)(uintptr_t)start, (size_t)(end - start), restore);
        address += chunk;
        input += chunk;
        size -= chunk;
    }
    return MRC_OK;
}

static void closure_collect(const mom_shared_cache_t *cache, int image,
                            uint8_t *visited, int *images, size_t capacity,
                            size_t *count) {
    if (image < 0 || (size_t)image >= cache->image_count || visited[image])
        return;
    visited[image] = 1;
    for (uint64_t ordinal = 1;; ordinal++) {
        char dependency[1024];
        if (image_dependency(cache, (size_t)image, ordinal, dependency,
                             sizeof(dependency)) != MRC_OK)
            break;
        int dependency_index = mom_shared_cache_find_image(cache, dependency);
        if (dependency_index >= 0)
            closure_collect(cache, dependency_index, visited, images, capacity,
                            count);
    }
    if (*count < capacity) images[*count] = image;
    (*count)++;
}

mrc_status_t mom_shared_cache_setup_tls(mom_shared_cache_t *cache,
                                        mom_process_t *process, int root_image,
                                        size_t *module_count) {
    if (!cache || !process || !module_count || root_image < 0 ||
        (size_t)root_image >= cache->image_count || !cache->region_count)
        return MRC_ERR_INVALID;
    *module_count = 0;
    uint8_t *visited = calloc(cache->image_count, 1);
    int *images = calloc(cache->image_count, sizeof(int));
    if (!visited || !images) {
        free(visited);
        free(images);
        return MRC_ERR_NOMEM;
    }
    size_t image_total = 0;
    closure_collect(cache, root_image, visited, images, cache->image_count,
                    &image_total);
    free(visited);

    uint64_t tls_base = mom_process_tls_base(process);
    uint64_t tls_get_addr = 0;
    (void)mom_shared_cache_resolve(cache, "___tls_get_addr", &tls_get_addr,
                                   NULL);
    mrc_status_t result = MRC_OK;
    for (size_t n = 0; n < image_total && n < cache->image_count; n++) {
        int index = images[n];
        uint64_t base = cache->images[index].address;
        struct mach_header_64 header;
        if (mom_shared_cache_read(cache, base, &header, sizeof(header)) !=
                MRC_OK ||
            header.magic != MH_MAGIC_64)
            continue;
        uint8_t *commands = malloc(header.sizeofcmds);
        if (!commands) {
            result = MRC_ERR_NOMEM;
            break;
        }
        if (mom_shared_cache_read(cache, base + sizeof(header), commands,
                                  header.sizeofcmds) != MRC_OK) {
            free(commands);
            continue;
        }
        uint64_t module_size = 0;
        uint32_t offset = 0;
        for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
             c++) {
            const struct load_command *command =
                (const struct load_command *)(const void *)(commands + offset);
            if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
                break;
            if (command->cmd == LC_SEGMENT_64) {
                const struct segment_command_64 *segment =
                    (const struct segment_command_64 *)(const void *)command;
                for (uint32_t s = 0; s < segment->nsects; s++) {
                    const struct section_64 *section =
                        (const struct section_64 *)(const void *)(
                            (const uint8_t *)command + 72 + (size_t)s * 80);
                    uint32_t type = section->flags & 0xff;
                    if (type == S_THREAD_LOCAL_REGULAR ||
                        type == S_THREAD_LOCAL_ZEROFILL) {
                        module_size = (module_size + 15) & ~(uint64_t)15;
                        module_size += section->size;
                    }
                }
            }
            offset += command->cmdsize;
        }
        if (!module_size) {
            free(commands);
            continue;
        }
        module_size = (module_size + 15) & ~(uint64_t)15;
        uint64_t module_offset = 0;
        if (!mom_process_tls_alloc(process, module_size, 16, &module_offset)) {
            free(commands);
            result = MRC_ERR_NOMEM;
            break;
        }
        uint64_t cursor = 0;
        offset = 0;
        for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
             c++) {
            const struct load_command *command =
                (const struct load_command *)(const void *)(commands + offset);
            if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
                break;
            if (command->cmd == LC_SEGMENT_64) {
                const struct segment_command_64 *segment =
                    (const struct segment_command_64 *)(const void *)command;
                for (uint32_t s = 0; s < segment->nsects; s++) {
                    const struct section_64 *section =
                        (const struct section_64 *)(const void *)(
                            (const uint8_t *)command + 72 + (size_t)s * 80);
                    uint32_t type = section->flags & 0xff;
                    if (type == S_THREAD_LOCAL_REGULAR) {
                        cursor = (cursor + 15) & ~(uint64_t)15;
                        if (mom_shared_cache_read(
                                cache, section->addr,
                                (void *)(uintptr_t)(tls_base + module_offset +
                                                    cursor),
                                (size_t)section->size) != MRC_OK) {
                            result = MRC_ERR_FAULT;
                            break;
                        }
                        cursor += section->size;
                    } else if (type == S_THREAD_LOCAL_ZEROFILL) {
                        cursor = (cursor + 15) & ~(uint64_t)15;
                        cursor += section->size;
                    }
                }
            }
            offset += command->cmdsize;
        }
        offset = 0;
        for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
             c++) {
            const struct load_command *command =
                (const struct load_command *)(const void *)(commands + offset);
            if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
                break;
            if (command->cmd == LC_SEGMENT_64) {
                const struct segment_command_64 *segment =
                    (const struct segment_command_64 *)(const void *)command;
                for (uint32_t s = 0; s < segment->nsects; s++) {
                    const struct section_64 *section =
                        (const struct section_64 *)(const void *)(
                            (const uint8_t *)command + 72 + (size_t)s * 80);
                    if ((section->flags & 0xff) != S_THREAD_LOCAL_VARIABLES)
                        continue;
                    size_t descriptor_count = (size_t)(section->size / 24);
                    for (size_t d = 0; d < descriptor_count; d++) {
                        uint64_t descriptor = section->addr + d * 24;
                        uint64_t words[3] = {0, 0, 0};
                        if (mom_shared_cache_read(cache, descriptor, words,
                                                  24) != MRC_OK)
                            continue;
                        if (!words[0] && tls_get_addr) words[0] = tls_get_addr;
                        words[2] += module_offset;
                        if (mom_shared_cache_write(cache, descriptor, words,
                                                   24) != MRC_OK) {
                            result = MRC_ERR_FAULT;
                            break;
                        }
                    }
                }
            }
            offset += command->cmdsize;
        }
        free(commands);
        if (result != MRC_OK) break;
        (*module_count)++;
    }
    free(images);
    return result;
}

#define MOM_CHAINED_IMPORT 1
#define MOM_CHAINED_IMPORT_ADDEND 2
#define MOM_CHAINED_IMPORT_ADDEND64 3

typedef struct mom_chained_import {
    char *name;
    int64_t addend;
    int weak;
} mom_chained_import_t;

static uint16_t get16(const uint8_t *p) {
    uint16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static int translate_fileoff(const uint8_t *commands, uint32_t sizeofcmds,
                             uint64_t fileoff, uint64_t *address) {
    uint32_t offset = 0;
    while (offset + 8 <= sizeofcmds) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > sizeofcmds)
            break;
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment =
                (const struct segment_command_64 *)(const void *)command;
            if (fileoff >= segment->fileoff &&
                fileoff < segment->fileoff + segment->filesize) {
                *address = segment->vmaddr + (fileoff - segment->fileoff);
                return 1;
            }
        }
        offset += command->cmdsize;
    }
    return 0;
}

mrc_status_t mom_shared_cache_apply_fixups(mom_shared_cache_t *cache,
                                           int image_index,
                                           size_t *out_rebased,
                                           size_t *out_bound) {
    if (!cache || image_index < 0 ||
        (size_t)image_index >= cache->image_count || !cache->region_count)
        return MRC_ERR_INVALID;
    if (out_rebased) *out_rebased = 0;
    if (out_bound) *out_bound = 0;
    uint64_t base = cache->images[image_index].address;
    struct mach_header_64 header;
    mrc_status_t status =
        mom_shared_cache_read(cache, base, &header, sizeof(header));
    if (status != MRC_OK || header.magic != MH_MAGIC_64)
        return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, base + sizeof(header), commands,
                                   header.sizeofcmds);
    if (status != MRC_OK) {
        free(commands);
        return status;
    }

    uint64_t fixups_addr = 0;
    uint32_t fixups_size = 0;
    uint32_t offset = 0;
    for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
         c++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_DYLD_CHAINED_FIXUPS) {
            const struct linkedit_data_command *data =
                (const struct linkedit_data_command *)(const void *)command;
            if (data->datasize &&
                translate_fileoff(commands, header.sizeofcmds, data->dataoff,
                                  &fixups_addr))
                fixups_size = data->datasize;
        }
        offset += command->cmdsize;
    }
    free(commands);
    if (!fixups_size) return MRC_ERR_NOT_FOUND;

    uint8_t *blob = malloc(fixups_size);
    if (!blob) return MRC_ERR_NOMEM;
    status = mom_shared_cache_read(cache, fixups_addr, blob, fixups_size);
    if (status != MRC_OK) {
        free(blob);
        return status;
    }
    uint32_t starts_offset = get32(blob + 4);
    uint32_t imports_offset = get32(blob + 8);
    uint32_t symbols_offset = get32(blob + 12);
    uint32_t imports_count = get32(blob + 16);
    uint32_t imports_format = get32(blob + 20);
    uint32_t symbols_format = get32(blob + 24);
    if (symbols_format != 0 || starts_offset >= fixups_size ||
        imports_offset >= fixups_size || symbols_offset >= fixups_size) {
        free(blob);
        return MRC_ERR_UNSUPPORTED;
    }
    size_t stride = imports_format == MOM_CHAINED_IMPORT        ? 4
                    : imports_format == MOM_CHAINED_IMPORT_ADDEND ? 8
                    : imports_format == MOM_CHAINED_IMPORT_ADDEND64 ? 16
                                                                    : 0;
    if (!stride ||
        (uint64_t)imports_offset + (uint64_t)imports_count * stride >
            fixups_size) {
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
            uint32_t raw = get32(entry);
            imports[i].weak = (raw >> 8) & 1;
            name_offset = raw >> 9;
        } else if (imports_format == MOM_CHAINED_IMPORT_ADDEND) {
            uint32_t raw = get32(entry);
            imports[i].weak = (raw >> 8) & 1;
            name_offset = (raw >> 9) & 0x7fffff;
            addend = (int32_t)get32(entry + 4);
        } else {
            uint64_t raw = get64(entry);
            imports[i].weak = (raw >> 16) & 1;
            name_offset = (uint32_t)(raw >> 32);
            addend = (int64_t)get64(entry + 8);
        }
        uint64_t name_at = (uint64_t)symbols_offset + name_offset;
        if (name_at >= fixups_size ||
            !memchr(blob + name_at, '\0', fixups_size - name_at)) {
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
        segment_count = get32(blob + starts_offset);
        if ((uint64_t)starts_offset + 4 + (uint64_t)segment_count * 4 >
            fixups_size)
            status = MRC_ERR_INVALID;
    }
    size_t rebased = 0, bound = 0;
    for (uint32_t segment = 0;
         status == MRC_OK && segment < segment_count; segment++) {
        uint32_t info_offset =
            get32(blob + starts_offset + 4 + (size_t)segment * 4);
        if (!info_offset) continue;
        uint64_t info_at = (uint64_t)starts_offset + info_offset;
        if (info_at + 22 > fixups_size) {
            status = MRC_ERR_INVALID;
            break;
        }
        const uint8_t *info = blob + info_at;
        uint16_t page_size = get16(info + 4);
        uint16_t pointer_format = get16(info + 6);
        uint64_t segment_offset = get64(info + 8);
        uint16_t page_count = get16(info + 20);
        if (info_at + 22 + (uint64_t)page_count * 2 > fixups_size) {
            status = MRC_ERR_INVALID;
            break;
        }
        if (pointer_format != 2 && pointer_format != 6) continue;
        for (uint16_t page = 0; page < page_count && status == MRC_OK; page++) {
            uint16_t page_start = get16(info + 22 + (size_t)page * 2);
            if (page_start == 0xffff) continue;
            uint64_t chain = page_start;
            for (;;) {
                uint64_t address = base + segment_offset +
                                   (uint64_t)page * page_size + chain;
                uint64_t raw = 0;
                if (mom_shared_cache_read(cache, address, &raw, 8) != MRC_OK) {
                    status = MRC_ERR_FAULT;
                    break;
                }
                int is_bind = (int)(raw >> 63);
                uint32_t next = (uint32_t)((raw >> 51) & 0xfff);
                uint64_t replacement = 0;
                if (is_bind) {
                    uint32_t ordinal = (uint32_t)(raw & 0xffffff);
                    int8_t pointer_addend = (int8_t)((raw >> 24) & 0xff);
                    if (ordinal >= imports_count) {
                        status = MRC_ERR_INVALID;
                        break;
                    }
                    uint64_t target = 0;
                    if (mom_shared_cache_resolve(cache, imports[ordinal].name,
                                                 &target, NULL) != MRC_OK) {
                        if (imports[ordinal].weak) {
                            target = 0;
                        } else if (!strcmp(imports[ordinal].name,
                                           "dyld_stub_binder")) {
                            if (next) chain += (uint64_t)next * 4;
                            continue;
                        } else {
                            status = MRC_ERR_NOT_FOUND;
                            break;
                        }
                    }
                    replacement = target + (uint64_t)(imports[ordinal].addend +
                                                      pointer_addend);
                    bound++;
                } else {
                    uint64_t target = raw & UINT64_C(0xfffffffff);
                    uint64_t high8 = (raw >> 36) & 0xff;
                    if (pointer_format == 2) target |= high8 << 56;
                    else target += base;
                    replacement = target; /* cache is unslid */
                    rebased++;
                }
                if (mom_shared_cache_write(cache, address, &replacement, 8) !=
                    MRC_OK) {
                    status = MRC_ERR_FAULT;
                    break;
                }
                if (!next) break;
                chain += (uint64_t)next * 4;
            }
        }
    }
    for (uint32_t i = 0; i < imports_count; i++) free(imports[i].name);
    free(imports);
    free(blob);
    if (out_rebased) *out_rebased = rebased;
    if (out_bound) *out_bound = bound;
    return status;
}

static size_t apply_slide_chain(uint64_t page_address, uint64_t page_offset,
                               uint64_t delta_mask, uint64_t delta_shift,
                               uint64_t value_mask, uint64_t value_add) {
    size_t applied = 0;
    for (;;) {
        uint64_t *location =
            (uint64_t *)(uintptr_t)(page_address + page_offset);
        uint64_t raw = *location;
        uint64_t delta = (raw & delta_mask) >> delta_shift;
        uint64_t new_value = raw & value_mask;
        if (new_value) new_value += value_add; /* cache slide is 0 here */
        *location = new_value;
        applied++;
        if (!delta) break;
        page_offset += delta;
    }
    return applied;
}

mrc_status_t mom_shared_cache_apply_slide_fixups(mom_shared_cache_t *cache) {
    if (!cache || !cache->region_count) return MRC_ERR_INVALID;
    size_t total = 0;
    for (size_t f = 0; f < cache->file_count; f++) {
        mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            mom_cache_mapping_t *mapping = &file->mappings[m];
            if (!mapping->slide_file_size) continue;
            if (mapping->slide_file_offset > file->size ||
                mapping->slide_file_size >
                    file->size - mapping->slide_file_offset)
                continue;
            const uint8_t *slide = file->data + mapping->slide_file_offset;
            if (get32(slide) != 2) continue; /* only slide-info v2 here */
            uint32_t page_size = get32(slide + 4);
            uint32_t starts_offset = get32(slide + 8);
            uint32_t starts_count = get32(slide + 12);
            uint32_t extras_offset = get32(slide + 16);
            uint32_t extras_count = get32(slide + 20);
            uint64_t delta_mask = get64(slide + 24);
            uint64_t value_add = get64(slide + 32);
            if (!page_size || !delta_mask ||
                (uint64_t)starts_offset + (uint64_t)starts_count * 2 >
                    mapping->slide_file_size ||
                (uint64_t)extras_offset + (uint64_t)extras_count * 2 >
                    mapping->slide_file_size)
                continue;
            uint64_t delta_shift = (uint64_t)__builtin_ctzll(delta_mask) - 2;
            uint64_t value_mask = ~delta_mask;
            const uint16_t *starts = (const uint16_t *)(slide + starts_offset);
            const uint16_t *extras = (const uint16_t *)(slide + extras_offset);

            int restore = 0;
            if (mapping->initprot & 1) restore |= PROT_READ;
            if (mapping->initprot & 2) restore |= PROT_WRITE;
            if (mapping->initprot & 4) restore |= PROT_EXEC;
            if (mprotect((void *)(uintptr_t)mapping->address,
                         (size_t)mapping->size,
                         PROT_READ | PROT_WRITE) != 0)
                continue;
            uint64_t page_limit = mapping->size / page_size;
            for (uint32_t page = 0; page < starts_count && page < page_limit;
                 page++) {
                uint16_t start = starts[page];
                if (start & 0x4000) continue;
                uint64_t page_address = mapping->address + (uint64_t)page * page_size;
                if (start & 0x8000) {
                    if (!extras_count) continue;
                    for (uint32_t index = start & 0x3fff;; index++) {
                        if (index >= extras_count) break;
                        uint16_t extra = extras[index];
                        total += apply_slide_chain(
                            page_address, (uint64_t)(extra & 0x3fff) * 4,
                            delta_mask, delta_shift, value_mask, value_add);
                        if (extra & 0x8000) break;
                    }
                } else {
                    total += apply_slide_chain(
                        page_address, (uint64_t)start * 4, delta_mask,
                        delta_shift, value_mask, value_add);
                }
            }
            mprotect((void *)(uintptr_t)mapping->address,
                     (size_t)mapping->size, restore);
        }
    }
    MRC_LOGD("cache", "slide fixups applied=%zu", total);
    return MRC_OK;
}

typedef struct mom_nearest_symbol {
    uint64_t target;
    uint64_t address;
    char name[512];
} mom_nearest_symbol_t;

static void trie_nearest(const uint8_t *trie, size_t size, size_t node,
                         const char *prefix, mom_nearest_symbol_t *state,
                         int depth) {
    if (depth > 128 || node >= size) return;
    size_t offset = node;
    uint64_t terminal_size = 0;
    if (read_uleb(trie, size, &offset, &terminal_size)) return;
    size_t terminal_start = offset;
    if (terminal_size) {
        size_t payload = offset;
        uint64_t flags = 0;
        if (read_uleb(trie, size, &payload, &flags)) return;
        if (!(flags & 0x08)) {
            uint64_t value = 0;
            if (read_uleb(trie, size, &payload, &value)) return;
            uint64_t address = value;
            if (address <= state->target && address >= state->address) {
                state->address = address;
                snprintf(state->name, sizeof(state->name), "%s", prefix);
            }
            if (flags & 0x10) {
                uint64_t resolver = 0;
                if (read_uleb(trie, size, &payload, &resolver)) return;
            }
        }
        offset = terminal_start + (size_t)terminal_size;
        if (offset > size) return;
    }
    if (offset >= size) return;
    uint8_t children = trie[offset++];
    for (uint8_t child = 0; child < children; child++) {
        char edge[512];
        if (read_cstring(trie, size, &offset, edge, sizeof(edge))) return;
        uint64_t child_node = 0;
        if (read_uleb(trie, size, &offset, &child_node)) return;
        char next[1024];
        int written = snprintf(next, sizeof(next), "%s%s", prefix, edge);
        if (written <= 0 || (size_t)written >= sizeof(next)) return;
        trie_nearest(trie, size, (size_t)child_node, next, state, depth + 1);
    }
}

mrc_status_t mom_shared_cache_symbolize(const mom_shared_cache_t *cache,
                                        uint64_t address, char *name,
                                        size_t name_capacity,
                                        uint64_t *symbol_address,
                                        uint64_t *function_start) {
    if (!cache || !name || !name_capacity) return MRC_ERR_INVALID;
    name[0] = '\0';
    if (symbol_address) *symbol_address = 0;
    if (function_start) *function_start = 0;

    int image_index = -1;
    uint64_t image_base = 0;
    for (size_t i = 0; i < cache->image_count && image_index < 0; i++) {
        uint64_t base = cache->images[i].address;
        struct mach_header_64 header;
        if (mom_shared_cache_read(cache, base, &header, sizeof(header)) != MRC_OK ||
            header.magic != MH_MAGIC_64)
            continue;
        uint8_t *commands = malloc(header.sizeofcmds);
        if (!commands) return MRC_ERR_NOMEM;
        int found = 0;
        if (mom_shared_cache_read(cache, base + sizeof(header), commands,
                                  header.sizeofcmds) == MRC_OK) {
            uint32_t offset = 0;
            for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
                 c++) {
                const struct load_command *command =
                    (const struct load_command *)(const void *)(commands + offset);
                if (command->cmdsize < 8 ||
                    offset + command->cmdsize > header.sizeofcmds)
                    break;
                if (command->cmd == LC_SEGMENT_64) {
                    const struct segment_command_64 *segment =
                        (const struct segment_command_64 *)(const void *)command;
                    if (address >= segment->vmaddr &&
                        address < segment->vmaddr + segment->vmsize)
                        found = 1;
                }
                offset += command->cmdsize;
            }
        }
        free(commands);
        if (found) {
            image_index = (int)i;
            image_base = base;
        }
    }
    if (image_index < 0) return MRC_ERR_NOT_FOUND;

    struct mach_header_64 header;
    if (mom_shared_cache_read(cache, image_base, &header, sizeof(header)) != MRC_OK)
        return MRC_ERR_INVALID;
    uint8_t *commands = malloc(header.sizeofcmds);
    if (!commands) return MRC_ERR_NOMEM;
    if (mom_shared_cache_read(cache, image_base + sizeof(header), commands,
                              header.sizeofcmds) != MRC_OK) {
        free(commands);
        return MRC_ERR_INVALID;
    }

    uint64_t exports_addr = 0;
    uint32_t exports_size = 0;
    uint64_t starts_addr = 0;
    uint32_t starts_size = 0;
    uint32_t offset = 0;
    for (uint32_t c = 0; c < header.ncmds && offset + 8 <= header.sizeofcmds;
         c++) {
        const struct load_command *command =
            (const struct load_command *)(const void *)(commands + offset);
        if (command->cmdsize < 8 || offset + command->cmdsize > header.sizeofcmds)
            break;
        if (command->cmd == LC_DYLD_EXPORTS_TRIE) {
            const struct linkedit_data_command *data =
                (const struct linkedit_data_command *)(const void *)command;
            uint64_t translated = 0;
            if (translate_fileoff(commands, header.sizeofcmds, data->dataoff,
                                  &translated)) {
                exports_addr = translated;
                exports_size = data->datasize;
            }
        } else if (command->cmd == LC_FUNCTION_STARTS) {
            const struct linkedit_data_command *data =
                (const struct linkedit_data_command *)(const void *)command;
            uint64_t translated = 0;
            if (translate_fileoff(commands, header.sizeofcmds, data->dataoff,
                                  &translated)) {
                starts_addr = translated;
                starts_size = data->datasize;
            }
        }
        offset += command->cmdsize;
    }
    free(commands);

    if (exports_size) {
        uint8_t *trie = malloc(exports_size);
        if (trie) {
            if (mom_shared_cache_read(cache, exports_addr, trie, exports_size) ==
                MRC_OK) {
                mom_nearest_symbol_t state = {.target = address - image_base,
                                              .address = 0};
                trie_nearest(trie, exports_size, 0, "", &state, 0);
                if (state.address && state.name[0]) {
                    snprintf(name, name_capacity, "%s", state.name);
                    if (symbol_address) *symbol_address = image_base + state.address;
                }
            }
            free(trie);
        }
    }

    if (starts_size) {
        uint8_t *starts = malloc(starts_size);
        if (starts && mom_shared_cache_read(cache, starts_addr, starts,
                                           starts_size) == MRC_OK) {
            size_t cursor = 0;
            uint64_t current = image_base;
            uint64_t best = 0;
            while (cursor < starts_size) {
                uint64_t delta = 0;
                if (read_uleb(starts, starts_size, &cursor, &delta)) break;
                if (!delta) break;
                current += delta;
                if (current <= address && current >= best) best = current;
            }
            if (function_start) *function_start = best;
            if (!name[0] && best)
                snprintf(name, name_capacity, "%s+%#llx",
                         cache->images[image_index].path,
                         (unsigned long long)(address - best));
        }
        free(starts);
    }
    return MRC_OK;
}

mrc_status_t mom_shared_cache_find_string(const mom_shared_cache_t *cache,
                                          const char *needle,
                                          uint64_t *address) {
    if (!cache || !needle || !address || !*needle) return MRC_ERR_INVALID;
    size_t needle_length = strlen(needle);
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        const uint8_t *data = file->data;
        size_t size = file->size;
        size_t cursor = 0;
        while (cursor + needle_length <= size) {
            const uint8_t *hit = memchr(data + cursor, needle[0],
                                        size - cursor - needle_length + 1);
            if (!hit) break;
            size_t at = (size_t)(hit - data);
            if (!memcmp(data + at, needle, needle_length)) {
                for (uint32_t m = 0; m < file->mapping_count; m++) {
                    const mom_cache_mapping_t *mapping = &file->mappings[m];
                    if (at >= mapping->file_offset &&
                        at + needle_length <=
                            mapping->file_offset + mapping->size) {
                        *address = mapping->address + (at - mapping->file_offset);
                        return MRC_OK;
                    }
                }
            }
            cursor = at + 1;
        }
    }
    return MRC_ERR_NOT_FOUND;
}

size_t mom_shared_cache_xrefs(const mom_shared_cache_t *cache,
                              uint64_t target, uint64_t *hits,
                              size_t capacity) {
    if (!cache || !target) return 0;
    size_t count = 0;
    for (size_t f = 0; f < cache->file_count; f++) {
        const mom_cache_file_t *file = &cache->files[f];
        for (uint32_t m = 0; m < file->mapping_count; m++) {
            const mom_cache_mapping_t *mapping = &file->mappings[m];
            if (!(mapping->initprot & 4) || !mapping->size) continue;
            const uint8_t *base = file->data + mapping->file_offset;
            uint64_t size = mapping->size;
            for (uint64_t i = 1; i + 4 <= size; i++) {
                if ((base[i - 1] & 0xc7) != 0x05) continue;
                int32_t displacement;
                memcpy(&displacement, base + i, sizeof(displacement));
                uint64_t next = mapping->address + i + 4;
                if (next + (int64_t)displacement != target) continue;
                if (hits && count < capacity) hits[count] = mapping->address + i;
                count++;
            }
            for (uint64_t i = 2; i + 8 <= size; i++) {
                if ((base[i - 2] != 0x48 && base[i - 2] != 0x49) ||
                    base[i - 1] < 0xb8 || base[i - 1] > 0xbf)
                    continue;
                uint64_t immediate;
                memcpy(&immediate, base + i, sizeof(immediate));
                if (immediate != target) continue;
                if (hits && count < capacity) hits[count] = mapping->address + i;
                count++;
            }
        }
    }
    return count;
}
