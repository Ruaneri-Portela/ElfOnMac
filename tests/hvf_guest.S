.text
.global _start
_start:
    // Verify original X18 and TPIDR_EL0 survive syscalls.
    mov x18, #0x4321
    mov x19, #0x1234
    msr tpidr_el0, x19
    mov x8, #172
    svc #0
    cbz x0, fail
    mov x20, #0x4321
    cmp x18, x20
    b.ne fail
    mrs x20, tpidr_el0
    cmp x19, x20
    b.ne fail

    // mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)
    mov x0, #0
    mov x1, #4096
    mov x2, #3
    mov x3, #0x22
    mov x4, #-1
    mov x5, #0
    mov x8, #222
    svc #0
    tbnz x0, #63, fail
    mov x19, x0
    mov w20, #65
    strb w20, [x19]

    // Create pipe, write one byte and read it back into guest memory.
    add x0, x19, #16
    mov x1, #0x800
    mov x8, #59
    svc #0
    cbnz x0, fail
    ldp w21, w22, [x19, #16]
    mov w0, w22
    mov x1, x19
    mov x2, #1
    mov x8, #64
    svc #0
    cmp x0, #1
    b.ne fail
    mov w0, w21
    add x1, x19, #1
    mov x2, #1
    mov x8, #63
    svc #0
    cmp x0, #1
    b.ne fail
    ldrb w20, [x19, #1]
    cmp w20, #65
    b.ne fail
    mov w0, w21
    mov x8, #57
    svc #0
    cbnz x0, fail
    mov w0, w22
    mov x8, #57
    svc #0
    cbnz x0, fail

    // Guest fd flags must not expose the host's always-CLOEXEC flag.
    add x0, x19, #16
    mov x1, #0x800
    mov x8, #59
    svc #0
    cbnz x0, fail
    ldp w21, w22, [x19, #16]
    mov w0, w21
    mov x1, #1
    mov x8, #25
    svc #0
    cbnz x0, fail
    mov w0, w21
    mov x1, #2
    mov x2, #1
    mov x8, #25
    svc #0
    cbnz x0, fail
    mov w0, w21
    mov x1, #1
    mov x8, #25
    svc #0
    cmp x0, #1
    b.ne fail
    // ppoll: the pipe is initially empty, then ready after writev.
    str w21, [x19, #64]
    mov w9, #1
    str w9, [x19, #68]
    stp xzr, xzr, [x19, #80]
    add x0, x19, #64
    mov x1, #1
    add x2, x19, #80
    mov x3, #0
    mov x4, #0
    mov x8, #73
    svc #0
    cbnz x0, fail
    // writev/readv with checked guest pointers.
    mov x9, #1
    stp x19, x9, [x19, #32]
    mov w0, w22
    add x1, x19, #32
    mov x2, #1
    mov x8, #66
    svc #0
    cmp x0, #1
    b.ne fail
    add x0, x19, #64
    mov x1, #1
    add x2, x19, #80
    mov x3, #0
    mov x4, #0
    mov x8, #73
    svc #0
    cmp x0, #1
    b.ne fail
    ldrh w9, [x19, #70]
    cmp w9, #1
    b.ne fail
    add x10, x19, #2
    mov x9, #1
    stp x10, x9, [x19, #32]
    mov w0, w21
    add x1, x19, #32
    mov x2, #1
    mov x8, #65
    svc #0
    cmp x0, #1
    b.ne fail
    ldrb w20, [x19, #2]
    cmp w20, #65
    b.ne fail
    // iovec addresses must remain guest addresses after the call.
    ldr x9, [x19, #32]
    add x10, x19, #2
    cmp x9, x10
    b.ne fail
    mov w0, w21
    mov x1, #1
    mov x2, #8
    mov x8, #63
    svc #0
    cmn x0, #14
    b.ne fail
    // Invalid legacy clone args (bogus exit signal and unaligned stack).
    mov x8, #220
    svc #0
    cmn x0, #22
    b.ne fail
    mov w0, w21
    mov x1, #0
    mov x2, #0
    mov x8, #62
    svc #0
    cmn x0, #29
    b.ne fail
    mov w0, w21
    mov x8, #57
    svc #0
    cbnz x0, fail
    mov w0, w22
    mov x8, #57
    svc #0
    cbnz x0, fail

    // Invalid clock ID and invalid sleep timespec.
    mov x0, #999
    add x1, x19, #80
    mov x8, #113
    svc #0
    cmn x0, #22
    b.ne fail
    mov x9, #-1
    stp x9, xzr, [x19, #80]
    add x0, x19, #80
    mov x1, #0
    mov x8, #101
    svc #0
    cmn x0, #22
    b.ne fail

    // Linux timespec/timeval at unaligned guest addresses.
    mov x0, #1
    add x1, x19, #129
    mov x8, #113
    svc #0
    cbnz x0, fail
    ldur x9, [x19, #137]
    movz x10, #0xca00
    movk x10, #0x3b9a, lsl #16
    cmp x9, x10
    b.hs fail
    add x0, x19, #129
    mov x1, #0
    mov x8, #169
    svc #0
    cbnz x0, fail
    ldur x9, [x19, #137]
    movz x10, #0x4240
    movk x10, #0xf, lsl #16
    cmp x9, x10
    b.hs fail
    // Virtual CPU affinity: single CPU, kernel mask size is 8 bytes.
    mov x0, #0
    mov x1, #8
    add x2, x19, #160
    mov x8, #123
    svc #0
    cmp x0, #8
    b.ne fail
    ldr x9, [x19, #160]
    cmp x9, #1
    b.ne fail
    // Query virtual RLIMIT_NOFILE.
    mov x0, #0
    mov x1, #7
    mov x2, #0
    add x3, x19, #176
    mov x8, #261
    svc #0
    cbnz x0, fail
    ldp x9, x10, [x19, #176]
    cmp x9, #256
    b.ne fail
    cmp x10, #256
    b.ne fail
    // Invalid timespec must fail without waiting.
    mov x9, #-1
    stp xzr, x9, [x19, #192]
    add x0, x19, #192
    mov x1, #0
    mov x8, #101
    svc #0
    cmn x0, #22
    b.ne fail

    // memfd_create + ftruncate + mmap through a virtual descriptor.
    strb wzr, [x19, #97]
    mov w9, #109
    strb w9, [x19, #96]
    add x0, x19, #96
    mov x1, #1
    mov x8, #279
    svc #0
    tbnz x0, #63, fail
    mov x21, x0
    mov x1, #1
    mov x8, #25
    svc #0
    cmp x0, #1
    b.ne fail
    mov x0, x21
    mov x1, #4096
    mov x8, #46
    svc #0
    cbnz x0, fail
    mov x0, x21
    mov x1, x19
    mov x2, #1
    mov x8, #64
    svc #0
    cmp x0, #1
    b.ne fail
    mov x0, #0
    mov x1, #4096
    mov x2, #1
    mov x3, #2
    mov x4, x21
    mov x5, #0
    mov x8, #222
    svc #0
    tbnz x0, #63, fail
    ldrb w9, [x0]
    cmp w9, #65
    b.ne fail
    mov x1, #4096
    mov x8, #215
    svc #0
    cbnz x0, fail
    mov x0, x21
    mov x8, #57
    svc #0
    cbnz x0, fail

    // Read-only mapping must be readable by write().
    mov x0, x19
    mov x1, #4096
    mov x2, #1
    mov x8, #226
    svc #0
    cbnz x0, fail
    mov x0, #1
    mov x1, x19
    mov x2, #1
    mov x8, #64
    svc #0
    cmp x0, #1
    b.ne fail
    mov x0, x19
    mov x1, #4096
    mov x8, #215
    svc #0
    cbnz x0, fail
    mov x0, #1
    mov x1, x19
    mov x2, #1
    mov x8, #64
    svc #0
    cmn x0, #14
    b.ne fail
    mov x0, #42
    b exit
fail:
    mov x0, #99
exit:
    mov x8, #93
    svc #0
    brk #0
