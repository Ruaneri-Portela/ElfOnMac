#ifndef EOM_GUEST_X86_EMIT_H
#define EOM_GUEST_X86_EMIT_H
#include <stddef.h>
#include <stdint.h>
#define EOM_X86_TRAMP_CAP 512
/* True when CPUID and XCR0 permit saving AVX state. */
int eom_x86_avx_enabled(void);
/* Frame matches the x86 syscall dispatcher ABI. Result slot is a frame
 * register index (0 for rax); slot 7 (rsp) is not supported. */
size_t eom_x86_emit(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                    uint64_t context,unsigned result_slot,uintptr_t ret,
                    const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc);
/* The leaf getter may clobber caller-saved GPRs, but must not touch
 * FP/SIMD state or call another function. It allows the FP save area
 * and all C calls to live on the private host stack. */
size_t eom_x86_emit_leaf(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                         uint64_t context,unsigned result_slot,uintptr_t ret,
                         const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc);
/* Integer-only variants: the getter and dispatch must not touch x87/SSE
 * state, so the FP save area is skipped. */
size_t eom_x86_emit_int(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                        uint64_t context,unsigned result_slot,uintptr_t ret,
                        const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc);
size_t eom_x86_emit_leaf_int(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                             uint64_t context,unsigned result_slot,uintptr_t ret,
                             const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc);
/* %gs-relative offsets of the pthread TSD slots holding this thread's hook
 * stack and the guest rsp saved at entry.  Negative until located at startup:
 * the legacy entry then builds the frame on the guest stack. */
extern int32_t eom_x86_hook_gs_hook;
extern int32_t eom_x86_hook_gs_save;
#endif
