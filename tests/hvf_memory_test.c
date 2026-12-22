#define _POSIX_C_SOURCE 200809L
#include "src/lib/engine/hvf/arm64/memory.h"
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>

int main(void)
{
    struct hvf_memory *m = calloc(1, sizeof(*m));
    assert(m);
    m->ram = calloc(1, HVF_RAM);
    assert(m->ram);
    m->flags[0x400000 / HVF_PAGE] = HVF_PAGE_IMAGE | HVF_PAGE_R | HVF_PAGE_X;
    m->flags[0x3ff000 / HVF_PAGE] = HVF_PAGE_IMAGE | HVF_PAGE_R | HVF_PAGE_W;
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
    assert(hvf_span(m, a, 1, HVF_PAGE_R) == m->ram + a);
    assert(!hvf_span(m, UINT64_MAX, 1, HVF_PAGE_R));
    assert(hvf_span(m, UINT64_MAX, 0, HVF_PAGE_R) == m->ram);
    char str[8];
    m->ram[a + 4095] = 'x'; m->ram[a + 4096] = 0;
    assert(hvf_string(m, a + 4095, str, sizeof(str)) == 0 && str[0] == 'x');
    assert(hvf_string(m, a + 4095, str, 1) == -36);
    assert(hvf_mprotect(m, a + 4096, 4096, 0) == 0);
    assert(hvf_string(m, a + 4095, str, sizeof(str)) == -14);
    assert(hvf_mprotect(m, a + 4096, 4096, 3) == 0);
    assert(hvf_mprotect(m, a, 4096, 0) == 0);
    assert(!hvf_access(m, a, 1, HVF_PAGE_R));
    assert(hvf_mprotect(m, a, 4096, 1) == 0);
    assert(hvf_access(m, a, 1, HVF_PAGE_R));
    assert(!hvf_access(m, a, 1, HVF_PAGE_W));
    assert(hvf_mprotect(m, a, 12288, 3) < 0);
    assert(!hvf_access(m, a, 1, HVF_PAGE_W));
    assert(hvf_mprotect(m, 0x3ff000, 4096, 1) == 0);
    assert(hvf_mprotect(m, 0x3ff000, 4096, 3) == -13);
    assert(hvf_munmap(m, 0x400000, 4096) == -22);
    assert(hvf_mmap(m, 0x400000, 4096, 3, 0x32, -1, 0) == -22);
    assert(hvf_munmap(m, a, 8192) == 0);
    assert(!hvf_access(m, a, 1, HVF_PAGE_R));
    assert(hvf_mmap(m, a, 8192, 3, 0x22, -1, 0) == a);
    assert(m->ram[a] == 0);
    char path[] = "/tmp/eom-hvf-map-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    int wo = open(path, O_WRONLY);
    assert(wo >= 0);
    assert(unlink(path) == 0);
    assert(write(fd, "abc", 3) == 3);
    assert(hvf_mmap_file(m, 0, 4096, 1, 2, wo, 0) == -13);
    close(wo);
    assert(hvf_mmap(m, a, 4096, 3, 0x100032, -1, 0) == -22);
    int64_t f = hvf_mmap_file(m, 0, 4096, 3, 2, fd, 0);
    assert(f > 0 && m->ram[f] == 'a' && m->ram[f+2] == 'c');
    assert(m->ram[f+3] == 0);
    m->ram[f] = 'z';
    char c;
    assert(lseek(fd, 0, SEEK_SET) == 0 && read(fd, &c, 1) == 1 && c == 'a');
    /* Paginas alem do EOF sao zeradas (ld.so mapeia .bss junto); W+X nao. */
    int64_t past = hvf_mmap_file(m, 0, 8192, 1, 2, fd, 0);
    assert(past > 0 && m->ram[past + 4096] == 0);
    assert(hvf_munmap(m, past, 8192) == 0);
    assert(hvf_mmap_file(m, f, 4096, 5, 0x100002, fd, 0) == -17);
    assert(m->ram[f] == 'z');
    assert(hvf_mmap_file(m, f, 4096, 5, 0x12, fd, 0) == f);
    assert(m->ram[f] == 'a' && m->icache_dirty);
    assert(hvf_access(m, f, 1, HVF_PAGE_X));
    assert(!hvf_access(m, f, 1, HVF_PAGE_W));
    /* Wine-style W^X emulation: W+X is accepted but the page is mapped with
     * one side at a time; faults flip it. */
    assert(hvf_mprotect(m, f, 4096, 7) == 0);
    assert(hvf_wx_flip(m, f, 0) == 0);
    assert(hvf_wx_flip(m, f, 1) == 1);
    assert(hvf_wx_flip(m, f, 1) == 0);
    assert(hvf_wx_flip(m, f, 0) == 1);
    assert(hvf_mmap_file(m, f, 8192, 7, 0x12, fd, 0) == -22);
    assert(hvf_access(m, f, 1, HVF_PAGE_X));
    assert(hvf_munmap(m, f, 4096) == 0);
    close(fd);
    hvf_memory_init(m, HVF_STACK_BASE);
    assert(hvf_mmap(m, 0, 4096, 3, 0x22, -1, 0) == -12);
    hvf_memory_init(m, UINT64_MAX);
    assert(hvf_mmap(m, 0, 4096, 3, 0x22, -1, 0) == -12);
    free(m->ram);
    free(m);
    return 0;
}
