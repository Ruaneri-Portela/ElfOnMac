// Minimal x86-64 guest for the native x86-64 MOM host path.
.globl _start
_start:
    movl $0x2000004, %eax
    movl $1, %edi
    leaq message(%rip), %rsi
    movl $8, %edx
    syscall
    xorl %edi, %edi
    movl $0x2000001, %eax
    syscall
    hlt
message:
    .ascii "MOM-X64\n"
