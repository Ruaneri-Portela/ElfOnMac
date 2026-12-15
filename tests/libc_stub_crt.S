.text
.globl _start
#if defined(__x86_64__)
_start:
  xor %ebp,%ebp
  pop %rsi
  mov %rsp,%rdx
  and $-16,%rsp
  lea main(%rip),%rdi
  call __libc_start_main@PLT
  ud2
#elif defined(__aarch64__)
_start:
  mov x29,#0
  mov x30,#0
  ldr x1,[sp]
  add x2,sp,#8
  adrp x0,main
  add x0,x0,:lo12:main
  bl __libc_start_main
  brk #0
#endif
.section .note.GNU-stack,"",%progbits
