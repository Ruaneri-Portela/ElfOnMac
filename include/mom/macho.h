#ifndef MOM_MACHO_H
#define MOM_MACHO_H

#include <stddef.h>
#include <stdint.h>

#include "mrc/status.h"

/* Guest CPU types use the Mach-O encoding (see <mach/machine.h>). */
#define MOM_CPU_TYPE_I386 7
#define MOM_CPU_TYPE_POWERPC 18
#define MOM_CPU_TYPE_POWERPC64 0x01000012
#define MOM_CPU_TYPE_X86_64 0x01000007
#define MOM_CPU_TYPE_ARM64 0x0100000c

#define MOM_CPU_SUBTYPE_MASK 0x00ffffffu

typedef struct mom_segment {
    char name[17];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    uint32_t maxprot;
    uint32_t initprot;
    uint32_t nsects;
    uint32_t flags;
} mom_segment_t;

typedef struct mom_section {
    char segment[17];
    char name[17];
    uint64_t address;
    uint64_t size;
    uint32_t offset;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t reserved2;
} mom_section_t;

typedef struct mom_symbol {
    const char *name; /* points into the image's string table */
    uint64_t value;
    uint8_t type;
    uint8_t section;
} mom_symbol_t;

typedef struct mom_macho mom_macho_t;

typedef struct mom_macho_options {
    /* 0 selects the default preference (x86_64, then host, then first). */
    uint32_t preferred_cpu_type;
    /* When non-zero, only this slice is accepted in a universal file. */
    uint32_t required_cpu_type;
} mom_macho_options_t;

/* Parse a Mach-O or universal file image. The buffer is copied. */
mrc_status_t mom_macho_parse(const void *data, size_t size,
                             const mom_macho_options_t *options,
                             mom_macho_t **out);
mrc_status_t mom_macho_open(const char *path, mom_macho_t **out);
mrc_status_t mom_macho_open_with(const char *path,
                                 const mom_macho_options_t *options,
                                 mom_macho_t **out);
void mom_macho_close(mom_macho_t *image);

uint32_t mom_macho_cpu_type(const mom_macho_t *image);
uint32_t mom_macho_cpu_subtype(const mom_macho_t *image);
uint32_t mom_macho_file_type(const mom_macho_t *image);
uint32_t mom_macho_platform(const mom_macho_t *image);
int mom_macho_is_64bit(const mom_macho_t *image);
int mom_macho_is_fat(const mom_macho_t *image);
const char *mom_macho_path(const mom_macho_t *image);
const char *mom_macho_cpu_name(uint32_t cpu_type);

size_t mom_macho_segment_count(const mom_macho_t *image);
const mom_segment_t *mom_macho_segment_at(const mom_macho_t *image, size_t index);
const mom_segment_t *mom_macho_segment_named(const mom_macho_t *image,
                                             const char *name);
/* vmaddr of the Mach header (__TEXT), used by chained-fixup offset pointers. */
uint64_t mom_macho_preferred_base(const mom_macho_t *image);
size_t mom_macho_section_count(const mom_macho_t *image);
const mom_section_t *mom_macho_section_at(const mom_macho_t *image,
                                         size_t index);
size_t mom_macho_symbol_count(const mom_macho_t *image);
mrc_status_t mom_macho_symbol_at(const mom_macho_t *image, size_t index,
                                 mom_symbol_t *out);
/* LC_DYSYMTAB indirect symbol table. */
const uint8_t *mom_macho_external_relocations(const mom_macho_t *image, size_t *count);
const uint8_t *mom_macho_local_relocations(const mom_macho_t *image, size_t *count);
mrc_status_t mom_macho_indirect_symbol_at(const mom_macho_t *image,
                                          size_t index, uint32_t *out);
/* Borrowed LC_DYLD_INFO rebase stream, valid until mom_macho_close. */
const uint8_t *mom_macho_rebase_info(const mom_macho_t *image, size_t *size);
const uint8_t *mom_macho_bind_info(const mom_macho_t *image, size_t *size);
/* LC_DYLD_CHAINED_FIXUPS blob inside the selected slice. */
mrc_status_t mom_macho_chained_fixups(const mom_macho_t *image,
                                      uint64_t *offset, uint32_t *size);
size_t mom_macho_dylib_count(const mom_macho_t *image);
const char *mom_macho_install_name(const mom_macho_t *image);
const char *mom_macho_dylib_at(const mom_macho_t *image, size_t index);
const char *mom_macho_dylinker(const mom_macho_t *image);

/* Entry point as a file offset (LC_MAIN) or UINT64_MAX when the image has
 * no supported entry metadata (for example MH_OBJECT or a raw thread state
 * that this version cannot decode). */
uint64_t mom_macho_entry_offset(const mom_macho_t *image);
/* Undefined external symbols in LC_SYMTAB; 0 when there is no symbol table. */
uint32_t mom_macho_undefined_symbol_count(const mom_macho_t *image);
/* Virtual entry address for a given slide; falls back to LC_UNIXTHREAD. */
mrc_status_t mom_macho_entry_address(const mom_macho_t *image, uint64_t slide,
                                     uint64_t *out);

/* Read bytes at a slice-relative file offset (segment fileoff space). */
mrc_status_t mom_macho_read(const mom_macho_t *image, uint64_t file_offset,
                            void *buffer, size_t size);

#endif
