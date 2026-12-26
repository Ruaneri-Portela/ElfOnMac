// An LC_MAIN function that calls the imported Darwin write(2) wrapper.
.globl _main
_main:
    cmpl $2, 4(%esp)
    jne bad
    movl 8(%esp), %eax
    movl 4(%eax), %eax
    cmpl $0x7865662d, (%eax) // "-fex"
    jne bad
    cmpb $0, 4(%eax)
    jne bad
    calll 1f
1:  popl %eax
    addl $(message - 1b), %eax
    pushl $(message_end - message)
    pushl %eax
    pushl $1
    calll *0x3004
    addl $12, %esp
    cmpl $(message_end - message), %eax
    jne bad
    xorl %eax, %eax
    retl
bad:
    movl $2, %eax
    retl
message:
    .ascii "MOM-I386-APP\n"
message_end:
