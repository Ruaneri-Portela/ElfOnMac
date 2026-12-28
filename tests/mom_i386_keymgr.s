// The statically linked C++ runtime keeps shared state in keymgr slots.
.globl _main
_main:
    pushl %ebp
    movl %esp, %ebp
    subl $24, %esp
    movl $14, (%esp)
    leal -4(%ebp), %eax
    movl %eax, 4(%esp)
    calll *0x3008
    testl %eax, %eax
    jne fail
    cmpl $0, -4(%ebp)
    jne fail
    movl $14, (%esp)
    movl $0x11223344, 4(%esp)
    calll *0x300c
    testl %eax, %eax
    jne fail
    movl $14, (%esp)
    calll *0x3004
    cmpl $0x11223344, %eax
    jne fail
    calll *0x3010
    testl %eax, %eax
    jne fail
    movl $99, (%esp)
    calll *0x3004
    testl %eax, %eax
    jne fail
    xorl %eax, %eax
    leave
    retl
fail:
    movl $1, %eax
    leave
    retl
