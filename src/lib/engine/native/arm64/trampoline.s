.text
.align 2

.global _hook_syscall_dispatch
.global _hook_read
.global _hook_write
.global _hook_exit
.global _hook_open
.global _hook_close
.global _hook_mmap
.global _hook_mprotect
.global _hook_munmap
.global _hook_brk
.global _hook_fcntl

.global _trampoline_undefined_syscall
.global _trampoline_undefined_syscall_patch_stack
.global _trampoline_undefined_syscall_patch_function
.global _trampoline_undefined_syscall_patch_x18_enter
.global _trampoline_undefined_syscall_patch_jit_top_fn
.global _trampoline_undefined_syscall_patch_fallback_fn
.global _trampoline_undefined_syscall_patch_retaddr_arg
.global _trampoline_undefined_syscall_patch_exit_tp
.global _trampoline_undefined_syscall_patch_point
.global _trampoline_undefined_syscall_end

.global _trampoline_defined_syscall
.global _trampoline_defined_syscall_patch_point_stack
.global _trampoline_defined_syscall_patch_jit_top_fn
.global _trampoline_defined_syscall_patch_fallback_fn
.global _trampoline_defined_syscall_patch_retaddr_arg
.global _trampoline_defined_syscall_patch_x18_enter
.global _trampoline_defined_syscall_patch_exit_tp
.global _trampoline_defined_syscall_patch_point_handler
.global _trampoline_defined_syscall_patch_point_retaddr
.global _trampoline_defined_syscall_end

.global _run_linux_entry

.extern _jit_stack_top
.extern _g_guest_auxv
.extern _g_guest_envp
.extern _g_guest_envc

.extern _get_syscall_function
.extern _g_host_tp
.extern _os_read
.extern _os_write
.extern _os_exit
.extern _os_open
.extern _os_close
.extern _os_mmap
.extern _os_mprotect
.extern _os_munmap
.extern _os_brk
.extern _os_fcntl
.extern _eom_probe_frame

/* ============================================================================
 * Hooks simples
 * ============================================================================
 */

_hook_read:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_read
    ldp x29, x30, [sp], #16
    ret

_hook_write:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_write
    ldp x29, x30, [sp], #16
    ret

_hook_open:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_open
    ldp x29, x30, [sp], #16
    ret

_hook_close:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_close
    ldp x29, x30, [sp], #16
    ret

