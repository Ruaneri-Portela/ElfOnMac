#include "mom/macho.h"

#include <mach-o/fat.h>
#include <mach-o/loader.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct mom_macho {
    uint8_t *data;
    size_t size;
    char *path;
    uint64_t slice_offset;
    uint64_t slice_size;
    int fat;
    int is_64;
    int big_endian;
    uint32_t cpu_type;
    uint32_t cpu_subtype;
    uint32_t file_type;
    uint32_t platform;
    mom_segment_t *segments;
    size_t segment_count;
    size_t segment_capacity;
    mom_section_t *sections;
    size_t section_count;
    size_t section_capacity;
    char **dylibs;
    char *install_name;
    size_t dylib_count;
    size_t dylib_capacity;
    char *dylinker;
    uint64_t entry_offset;
    int has_lc_main;
    uint64_t thread_entry;
    int has_thread_entry;
    uint64_t symoff;
    uint32_t nsyms;
    uint64_t stroff;
    uint32_t strsize;
    int has_symtab;
    uint32_t indirectsymoff;
    uint32_t nindirectsyms;
    uint32_t extreloff, nextrel;
    uint32_t locreloff, nlocrel;
    uint64_t chained_offset;
    uint32_t chained_size;
    int has_chained;
    const uint8_t *rebase;
    uint32_t rebase_size;
    const uint8_t *bind;
    uint32_t bind_size;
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

static uint32_t get32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t get64be(const uint8_t *p) {
    return ((uint64_t)get32be(p) << 32) | get32be(p + 4);
}

static uint32_t image32(const mom_macho_t *image, const uint8_t *p) {
    return image->big_endian ? get32be(p) : get32(p);
}

static uint64_t image64(const mom_macho_t *image, const uint8_t *p) {
    return image->big_endian ? get64be(p) : get64(p);
}

static int span_ok(uint64_t offset, uint64_t length, uint64_t total) {
    return offset <= total && length <= total - offset;
}

static void copy_name(char out[17], const uint8_t *source) {
    memcpy(out, source, 16);
    out[16] = '\0';
}

const char *mom_macho_cpu_name(uint32_t cpu_type) {
    switch (cpu_type) {
    case MOM_CPU_TYPE_X86_64: return "x86_64";
    case MOM_CPU_TYPE_I386: return "i386";
    case MOM_CPU_TYPE_POWERPC: return "ppc";
    case MOM_CPU_TYPE_POWERPC64: return "ppc64";
    case MOM_CPU_TYPE_ARM64: return "arm64";
    default: return "unknown";
    }
}

static int host_cpu_type(void) {
#if defined(__aarch64__) || defined(__arm64__)
    return MOM_CPU_TYPE_ARM64;
#elif defined(__x86_64__)
    return MOM_CPU_TYPE_X86_64;
#else
    return MOM_CPU_TYPE_I386;
#endif
}

static mrc_status_t add_segment(mom_macho_t *image, const mom_segment_t *segment) {
    if (image->segment_count == image->segment_capacity) {
        size_t capacity = image->segment_capacity ? image->segment_capacity * 2 : 8;
        mom_segment_t *grown = realloc(image->segments,
                                       capacity * sizeof(*image->segments));
        if (!grown) return MRC_ERR_NOMEM;
        image->segments = grown;
        image->segment_capacity = capacity;
    }
    image->segments[image->segment_count++] = *segment;
    return MRC_OK;
}

static mrc_status_t add_section(mom_macho_t *image,
                                const mom_section_t *section) {
    if (image->section_count == image->section_capacity) {
        size_t capacity = image->section_capacity ? image->section_capacity * 2 : 16;
        mom_section_t *grown =
            realloc(image->sections, capacity * sizeof(*image->sections));
        if (!grown) return MRC_ERR_NOMEM;
        image->sections = grown;
        image->section_capacity = capacity;
    }
    image->sections[image->section_count++] = *section;
    return MRC_OK;
}

