// The last dlclose runs this DSO's destructors on the guest CPU.
.globl _main
_main:
    pushl %ebp
    movl %esp, %ebp
    pushl %edi
    pushl %esi
    subl $16, %esp
    movl $0, -12(%ebp)
    calll 1f
1:  popl %edi
    leal (path-1b)(%edi), %eax
    pushl $2
    pushl %eax
    calll *0x3004
    testl %eax, %eax
    jz failed
    movl %eax, %esi
    calll *0x3004
    addl $8, %esp
    cmpl %esi, %eax
    jne failed
    pushl %esi
    leal -12(%ebp), %eax
    pushl %eax
    leal (release-1b)(%edi), %eax
    pushl %eax
    calll *0x3008
    addl $12, %esp
    testl %eax, %eax
    jne failed
    pushl %esi
    calll *0x300c
    testl %eax, %eax
    jne failed
    cmpl $0, -12(%ebp)
    jne failed
    calll *0x300c
    testl %eax, %eax
    jne failed
    cmpl $1, -12(%ebp)
    jne failed
    calll *0x300c
    cmpl $-1, %eax
    jne failed
    xorl %eax, %eax
    jmp done
failed:
    movl $1, %eax
done:
    leal -8(%ebp), %esp
    popl %esi
    popl %edi
    leave
    retl
release:
    movl 4(%esp), %eax
    incl (%eax)
    retl
path:
    .asciz "./mom_i386_dynamic"
