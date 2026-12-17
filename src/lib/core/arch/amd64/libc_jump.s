.text
.align 4
.globl _eom_guest_setjmp
.globl _eom_guest_longjmp

/* Buffer privado do bridge (64 bytes):
 *  0..40  rbx, rbp, r12-r15
 *  48     rsp depois do retorno
 *  56     rip de retorno */
_eom_guest_setjmp:
  movq %rbx, 0(%rdi)
  movq %rbp, 8(%rdi)
  movq %r12, 16(%rdi)
  movq %r13, 24(%rdi)
  movq %r14, 32(%rdi)
  movq %r15, 40(%rdi)
  leaq 8(%rsp), %rax
  movq %rax, 48(%rdi)
  movq (%rsp), %rax
  movq %rax, 56(%rdi)
  xorl %eax, %eax
  ret

_eom_guest_longjmp:
  movq %rdi, %rax
  movq 0(%rax), %rbx
  movq 8(%rax), %rbp
  movq 16(%rax), %r12
  movq 24(%rax), %r13
  movq 32(%rax), %r14
  movq 40(%rax), %r15
  movq 48(%rax), %rsp
  movq 56(%rax), %rdx
  movl %esi, %eax
  testl %eax, %eax
  jne 1f
  movl $1, %eax
1:
  jmpq *%rdx
