// Multi-dylib fixture: shim_write comes from the first libSystem shim and
// shim_write_bang from the second.
.globl _start
_start:
    leaq one(%rip), %rdi
    callq _shim_write
    leaq two(%rip), %rdi
    callq _shim_write_bang
    movl $0x2000001, %eax
    xorl %edi, %edi
    syscall
one:
    .asciz "ONE"
two:
    .asciz "TWO"
