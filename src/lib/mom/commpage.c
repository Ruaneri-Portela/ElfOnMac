#include "mom/commpage.h"

#include "mrc/hardware.h"
#include "mrc/platform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* x86-64 commpage offsets, from XNU osfmk/i386/cpu_capabilities.h. */
#define COMM_PAGE_SIGNATURE 0x000u
#define COMM_PAGE_CPU_CAPABILITIES64 0x010u
#define COMM_PAGE_VERSION 0x01eu
#define COMM_PAGE_CPU_CAPABILITIES 0x020u
#define COMM_PAGE_NCPUS 0x022u
#define COMM_PAGE_CACHE_LINESIZE 0x026u
#define COMM_PAGE_ACTIVE_CPUS 0x034u
#define COMM_PAGE_PHYSICAL_CPUS 0x035u
#define COMM_PAGE_LOGICAL_CPUS 0x036u
#define COMM_PAGE_CPU_CLUSTERS 0x037u
#define COMM_PAGE_MEMORY_SIZE 0x038u
#define COMM_PAGE_KERNEL_PAGE_SHIFT 0x04du
#define COMM_PAGE_USER_PAGE_SHIFT_64 0x04eu
#define COMM_PAGE_NT_TSC_BASE 0x050u
#define COMM_PAGE_NT_SCALE 0x058u
#define COMM_PAGE_NT_SHIFT 0x05cu
#define COMM_PAGE_NT_NS_BASE 0x060u
#define COMM_PAGE_NT_GENERATION 0x068u
#define COMM_PAGE_GTOD_GENERATION 0x06cu
#define COMM_PAGE_GTOD_NS_BASE 0x070u
#define COMM_PAGE_GTOD_SEC_BASE 0x078u
#define COMM_PAGE_APPROX_TIME 0x080u
#define COMM_PAGE_APPROX_TIME_SUPPORTED 0x088u
#define COMM_PAGE_BOOTTIME_USEC 0x0c8u

struct mom_commpage {
    void *mapping;
    size_t size;
};

static void put16(uint8_t *p, uint16_t value) {
    memcpy(p, &value, sizeof(value));
}
static void put32(uint8_t *p, uint32_t value) {
    memcpy(p, &value, sizeof(value));
}
static void put64(uint8_t *p, uint64_t value) {
    memcpy(p, &value, sizeof(value));
}

