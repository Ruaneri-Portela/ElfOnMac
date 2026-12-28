// Each indirect branch forces a distinct translation. The generated host
// code exceeds FEX-Darwin's initial 16 MiB cache, even for small blocks.
.globl _main
_main:
    calll 1f
1:  popl %eax
    addl $(2f-1b), %eax
    xorl %ecx, %ecx
2:
    .rept 300000
    incl %ecx
    leal 6(%eax), %eax
    jmpl *%eax
    .endr
    xorl %eax, %eax
    cmpl $300000, %ecx
    setne %al
    retl
