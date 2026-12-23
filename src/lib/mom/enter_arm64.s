// Enter guest code on a dedicated stack, then terminate through the host
// exit syscall if the guest ever returns (x0 is the guest return value).
.globl _mom_enter_guest
.globl _mom_enter_guest_call
_mom_enter_guest:
_mom_enter_guest_call:
    mov sp, x0
    mov x29, #0
    blr x1
    mov x16, #1
    svc #0x80
