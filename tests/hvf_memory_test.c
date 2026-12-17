#include "src/lib/engine/hvf/arm64/memory.h"
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>

int main(void)
{
    struct hvf_memory *m = calloc(1, sizeof(*m));
    assert(m);
    m->ram = calloc(1, HVF_RAM);
    assert(m->ram);
    m->flags[0x400000 / HVF_PAGE] = HVF_PAGE_R | HVF_PAGE_X;
    hvf_memory_init(m, 0x401000);
    assert(!hvf_access(m, 0x8000, 1, HVF_PAGE_R));
    assert(!hvf_access(m, UINT64_MAX, 16, HVF_PAGE_R));
    assert(hvf_brk(m, 0) == 0x401000);
    assert(hvf_brk(m, 0x402001) == 0x402001);
    assert(hvf_access(m, 0x401000, 8192, HVF_PAGE_W));
    assert(hvf_brk(m, 0x401000) == 0x401000);
    assert(!hvf_access(m, 0x401000, 1, HVF_PAGE_R));
    assert(hvf_mmap(m, 0, 4096, 7, 0x22, -1, 0) == -22);
    int64_t a = hvf_mmap(m, 0, 8192, 3, 0x22, -1, 0);
    assert(a > 0 && m->dirty);
    assert(hvf_access(m, a + 4095, 2, HVF_PAGE_W));
    m->ram[a] = 42;
    assert(hvf_mprotect(m, a, 4096, 0) == 0);
    assert(!hvf_access(m, a, 1, HVF_PAGE_R));
    assert(hvf_mprotect(m, a, 4096, 1) == 0);
    assert(hvf_access(m, a, 1, HVF_PAGE_R));
    assert(!hvf_access(m, a, 1, HVF_PAGE_W));
    assert(hvf_mprotect(m, a, 12288, 3) == -12);
    assert(!hvf_access(m, a, 1, HVF_PAGE_W));
    assert(hvf_munmap(m, 0x400000, 4096) == -22);
    assert(hvf_munmap(m, a, 8192) == 0);
    assert(!hvf_access(m, a, 1, HVF_PAGE_R));
    assert(hvf_mmap(m, a, 8192, 3, 0x22, -1, 0) == a);
    assert(m->ram[a] == 0);
    hvf_memory_init(m, HVF_STACK_BASE);
    assert(hvf_mmap(m, 0, 4096, 3, 0x22, -1, 0) == -12);
    free(m->ram);
    free(m);
    return 0;
}