static mrc_status_t add_dylib(mom_macho_t *image, const char *name) {
    if (image->dylib_count == image->dylib_capacity) {
        size_t capacity = image->dylib_capacity ? image->dylib_capacity * 2 : 8;
        char **grown = realloc(image->dylibs, capacity * sizeof(*image->dylibs));
        if (!grown) return MRC_ERR_NOMEM;
        image->dylibs = grown;
        image->dylib_capacity = capacity;
    }
    char *copy = strdup(name);
    if (!copy) return MRC_ERR_NOMEM;
    image->dylibs[image->dylib_count++] = copy;
    return MRC_OK;
}

static int dylib_command(uint32_t cmd) {
    switch (cmd) {
    case LC_LOAD_DYLIB:
    case LC_LOAD_WEAK_DYLIB:
    case LC_REEXPORT_DYLIB:
    case LC_LAZY_LOAD_DYLIB:
    case LC_LOAD_UPWARD_DYLIB:
        return 1;
    default:
        return 0;
    }
}

static mrc_status_t parse_thread_entry(mom_macho_t *image, const uint8_t *cmd,
                                       uint32_t cmdsize) {
    if (cmdsize < 16) return MRC_ERR_INVALID;
    uint32_t flavor = image32(image, cmd + 8);
    uint32_t count = image32(image, cmd + 12);
    uint64_t state_words = (uint64_t)count * 4;
    if (state_words > cmdsize - 16) return MRC_ERR_INVALID;
    const uint8_t *state = cmd + 16;
    if (image->cpu_type == MOM_CPU_TYPE_X86_64 && flavor == 4 &&
        state_words >= 21 * 8) {
        image->thread_entry = image64(image, state + 16 * 8); /* rip */
        image->has_thread_entry = 1;
    } else if (image->cpu_type == MOM_CPU_TYPE_I386 && flavor == 1 &&
               state_words >= 16 * 4) {
        image->thread_entry = image32(image, state + 10 * 4); /* eip */
        image->has_thread_entry = 1;
    } else if (image->cpu_type == MOM_CPU_TYPE_POWERPC && flavor == 1 &&
               state_words >= 40 * 4) {
        image->thread_entry = image32(image, state); /* srr0 */
        image->has_thread_entry = 1;
    } else if (image->cpu_type == MOM_CPU_TYPE_POWERPC64 && flavor == 5 &&
               state_words >= 76 * 4) {
        image->thread_entry = image64(image, state); /* srr0 */
        image->has_thread_entry = 1;
    } else if (image->cpu_type == MOM_CPU_TYPE_ARM64 && flavor == 6 &&
               state_words >= 34 * 8) {
        image->thread_entry = image64(image, state + 32 * 8); /* pc */
        image->has_thread_entry = 1;
    }
    return MRC_OK;
}

