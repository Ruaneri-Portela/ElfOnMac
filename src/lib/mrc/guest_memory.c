#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mrc/guest_memory.h"

#include "mrc/platform.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif

typedef struct mrc_mapping {
    uint64_t address; /* guest address */
    uint64_t size;    /* guest size, 4 KiB rounded */
    uint32_t prot;    /* protection requested at map time */
    uint32_t flags;
    void *host;
    uint64_t host_size;   /* whole host pages */
    uint32_t *page_prot;  /* one entry per host page */
} mrc_mapping_t;

struct mrc_guest_as {
    pthread_mutex_t lock;
    uint32_t flags;
    mrc_mapping_t *mappings;
    size_t count;
    size_t capacity;
    uint64_t mapped_bytes;
};

static uint64_t round_up(uint64_t value, uint64_t alignment) {
    uint64_t mask = alignment - 1;
    if (value > UINT64_MAX - mask) return UINT64_MAX;
    return (value + mask) & ~mask;
}

static int prot_valid(uint32_t prot) {
    return (prot & ~(uint32_t)(MRC_PROT_READ | MRC_PROT_WRITE | MRC_PROT_EXEC)) == 0;
}

static int flags_valid(uint32_t flags) {
    return (flags & ~(uint32_t)(MRC_MAP_SHARED | MRC_MAP_FIXED |
                                MRC_MAP_ANONYMOUS)) == 0;
}

static int host_prot(uint32_t prot) {
    int out = PROT_NONE;
    if (prot & MRC_PROT_READ) out |= PROT_READ;
    if (prot & MRC_PROT_WRITE) out |= PROT_WRITE;
    if (prot & MRC_PROT_EXEC) out |= PROT_EXEC;
    return out;
}

static int ranges_overlap(uint64_t a, uint64_t asize, uint64_t b, uint64_t bsize) {
    return a < b + bsize && b < a + asize;
}

/* Host page index containing a guest address of the mapping. */
static uint64_t page_index(const mrc_mapping_t *mapping, uint64_t address) {
    return (address - (uint64_t)(uintptr_t)mapping->host) / mrc_host_page_size();
}

mrc_guest_as_t *mrc_guest_as_create(uint32_t flags) {
    if (flags & ~(uint32_t)MRC_AS_32BIT) return NULL;
    mrc_guest_as_t *as = calloc(1, sizeof(*as));
    if (!as) return NULL;
    if (pthread_mutex_init(&as->lock, NULL) != 0) {
        free(as);
        return NULL;
    }
    as->flags = flags;
    return as;
}

void mrc_guest_as_destroy(mrc_guest_as_t *as) {
    if (!as) return;
    for (size_t i = 0; i < as->count; i++)
        if (as->mappings[i].host) {
            munmap(as->mappings[i].host, (size_t)as->mappings[i].host_size);
            free(as->mappings[i].page_prot);
        }
    free(as->mappings);
    pthread_mutex_destroy(&as->lock);
    free(as);
}

