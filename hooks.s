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
.global _trampoline_undefined_syscall_patch_point
.global _trampoline_undefined_syscall_end

.global _trampoline_defined_syscall
.global _trampoline_defined_syscall_patch_point_stack
.global _trampoline_defined_syscall_patch_point_handler
.global _trampoline_defined_syscall_patch_point_retaddr
.global _trampoline_defined_syscall_end

.global _run_linux_entry

.extern _jit_stack_top

.extern _get_syscall_function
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
    mov     x28, sp                      // salva SP original

_trampoline_undefined_syscall_patch_stack:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    mov     sp, x27                     // troca para stack JIT

    //sub     sp, sp, (31*8 + 16)

    // NÃO salva x0
    str     x1,  [sp, #0]

    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]

    str     x30, [sp, #240]
    mrs     x9, nzcv
    str     x9,  [sp, #248]

_trampoline_undefined_syscall_patch_function:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    blr     x27                         // chama handler

    // restaura flags e registradores (exceto x0)
    ldr     x9, [sp, #248]
    msr     nzcv, x9
    ldr     x30, [sp, #240]

    ldp     x28, x29, [sp, #224]
    ldp     x26, x27, [sp, #208]
    ldp     x24, x25, [sp, #192]
    ldp     x22, x23, [sp, #176]
    ldp     x20, x21, [sp, #160]
    ldp     x18, x19, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldr     x1,  [sp, #0]

    //add     sp, sp, #(31*8 + 16)

    mov     sp, x28                    // restaura SP original

_trampoline_undefined_syscall_patch_point:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    br      x27

_trampoline_undefined_syscall_end:


/* ============================================================================
 * Trampoline definida
 * ============================================================================
 */

_trampoline_defined_syscall:
    mov     x28, sp

_trampoline_defined_syscall_patch_point_stack:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    mov     sp, x27

    //sub     sp, sp, #(31*8 + 16)

    // NÃO salva x0
    str     x1,  [sp, #0]

    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]

    str     x30, [sp, #240]
    mrs     x9, nzcv
    str     x9,  [sp, #248]

_trampoline_defined_syscall_patch_point_handler:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    blr     x27

    ldr     x9, [sp, #248]
    msr     nzcv, x9
    ldr     x30, [sp, #240]

    ldp     x28, x29, [sp, #224]
    ldp     x26, x27, [sp, #208]
    ldp     x24, x25, [sp, #192]
    ldp     x22, x23, [sp, #176]
    ldp     x20, x21, [sp, #160]
    ldp     x18, x19, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldr     x1,  [sp, #0]

    //add     sp, sp, #(31*8 + 16)

    mov     sp, x28

_trampoline_defined_syscall_patch_point_retaddr:
    movz    x27, #0
    movk    x27, #0, lsl #16
    movk    x27, #0, lsl #32
    movk    x27, #0, lsl #48
    br      x27

_trampoline_defined_syscall_end:

/* ============================================================================
 * Entry Linux
 * ============================================================================
 */

_run_linux_entry:
    // x0 = entry
    // x1 = argc
    // x2 = argv
    mov x9, sp
    bic x9, x9, #15    // alinhar stack a 16 bytes

    mov x19, x1        // x19 = argc
    mov x20, x2        // x20 = argv

    // empilha argc
    str x19, [x9, #-8]!

    // empilha argv[i]
    mov x21, #0
1:
    cmp x21, x19
    b.ge 2f
    ldr x10, [x20, x21, lsl #3]  // pega argv[i]
    str x10, [x9, #-8]!          // empilha
    add x21, x21, #1
    b 1b

2:
    // empilha null terminators
    str xzr, [x9, #-8]!   // final de argv
    str xzr, [x9, #-8]!   // final de envp

    // espaço reservado para brk info ou TLS se necessário
    mov x10, #4096
    mov x11, #6
    stp x10, x11, [x9, #-16]!   // empilha dois valores
    stp xzr, xzr, [x9, #-16]!   // empilha zeros adicionais

    // chama entry
    br x0