static mrc_status_t parse_thin(mom_macho_t *image) {
    const uint8_t *data = image->data + image->slice_offset;
    size_t size = (size_t)image->slice_size;
    if (size < 28) return MRC_ERR_INVALID;

    uint32_t magic = get32(data);
    int is_64;
    if (magic == MH_MAGIC) is_64 = 0;
    else if (magic == MH_MAGIC_64) is_64 = 1;
    else if (magic == MH_CIGAM) { is_64 = 0; image->big_endian = 1; }
    else if (magic == MH_CIGAM_64) { is_64 = 1; image->big_endian = 1; }
    else return MRC_ERR_INVALID;
    image->is_64 = is_64;

    size_t header_size = is_64 ? 32 : 28;
    if (size < header_size) return MRC_ERR_INVALID;
    image->cpu_type = image32(image, data + 4);
    if (image->big_endian != (image->cpu_type == MOM_CPU_TYPE_POWERPC ||
                              image->cpu_type == MOM_CPU_TYPE_POWERPC64) ||
        (image->cpu_type == MOM_CPU_TYPE_POWERPC && is_64) ||
        (image->cpu_type == MOM_CPU_TYPE_POWERPC64 && !is_64))
        return MRC_ERR_UNSUPPORTED;
    image->cpu_subtype = image32(image, data + 8) & MOM_CPU_SUBTYPE_MASK;
    image->file_type = image32(image, data + 12);
    uint32_t ncmds = image32(image, data + 16);
    uint32_t sizeofcmds = image32(image, data + 20);
    if (sizeofcmds > size - header_size) return MRC_ERR_INVALID;
    if (ncmds > sizeofcmds / 8) return MRC_ERR_INVALID;

    uint64_t cursor = header_size;
    uint64_t commands_end = header_size + sizeofcmds;
    for (uint32_t i = 0; i < ncmds; i++) {
        if (cursor + 8 > commands_end) return MRC_ERR_INVALID;
        const uint8_t *cmd = data + cursor;
        uint32_t command = image32(image, cmd);
        uint32_t cmdsize = image32(image, cmd + 4);
        if (cmdsize < 8 || (cmdsize & 3) || cursor + cmdsize > commands_end)
            return MRC_ERR_INVALID;

        if (command == LC_SEGMENT && !is_64) {
            if (cmdsize < 56) return MRC_ERR_INVALID;
            uint32_t nsects = image32(image, cmd + 48);
            if ((uint64_t)nsects * 68 > cmdsize - 56) return MRC_ERR_INVALID;
            mom_segment_t segment = {0};
            copy_name(segment.name, cmd + 8);
            segment.vmaddr = image32(image, cmd + 24);
            segment.vmsize = image32(image, cmd + 28);
            segment.fileoff = image32(image, cmd + 32);
            segment.filesize = image32(image, cmd + 36);
            segment.maxprot = image32(image, cmd + 40);
            segment.initprot = image32(image, cmd + 44);
            segment.nsects = nsects;
            segment.flags = image32(image, cmd + 52);
            if (!span_ok(segment.fileoff, segment.filesize, size) ||
                segment.vmaddr + segment.vmsize < segment.vmaddr)
                return MRC_ERR_INVALID;
            mrc_status_t status = add_segment(image, &segment);
            if (status != MRC_OK) return status;
            for (uint32_t s = 0; s < nsects; s++) {
                const uint8_t *raw = cmd + 56 + (uint64_t)s * 68;
                mom_section_t section = {0};
                copy_name(section.name, raw);
                copy_name(section.segment, raw + 16);
                section.address = image32(image, raw + 32);
                section.size = image32(image, raw + 36);
                section.offset = image32(image, raw + 40);
                section.flags = image32(image, raw + 56);
                section.reserved1 = image32(image, raw + 60);
                section.reserved2 = image32(image, raw + 64);
                status = add_section(image, &section);
                if (status != MRC_OK) return status;
            }
        } else if (command == LC_SEGMENT_64 && is_64) {
            if (cmdsize < 72) return MRC_ERR_INVALID;
            uint32_t nsects = image32(image, cmd + 64);
            if ((uint64_t)nsects * 80 > cmdsize - 72) return MRC_ERR_INVALID;
            mom_segment_t segment = {0};
            copy_name(segment.name, cmd + 8);
            segment.vmaddr = image64(image, cmd + 24);
            segment.vmsize = image64(image, cmd + 32);
            segment.fileoff = image64(image, cmd + 40);
            segment.filesize = image64(image, cmd + 48);
            segment.maxprot = image32(image, cmd + 56);
            segment.initprot = image32(image, cmd + 60);
            segment.nsects = nsects;
            segment.flags = image32(image, cmd + 68);
            if (!span_ok(segment.fileoff, segment.filesize, size) ||
                segment.vmaddr + segment.vmsize < segment.vmaddr)
                return MRC_ERR_INVALID;
            mrc_status_t status = add_segment(image, &segment);
            if (status != MRC_OK) return status;
            for (uint32_t s = 0; s < nsects; s++) {
                const uint8_t *raw = cmd + 72 + (uint64_t)s * 80;
                mom_section_t section = {0};
                copy_name(section.name, raw);
                copy_name(section.segment, raw + 16);
                section.address = image64(image, raw + 32);
                section.size = image64(image, raw + 40);
                section.offset = image32(image, raw + 48);
                section.flags = image32(image, raw + 64);
                section.reserved1 = image32(image, raw + 68);
                section.reserved2 = image32(image, raw + 72);
                status = add_section(image, &section);
                if (status != MRC_OK) return status;
            }
        } else if (command == LC_ID_DYLIB || dylib_command(command)) {
            if (cmdsize < 24) return MRC_ERR_INVALID;
            uint32_t name_offset = image32(image, cmd + 8);
            if (name_offset >= cmdsize) return MRC_ERR_INVALID;
            const char *name = (const char *)(cmd + name_offset);
            if (!memchr(name, '\0', cmdsize - name_offset)) return MRC_ERR_INVALID;
            if (command == LC_ID_DYLIB) {
                if (image->install_name || name_offset < 24) return MRC_ERR_INVALID;
                image->install_name = strdup(name);
                if (!image->install_name) return MRC_ERR_NOMEM;
            } else {
                mrc_status_t status = add_dylib(image, name);
                if (status != MRC_OK) return status;
            }
        } else if (command == LC_LOAD_DYLINKER) {
            if (cmdsize < 12) return MRC_ERR_INVALID;
            uint32_t name_offset = image32(image, cmd + 8);
            if (name_offset >= cmdsize) return MRC_ERR_INVALID;
            const char *name = (const char *)(cmd + name_offset);
            if (!memchr(name, '\0', cmdsize - name_offset)) return MRC_ERR_INVALID;
            free(image->dylinker);
            image->dylinker = strdup(name);
            if (!image->dylinker) return MRC_ERR_NOMEM;
        } else if (command == LC_SYMTAB) {
            if (cmdsize < 24) return MRC_ERR_INVALID;
            uint64_t symoff = image32(image, cmd + 8);
            uint32_t nsyms = image32(image, cmd + 12);
            uint64_t stroff = image32(image, cmd + 16);
            uint32_t strsize = image32(image, cmd + 20);
            uint64_t entry_size = is_64 ? 16 : 12;
            if (!span_ok(symoff, (uint64_t)nsyms * entry_size, size) ||
                !span_ok(stroff, strsize, size))
                return MRC_ERR_INVALID;
            image->symoff = symoff;
            image->nsyms = nsyms;
            image->stroff = stroff;
            image->strsize = strsize;
            image->has_symtab = 1;
        } else if (command == LC_DYSYMTAB) {
            if (cmdsize < 80) return MRC_ERR_INVALID;
            uint32_t indirectsymoff = image32(image, cmd + 56);
            uint32_t nindirectsyms = image32(image, cmd + 60);
            if (!span_ok(indirectsymoff, (uint64_t)nindirectsyms * 4, size))
                return MRC_ERR_INVALID;
            image->indirectsymoff = indirectsymoff;
            image->nindirectsyms = nindirectsyms;
            image->extreloff = image32(image, cmd + 64);
            image->nextrel = image32(image, cmd + 68);
            image->locreloff = image32(image, cmd + 72);
            image->nlocrel = image32(image, cmd + 76);
            if (!span_ok(image->locreloff, (uint64_t)image->nlocrel * 8, size))
                return MRC_ERR_INVALID;
            if (!span_ok(image->extreloff, (uint64_t)image->nextrel * 8, size))
                return MRC_ERR_INVALID;
        } else if (command == LC_DYLD_INFO || command == LC_DYLD_INFO_ONLY) {
            if (cmdsize < 48) return MRC_ERR_INVALID;
            uint32_t offset = image32(image, cmd + 8);
            uint32_t length = image32(image, cmd + 12);
            if (!span_ok(offset, length, size)) return MRC_ERR_INVALID;
            image->rebase = image->data + image->slice_offset + offset;
            image->rebase_size = length;
            offset = image32(image, cmd + 16);
            length = image32(image, cmd + 20);
            if (!span_ok(offset, length, size)) return MRC_ERR_INVALID;
            image->bind = image->data + image->slice_offset + offset;
            image->bind_size = length;
        } else if (command == LC_DYLD_CHAINED_FIXUPS) {
            if (cmdsize < 16) return MRC_ERR_INVALID;
            uint32_t dataoff = image32(image, cmd + 8);
            uint32_t datasize = image32(image, cmd + 12);
            if (!span_ok(dataoff, datasize, size)) return MRC_ERR_INVALID;
            image->chained_offset = dataoff;
            image->chained_size = datasize;
            image->has_chained = 1;
        } else if (command == LC_MAIN) {
            if (cmdsize < 24) return MRC_ERR_INVALID;
            image->entry_offset = image64(image, cmd + 8);
            image->has_lc_main = 1;
        } else if (command == LC_UNIXTHREAD) {
            mrc_status_t status = parse_thread_entry(image, cmd, cmdsize);
            if (status != MRC_OK) return status;
        } else if (command == LC_BUILD_VERSION) {
            if (cmdsize < 24) return MRC_ERR_INVALID;
            uint32_t tools = image32(image, cmd + 20);
            if ((uint64_t)tools * 8 > cmdsize - 24) return MRC_ERR_INVALID;
            image->platform = image32(image, cmd + 8);
        } else if (command == LC_VERSION_MIN_MACOSX) {
            if (image->platform == 0) image->platform = 1; /* PLATFORM_MACOS */
        }
        cursor += cmdsize;
    }
    if (cursor != commands_end && image->file_type != MH_OBJECT)
        return MRC_ERR_INVALID;
    if (image->segment_count == 0 && image->file_type != MH_OBJECT)
        return MRC_ERR_INVALID;
    return MRC_OK;
}