mrc_status_t mrc_guest_as_map(mrc_guest_as_t *as,
                              const mrc_mapping_request_t *request,
                              uint64_t *out_address) {
    if (!as || !request || !out_address || request->size == 0)
        return MRC_ERR_INVALID;
    if (!prot_valid(request->prot) || !flags_valid(request->flags))
        return MRC_ERR_INVALID;

    uint64_t size = round_up(request->size, MRC_GUEST_PAGE_SIZE);
    if (size == UINT64_MAX) return MRC_ERR_RANGE;
    uint64_t address = request->address;
    if (address & (MRC_GUEST_PAGE_SIZE - 1)) return MRC_ERR_INVALID;
    if ((request->flags & MRC_MAP_FIXED) && !address) return MRC_ERR_INVALID;

    size_t host_page = mrc_host_page_size();
    if ((request->flags & MRC_MAP_FIXED) && address &&
        (address & (host_page - 1)))
        return MRC_ERR_UNSUPPORTED;

    int anonymous = (request->flags & MRC_MAP_ANONYMOUS) != 0;
    int fd = anonymous ? -1 : request->fd;
    if (!anonymous && fd < 0) return MRC_ERR_INVALID;
    if (!anonymous && (request->file_offset < 0 ||
                       ((uint64_t)request->file_offset & (host_page - 1))))
        return MRC_ERR_UNSUPPORTED;

    uint64_t host_size = round_up(size, host_page);
    if (host_size == UINT64_MAX || host_size > SIZE_MAX ||
        address > UINT64_MAX - host_size) return MRC_ERR_RANGE;
    if ((as->flags & MRC_AS_32BIT) &&
        (address + host_size < address || address + host_size > UINT64_C(0x100000000)))
        return MRC_ERR_RANGE;

    int map_flags = (request->flags & MRC_MAP_SHARED) ? MAP_SHARED : MAP_PRIVATE;
    if (anonymous) map_flags |= MAP_ANONYMOUS;
    void *hint = address ? (void *)(uintptr_t)address : NULL;
    void *host = mmap(hint, (size_t)host_size, host_prot(request->prot),
                      map_flags, fd, anonymous ? 0 : (off_t)request->file_offset);
    if (host == MAP_FAILED) return mrc_status_from_errno(errno);

    uint64_t guest = (uint64_t)(uintptr_t)host;
    if ((request->flags & MRC_MAP_FIXED) && address && guest != address) {
        munmap(host, (size_t)host_size);
        return MRC_ERR_EXISTS;
    }
    if ((as->flags & MRC_AS_32BIT) &&
        guest + host_size > UINT64_C(0x100000000)) {
        munmap(host, (size_t)host_size);
        return MRC_ERR_NOMEM;
    }

    mrc_status_t status = MRC_OK;
    pthread_mutex_lock(&as->lock);
    for (size_t i = 0; i < as->count; i++) {
        const mrc_mapping_t *m = &as->mappings[i];
        if (ranges_overlap(guest, size, m->address, m->size) ||
            ranges_overlap((uint64_t)(uintptr_t)host, host_size,
                           (uint64_t)(uintptr_t)m->host, m->host_size)) {
            status = MRC_ERR_EXISTS;
            break;
        }
    }
    if (status == MRC_OK && as->count == as->capacity) {
        size_t capacity = as->capacity ? as->capacity * 2 : 16;
        mrc_mapping_t *grown =
            realloc(as->mappings, capacity * sizeof(*as->mappings));
        if (grown) {
            as->mappings = grown;
            as->capacity = capacity;
        } else {
            status = MRC_ERR_NOMEM;
        }
    }
    if (status == MRC_OK) {
        size_t page_count = (size_t)(host_size / mrc_host_page_size());
        uint32_t *page_prot = malloc(page_count * sizeof(*page_prot));
        if (!page_prot) {
            status = MRC_ERR_NOMEM;
        } else {
            for (size_t i = 0; i < page_count; i++) page_prot[i] = request->prot;
            mrc_mapping_t mapping = {
                .address = guest,
                .size = size,
                .prot = request->prot,
                .flags = request->flags,
                .host = host,
                .host_size = host_size,
                .page_prot = page_prot,
            };
            size_t at = 0;
            while (at < as->count && as->mappings[at].address < guest) at++;
            memmove(&as->mappings[at + 1], &as->mappings[at],
                    (as->count - at) * sizeof(*as->mappings));
            as->mappings[at] = mapping;
            as->count++;
            as->mapped_bytes += size;
            *out_address = guest;
        }
    }
    pthread_mutex_unlock(&as->lock);
    if (status != MRC_OK) munmap(host, (size_t)host_size);
    return status;
}

