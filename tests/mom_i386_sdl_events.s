// SDL2 event round trip without a display. No host pointers in the guest.
.globl _main
_main:
    pushl %ebp
    movl %esp, %ebp
    pushl %esi
    pushl %edi
    subl $64, %esp
    movl %esp, %esi
    pushl $0x4000 // SDL_INIT_EVENTS
    calll *0x3004
    addl $4, %esp
    testl %eax, %eax
    jne failed
    movl %esi, %edi
    xorl %eax, %eax
    movl $14, %ecx
    rep stosl
    movl $0x300, (%esi) // SDL_KEYDOWN
    movb $1, 12(%esi)
    movl $26, 16(%esi) // SDL_SCANCODE_W
    movl $119, 20(%esi)
    pushl %esi
    calll *0x3008
    cmpl $1, %eax
    jne failed
    movl $0, 16(%esi)
    movl $0, 20(%esi)
    movl $-1, 52(%esi)
    movl $42, 56(%esi)
    movl $16, %edi
next:
    calll *0x300c
    cmpl $1, %eax
    jne failed
    cmpl $0x300, (%esi)
    je check
    decl %edi
    jnz next
    jmp failed
check:
    cmpl $26, 16(%esi)
    jne failed
    cmpl $119, 20(%esi)
    jne failed
    cmpl $0, 52(%esi)
    jne failed
    cmpl $42, 56(%esi)
    jne failed
    movl $0x650, (%esi) // SDL_CONTROLLERAXISMOTION
    movl $-1, 8(%esi) // synthetic event, no attached instance
    movb $1, 12(%esi) // left Y
    movw $-23000, 16(%esi)
    calll *0x3008
    cmpl $1, %eax
    jne failed
    movl $0, 16(%esi)
    movl $16, %edi
axis_poll:
    calll *0x300c
    testl %eax, %eax
    jz axis_retry // SDL can end the previous poll cycle first.
    cmpl $0x650, (%esi)
    je axis_check
axis_retry:
    decl %edi
    jnz axis_poll
    jmp failed
axis_check:
    cmpl $1, %eax
    jne failed
    cmpl $-1, 8(%esi)
    jne failed
    cmpb $1, 12(%esi)
    jne failed
    cmpw $-23000, 16(%esi)
    jne failed
    cmpl $42, 56(%esi)
    jne failed
    movl $0x1000, (%esi) // SDL_DROPFILE has a host pointer; reject it.
    calll *0x3008
    cmpl $-1, %eax
    jne failed
    calll *0x3010
    xorl %eax, %eax
    jmp done
failed:
    movl $1, %eax
done:
    leal -8(%ebp), %esp
    popl %edi
    popl %esi
    leave
    retl