static mrc_status_t select_slice(const mom_macho_t *image,
                                 const mom_macho_options_t *options,
                                 uint64_t *out_offset, uint64_t *out_size) {
    const uint8_t *data = image->data;
    uint32_t nfat = get32be(data + 4);
    if (nfat == 0 || nfat > 64) return MRC_ERR_INVALID;
    uint32_t fat_magic = get32be(data);
    int fat64 = fat_magic == FAT_MAGIC_64;
    uint64_t entry_size = fat64 ? 32 : 20;
    uint64_t table = 8 + (uint64_t)nfat * entry_size;
    if (table > image->size) return MRC_ERR_INVALID;

    int chosen = -1;
    uint32_t preferred = options ? options->preferred_cpu_type : 0;
    uint32_t required = options ? options->required_cpu_type : 0;

    /* A required slice is exclusive; otherwise preferred, the MOM default
     * order (x86_64, host ISA) and finally the first slice. */
    if (required) {
        for (uint32_t i = 0; i < nfat; i++) {
            const uint8_t *entry = data + 8 + (uint64_t)i * entry_size;
            if (get32be(entry) == required) {
                chosen = (int)i;
                break;
            }
        }
        if (chosen < 0) return MRC_ERR_NOT_FOUND;
    } else {
        uint32_t order[] = {preferred, MOM_CPU_TYPE_X86_64,
                            (uint32_t)host_cpu_type(), MOM_CPU_TYPE_I386,
                            MOM_CPU_TYPE_POWERPC64, MOM_CPU_TYPE_POWERPC};
        for (size_t o = 0; o < sizeof(order) / sizeof(order[0]) && chosen < 0; o++) {
            if (!order[o]) continue;
            for (uint32_t i = 0; i < nfat; i++) {
                const uint8_t *entry = data + 8 + (uint64_t)i * entry_size;
                if (get32be(entry) == order[o]) {
                    chosen = (int)i;
                    break;
                }
            }
        }
        if (chosen < 0) chosen = 0;
    }

    const uint8_t *entry = data + 8 + (uint64_t)chosen * entry_size;
    uint64_t offset = fat64 ? get64be(entry + 8) : get32be(entry + 8);
    uint64_t size = fat64 ? get64be(entry + 16) : get32be(entry + 12);
    if (!span_ok(offset, size, image->size) || size < 28)
        return MRC_ERR_INVALID;
    *out_offset = offset;
    *out_size = size;
    return MRC_OK;
}