mrc_status_t mrc_guest_as_unmap(mrc_guest_as_t *as, uint64_t address,
                                uint64_t size) {
    if (!as || !size || (address & (MRC_GUEST_PAGE_SIZE - 1)))
        return MRC_ERR_INVALID;
    size = round_up(size, MRC_GUEST_PAGE_SIZE);
    if (size == UINT64_MAX || address > UINT64_MAX - size) return MRC_ERR_RANGE;
    uint64_t end = address + size, hp = mrc_host_page_size();
    mrc_status_t status = MRC_OK;
    uint32_t *split_prot = NULL;
    pthread_mutex_lock(&as->lock);

    /* Validate the entire request first, including the 4/16 KiB boundary.
     * A contiguous unmap can split at most one existing mapping in two. */
    for (size_t i = 0; i < as->count; i++) {
        const mrc_mapping_t *m = &as->mappings[i];
        uint64_t me = m->address + m->size;
        uint64_t lo = address > m->address ? address : m->address;
        uint64_t hi = end < me ? end : me;
        if (lo >= hi) continue;
        if ((lo & (hp-1)) || (hi != me && (hi & (hp-1)))) {
            status = MRC_ERR_UNSUPPORTED;
            goto done;
        }
        if (lo > m->address && hi < me) {
            size_t pages = (size_t)((m->host_size - (hi-m->address))/hp);
            split_prot = malloc(pages * sizeof(*split_prot));
            if (!split_prot) { status = MRC_ERR_NOMEM; goto done; }
            memcpy(split_prot, m->page_prot + (hi-m->address)/hp,
                   pages * sizeof(*split_prot));
            if (as->count == as->capacity) {
                if (as->count >= SIZE_MAX/sizeof(*as->mappings)) {
                    status = MRC_ERR_NOMEM; goto done;
                }
                size_t cap = as->count + 1;
                mrc_mapping_t *v = realloc(as->mappings, cap*sizeof(*v));
                if (!v) { status = MRC_ERR_NOMEM; goto done; }
                as->mappings = v;
                as->capacity = cap;
            }
        }
    }

    /* Update metadata only after each successful host unmap. If the OS
     * rejects a later range, earlier successful unmaps stay accurately
     * represented; remaining mappings are untouched. */
    for (size_t i = 0; i < as->count;) {
        mrc_mapping_t *m = &as->mappings[i];
        uint64_t me = m->address + m->size;
        uint64_t lo = address > m->address ? address : m->address;
        uint64_t hi = end < me ? end : me;
        if (lo >= hi) { i++; continue; }
        uint64_t left = lo-m->address, right = me-hi;
        uint64_t offset = hi-m->address;
        uint64_t bytes = right ? hi-lo : m->host_size-left;
        if (munmap((uint8_t *)m->host+left,(size_t)bytes) != 0) {
            status = mrc_status_from_errno(errno);
            goto done;
        }
        as->mapped_bytes -= hi-lo;
        if (left && right) {
            mrc_mapping_t r = *m;
            r.address = hi; r.size = right;
            r.host = (uint8_t *)m->host+offset;
            r.host_size -= offset;
            r.page_prot = split_prot; split_prot = NULL;
            m->size = m->host_size = left;
            memmove(m+2,m+1,(as->count-i-1)*sizeof(*m));
            m[1] = r;
            as->count++; i += 2;
        } else if (left) {
            m->size = m->host_size = left;
            i++;
        } else if (right) {
            m->address = hi; m->size = right;
            m->host = (uint8_t *)m->host+offset;
            m->host_size -= offset;
            memmove(m->page_prot,m->page_prot+offset/hp,
                    (size_t)(m->host_size/hp)*sizeof(*m->page_prot));
            i++;
        } else {
            free(m->page_prot);
            memmove(m,m+1,(as->count-i-1)*sizeof(*m));
            as->count--;
        }
    }
done:
    free(split_prot);
    pthread_mutex_unlock(&as->lock);
    return status;
}

