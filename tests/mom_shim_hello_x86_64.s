// x86-64 fixture that imports shim_write and shim_tls_get from the
// freestanding libSystem shim. Exercises MOM's dyld binding and guest TLS.
.globl _start
_start:
    callq _shim_tls_get
    cmpl $7, %eax
    jne bad
    leaq message(%rip), %rdi
    callq _shim_write
    xorl %edi, %edi
    jmp exit
bad:
    movl $2, %edi
exit:
    movl $0x2000001, %eax
    syscall
message:
    .asciz "SHIM-OK\n"
