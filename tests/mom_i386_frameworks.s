// Imports ordered by tests/CMakeLists.txt; Mach-O indirect table at 0x3004.
.globl _main
_main:
    pushl %ebx
    pushl %esi
    pushl %edi
    subl $32, %esp
    movl 0x3004, %eax          // NSPasteboardTypeString global
    movl (%eax), %ebx          // guest object reference
    movl %esp, %edi

    pushl %ebx
    calll *0x3008              // CFGetTypeID
    addl $4, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %esi

    pushl $0x08000100         // kCFStringEncodingUTF8
    pushl $32
    pushl %edi
    pushl %ebx
    calll *0x300c             // CFStringGetCString
    addl $16, %esp
    testl %eax, %eax
    jz bad
    cmpl $0x6c627570, (%edi)  // "publ"
    jne bad

    pushl %ebx
    calll *0x3028             // CFStringGetLength
    addl $4, %esp
    cmpl $22, %eax            // length of public.utf8-plain-text
    jne bad

    pushl $0x08000100
    pushl $32
    pushl %ebx                // read-only constant is not a writable buffer
    pushl %ebx
    calll *0x300c
    addl $16, %esp
    testl %eax, %eax
    jnz bad

    pushl %ebx
    calll *0x3010             // objc_sync_enter
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x3014             // objc_sync_exit
    addl $4, %esp
    testl %eax, %eax
    jne bad

    pushl $0x40000000         // height = 2
    pushl $0x40000000         // width = 2
    pushl $0
    pushl $0
    pushl $0x3f800000         // point.y = 1
    pushl $0x3f800000         // point.x = 1
    calll *0x3018             // NSPointInRect
    addl $24, %esp
    testl %eax, %eax
    jz bad

    movl 0x301c, %eax         // NSZeroPoint
    movl (%eax), %ecx
    orl 4(%eax), %ecx
    jnz bad

    movl 0x3020, %eax         // kCFBooleanTrue
    pushl (%eax)
    calll *0x3008             // CFGetTypeID
    addl $4, %esp
    testl %eax, %eax
    jz bad
    cmpl %esi, %eax
    je bad

    movl 0x302c, %eax         // kCFAllocatorDefault
    cmpl $0, (%eax)
    jne bad

    pushl %ebx
    calll *0x3024             // CFRelease of a process-lifetime constant
    addl $4, %esp

    // A fabricated reference cannot reach host CFGetTypeID or objc_sync.
    pushl $1
    calll *0x3008
    addl $4, %esp
    testl %eax, %eax
    jnz bad
    pushl $1
    calll *0x3010
    addl $4, %esp
    testl %eax, %eax
    jz bad

    xorl %eax, %eax
    jmp done
bad:
    movl $2, %eax
done:
    addl $32, %esp
    popl %edi
    popl %esi
    popl %ebx
    retl
