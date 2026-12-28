.globl _main
_main:
    pushl %ebp
    movl %esp, %ebp
    subl $40, %esp
    calll 1f
1:  popl %edx
    leal -4(%ebp), %eax
    pushl %eax
    leal -16(%ebp), %eax
    pushl %eax
    leal -20(%ebp), %eax
    pushl %eax
    leal -32(%ebp), %eax
    pushl %eax
    leal (format-1b)(%edx), %eax
    pushl %eax
    leal (input-1b)(%edx), %eax
    pushl %eax
    calll *0x3004
    cmpl $4, %eax
    jne fail
    cmpl $0x616e6962, -32(%ebp)
    jne fail
    cmpb $0, -26(%ebp)
    jne fail
    cmpl $2, -20(%ebp)
    jne fail
    cmpl $0x00786d64, -16(%ebp)
    jne fail
    cmpl $0x40200000, -4(%ebp)
    jne fail
    xorl %eax, %eax
    leave
    retl
fail:
    movl $1, %eax
    leave
    retl
input:
    .asciz "encoding binary 2 format dmx:2.5"
format:
    .asciz "encoding %s %d format %3s:%f"
