.text
.align 2
.globl _eom_guest_setjmp
.globl _eom_guest_longjmp

/* glibc AArch64 __jmp_buf: x19-x28, x29, x30, SP, d8-d15. */
_eom_guest_setjmp:
  stp x19, x20, [x0, #0]
  stp x21, x22, [x0, #16]
  stp x23, x24, [x0, #32]
  stp x25, x26, [x0, #48]
  stp x27, x28, [x0, #64]
  stp x29, x30, [x0, #80]
  mov x1, sp
  str x1, [x0, #104]
  stp d8, d9, [x0, #112]
  stp d10, d11, [x0, #128]
  stp d12, d13, [x0, #144]
  stp d14, d15, [x0, #160]
  mov w0, #0
  ret

_eom_guest_longjmp:
  mov x2, x0
  cmp w1, #0
  mov w3, #1
  csel w3, w1, w3, ne
  ldp x19, x20, [x2, #0]
  ldp x21, x22, [x2, #16]
  ldp x23, x24, [x2, #32]
  ldp x25, x26, [x2, #48]
  ldp x27, x28, [x2, #64]
  ldp x29, x30, [x2, #80]
  ldr x4, [x2, #104]
  ldp d8, d9, [x2, #112]
  ldp d10, d11, [x2, #128]
  ldp d12, d13, [x2, #144]
  ldp d14, d15, [x2, #160]
  mov sp, x4
  mov w0, w3
  br x30

