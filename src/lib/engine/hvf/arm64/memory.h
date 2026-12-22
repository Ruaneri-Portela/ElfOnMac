#ifndef EOM_HVF_MEMORY_H
#define EOM_HVF_MEMORY_H
#include <stdint.h>

#define HVF_PAGE 4096ULL
#define HVF_RAM (64ULL * 1024 * 1024)
#define HVF_USER_BASE 0x200000ULL
#define HVF_STACK_SIZE (1024ULL * 1024)
#define HVF_STACK_BASE (HVF_RAM - HVF_STACK_SIZE)
#define HVF_L3 0x13000ULL
/* ELF PF_* bits, not Linux PROT_* bits. */
#define HVF_PAGE_X 1u
#define HVF_PAGE_W 2u
#define HVF_PAGE_R 4u
#define HVF_PAGE_IMAGE 64u
#define HVF_PAGE_DYNAMIC 128u
/* Wine-style W^X emulation: the guest wants both W and X; the page is mapped
 * with one side at a time and HVF_PAGE_WX_EXEC records which one is live. */
#define HVF_PAGE_WX 256u
#define HVF_PAGE_WX_EXEC 512u

struct hvf_memory {
    unsigned char *ram;
    unsigned short flags[HVF_RAM / HVF_PAGE];
    uint64_t heap_base, heap_end, heap_limit;
    int dirty, icache_dirty;
};

int hvf_access(const struct hvf_memory *m, uint64_t address, uint64_t size,
               unsigned permission);
/* Translate only validated guest spans. Zero-length spans use a safe dummy.
 * Copy paths without scanning through inaccessible pages. */
void *hvf_span(const struct hvf_memory *m, uint64_t address, uint64_t size,
               unsigned permission);
int hvf_string(const struct hvf_memory *m, uint64_t address,
               char *out, uint64_t capacity);
uint64_t hvf_user_descriptor(uint64_t address, unsigned flags);
void hvf_memory_init(struct hvf_memory *m, uint64_t image_end);
int64_t hvf_mmap(struct hvf_memory *m, uint64_t hint, uint64_t length,
                 uint64_t prot, uint64_t flags, uint64_t fd, uint64_t offset);
int64_t hvf_mmap_file(struct hvf_memory *m, uint64_t hint, uint64_t length,
                     uint64_t prot, uint64_t flags, int fd, uint64_t offset);
int64_t hvf_mprotect(struct hvf_memory *m, uint64_t address, uint64_t length,
                     uint64_t prot);
/* Wine-style W^X: flip a page that wants both W and X to the requested side.
 * Returns 1 when the page changed and the faulting instruction must retry. */
int64_t hvf_wx_flip(struct hvf_memory *m, uint64_t address, int want_exec);
int64_t hvf_munmap(struct hvf_memory *m, uint64_t address, uint64_t length);
uint64_t hvf_brk(struct hvf_memory *m, uint64_t address);
#endif
