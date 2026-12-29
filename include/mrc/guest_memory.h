#ifndef MRC_GUEST_MEMORY_H
#define MRC_GUEST_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "mrc/status.h"

/* Guest address space.
 *
 * The guest ABI is 4 KiB paged. Apple Silicon hosts use 16 KiB pages, so a
 * single host page can back up to four guest pages. This first runtime
 * version keeps that mismatch explicit:
 *
 *   - mappings are tracked at guest 4 KiB granularity;
 *   - the host mapping always covers whole host pages;
 *   - mprotect/munmap of a range that covers only part of a host page are
 *     rejected with MRC_ERR_UNSUPPORTED instead of silently changing the
 *     protection of neighbouring guest pages;
 *   - a fixed address must be host-page aligned on hosts with a page size
 *     larger than 4 KiB (use an unaligned hint for kernel placement).
 *
 * JIT software checks for sub-host-page protection are a later layer.
 */

#define MRC_GUEST_PAGE_SIZE 4096u

typedef enum mrc_guest_as_flags {
    MRC_AS_NONE = 0,
    /* Guest virtual addresses must stay below 4 GiB. */
    MRC_AS_32BIT = 1u << 0
} mrc_guest_as_flags_t;

typedef enum mrc_prot {
    MRC_PROT_NONE = 0,
    MRC_PROT_READ = 1u << 0,
    MRC_PROT_WRITE = 1u << 1,
    MRC_PROT_EXEC = 1u << 2
} mrc_prot_t;

typedef enum mrc_map_flags {
    MRC_MAP_NONE = 0,
    MRC_MAP_SHARED = 1u << 0,
    MRC_MAP_FIXED = 1u << 1, /* address is exact; fail if unavailable */
    MRC_MAP_ANONYMOUS = 1u << 2
} mrc_map_flags_t;

typedef struct mrc_mapping_request {
    uint64_t address; /* hint, or exact with MRC_MAP_FIXED */
    uint64_t size;
    uint32_t prot;  /* mrc_prot_t bits */
    uint32_t flags; /* mrc_map_flags_t bits */
    int fd;         /* ignored for MRC_MAP_ANONYMOUS */
    int64_t file_offset;
} mrc_mapping_request_t;

typedef struct mrc_mapping_info {
    uint64_t address;
    uint64_t size;
    uint32_t prot;
    uint32_t flags;
    uint64_t host_address;
    uint64_t host_size;
} mrc_mapping_info_t;

typedef struct mrc_guest_as mrc_guest_as_t;

mrc_guest_as_t *mrc_guest_as_create(uint32_t flags);
void mrc_guest_as_destroy(mrc_guest_as_t *as);

mrc_status_t mrc_guest_as_map(mrc_guest_as_t *as,
                              const mrc_mapping_request_t *request,
                              uint64_t *out_address);
/* Host-page-aligned partial unmaps split or trim mappings. Unmapping the
 * last guest bytes releases host-page padding. Unsafe subpage cuts fail. */
mrc_status_t mrc_guest_as_unmap(mrc_guest_as_t *as, uint64_t address,
                                uint64_t size);
mrc_status_t mrc_guest_as_protect(mrc_guest_as_t *as, uint64_t address,
                                  uint64_t size, uint32_t prot);
/* Exact lookup: returns the mapping that contains address. */
mrc_status_t mrc_guest_as_query(mrc_guest_as_t *as, uint64_t address,
                                mrc_mapping_info_t *out);
size_t mrc_guest_as_mapping_count(mrc_guest_as_t *as);
/* Total guest bytes currently mapped. */
uint64_t mrc_guest_as_mapped_bytes(mrc_guest_as_t *as);

#endif
