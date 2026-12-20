#ifndef ELFONMAC_OPENAL_BRIDGE_H
#define ELFONMAC_OPENAL_BRIDGE_H

#include <stdint.h>

/* Syscall used by the guest OpenAL shim to reach the host OpenAL module.
 * a0 = function name (guest string), a1 = saved register block.
 * 0x3000 is the libc stub range and 0x6000/0x6001 are OpenCL/Vulkan. */
#define EOM_OPENAL_SYSCALL 0x4000

/* Saved argument registers of one OpenAL call. i[0..7] mirror x0-x7
 * (rdi..r9 on x86-64) and f[0..7] hold the raw bits of d0-d7 (xmm0-7).
 * The host restores them, calls the real OpenAL.framework entry point and
 * writes the return registers back into i[0]/f[0]. */
typedef struct {
  uint64_t i[8];
  uint64_t f[8];
} eom_openal_block_t;

/* Host dispatch for one shim call. Returns the value left in x0/rax. */
int64_t eom_openal_syscall(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                           uint64_t a4, uint64_t a5);

#endif
