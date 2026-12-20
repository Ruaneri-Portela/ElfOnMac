/* Copied to guest executable memory. No Mach-O relocations or host calls.
 * r11 (x86-64) / x16 (AArch64) carries the address of startup metadata.
 * The guest CRT supplies main, argc and argv using the Linux ABI. */
.text
.p2align 4
.globl _eom_stub_start_begin
.globl _eom_stub_start_end
_eom_stub_start_begin:
#if defined(__x86_64__)
    andq $-16, %rsp
    movq %r11, %rbx
    movq %rdi, %r12
    movq %rsi, %r13
    movq %rdx, %r14
    leaq 8(%r14,%r13,8), %r15
    movq %r15, 48(%rbx)
    movq 0(%rbx), %rax
    testq %rax, %rax
    jz 1f
    movq %r13, %rdi
    movq %r14, %rsi
    movq %r15, %rdx
    callq *%rax
1:  xorq %rbp, %rbp
2:  cmpq 16(%rbx), %rbp
    jae 3f
    movq 8(%rbx), %rax
    movq (%rax,%rbp,8), %rax
    incq %rbp
    testq %rax, %rax
    jz 2b
    movq %r13, %rdi
    movq %r14, %rsi
    movq %r15, %rdx
    callq *%rax
    jmp 2b
3:  movq %r13, %rdi
    movq %r14, %rsi
    movq %r15, %rdx
    callq *%r12
    movl %eax, %r12d
    movq 40(%rbx), %rbp
4:  testq %rbp, %rbp
    jz 5f
    decq %rbp
    movq 32(%rbx), %rax
    movq (%rax,%rbp,8), %rax
    testq %rax, %rax
    jz 4b
    callq *%rax
    jmp 4b
5:  movq 24(%rbx), %rax
    testq %rax, %rax
    jz 6f
    callq *%rax
6:  movl %r12d, %edi
    movl $60, %eax
    syscall
    ud2
#elif defined(__aarch64__) || defined(__arm64__)
    mov x23, x16
    mov x19, x0
    mov x20, x1
    mov x21, x2
    add x22, x21, x20, lsl #3
    add x22, x22, #8
    str x22, [x23, #48]
    ldr x9, [x23]
    cbz x9, 1f
    mov x0, x20
    mov x1, x21
    mov x2, x22
    blr x9
1:  mov x24, #0
2:  ldr x9, [x23, #16]
    cmp x24, x9
    b.hs 3f
    ldr x9, [x23, #8]
    ldr x9, [x9, x24, lsl #3]
    add x24, x24, #1
    cbz x9, 2b
    mov x0, x20
    mov x1, x21
    mov x2, x22
    blr x9
    b 2b
3:  ldr x10, [x23, #56]
    cbz x10, 7f
    mov x0, x20
    mov x1, x21
    mov x2, x19
    blr x10
7:  mov x0, x20
    mov x1, x21
    mov x2, x22
    blr x19
    mov w25, w0
    ldr x24, [x23, #40]
4:  cbz x24, 5f
    sub x24, x24, #1
    ldr x9, [x23, #32]
    ldr x9, [x9, x24, lsl #3]
    cbz x9, 4b
    blr x9
    b 4b
5:  ldr x9, [x23, #24]
    cbz x9, 6f
    blr x9
6:  mov w0, w25
    mov x8, #93
    svc #0
    brk #0
#endif
_eom_stub_start_end:
