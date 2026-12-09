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
.global _trampoline_undefined_syscall_patch_stack_tls
.global _trampoline_undefined_syscall_patch_stack_base
.global _trampoline_undefined_syscall_patch_function
.global _trampoline_undefined_syscall_patch_good_tp_addr
.global _trampoline_undefined_syscall_patch_host_tp
.global _trampoline_undefined_syscall_patch_exit_tp
.global _trampoline_undefined_syscall_patch_point
.global _trampoline_undefined_syscall_end

.global _trampoline_defined_syscall
.global _trampoline_defined_syscall_patch_point_stack
.global _trampoline_defined_syscall_patch_stack_tls
.global _trampoline_defined_syscall_patch_stack_base
.global _trampoline_defined_syscall_patch_good_tp_addr
.global _trampoline_defined_syscall_patch_host_tp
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
    bl _os_exit
    udf #0

/* Inicio de uma thread do convidado:
 *   x0 = topo da stack do convidado, x1 = TLS (0 = manter),
 *   x2 = array {x1..x30, entry} do estado no clone.
 * x16/x17 sao scratch pela ABI: perdem-se na entrada da thread. */
.global _run_guest_thread
_run_guest_thread:
    mov     sp, x0
    cbz     x1, 1f
    msr     tpidr_el0, x1
1:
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

    mov x0, x8
    bl _get_syscall_function
    cbz x0, .Lnosys
    mov x8, x0

    ldp x4, x5, [sp], #16
    ldp x2, x3, [sp], #16
    ldp x0, x1, [sp], #16

    blr x8
    b .Lret

.Lnosys:
    add sp, sp, #48
    mov x0, #-38

.Lret:
    ldp x29, x30, [sp], #16
    ret

/* ============================================================================
 * Trampoline indefinida
 * ============================================================================
 */
_trampoline_undefined_syscall:
    str     x28, [sp, #-8]!               // guarda x28 do convidado
    mov     x28, sp                      // salva SP original

_trampoline_undefined_syscall_patch_stack:
    mrs     x16, tpidrro_el0            // thread pointer do host
_trampoline_undefined_syscall_patch_stack_tls:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x16, [x16, x17]             // save-area do JIT desta thread
_trampoline_undefined_syscall_patch_stack_base:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    cmp     sp, x17                     // sp ja dentro da stack JIT?
    b.lo    2f
    cmp     sp, x16
    b.hi    2f
    mov     x16, sp                     // sim: desce a partir do sp atual (aninhamento)
2:  and     x16, x16, #-16            // stp q exige alinhamento de 16
    mov     sp, x16                     // troca para stack JIT
    sub     sp, sp, #0x300             // espaço para regs FP + frame do handler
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

_trampoline_undefined_syscall_patch_good_tp_addr:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x9, [x17]
    mrs     x16, tpidr_el0
    lsr     x10, x16, #16
    cbz     x10, 1f
    mov     x9, x16
1:
    str     x9, [x17]
    str     x9, [sp, #512]
_trampoline_undefined_syscall_patch_host_tp:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x16, [x17]
    msr     tpidr_el0, x16
_trampoline_undefined_syscall_patch_function:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16                         // chama handler
_trampoline_undefined_syscall_patch_exit_tp:
    ldr     x16, [sp, #512]              // TP do convidado desta thread
    msr     tpidr_el0, x16

    // restaura flags e registradores (exceto x0)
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
    add     sp, sp, #8
    mov     x28, x16                    // restaura SP original

_trampoline_undefined_syscall_patch_point:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    br      x16

_trampoline_undefined_syscall_end:


/* ============================================================================
 * Trampoline definida
 * ============================================================================
 */

_trampoline_defined_syscall:
    str     x28, [sp, #-8]!               // guarda x28 do convidado
    mov     x28, sp

_trampoline_defined_syscall_patch_point_stack:
    mrs     x16, tpidrro_el0            // thread pointer do host
_trampoline_defined_syscall_patch_stack_tls:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x16, [x16, x17]             // save-area do JIT desta thread
_trampoline_defined_syscall_patch_stack_base:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    cmp     sp, x17                     // sp ja dentro da stack JIT?
    b.lo    2f
    cmp     sp, x16
    b.hi    2f
    mov     x16, sp                     // sim: desce a partir do sp atual (aninhamento)
2:  and     x16, x16, #-16            // stp q exige alinhamento de 16
    mov     sp, x16
    sub     sp, sp, #0x300             // espaço para salvar regs FP + frame do handler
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

_trampoline_defined_syscall_patch_good_tp_addr:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x9, [x17]
    mrs     x16, tpidr_el0
    lsr     x10, x16, #16
    cbz     x10, 1f
    mov     x9, x16
1:
    str     x9, [x17]
    str     x9, [sp, #512]
_trampoline_defined_syscall_patch_host_tp:
    movz    x17, #0
    movk    x17, #0, lsl #16
    movk    x17, #0, lsl #32
    movk    x17, #0, lsl #48
    ldr     x16, [x17]
    msr     tpidr_el0, x16
_trampoline_defined_syscall_patch_point_handler:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    blr     x16
_trampoline_defined_syscall_patch_exit_tp:
    ldr     x16, [sp, #512]              // TP do convidado desta thread
    msr     tpidr_el0, x16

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
    add     sp, sp, #8
    mov     x28, x16

_trampoline_defined_syscall_patch_point_retaddr:
    movz    x16, #0
    movk    x16, #0, lsl #16
    movk    x16, #0, lsl #32
    movk    x16, #0, lsl #48
    br      x16

_trampoline_defined_syscall_end:

/* ============================================================================
 * Entry Linux
 * ============================================================================
 */

_run_linux_entry:
    // x0 = entry, x1 = argc, x2 = argv
    mov x19, x1        // x19 = argc
    mov x20, x2        // x20 = argv

    mov x9, sp
    bic x9, x9, #15    // topo da stack alinhado a 16 bytes

    // Layout inicial (ABI Linux AArch64):
    //   argc, argv[0..argc-1], NULL, envp[0..envc-1], NULL, auxv[...]
    // Reserva com folga para envp e auxv. Múltiplo de 16 mantém SP alinhado.
    adrp x22, _g_guest_envc@PAGE
    ldr x22, [x22, _g_guest_envc@PAGEOFF]
    add x10, x22, x19
    add x10, x10, #(2 + 2*32 + 2)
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
    br x0