mrc_status_t mom_commpage_create_at(uint64_t address, mom_commpage_t **out) {
    if (!out || !address) return MRC_ERR_INVALID;
    *out = NULL;
    size_t size = mrc_host_page_size();
    if (size < MOM_COMMPAGE_DATA_SIZE) size = MOM_COMMPAGE_DATA_SIZE;
    void *hint = (void *)(uintptr_t)address;
    void *mapping = mmap(hint, size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return mrc_status_from_errno(errno);
    if ((uintptr_t)mapping != address) {
        munmap(mapping, size);
        return MRC_ERR_EXISTS;
    }

    uint8_t *data = mapping;
    memset(data, 0, size);
    memcpy(data + COMM_PAGE_SIGNATURE, "commpage 64-bit", 16);
    put16(data + COMM_PAGE_VERSION, MOM_COMMPAGE_VERSION);

    const mrc_hardware_info_t *hardware = mrc_hardware();
    unsigned cores = hardware->logical_cores ? hardware->logical_cores : 1;
    uint8_t cores8 = cores > 255 ? 255 : (uint8_t)cores;
    put16(data + COMM_PAGE_CACHE_LINESIZE, 128);
    data[COMM_PAGE_ACTIVE_CPUS] = 1;
    data[COMM_PAGE_PHYSICAL_CPUS] = hardware->physical_cores
                                       ? (uint8_t)(hardware->physical_cores > 255 ? 255 : hardware->physical_cores)
                                       : cores8;
    data[COMM_PAGE_LOGICAL_CPUS] = cores8;
    data[COMM_PAGE_CPU_CLUSTERS] = 1;
    put64(data + COMM_PAGE_MEMORY_SIZE, hardware->memory_bytes);
    data[COMM_PAGE_KERNEL_PAGE_SHIFT] = 14; /* Apple Silicon 16 KiB */
    data[COMM_PAGE_USER_PAGE_SHIFT_64] = 12; /* guest ABI 4 KiB */

    /* Monotonic time source. Scale 1 / shift 0 means the raw value is in
     * nanoseconds, which is what mrc_monotonic_ns returns. */
    uint64_t now = mrc_monotonic_ns();
    if (now == UINT64_MAX) now = 0;
    put64(data + COMM_PAGE_NT_TSC_BASE, 0);
    put64(data + COMM_PAGE_NT_SCALE, 1);
    put32(data + COMM_PAGE_NT_SHIFT, 0);
    put64(data + COMM_PAGE_NT_NS_BASE, 0);
    put32(data + COMM_PAGE_NT_GENERATION, 1);
    put32(data + COMM_PAGE_GTOD_GENERATION, 1);
    put64(data + COMM_PAGE_GTOD_NS_BASE, 0);
    put64(data + COMM_PAGE_GTOD_SEC_BASE, 0);
    put64(data + COMM_PAGE_APPROX_TIME, now);
    put64(data + COMM_PAGE_APPROX_TIME_SUPPORTED, 1);
    put64(data + COMM_PAGE_BOOTTIME_USEC, 0);
    put32(data + COMM_PAGE_CPU_CAPABILITIES, 0);
    put64(data + COMM_PAGE_CPU_CAPABILITIES64, 0);
    data[COMM_PAGE_NCPUS] = cores8;

    if (mprotect(mapping, size, PROT_READ) != 0) {
        int saved = errno;
        munmap(mapping, size);
        return mrc_status_from_errno(saved);
    }
    mom_commpage_t *commpage = calloc(1, sizeof(*commpage));
    if (!commpage) {
        munmap(mapping, size);
        return MRC_ERR_NOMEM;
    }
    commpage->mapping = mapping;
    commpage->size = size;
    *out = commpage;
    return MRC_OK;
}

mrc_status_t mom_commpage_create(mom_commpage_t **out) {
    return mom_commpage_create_at(MOM_COMMPAGE_X86_64_BASE, out);
}

void mom_commpage_destroy(mom_commpage_t *commpage) {
    if (!commpage) return;
    munmap(commpage->mapping, commpage->size);
    free(commpage);
}

uint64_t mom_commpage_base(const mom_commpage_t *commpage) {
    return commpage ? (uint64_t)(uintptr_t)commpage->mapping : 0;
}

size_t mom_commpage_size(const mom_commpage_t *commpage) {
    return commpage ? commpage->size : 0;
}

mrc_status_t mom_commpage_register(mom_commpage_t *commpage,
                                   mom_process_t *process) {
    if (!commpage || !process) return MRC_ERR_INVALID;
    return mom_process_add_aux_range(process, mom_commpage_base(commpage),
                                     MOM_COMMPAGE_DATA_SIZE, MRC_PROT_READ);
}

typedef int (*mom_commpage_write_fn)(void *context, uint64_t address,
                                     const void *data, size_t size);

static int process_write(void *context, uint64_t address, const void *data,
                         size_t size) {
    mom_process_t *process = context;
    if (mom_process_set_writable(process, address, size, 1) != MRC_OK)
        return -1;
    memcpy((void *)(uintptr_t)address, data, size);
    (void)mom_process_set_writable(process, address, size, 0);
    return 0;
}

static int raw_write(void *context, uint64_t address, const void *data,
                     size_t size) {
    (void)context;
    memcpy((void *)(uintptr_t)address, data, size);
    return 0;
}

static size_t scan_references(uint8_t *base, uint64_t size, uint64_t window,
                              mom_commpage_write_fn write_fn, void *context) {
    const uint64_t abi_base = MOM_COMMPAGE_X86_64_BASE;
    const uint64_t abi_end = abi_base + MOM_COMMPAGE_DATA_SIZE;
    size_t patched = 0;
    if (size < 8) return 0;

    /* RIP-relative disp32 (mod=00, rm=101): target = next + disp.
     * Only inspect bytes whose predecessor can be that ModRM. */
    for (uint64_t i = 1; i + 4 <= size; i++) {
        if ((base[i - 1] & 0xc7) != 0x05) continue;
        int32_t displacement;
        memcpy(&displacement, base + i, sizeof(displacement));
        uint64_t next = (uint64_t)(uintptr_t)(base + i + 4);
        uint64_t target = next + (int64_t)displacement;
        if (target < abi_base || target >= abi_end) continue;
        int32_t replacement = (int32_t)((window + (target - abi_base)) - next);
        if (write_fn(context, (uint64_t)(uintptr_t)(base + i), &replacement,
                     sizeof(replacement)) == 0)
            patched++;
    }

    /* movabs $imm64, %r64: 48/49 B8-BF imm64. Cheap prefix check first. */
    for (uint64_t i = 0; i + 10 <= size; i++) {
        if ((base[i] != 0x48 && base[i] != 0x49) || base[i + 1] < 0xb8 ||
            base[i + 1] > 0xbf)
            continue;
        uint64_t value;
        memcpy(&value, base + i + 2, sizeof(value));
        if (value < abi_base || value >= abi_end) continue;
        uint64_t replacement = window + (value - abi_base);
        if (write_fn(context, (uint64_t)(uintptr_t)(base + i + 2),
                     &replacement, sizeof(replacement)) == 0)
            patched++;
    }
    return patched;
}

size_t mom_commpage_patch(mom_process_t *process, const mom_macho_t *image,
                          uint64_t window) {
    if (!process || !image || !window || window == MOM_COMMPAGE_X86_64_BASE)
        return 0;
    const uint64_t slide = mom_process_slide(process);
    size_t patched = 0;
    for (size_t s = 0; s < mom_macho_segment_count(image); s++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, s);
        if (!(segment->initprot & 4) || !segment->filesize) continue;
        uint8_t *base = (uint8_t *)(uintptr_t)(segment->vmaddr + slide);
        patched += scan_references(base, segment->filesize, window, process_write,
                                   process);
    }
    return patched;
}

size_t mom_commpage_patch_region(uint64_t base, uint64_t size, uint64_t window) {
    if (!base || !size || window == MOM_COMMPAGE_X86_64_BASE) return 0;
    void *address = (void *)(uintptr_t)base;
    if (mprotect(address, (size_t)size, PROT_READ | PROT_WRITE) != 0) return 0;
    size_t patched = scan_references(address, size, window, raw_write, NULL);
    mprotect(address, (size_t)size, PROT_READ | PROT_EXEC);
    return patched;
}