mrc_status_t mom_macho_parse(const void *data, size_t size,
                             const mom_macho_options_t *options,
                             mom_macho_t **out) {
    if (!out) return MRC_ERR_INVALID;
    *out = NULL;
    if (!data || size < 8) return MRC_ERR_INVALID;
    mom_macho_t *image = calloc(1, sizeof(*image));
    if (!image) return MRC_ERR_NOMEM;
    image->data = malloc(size);
    if (!image->data) {
        free(image);
        return MRC_ERR_NOMEM;
    }
    memcpy(image->data, data, size);
    image->size = size;
    image->slice_size = size;
    image->entry_offset = UINT64_MAX;

    mrc_status_t status = MRC_OK;
    uint32_t be_magic = get32be(image->data);
    if (be_magic == FAT_MAGIC || be_magic == FAT_MAGIC_64) {
        image->fat = 1;
        status = select_slice(image, options, &image->slice_offset,
                              &image->slice_size);
    }
    if (status == MRC_OK) status = parse_thin(image);
    if (status == MRC_OK && options && options->required_cpu_type &&
        image->cpu_type != options->required_cpu_type)
        status = MRC_ERR_NOT_FOUND;
    if (status != MRC_OK) {
        mom_macho_close(image);
        return status;
    }
    *out = image;
    return MRC_OK;
}

