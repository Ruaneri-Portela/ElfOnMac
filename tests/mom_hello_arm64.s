// Minimal freestanding Mach-O fixture for the Darwin personality: open,
// close, a double close that must report an error through the carry flag,
// write and exit. "MOM-OK" is printed only when every check passed. Built
// only for the ARM64 host tests.
.globl _start
_start:
    // fd = open("/dev/null", O_WRONLY)
    adr x0, devnull
    mov x1, #1
    mov x2, #0
    mov x16, #5
    svc #0x80
    b.cs fail
    mov x19, x0

    // close(fd)
    mov x0, x19
    mov x16, #6
    svc #0x80
    b.cs fail

    // close(fd) again must fail (carry set)
    mov x0, x19
    mov x16, #6
    svc #0x80
    b.cc fail

    // reply = mach_reply_port(); must be a nonzero virtual port
    mov x16, #-26
    svc #0x80
    cbz x0, fail

    // task_self_trap() is stable across calls
    mov x16, #-28
    svc #0x80
    cbz x0, fail
    mov x20, x0
    mov x16, #-28
    svc #0x80
    cmp x0, x20
    b.ne fail

    // write(1, "MOM-OK\n", 7)
    mov x0, #1
    adr x1, message
    mov x2, #7
    mov x16, #4
    svc #0x80
    b.cs fail

    mov x0, #0
    mov x16, #1
    svc #0x80
fail:
    mov x0, #2
    mov x16, #1
    svc #0x80
message:
    .ascii "MOM-OK\n"
devnull:
    .asciz "/dev/null"
