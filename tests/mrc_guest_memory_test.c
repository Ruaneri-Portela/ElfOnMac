#include "mrc/guest_memory.h"
#include "mrc/platform.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(void) {
    const size_t host_page = mrc_host_page_size();
    assert(host_page >= 4096 && (host_page & (host_page - 1)) == 0);

    mrc_guest_as_t *as = mrc_guest_as_create(0);
    assert(as != NULL);
    assert(mrc_guest_as_mapping_count(as) == 0);

    /* Anonymous read/write mapping; the kernel places it host-page aligned. */
    mrc_mapping_request_t request = {
        .address = 0,
        .size = 3 * MRC_GUEST_PAGE_SIZE,
        .prot = MRC_PROT_READ | MRC_PROT_WRITE,
        .flags = MRC_MAP_ANONYMOUS,
        .fd = -1,
        .file_offset = 0,
    };
    uint64_t address = 0;
    mrc_mapping_request_t fixed_zero = request;
    fixed_zero.flags |= MRC_MAP_FIXED;
    assert(mrc_guest_as_map(as, &fixed_zero, &address) == MRC_ERR_INVALID);
    request.file_offset = -1; /* ignored for anonymous mappings */
    assert(mrc_guest_as_map(as, &request, &address) == MRC_OK);
    assert(address % MRC_GUEST_PAGE_SIZE == 0);
    assert(mrc_guest_as_mapping_count(as) == 1);
    assert(mrc_guest_as_mapped_bytes(as) == 3 * MRC_GUEST_PAGE_SIZE);

    mrc_mapping_info_t info;
    assert(mrc_guest_as_query(as, address, &info) == MRC_OK);
    assert(info.address == address);
    assert(info.size == 3 * MRC_GUEST_PAGE_SIZE);
    assert(info.host_size >= info.size);
    assert(info.host_size % host_page == 0);
    assert(info.prot == (MRC_PROT_READ | MRC_PROT_WRITE));
    assert(mrc_guest_as_query(as, address + info.host_size + host_page, &info) ==
           MRC_ERR_NOT_FOUND);

    /* Re-mapping the same guest address must not clobber it. */
    mrc_mapping_request_t again = request;
    again.flags |= MRC_MAP_FIXED;
    again.address = address;
    again.size = MRC_GUEST_PAGE_SIZE;
    uint64_t ignored = 0;
    assert(mrc_guest_as_map(as, &again, &ignored) == MRC_ERR_EXISTS);

    /* Changing protection of a subrange that shares the host mapping with
     * differently-protected guest pages is explicitly unsupported. */
    assert(mrc_guest_as_protect(as, address, 4 * MRC_GUEST_PAGE_SIZE,
                                MRC_PROT_NONE) == MRC_ERR_NOT_FOUND);
    assert(mrc_guest_as_query(as, address, &info) == MRC_OK);
    assert(info.prot == (MRC_PROT_READ | MRC_PROT_WRITE));
    assert(mrc_guest_as_protect(as, address, MRC_GUEST_PAGE_SIZE,
                                MRC_PROT_READ) ==
           (host_page > MRC_GUEST_PAGE_SIZE ? MRC_ERR_UNSUPPORTED : MRC_OK));
    /* Whole mapping is fine. */
    assert(mrc_guest_as_protect(as, address, 3 * MRC_GUEST_PAGE_SIZE,
                                MRC_PROT_READ) == MRC_OK);
    assert(mrc_guest_as_query(as, address, &info) == MRC_OK);
    assert(info.prot == MRC_PROT_READ);

    /* A complete host page may be trimmed; unsafe subpage cuts still fail. */
    assert(mrc_guest_as_unmap(as, address, MRC_GUEST_PAGE_SIZE) ==
           (host_page > MRC_GUEST_PAGE_SIZE ? MRC_ERR_UNSUPPORTED : MRC_OK));
    assert(mrc_guest_as_unmap(as, address, 3 * MRC_GUEST_PAGE_SIZE) == MRC_OK);
    assert(mrc_guest_as_mapping_count(as) == 0);
    assert(mrc_guest_as_mapped_bytes(as) == 0);
    mrc_guest_as_destroy(as);

    /* Per-host-page protection inside one mapping. */
    as = mrc_guest_as_create(0);
    assert(as != NULL);
    mrc_mapping_request_t multi = {
        .address = 0,
        .size = 5 * MRC_GUEST_PAGE_SIZE,
        .prot = MRC_PROT_READ | MRC_PROT_WRITE,
        .flags = MRC_MAP_ANONYMOUS,
        .fd = -1,
    };
    uint64_t multi_address = 0;
    assert(mrc_guest_as_map(as, &multi, &multi_address) == MRC_OK);
    assert(mrc_guest_as_protect(as, multi_address, host_page, MRC_PROT_READ) ==
           MRC_OK);
    assert(mrc_guest_as_query(as, multi_address, &info) == MRC_OK);
    assert(info.prot == MRC_PROT_READ);
    assert(mrc_guest_as_query(as, multi_address + host_page, &info) == MRC_OK);
    assert(info.prot == (MRC_PROT_READ | MRC_PROT_WRITE));
    mrc_status_t partial = mrc_guest_as_protect(
        as, multi_address, 3 * MRC_GUEST_PAGE_SIZE, MRC_PROT_WRITE);
    if (host_page > 3 * MRC_GUEST_PAGE_SIZE)
        assert(partial == MRC_ERR_UNSUPPORTED);
    else
        assert(partial == MRC_OK);
    assert(mrc_guest_as_protect(as, multi_address + host_page,
                                MRC_GUEST_PAGE_SIZE,
                                MRC_PROT_READ | MRC_PROT_WRITE) == MRC_OK);
    assert(mrc_guest_as_unmap(as, multi_address, 5 * MRC_GUEST_PAGE_SIZE) ==
           MRC_OK);
    mrc_guest_as_destroy(as);

    /* Split a mapping, preserving the right fragment's protection and data. */
    as = mrc_guest_as_create(0);
    assert(as);
    multi.size = 3 * host_page + MRC_GUEST_PAGE_SIZE;
    assert(mrc_guest_as_map(as, &multi, &multi_address) == MRC_OK);
    uint8_t *data = (uint8_t *)(uintptr_t)multi_address;
    data[0] = 0x12; data[2*host_page] = 0x34;
    assert(mrc_guest_as_protect(as, multi_address+2*host_page,
                               host_page, MRC_PROT_READ) == MRC_OK);
    assert(mrc_guest_as_unmap(as, multi_address+host_page, host_page) == MRC_OK);
    assert(mrc_guest_as_mapping_count(as) == 2);
    assert(mrc_guest_as_mapped_bytes(as) == 2*host_page+MRC_GUEST_PAGE_SIZE);
    assert(mrc_guest_as_query(as, multi_address+host_page, &info) == MRC_ERR_NOT_FOUND);
    assert(mrc_guest_as_query(as, multi_address+2*host_page, &info) == MRC_OK);
    assert(info.address == multi_address+2*host_page && info.prot == MRC_PROT_READ);
    assert(data[0] == 0x12 && data[2*host_page] == 0x34);
    assert(mrc_guest_as_unmap(as, multi_address+2*host_page, host_page) == MRC_OK);
    assert(mrc_guest_as_query(as, multi_address+3*host_page, &info) == MRC_OK);
    assert(info.prot == (MRC_PROT_READ|MRC_PROT_WRITE));
    assert(mrc_guest_as_unmap(as, multi_address, multi.size) == MRC_OK);
    assert(mrc_guest_as_mapping_count(as) == 0 && mrc_guest_as_mapped_bytes(as) == 0);
    mrc_guest_as_destroy(as);

    /* 32-bit address spaces reject mappings past 4 GiB up front. */
    as = mrc_guest_as_create(MRC_AS_32BIT);
    assert(as != NULL);
    mrc_mapping_request_t high = {
        .address = UINT64_C(0x100000000),
        .size = MRC_GUEST_PAGE_SIZE,
        .prot = MRC_PROT_READ | MRC_PROT_WRITE,
        .flags = MRC_MAP_ANONYMOUS | MRC_MAP_FIXED,
        .fd = -1,
    };
    assert(mrc_guest_as_map(as, &high, &ignored) == MRC_ERR_RANGE);
    mrc_guest_as_destroy(as);

    printf("mrc_guest_memory: ok (host page %zu)\n", host_page);
    return 0;
}