mrc_status_t mom_macho_open_with(const char *path,
                                 const mom_macho_options_t *options,
                                 mom_macho_t **out) {
    if (!out) return MRC_ERR_INVALID;
    *out = NULL;
    if (!path) return MRC_ERR_INVALID;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return mrc_status_from_errno(errno);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int saved = errno;
        close(fd);
        return mrc_status_from_errno(saved);
    }
    if (!S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(fd);
        return MRC_ERR_INVALID;
    }
    if ((uint64_t)st.st_size > SIZE_MAX) {
        close(fd);
        return MRC_ERR_RANGE;
    }
    size_t size = (size_t)st.st_size;
    uint8_t *data = malloc(size);
    if (!data) {
        close(fd);
        return MRC_ERR_NOMEM;
    }
    size_t done = 0;
    while (done < size) {
        ssize_t got = read(fd, data + done, size - done);
        if (got < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            free(data);
            close(fd);
            return mrc_status_from_errno(saved);
        }
        if (got == 0) break;
        done += (size_t)got;
    }
    close(fd);
    if (done != size) {
        free(data);
        return MRC_ERR_IO;
    }
    mrc_status_t status = mom_macho_parse(data, size, options, out);
    free(data);
    if (status != MRC_OK) return status;
    (*out)->path = strdup(path);
    if (!(*out)->path) {
        mom_macho_close(*out);
        *out = NULL;
        return MRC_ERR_NOMEM;
    }
    return MRC_OK;
}

mrc_status_t mom_macho_open(const char *path, mom_macho_t **out) {
    return mom_macho_open_with(path, NULL, out);
}

void mom_macho_close(mom_macho_t *image) {
    if (!image) return;
    for (size_t i = 0; i < image->dylib_count; i++) free(image->dylibs[i]);
    free(image->dylibs);
    free(image->install_name);
    free(image->dylinker);
    free(image->sections);
    free(image->segments);
    free(image->path);
    free(image->data);
    free(image);
}

