// Minimal freestanding x86-64 Mach-O fixture: raw Darwin syscalls only.
// It checks the MOM commpage window and a guest %fs (TLS) block.
.globl _start
_start:
    vxorps %xmm0, %xmm0, %xmm0
    vbroadcastss %xmm0, %ymm0
    vzeroupper
    movabsq $0x7fffffe0001e, %rax
    movzwl (%rax), %ecx
    cmpl $14, %ecx
    jne bad
    movq $0x1234, %fs:0x20
    movq %fs:0x20, %rax
    cmpq $0x1234, %rax
    jne bad
    movl $0x2000004, %eax        // write
    movl $1, %edi
    leaq message(%rip), %rsi
    movl $8, %edx
    syscall
    xorl %edi, %edi
    jmp exit
bad:
    movl $2, %edi
exit:
    movl $0x2000001, %eax        // exit
    syscall
message:
    .ascii "MOM-X86\n"
