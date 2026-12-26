// Freestanding i386 Darwin fixture source. The modern ld64 no longer links
// i386, so tests/make_i386_macho.py assembles this file to an object and wraps
// its __text bytes in a minimal 32-bit Mach-O executable.
.globl _start
.globl _shim_value
.globl _dlopen
.globl _dlsym
.globl _exit
.globl _write
.globl _fwrite
.globl ___stderrp
.globl ___stdinp
.globl ___stack_chk_fail
.globl ___stack_chk_guard
.globl dyld_stub_binder
.globl _dynamic_marker
_start:
    cmpl $1, (%esp)
    jne bad
    movl 4(%esp), %eax
    testl %eax, %eax
    je bad
    movl (%eax), %eax
    testl %eax, %eax
    je bad
    calll *0x3004
    cmpl $42, %eax
    jne bad
    calll 1f
1:  popl %eax
    addl $(message - 1b), %eax
    movl $1, %ebx
    movl %eax, %ecx
    movl $8, %edx
    movl $0x2000004, %eax
    int $0x80
    xorl %ebx, %ebx
    jmp exit
bad:
    movl $2, %ebx
exit:
    movl $0x2000001, %eax
    int $0x80
message:
    .ascii "MOM-386\n"
_shim_value:
    movl $42, %eax
    retl

_dlopen:
    pushl %ebx
    movl 8(%esp), %ebx
    movl 12(%esp), %ecx
    movl $0x7fff2001, %eax
    int $0x80
    popl %ebx
    retl

_dlsym:
    pushl %ebx
    movl 8(%esp), %ebx
    movl 12(%esp), %ecx
    movl $0x7fff2002, %eax
    int $0x80
    popl %ebx
    retl

_exit:
    movl 4(%esp), %ebx
    movl $0x2000001, %eax
    int $0x80
    hlt

_write:
    pushl %ebx
    movl 8(%esp), %ebx
    movl 12(%esp), %ecx
    movl 16(%esp), %edx
    movl $0x2000004, %eax
    int $0x80
    popl %ebx
    retl

_fwrite:
    pushl %ebx
    movl 8(%esp), %ecx
    movl 12(%esp), %eax
    imull 16(%esp), %eax
    movl %eax, %edx
    movl $2, %ebx
    movl $0x2000004, %eax
    int $0x80
    popl %ebx
    retl

___stack_chk_fail:
    movl $127, %ebx
    movl $0x2000001, %eax
    int $0x80
    hlt

dyld_stub_binder:
    retl

.p2align 2
_dynamic_marker:
    movl $84, %eax
    retl

.p2align 2
___stderrp:
    .long 0

.p2align 2
___stdinp:
    .long 0

.p2align 2
___stack_chk_guard:
    .long 0x6d6f6d31