uint32_t mom_macho_cpu_type(const mom_macho_t *image) {
    return image ? image->cpu_type : 0;
}
uint32_t mom_macho_cpu_subtype(const mom_macho_t *image) {
    return image ? image->cpu_subtype : 0;
}
uint32_t mom_macho_file_type(const mom_macho_t *image) {
    return image ? image->file_type : 0;
}
uint32_t mom_macho_platform(const mom_macho_t *image) {
    return image ? image->platform : 0;
}
int mom_macho_is_64bit(const mom_macho_t *image) { return image ? image->is_64 : 0; }
int mom_macho_is_fat(const mom_macho_t *image) { return image ? image->fat : 0; }
const char *mom_macho_path(const mom_macho_t *image) {
    return image && image->path ? image->path : "";
}

size_t mom_macho_segment_count(const mom_macho_t *image) {
    return image ? image->segment_count : 0;
}

const mom_segment_t *mom_macho_segment_at(const mom_macho_t *image,
                                          size_t index) {
    if (!image || index >= image->segment_count) return NULL;
    return &image->segments[index];
}

const mom_segment_t *mom_macho_segment_named(const mom_macho_t *image,
                                             const char *name) {
    if (!image || !name) return NULL;
    for (size_t i = 0; i < image->segment_count; i++)
        if (!strcmp(image->segments[i].name, name)) return &image->segments[i];
    return NULL;
}

uint64_t mom_macho_preferred_base(const mom_macho_t *image) {
    const mom_segment_t *text = mom_macho_segment_named(image, "__TEXT");
    if (text) return text->vmaddr;
    uint64_t low = UINT64_MAX;
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (segment->vmsize && segment->vmaddr < low) low = segment->vmaddr;
    }
    return low == UINT64_MAX ? 0 : low;
}

size_t mom_macho_section_count(const mom_macho_t *image) {
    return image ? image->section_count : 0;
}

const mom_section_t *mom_macho_section_at(const mom_macho_t *image,
                                         size_t index) {
    if (!image || index >= image->section_count) return NULL;
    return &image->sections[index];
}

size_t mom_macho_symbol_count(const mom_macho_t *image) {
    return image && image->has_symtab ? image->nsyms : 0;
}

mrc_status_t mom_macho_symbol_at(const mom_macho_t *image, size_t index,
                                 mom_symbol_t *out) {
    if (!image || !out || !image->has_symtab || index >= image->nsyms)
        return MRC_ERR_NOT_FOUND;
    size_t entry_size = image->is_64 ? 16 : 12;
    const uint8_t *entry =
        image->data + image->slice_offset + image->symoff + index * entry_size;
    uint32_t name_offset = image32(image, entry);
    if (name_offset >= image->strsize) return MRC_ERR_INVALID;
    const char *name =
        (const char *)(image->data + image->slice_offset + image->stroff +
                       name_offset);
    if (!memchr(name, '\0', image->strsize - name_offset)) return MRC_ERR_INVALID;
    out->name = name;
    out->type = entry[4];
    out->section = entry[5];
    out->value = image->is_64 ? image64(image, entry + 8) : image32(image, entry + 8);
    return MRC_OK;
}

const uint8_t *mom_macho_local_relocations(const mom_macho_t *image, size_t *count) {
    if (!count) return NULL;
    *count = image ? image->nlocrel : 0;
    return *count ? image->data + image->slice_offset + image->locreloff : NULL;
}

const uint8_t *mom_macho_external_relocations(const mom_macho_t *image, size_t *count) {
    if (!count) return NULL;
    *count = image ? image->nextrel : 0;
    return *count ? image->data + image->slice_offset + image->extreloff : NULL;
}

mrc_status_t mom_macho_indirect_symbol_at(const mom_macho_t *image,
                                          size_t index, uint32_t *out) {
    if (!image || !out || index >= image->nindirectsyms)
        return MRC_ERR_NOT_FOUND;
    const uint8_t *entry =
        image->data + image->slice_offset + image->indirectsymoff + index * 4;
    *out = image32(image, entry);
    return MRC_OK;
}