_hook_exit:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    /* Diagnostic: log the armed musl lock word at thread exit (leaked
     * congestion detection). x0 is the exit code: preserve it. */
    stp x0, x1, [sp, #-16]!
    bl _eom_thread_exit_trace
    ldp x0, x1, [sp], #16
    bl _os_exit
    udf #0

/* Inicio de uma thread do convidado:
 *   x0 = topo da stack do convidado, x1 = TLS (0 = manter),
 *   x2 = array {x1..x30, entry} do estado no clone.
 * x16/x17 sao scratch pela ABI: perdem-se na entrada da thread. */
.global _run_guest_thread
_run_guest_thread:
    mov     sp, x0
    /* Guest TP is virtual: TPIDR_EL0 always holds the host TP, and guest
     * MRS/MSR tpidr_el0 are patched to the per-thread shadow (registered
     * by thread_starter). Never install guest TLS in the real TP: Darwin
     * signal delivery and sigreturn need the host TP. */
    str     x2, [sp, #-16]!          // base do array na stack
    mov     x17, x2
    ldp     x1, x2, [x17], #16       // x1,x2
    add     x17, x17, #8            // salta x3
    ldp     x4, x5, [x17], #16
    ldp     x6, x7, [x17], #16
    ldp     x8, x9, [x17], #16
    add     x17, x17, #8            // salta x10
    ldp     x11, x12, [x17], #16
    ldp     x13, x14, [x17], #16
    ldr     x15, [x17], #8
    add     x17, x17, #16           // salta x16,x17
    ldp     x18, x19, [x17], #16
    ldp     x20, x21, [x17], #16
    ldp     x22, x23, [x17], #16
    ldp     x24, x25, [x17], #16
    ldp     x26, x27, [x17], #16
    ldp     x28, x29, [x17], #16
    ldr     x30, [x17], #8
    ldr     x16, [x17]              // entry
    ldr     x17, [sp], #16          // base
    ldr     x3, [x17, #16]          // x3
    ldr     x10, [x17, #72]         // x10
    ldr     x17, [x17, #128]        // x17
    // Linux clone returns zero in the child. Only the guest wrapper
    // knows whether its function and argument live on the stack or in GPRs.
    mov     x0, xzr
    br      x16

_hook_mmap:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_mmap
    ldp x29, x30, [sp], #16
    ret

_hook_mprotect:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_mprotect
    ldp x29, x30, [sp], #16
    ret

_hook_munmap:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_munmap
    ldp x29, x30, [sp], #16
    ret

_hook_brk:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_brk
    ldp x29, x30, [sp], #16
    ret

_hook_fcntl:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _os_fcntl
    ldp x29, x30, [sp], #16
    ret

/* ============================================================================
 * Hook syscall_dispatch
 * ============================================================================
 */

_hook_syscall_dispatch:
    stp x29, x30, [sp, #-16]!
    mov x29, sp

    stp x0, x1, [sp, #-16]!
    stp x2, x3, [sp, #-16]!
    stp x4, x5, [sp, #-16]!
    stp x6, x7, [sp, #-16]!

    mov x0, x8
    bl _get_syscall_function
    cbz x0, .Lnosys
    mov x8, x0

    ldp x6, x7, [sp], #16
    ldp x4, x5, [sp], #16
    ldp x2, x3, [sp], #16
    ldp x0, x1, [sp], #16

    blr x8
    b .Lret

.Lnosys:
    add sp, sp, #64
    mov x0, #-38

.Lret:
    ldp x29, x30, [sp], #16
    ret

/* ============================================================================
 * Trampoline indefinida
 * ============================================================================
 */
_trampoline_undefined_syscall:
    /* SP must stay 16-byte aligned for any memory access using it as base:
     * one 16-byte push keeps that invariant while saving both registers. */
    stp     x28, x16, [sp, #-16]!         // guarda x28 do convidado e x16
    mov     x28, sp                      // salva SP original

_trampoline_undefined_syscall_patch_stack:
    /* Stage the save frame on the guest stack itself: correct per guest
     * thread by construction. Copied to the JIT slice below. */
    mov     x16, sp
    and     x16, x16, #-16
    mov     sp, x16
    sub     sp, sp, #0x500
    str     x16, [sp, #536]              // SP do convidado no svc (diagnostico)
    stp     q0, q1, [sp, #0]
    stp     q2, q3, [sp, #32]
    stp     q4, q5, [sp, #64]
    stp     q6, q7, [sp, #96]

    //sub     sp, sp, (31*8 + 16)

    // NÃO salva x0
    str     x1,  [sp, #256]

    stp     x2,  x3,  [sp, #272]
    stp     x4,  x5,  [sp, #288]
    stp     x6,  x7,  [sp, #304]
    stp     x8,  x9,  [sp, #320]
    stp     x10, x11, [sp, #336]
    stp     x12, x13, [sp, #352]
    stp     x14, x15, [sp, #368]
    stp     x16, x17, [sp, #384]
    stp     x18, x19, [sp, #400]
    stp     x20, x21, [sp, #416]
    stp     x22, x23, [sp, #432]
    stp     x24, x25, [sp, #448]
    stp     x26, x27, [sp, #464]
    str     x28, [sp, #480]
    str     x29, [sp, #488]

    str     x30, [sp, #496]
    mrs     x9, nzcv
    str     x9,  [sp, #504]
    mrs     x9, fpcr
    str     x9, [sp, #544]
    mrs     x9, fpsr
    str     x9, [sp, #552]
    str     x0,  [sp, #520]              // x0 guest (o helper o destroi)
    mrs     x9, tpidr_el0                // guest TP at entry (before any host call)
    str     x9,  [sp, #528]
    add     x16, sp, #768
    stp     q8, q9, [x16, #0]
    stp     q10, q11, [x16, #32]
    stp     q12, q13, [x16, #64]
    stp     q14, q15, [x16, #96]
    stp     q16, q17, [x16, #128]
    stp     q18, q19, [x16, #160]
    stp     q20, q21, [x16, #192]
    stp     q22, q23, [x16, #224]
    stp     q24, q25, [x16, #256]
    stp     q26, q27, [x16, #288]
    stp     q28, q29, [x16, #320]
    stp     q30, q31, [x16, #352]

    /* Switch to this host thread's JIT stack slice. The top comes from
     * pthread-specific storage via a C helper: __thread offsets relative
     * to TPIDRRO_EL0 differ per thread on Darwin, so patched TLS offsets
     * computed on the main thread pointed at garbage in guest threads. */
_trampoline_undefined_syscall_patch_jit_top_fn:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                 // x0 = slice top (frame staged on guest stack)
    ldr     x17, [x0, #-16]     // cursor: next free frame top
    /* Clamp a leaked cursor near the bottom instead of resetting to the top:
     * resetting would reuse frames that are still active (for example the
     * C locals of an interrupted hook). */
    mov     x11, #0xF0000
    sub     x11, x0, x11
    cmp     x17, x11
    b.hs    5f
    mov     x17, x11
5:  sub     x16, x17, #0x500    // frame base
    str     x16, [x0, #-16]     // cursor = frame base
    str     x0, [x16, #1248]    // slice top in frame
    str     x17, [x16, #1240]   // frame top in frame
    mov     x12, x16            // frame base
    mov     x17, sp             // staged frame (guest stack)
    mov     x10, #0x480
6:  ldr     x11, [x17], #8
    str     x11, [x16], #8
    subs    x10, x10, #8
    b.ne    6b
    mov     sp, x12
    /* Keep TPIDR_EL0 on the host TP. The guest TP lives in the per-thread
     * shadow used by the patched MRS/MSR tpidr_el0 trampolines, so signal
     * frames and Darwin's sigreturn always see a valid host TP. */
    ldr     x16, [sp, #528]              // entry TP snapshot (host)
    lsr     x10, x16, #16
    cbz     x10, 7f
    mov     x9, x16
    b       8f
7:
_trampoline_undefined_syscall_patch_fallback_fn:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                 // x0 = per-thread last good guest TP
    mov     x9, x0
8:  str     x9, [sp, #512]
    /* O helper chamou codigo C e destruiu x0-x18: restaura os args
     * da syscall a partir da frame antes do handler. */
    ldr     x0, [sp, #520]
    ldr     x1, [sp, #256]
    ldp     x2, x3, [sp, #272]
    ldp     x4, x5, [sp, #288]
    ldp     x6, x7, [sp, #304]
    ldp     x8, x9, [sp, #320]
    ldp     x10, x11, [sp, #336]
    ldp     x12, x13, [sp, #352]
    ldp     x14, x15, [sp, #368]
    ldp     x16, x17, [sp, #384]
_trampoline_undefined_syscall_patch_retaddr_arg:
    movz    x6, #0
    movk    x6, #0, lsl #16
    movk    x6, #0, lsl #32
    movk    x6, #0, lsl #48     // x6 = resume PC (svc+4)
    mov     x7, sp              // x7 = save frame base
_trampoline_undefined_syscall_patch_function:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                         // chama handler
_trampoline_undefined_syscall_patch_x18_enter:
    /* Back to guest code: re-enable the custom x18 ABI. x0 holds the
     * syscall result, so keep it in a free frame slot across the call. */
    str     x0, [sp, #560]
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                         // eom_x18_guest_enter()
    ldr     x0, [sp, #560]
_trampoline_undefined_syscall_patch_exit_tp:
    ldr     x16, [sp, #1248]             // slice top
    ldr     x9, [sp, #1240]              // frame top
    str     x9, [x16, #-16]              // release frame (cursor)
    add     x16, sp, #768
    ldp     q8, q9, [x16, #0]
    ldp     q10, q11, [x16, #32]
    ldp     q12, q13, [x16, #64]
    ldp     q14, q15, [x16, #96]
    ldp     q16, q17, [x16, #128]
    ldp     q18, q19, [x16, #160]
    ldp     q20, q21, [x16, #192]
    ldp     q22, q23, [x16, #224]
    ldp     q24, q25, [x16, #256]
    ldp     q26, q27, [x16, #288]
    ldp     q28, q29, [x16, #320]
    ldp     q30, q31, [x16, #352]

    // restaura flags e registradores (exceto x0)
    ldr     x9, [sp, #544]
    msr     fpcr, x9
    ldr     x9, [sp, #552]
    msr     fpsr, x9
    ldr     x9, [sp, #504]
    msr     nzcv, x9
    ldr     x30, [sp, #496]

    ldr     x29, [sp, #488]
    ldr     x28, [sp, #480]
    ldp     x26, x27, [sp, #464]
    ldp     x24, x25, [sp, #448]
    ldp     x22, x23, [sp, #432]
    ldp     x20, x21, [sp, #416]
    ldp     x18, x19, [sp, #400]
    ldp     x16, x17, [sp, #384]
    ldp     x14, x15, [sp, #368]
    ldp     x12, x13, [sp, #352]
    ldp     x10, x11, [sp, #336]
    ldp     x8,  x9,  [sp, #320]
    ldp     x6,  x7,  [sp, #304]
    ldp     x4,  x5,  [sp, #288]
    ldp     x2,  x3,  [sp, #272]
    ldr     x1,  [sp, #256]

    ldp     q0, q1, [sp, #0]
    ldp     q2, q3, [sp, #32]
    ldp     q4, q5, [sp, #64]
    ldp     q6, q7, [sp, #96]

    //add     sp, sp, #(31*8 + 16)

    ldr     x28, [sp, #480]
    mov     x16, x28
    ldr     x16, [x16]
    mov     sp, x28
    add     sp, sp, #16
    mov     x28, x16                    // restaura SP original
    ldr     x16, [sp, #-8]              // restaura x16 sem scratch adicional

_trampoline_undefined_syscall_patch_point:
    nop                                 // patched to B svc+4 (preserves x16)
    nop
    nop
    nop
    nop

_trampoline_undefined_syscall_end:


/* ============================================================================
 * Trampoline definida
 * ============================================================================
 */

_trampoline_defined_syscall:
    /* One 16-byte push: keeps SP 16-byte aligned for later SP-based stores. */
    stp     x28, x16, [sp, #-16]!         // guarda x28 do convidado e x16
    mov     x28, sp

_trampoline_defined_syscall_patch_point_stack:
    /* Stage save frame on guest stack (ver trampoline indefinida). */
    mov     x16, sp
    and     x16, x16, #-16
    mov     sp, x16
    sub     sp, sp, #0x500
    str     x16, [sp, #536]              // SP do convidado no svc (diagnostico)
    stp     q0, q1, [sp, #0]
    stp     q2, q3, [sp, #32]
    stp     q4, q5, [sp, #64]
    stp     q6, q7, [sp, #96]

    //sub     sp, sp, #(31*8 + 16)

    // NÃO salva x0
    str     x1,  [sp, #256]

    stp     x2,  x3,  [sp, #272]
    stp     x4,  x5,  [sp, #288]
    stp     x6,  x7,  [sp, #304]
    stp     x8,  x9,  [sp, #320]
    stp     x10, x11, [sp, #336]
    stp     x12, x13, [sp, #352]
    stp     x14, x15, [sp, #368]
    stp     x16, x17, [sp, #384]
    stp     x18, x19, [sp, #400]
    stp     x20, x21, [sp, #416]
    stp     x22, x23, [sp, #432]
    stp     x24, x25, [sp, #448]
    stp     x26, x27, [sp, #464]
    str     x28, [sp, #480]
    str     x29, [sp, #488]

    str     x30, [sp, #496]
    mrs     x9, nzcv
    str     x9,  [sp, #504]
    mrs     x9, fpcr
    str     x9, [sp, #544]
    mrs     x9, fpsr
    str     x9, [sp, #552]
    str     x0,  [sp, #520]              // x0 guest (o helper o destroi)
    mrs     x9, tpidr_el0                // guest TP at entry (before any host call)
    str     x9,  [sp, #528]
    add     x16, sp, #768
    stp     q8, q9, [x16, #0]
    stp     q10, q11, [x16, #32]
    stp     q12, q13, [x16, #64]
    stp     q14, q15, [x16, #96]
    stp     q16, q17, [x16, #128]
    stp     q18, q19, [x16, #160]
    stp     q20, q21, [x16, #192]
    stp     q22, q23, [x16, #224]
    stp     q24, q25, [x16, #256]
    stp     q26, q27, [x16, #288]
    stp     q28, q29, [x16, #320]
    stp     q30, q31, [x16, #352]

    /* Switch to this host thread's JIT stack slice. The top comes from
     * pthread-specific storage via a C helper: __thread offsets relative
     * to TPIDRRO_EL0 differ per thread on Darwin, so patched TLS offsets
     * computed on the main thread pointed at garbage in guest threads. */
_trampoline_defined_syscall_patch_jit_top_fn:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                 // x0 = slice top (frame staged on guest stack)
    ldr     x17, [x0, #-16]     // cursor: next free frame top
    /* Clamp a leaked cursor near the bottom instead of resetting to the top:
     * resetting would reuse frames that are still active (for example the
     * C locals of an interrupted hook). */
    mov     x11, #0xF0000
    sub     x11, x0, x11
    cmp     x17, x11
    b.hs    5f
    mov     x17, x11
5:  sub     x16, x17, #0x500    // frame base
    str     x16, [x0, #-16]     // cursor = frame base
    str     x0, [x16, #1248]    // slice top in frame
    str     x17, [x16, #1240]   // frame top in frame
    mov     x12, x16            // frame base
    mov     x17, sp             // staged frame (guest stack)
    mov     x10, #0x480
6:  ldr     x11, [x17], #8
    str     x11, [x16], #8
    subs    x10, x10, #8
    b.ne    6b
    mov     sp, x12
    /* TPIDR_EL0 stays on the host TP; the guest TP is only stored in the
     * frame for bookkeeping (see the undefined trampoline above). */
    ldr     x16, [sp, #528]              // entry TP snapshot (host)
    lsr     x10, x16, #16
    cbz     x10, 7f
    mov     x9, x16
    b       8f
7:
_trampoline_defined_syscall_patch_fallback_fn:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                 // x0 = per-thread last good guest TP
    mov     x9, x0
8:  str     x9, [sp, #512]
    /* O helper chamou codigo C e destruiu x0-x18: restaura os args
     * da syscall a partir da frame antes do handler. */
    ldr     x0, [sp, #520]
    ldr     x1, [sp, #256]
    ldp     x2, x3, [sp, #272]
    ldp     x4, x5, [sp, #288]
    ldp     x6, x7, [sp, #304]
    ldp     x8, x9, [sp, #320]
    ldp     x10, x11, [sp, #336]
    ldp     x12, x13, [sp, #352]
    ldp     x14, x15, [sp, #368]
    ldp     x16, x17, [sp, #384]
_trampoline_defined_syscall_patch_retaddr_arg:
    movz    x6, #0
    movk    x6, #0, lsl #16
    movk    x6, #0, lsl #32
    movk    x6, #0, lsl #48     // x6 = resume PC (svc+4)
    mov     x7, sp              // x7 = save frame base
_trampoline_defined_syscall_patch_point_handler:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16
_trampoline_defined_syscall_patch_x18_enter:
    /* Back to guest code: re-enable the custom x18 ABI. x0 holds the
     * syscall result, so keep it in a free frame slot across the call. */
    str     x0, [sp, #560]
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                         // eom_x18_guest_enter()
    ldr     x0, [sp, #560]
_trampoline_defined_syscall_patch_exit_tp:
    ldr     x16, [sp, #1248]             // slice top
    ldr     x9, [sp, #1240]              // frame top
    str     x9, [x16, #-16]              // release frame (cursor)
    add     x16, sp, #768
    ldp     q8, q9, [x16, #0]
    ldp     q10, q11, [x16, #32]
    ldp     q12, q13, [x16, #64]
    ldp     q14, q15, [x16, #96]
    ldp     q16, q17, [x16, #128]
    ldp     q18, q19, [x16, #160]
    ldp     q20, q21, [x16, #192]
    ldp     q22, q23, [x16, #224]
    ldp     q24, q25, [x16, #256]
    ldp     q26, q27, [x16, #288]
    ldp     q28, q29, [x16, #320]
    ldp     q30, q31, [x16, #352]

    ldr     x9, [sp, #544]
    msr     fpcr, x9
    ldr     x9, [sp, #552]
    msr     fpsr, x9
    ldr     x9, [sp, #504]
    msr     nzcv, x9
    ldr     x30, [sp, #496]

    ldr     x29, [sp, #488]
    ldr     x28, [sp, #480]
    ldp     x26, x27, [sp, #464]
    ldp     x24, x25, [sp, #448]
    ldp     x22, x23, [sp, #432]
    ldp     x20, x21, [sp, #416]
    ldp     x18, x19, [sp, #400]
    ldp     x16, x17, [sp, #384]
    ldp     x14, x15, [sp, #368]
    ldp     x12, x13, [sp, #352]
    ldp     x10, x11, [sp, #336]
    ldp     x8,  x9,  [sp, #320]
    ldp     x6,  x7,  [sp, #304]
    ldp     x4,  x5,  [sp, #288]
    ldp     x2,  x3,  [sp, #272]
    ldr     x1,  [sp, #256]

    //add     sp, sp, #(31*8 + 16)

    ldp     q0, q1, [sp, #0]
    ldp     q2, q3, [sp, #32]
    ldp     q4, q5, [sp, #64]
    ldp     q6, q7, [sp, #96]
    ldr     x28, [sp, #480]
    mov     x16, x28
    ldr     x16, [x16]
    mov     sp, x28
    add     sp, sp, #16
    mov     x28, x16
    ldr     x16, [sp, #-8]              // restaura x16 sem scratch adicional

_trampoline_defined_syscall_patch_point_retaddr:
    nop                                 // patched to B svc+4 (preserves x16)
    nop
    nop
    nop
    nop

_trampoline_defined_syscall_end:

/* ============================================================================
 * Entry Linux
 * ============================================================================
 */

_run_linux_entry:
    // x0 = entry, x1 = argc, x2 = argv, x3 = guest stack top
    mov x25, x0
    mov x19, x1        // x19 = argc
    mov x20, x2        // x20 = argv

    mov x9, x3
    bic x9, x9, #15    // topo da stack alinhado a 16 bytes

    // Layout inicial (ABI Linux AArch64):
    //   argc, argv[0..argc-1], NULL, envp[0..envc-1], NULL, auxv[...]
    // Reserva com folga para envp e auxv. Múltiplo de 16 mantém SP alinhado.
    adrp x22, _g_guest_envc@PAGE
    ldr x22, [x22, _g_guest_envc@PAGEOFF]
    add x10, x22, x19
    // + EOM_ENTRY_TOP_RESERVE (64 words = 512 bytes): AT_RANDOM and
    // AT_EXECFN data written by the loader at the top of the stack.
    add x10, x10, #(2 + 2*32 + 2 + 64)
    lsl x10, x10, #3
    add x10, x10, #15
    bic x10, x10, #15
    sub x9, x9, x10
    mov sp, x9

    str x19, [x9], #8             // argc  <-- SP do _start aponta para aqui
    mov x21, #0
1:
    cmp x21, x19
    b.ge 2f
    ldr x22, [x20, x21, lsl #3]   // argv[i]
    str x22, [x9], #8
    add x21, x21, #1
    b 1b
2:
    str xzr, [x9], #8             // argv[argc] = NULL
    adrp x22, _g_guest_envp@PAGE
    ldr x22, [x22, _g_guest_envp@PAGEOFF]
    adrp x23, _g_guest_envc@PAGE
    ldr x23, [x23, _g_guest_envc@PAGEOFF]
    mov x21, #0
5:
    cmp x21, x23
    b.ge 6f
    ldr x24, [x22, x21, lsl #3]
    str x24, [x9], #8
    add x21, x21, #1
    b 5b
6:
    str xzr, [x9], #8             // envp[envc] = NULL

    // copia pares (type,value) de _g_guest_auxv ate AT_NULL
    adrp x22, _g_guest_auxv@PAGE
    ldr x22, [x22, _g_guest_auxv@PAGEOFF]
    cbz x22, 4f
3:
    ldr x23, [x22], #8            // type
    str x23, [x9], #8
    ldr x24, [x22], #8            // value
    str x24, [x9], #8
    cbnz x23, 3b                // para depois de AT_NULL (type 0)
4:

    // chama entry
    // ABI do kernel no inicio do processo: x0 = rtld_fini (0 em binarios
    // estaticos; o ld.so preenche o proprio valor no seu _start). Nunca
    // passe o endereco de entrada aqui: o convidado o registaria no atexit
    // e reentraria em _start no exit.
    /* Enter the custom x18 ABI, preserving every register the guest entry
     * may observe (the C call clobbers x0-x18 and x30). x18 is restored
     * after enabling, as the ABI contract requires. */
    sub sp, sp, #160
    stp x0, x1, [sp]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x30, [sp, #144]
    bl _eom_x18_guest_enter
    ldp x0, x1, [sp]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x30, [sp, #144]
    add sp, sp, #160
    /* Top-level return: the guest's outermost frame must not return into
     * host code (the lr of the bl above is the next function's entry, which
     * used to self-loop). Point it at a BRK marker that the trap handler
     * turns into a clean exit with x0 as the status. */
    adrp x30, _eom_guest_return_trap@PAGE
    add x30, x30, _eom_guest_return_trap@PAGEOFF
    mov x0, #0
    br x25

/* Landing pad for a return from the guest's outermost frame. */
.global _eom_guest_return_trap
_eom_guest_return_trap:
    brk #0xDFFF

/* ============================================================================
 * Retomada de contexto do convidado sem __sigreturn do Darwin
 * ============================================================================
 * x0 = state: { x0..x30, sp, pc, cpsr } (34 u64)
 * x1 = stub de 24 bytes:  ldr x10, [pc, #8]; b pc; .quad x10_do_convidado
 * O ultimo registrador (x10) e restaurado pelo stub, pois nao ha mais
 * nenhum registrador livre para carregar o PC.
 */
.global _eom_guest_sigresume
_eom_guest_sigresume:
    mov     x16, x0
    ldr     x9, [x16, #248]              // sp do convidado
    sub     x9, x9, #48
    str     x1,  [x9, #32]               // stub
    ldr     x10, [x16, #0]
    str     x10, [x9, #0]                // x0
    ldr     x10, [x16, #72]
    str     x10, [x9, #8]                // x9
    ldr     x10, [x16, #80]
    str     x10, [x9, #16]               // x10
    ldr     x10, [x16, #128]
    str     x10, [x9, #24]               // x16
    ldr     x10, [x16, #264]             // cpsr
    msr     nzcv, x10
    ldp     x1,  x2,  [x16, #8]
    ldp     x3,  x4,  [x16, #24]
    ldp     x5,  x6,  [x16, #40]
    ldp     x7,  x8,  [x16, #56]
    ldp     x11, x12, [x16, #88]
    ldp     x13, x14, [x16, #104]
    ldp     x15, x17, [x16, #120]
    ldp     x18, x19, [x16, #144]
    ldp     x20, x21, [x16, #160]
    ldp     x22, x23, [x16, #176]
    ldp     x24, x25, [x16, #192]
    ldp     x26, x27, [x16, #208]
    ldp     x28, x29, [x16, #224]
    ldr     x30, [x16, #240]
    mov     sp, x9
    ldr     x10, [sp, #32]
    ldr     x0,  [sp, #0]
    ldr     x9,  [sp, #8]
    ldr     x16, [sp, #24]
    add     sp, sp, #48
    br      x10

/* Retomada quando o stub PC-relativo nao e possivel (PC no dyld shared
 * cache): usa x16 como portador do salto e o sacrifica. x0 = state,
 * x1 = pc alvo. EOM_RESUME_CLOBBER_X16 controla o uso no lado C. */
.global _eom_guest_sigresume_x16
_eom_guest_sigresume_x16:
    mov     x16, x0
    ldr     x9, [x16, #248]
    sub     x9, x9, #32
    str     x1, [x9, #24]                // pc alvo
    ldr     x10, [x16, #0]
    str     x10, [x9, #0]                // x0
    ldr     x10, [x16, #72]
    str     x10, [x9, #8]                // x9
    ldr     x10, [x16, #264]
    msr     nzcv, x10
    ldp     x1,  x2,  [x16, #8]
    ldp     x3,  x4,  [x16, #24]
    ldp     x5,  x6,  [x16, #40]
    ldp     x7,  x8,  [x16, #56]
    ldr     x10, [x16, #80]
    ldp     x11, x12, [x16, #88]
    ldp     x13, x14, [x16, #104]
    ldp     x15, x17, [x16, #120]
    ldp     x18, x19, [x16, #144]
    ldp     x20, x21, [x16, #160]
    ldp     x22, x23, [x16, #176]
    ldp     x24, x25, [x16, #192]
    ldp     x26, x27, [x16, #208]
    ldp     x28, x29, [x16, #224]
    ldr     x30, [x16, #240]
    mov     sp, x9
    ldr     x16, [sp, #24]
    ldr     x0, [sp, #0]
    ldr     x9, [sp, #8]
    add     sp, sp, #32
    br      x16

/* uintptr_t eom_read_x18(void): observe the live platform register. */
.globl _eom_read_x18
_eom_read_x18:
    mov     x0, x18
    ret

/* uintptr_t eom_read_tpidr(void): observe the live thread pointer. */
.globl _eom_read_tpidr
_eom_read_tpidr:
    mrs     x0, tpidr_el0
    ret
