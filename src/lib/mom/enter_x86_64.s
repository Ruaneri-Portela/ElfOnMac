// Enter guest code on a dedicated stack.
//
// mom_enter_guest (process entry, like _start): argc is at %rsp and the guest
// is not expected to return.
//
// mom_enter_guest_call (dyld-less leaf entry): the entry behaves like a normal
// function; its return value becomes the process exit code.
.globl _mom_enter_guest
_mom_enter_guest:
    movq %rdi, %rsp
    xorl %ebp, %ebp
    jmpq *%rsi

.globl _mom_enter_guest_call
_mom_enter_guest_call:
    movq %rdi, %rsp
    xorl %ebp, %ebp
    callq *%rsi
    movl %eax, %edi
    movl $0x2000001, %eax
    syscall