mrc_status_t mom_macho_chained_fixups(const mom_macho_t *image,
                                      uint64_t *offset, uint32_t *size) {
    if (!image || !image->has_chained || !offset || !size)
        return MRC_ERR_NOT_FOUND;
    *offset = image->chained_offset;
    *size = image->chained_size;
    return MRC_OK;
}

const uint8_t *mom_macho_rebase_info(const mom_macho_t *image, size_t *size) {
    if (!image || !size) return NULL;
    *size = image->rebase_size;
    return image->rebase;
}

const uint8_t *mom_macho_bind_info(const mom_macho_t *image, size_t *size) {
    if (!image || !size) return NULL;
    *size = image->bind_size;
    return image->bind;
}

const char *mom_macho_install_name(const mom_macho_t *image) {
    return image ? image->install_name : NULL;
}

size_t mom_macho_dylib_count(const mom_macho_t *image) {
    return image ? image->dylib_count : 0;
}

const char *mom_macho_dylib_at(const mom_macho_t *image, size_t index) {
    if (!image || index >= image->dylib_count) return NULL;
    return image->dylibs[index];
}

const char *mom_macho_dylinker(const mom_macho_t *image) {
    return image ? image->dylinker : NULL;
}

uint64_t mom_macho_entry_offset(const mom_macho_t *image) {
    if (!image) return UINT64_MAX;
    if (image->has_lc_main) return image->entry_offset;
    return UINT64_MAX;
}

uint32_t mom_macho_undefined_symbol_count(const mom_macho_t *image) {
    if (!image || !image->has_symtab) return 0;
    const uint8_t *symbols = image->data + image->slice_offset + image->symoff;
    size_t entry_size = image->is_64 ? 16 : 12;
    uint32_t count = 0;
    for (uint32_t i = 0; i < image->nsyms; i++) {
        const uint8_t *entry = symbols + (size_t)i * entry_size;
        uint8_t type = entry[4];
        uint64_t value = image->is_64 ? image64(image, entry + 8) : image32(image, entry + 8);
        /* N_TYPE mask 0x0e, N_UNDF 0x0: undefined unless it is a common
         * symbol (non-zero value). */
        if ((type & 0x0e) == 0 && value == 0) count++;
    }
    return count;
}

mrc_status_t mom_macho_entry_address(const mom_macho_t *image, uint64_t slide,
                                     uint64_t *out) {
    if (!image || !out) return MRC_ERR_INVALID;
    if (image->has_lc_main) {
        const mom_segment_t *text = mom_macho_segment_named(image, "__TEXT");
        if (!text) return MRC_ERR_NOT_FOUND;
        if (image->entry_offset < text->fileoff)
            return MRC_ERR_RANGE;
        uint64_t delta = image->entry_offset - text->fileoff;
        if (delta >= text->filesize || delta >= text->vmsize ||
            text->vmaddr > UINT64_MAX - slide ||
            delta > UINT64_MAX - (text->vmaddr + slide))
            return MRC_ERR_RANGE;
        *out = text->vmaddr + slide + delta;
        return MRC_OK;
    }
    if (image->has_thread_entry) {
        if (image->thread_entry > UINT64_MAX - slide) return MRC_ERR_RANGE;
        *out = image->thread_entry + slide;
        return MRC_OK;
    }
    return MRC_ERR_NOT_FOUND;
}

mrc_status_t mom_macho_read(const mom_macho_t *image, uint64_t file_offset,
                            void *buffer, size_t size) {
    if (!image || !buffer) return MRC_ERR_INVALID;
    if (!span_ok(file_offset, size, image->slice_size))
        return MRC_ERR_RANGE;
    memcpy(buffer, image->data + image->slice_offset + file_offset, size);
    return MRC_OK;
}
