// Two initializer functions used by mom_initializers_test: each increments
// the shared counter in __DATA.
.globl _start
_start:
    movl $0x2000001, %eax
    xorl %edi, %edi
    syscall

.globl _init_one
_init_one:
    incl _counter(%rip)
    ret
.globl _init_two
_init_two:
    incl _counter(%rip)
    ret

// Keep __TEXT 16 KiB aligned so __DATA starts on its own host page.
.space 0x3000

.data
.globl _counter
.p2align 2
_counter:
    .long 0