mrc_status_t mrc_guest_as_protect(mrc_guest_as_t *as, uint64_t address,
                                  uint64_t size, uint32_t prot) {
    if (!as || size == 0 || !prot_valid(prot)) return MRC_ERR_INVALID;
    if (address & (MRC_GUEST_PAGE_SIZE - 1)) return MRC_ERR_INVALID;
    size = round_up(size, MRC_GUEST_PAGE_SIZE);
    if (size == UINT64_MAX || address + size < address) return MRC_ERR_RANGE;
    uint64_t end = address + size;
    const uint64_t host_page = mrc_host_page_size();

    mrc_status_t status = MRC_OK;
    pthread_mutex_lock(&as->lock);

    /* A protection request must cover mapped guest bytes throughout.
     * Reject holes before modifying any host page. Mappings are sorted. */
    uint64_t covered = address;
    for (size_t i = 0; i < as->count && covered < end; i++) {
        const mrc_mapping_t *m = &as->mappings[i];
        uint64_t map_end = m->address + m->size;
        if (map_end <= covered) continue;
        if (m->address > covered) break;
        covered = map_end;
    }
    if (covered < end) {
        pthread_mutex_unlock(&as->lock);
        return MRC_ERR_NOT_FOUND;
    }

    /* Validate first: a page may only change protection when the request
     * covers every guest byte of that mapping on the page. Otherwise the
     * change would silently affect neighbouring guest pages. */
    for (size_t i = 0; i < as->count && status == MRC_OK; i++) {
        const mrc_mapping_t *m = &as->mappings[i];
        uint64_t intersection_start = m->address > address ? m->address : address;
        uint64_t intersection_end =
            m->address + m->size < end ? m->address + m->size : end;
        if (intersection_start >= intersection_end) continue;
        uint64_t first =
            (intersection_start - (uint64_t)(uintptr_t)m->host) / host_page;
        uint64_t last =
            (intersection_end - 1 - (uint64_t)(uintptr_t)m->host) / host_page;
        for (uint64_t page = first; page <= last; page++) {
            uint64_t page_start = (uint64_t)(uintptr_t)m->host + page * host_page;
            uint64_t page_end = page_start + host_page;
            uint64_t map_start = page_start > m->address ? page_start : m->address;
            uint64_t map_end_raw = m->address + m->size;
            uint64_t map_end = page_end < map_end_raw ? page_end : map_end_raw;
            uint64_t req_start =
                page_start > intersection_start ? page_start : intersection_start;
            uint64_t req_end =
                page_end < intersection_end ? page_end : intersection_end;
            int full = req_start <= map_start && req_end >= map_end;
            if (!full && m->page_prot[page] != prot) {
                status = MRC_ERR_UNSUPPORTED;
                break;
            }
        }
    }

    for (size_t i = 0; i < as->count && status == MRC_OK; i++) {
        mrc_mapping_t *m = &as->mappings[i];
        uint64_t intersection_start = m->address > address ? m->address : address;
        uint64_t intersection_end =
            m->address + m->size < end ? m->address + m->size : end;
        if (intersection_start >= intersection_end) continue;
        uint64_t first =
            (intersection_start - (uint64_t)(uintptr_t)m->host) / host_page;
        uint64_t last =
            (intersection_end - 1 - (uint64_t)(uintptr_t)m->host) / host_page;
        for (uint64_t page = first; page <= last; page++) {
            uint64_t page_start = (uint64_t)(uintptr_t)m->host + page * host_page;
            uint64_t page_end = page_start + host_page;
            uint64_t map_start = page_start > m->address ? page_start : m->address;
            uint64_t map_end_raw = m->address + m->size;
            uint64_t map_end = page_end < map_end_raw ? page_end : map_end_raw;
            uint64_t req_start =
                page_start > intersection_start ? page_start : intersection_start;
            uint64_t req_end =
                page_end < intersection_end ? page_end : intersection_end;
            if (!(req_start <= map_start && req_end >= map_end)) continue;
            if (mprotect((void *)(uintptr_t)page_start, (size_t)host_page,
                         host_prot(prot)) != 0) {
                status = mrc_status_from_errno(errno);
                break;
            }
            m->page_prot[page] = prot;
        }
    }
    pthread_mutex_unlock(&as->lock);
    return status;
}

mrc_status_t mrc_guest_as_query(mrc_guest_as_t *as, uint64_t address,
                                mrc_mapping_info_t *out) {
    if (!as || !out) return MRC_ERR_INVALID;
    mrc_status_t status = MRC_ERR_NOT_FOUND;
    pthread_mutex_lock(&as->lock);
    for (size_t i = 0; i < as->count; i++) {
        const mrc_mapping_t *m = &as->mappings[i];
        if (address < m->address || address >= m->address + m->size) continue;
        out->address = m->address;
        out->size = m->size;
        out->prot = m->page_prot[page_index(m, address)];
        out->flags = m->flags;
        out->host_address = (uint64_t)(uintptr_t)m->host;
        out->host_size = m->host_size;
        status = MRC_OK;
        break;
    }
    pthread_mutex_unlock(&as->lock);
    return status;
}

size_t mrc_guest_as_mapping_count(mrc_guest_as_t *as) {
    if (!as) return 0;
    pthread_mutex_lock(&as->lock);
    size_t count = as->count;
    pthread_mutex_unlock(&as->lock);
    return count;
}

uint64_t mrc_guest_as_mapped_bytes(mrc_guest_as_t *as) {
    if (!as) return 0;
    pthread_mutex_lock(&as->lock);
    uint64_t bytes = as->mapped_bytes;
    pthread_mutex_unlock(&as->lock);
    return bytes;
}
