// Freestanding i386 Darwin fixture source. The modern ld64 no longer links
// i386, so tests/make_i386_macho.py assembles this file to an object and wraps
// its __text bytes in a minimal 32-bit Mach-O executable.
.globl _start
_start:
    calll 1f
1:  popl %eax
    addl $(message - 1b), %eax
    movl $1, %ebx
    movl %eax, %ecx
    movl $8, %edx
    movl $0x2000004, %eax
    int $0x80
    xorl %ebx, %ebx
    movl $0x2000001, %eax
    int $0x80
message:
    .ascii "MOM-386\n"
