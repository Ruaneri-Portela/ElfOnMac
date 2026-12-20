#ifndef EOM_HVF_ARM64_TRAP_H
#define EOM_HVF_ARM64_TRAP_H
#include <stdint.h>

/* ESR_ELx exception class and immediate for AArch64 SVC/HVC. */
static inline int hvf_trap_matches(uint64_t syndrome, unsigned ec, unsigned imm)
{
    return ((syndrome >> 26) & 63u) == ec && (syndrome & 0xffffu) == imm;
}

static inline int hvf_trap_at(uint64_t pc, uint64_t instruction)
{
    /* Accept either PC convention exposed by HVF for an HVC exit. */
    return pc == instruction || pc == instruction + 4;
}

static inline int hvf_trap_is_syscall(uint64_t syndrome, uint64_t pc,
                                      uint64_t vector, uint64_t esr,
                                      uint64_t spsr, uint64_t elr)
{
    /* EL0t only (including the nRW bit); ELR is the post-SVC PC. */
    return hvf_trap_matches(syndrome, 0x16, 5) && hvf_trap_at(pc, vector) &&
           hvf_trap_matches(esr, 0x15, 0) && (spsr & 0x1fu) == 0 &&
           elr >= 4 && (elr & 3u) == 0;
}
#endif
