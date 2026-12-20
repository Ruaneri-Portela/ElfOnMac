#include "src/lib/engine/hvf/arm64/trap.h"
#include <assert.h>

int main(void)
{
    const uint64_t hvc = (0x16ULL << 26) | (1ULL << 25) | 5;
    const uint64_t svc = (0x15ULL << 26) | (1ULL << 25);
    const uint64_t vector = 0x8400, elr = 0x400004;
    assert(hvf_trap_is_syscall(hvc, vector, vector, svc, 0, elr));
    assert(hvf_trap_is_syscall(hvc, vector + 4, vector, svc, 0xf0000000, elr));
    assert(!hvf_trap_is_syscall(hvc, vector + 8, vector, svc, 0, elr));
    assert(!hvf_trap_is_syscall(hvc ^ 1, vector, vector, svc, 0, elr));
    assert(!hvf_trap_is_syscall(svc, vector, vector, svc, 0, elr));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, svc | 1, 0, elr));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, hvc, 0, elr));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, svc, 5, elr));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, svc, 0x10, elr));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, svc, 0, 0));
    assert(!hvf_trap_is_syscall(hvc, vector, vector, svc, 0, elr + 2));
    return 0;
}
