// Imports ordered by tests/CMakeLists.txt; indirect slots start at 0x3004.
.globl _main
_main:
    pushl %ebp
    movl %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    subl $384, %esp
    movl %esp, %esi
    xorl %ebx, %ebx

    // Local strings and writable buffers.
    movl $0x6c6c6568, 0(%esi)      // "hello"
    movb $0x6f, 4(%esi)
    movb $0, 5(%esi)
    movl $0x6c726f77, 8(%esi)      // "world"
    movb $0x64, 12(%esi)
    movb $0, 13(%esi)
    movl $0x706c6568, 16(%esi)     // "help"
    movb $0, 20(%esi)
    movl $0x6c6c6548, 24(%esi)     // "Hello"
    movb $0x6f, 28(%esi)
    movb $0, 29(%esi)
    movl $0x007a7978, 32(%esi)     // "xyz"
    movl $0x0032342d, 40(%esi)     // "-42"
    movl $0x66317830, 48(%esi)     // "0x1f"
    movb $0, 52(%esi)
    movl $0x64636261, 56(%esi)     // "abcd"
    movb $0, 60(%esi)
    movl $0x007a6261, 64(%esi)     // "abz"
    movl $0x00006c6c, 76(%esi)     // "ll"
    movl $0x00352e32, 160(%esi)    // "2.5"
    movl $0x34393234, 168(%esi)    // "4294967297"
    movl $0x32373639, 172(%esi)
    movl $0x00003739, 176(%esi)
    movl $0x6374652f, 184(%esi)    // "/etc/hosts"
    movl $0x736f682f, 188(%esi)
    movl $0x00007374, 192(%esi)
    movl $0x7665642f, 200(%esi)    // "/dev/null"
    movl $0x6c756e2f, 204(%esi)
    movl $0x0000006c, 208(%esi)
    movl $0x706d742f, 216(%esi)    // "/tmp"
    movl $0x6d2e7768, 344(%esi)    // "hw.machine"
    movl $0x69686361, 348(%esi)
    movl $0x0000656e, 352(%esi)
    movl $0x00000072, 356(%esi)    // "r"
    movl $0x00000077, 358(%esi)    // "w"
    movl $0x00636261, 360(%esi)    // "abc"

    // strlen("hello") == 5.
    pushl %esi
    calll *0x3004
    addl $4, %esp
    cmpl $5, %eax
    jne bad

    // strcmp / strncmp.
    pushl %esi
    pushl %esi
    calll *0x3008
    addl $8, %esp
    testl %eax, %eax
    jne bad
    leal 8(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x3008
    addl $8, %esp
    testl %eax, %eax
    jz bad
    pushl $0
    leal 8(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x300c
    addl $12, %esp
    testl %eax, %eax
    jne bad
    pushl $3
    leal 16(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x300c
    addl $12, %esp
    testl %eax, %eax
    jne bad

    // strcasecmp / strncasecmp.
    leal 24(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x3010
    addl $8, %esp
    testl %eax, %eax
    jne bad
    pushl $5
    leal 24(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x3014
    addl $12, %esp
    testl %eax, %eax
    jne bad

    // strchr / strrchr.
    pushl $0x6c
    pushl %esi
    calll *0x3018
    addl $8, %esp
    leal 2(%esi), %edx
    cmpl %edx, %eax
    jne bad
    pushl $0
    pushl %esi
    calll *0x3018
    addl $8, %esp
    leal 5(%esi), %edx
    cmpl %edx, %eax
    jne bad
    pushl $0x6c
    pushl %esi
    calll *0x301c
    addl $8, %esp
    leal 3(%esi), %edx
    cmpl %edx, %eax
    jne bad

    // strstr.
    leal 76(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x3020
    addl $8, %esp
    leal 2(%esi), %edx
    cmpl %edx, %eax
    jne bad
    leal 32(%esi), %eax
    pushl %eax
    pushl %esi
    calll *0x3020
    addl $8, %esp
    testl %eax, %eax
    jnz bad

    // strlcpy / strlcat into buffer at 88.
    pushl $4
    pushl %esi
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3024
    addl $12, %esp
    cmpl $5, %eax
    jne bad
    cmpb $0x68, 88(%esi)
    jne bad
    cmpb $0x65, 89(%esi)
    jne bad
    cmpb $0x6c, 90(%esi)
    jne bad
    cmpb $0, 91(%esi)
    jne bad
    pushl $12
    leal 8(%esi), %eax
    pushl %eax
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3028
    addl $12, %esp
    cmpl $8, %eax
    jne bad
    movl 88(%esi), %eax
    cmpl $0x776c6568, %eax
    jne bad
    movl 92(%esi), %eax
    cmpl $0x646c726f, %eax
    jne bad
    cmpb $0, 96(%esi)
    jne bad

    // memcpy / memcmp.
    pushl $6
    pushl %esi
    leal 88(%esi), %eax
    pushl %eax
    calll *0x302c
    addl $12, %esp
    leal 88(%esi), %edx
    cmpl %edx, %eax
    jne bad
    pushl $6
    pushl %esi
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3038
    addl $12, %esp
    testl %eax, %eax
    jne bad

    // memmove overlap: memcpy("abcd"), then move 4 bytes from +0 to +2.
    pushl $5
    leal 56(%esi), %eax
    pushl %eax
    leal 88(%esi), %eax
    pushl %eax
    calll *0x302c
    addl $12, %esp
    pushl $4
    leal 88(%esi), %eax
    pushl %eax
    leal 90(%esi), %eax
    pushl %eax
    calll *0x3030
    addl $12, %esp
    leal 90(%esi), %edx
    cmpl %edx, %eax
    jne bad
    movl 88(%esi), %eax
    cmpl $0x62616261, %eax
    jne bad
    cmpb $0x63, 92(%esi)
    jne bad
    cmpb $0x64, 93(%esi)
    jne bad

    // memset.
    pushl $4
    pushl $0x78
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3034
    addl $12, %esp
    cmpl $0x78787878, 88(%esi)
    jne bad

    // ___memmove_chk / ___memset_chk.
    pushl $6
    pushl $6
    pushl %esi
    leal 88(%esi), %eax
    pushl %eax
    calll *0x303c
    addl $16, %esp
    testl %eax, %eax
    jz bad
    movl 88(%esi), %eax
    cmpl $0x6c6c6568, %eax
    jne bad
    cmpb $0x6f, 92(%esi)
    jne bad
    cmpb $0, 93(%esi)
    jne bad
    pushl $3
    pushl $6
    pushl %esi
    leal 88(%esi), %eax
    pushl %eax
    calll *0x303c
    addl $16, %esp
    testl %eax, %eax
    jnz bad
    pushl $4
    pushl $3
    pushl $0x79
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3040
    addl $16, %esp
    testl %eax, %eax
    jz bad
    cmpb $0x79, 88(%esi)
    jne bad
    cmpb $0x79, 90(%esi)
    jne bad
    cmpb $0x6c, 91(%esi)
    jne bad
    pushl $4
    pushl $5
    pushl $0x79
    leal 88(%esi), %eax
    pushl %eax
    calll *0x3040
    addl $16, %esp
    testl %eax, %eax
    jnz bad

    // atoi / strtol / strtoul.
    leal 40(%esi), %eax
    pushl %eax
    calll *0x3044
    addl $4, %esp
    cmpl $-42, %eax
    jne bad
    pushl $0
    leal 72(%esi), %eax
    pushl %eax
    leal 48(%esi), %eax
    pushl %eax
    calll *0x3048
    addl $12, %esp
    cmpl $31, %eax
    jne bad
    leal 52(%esi), %edx
    cmpl %edx, 72(%esi)
    jne bad
    pushl $10
    pushl $0
    leal 40(%esi), %eax
    pushl %eax
    calll *0x3048
    addl $12, %esp
    cmpl $-42, %eax
    jne bad
    pushl $0
    pushl $0
    leal 48(%esi), %eax
    pushl %eax
    calll *0x304c
    addl $12, %esp
    cmpl $31, %eax
    jne bad

    // abs / tolower / toupper.
    pushl $-7
    calll *0x3050
    addl $4, %esp
    cmpl $7, %eax
    jne bad
    pushl $0x41
    calll *0x3054
    addl $4, %esp
    cmpl $0x61, %eax
    jne bad
    pushl $0x7a
    calll *0x3058
    addl $4, %esp
    cmpl $0x5a, %eax
    jne bad

    // mach_timebase_info.
    leal 80(%esi), %eax
    pushl %eax
    calll *0x305c
    addl $4, %esp
    testl %eax, %eax
    jne bad
    cmpl $0, 80(%esi)
    je bad
    cmpl $0, 84(%esi)
    je bad

    // CFStringCreateWithCString("hello") and handle accessors.
    pushl $0x08000100
    pushl %esi
    pushl $0
    calll *0x3060
    addl $12, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl %ebx
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jz bad
    pushl %ebx
    calll *0x3068
    addl $4, %esp
    cmpl $5, %eax
    jne bad
    pushl $0x08000100
    pushl $32
    leal 88(%esi), %eax
    pushl %eax
    pushl %ebx
    calll *0x306c
    addl $16, %esp
    testl %eax, %eax
    jz bad
    movl 88(%esi), %eax
    cmpl $0x6c6c6568, %eax
    jne bad
    cmpb $0x6f, 92(%esi)
    jne bad
    cmpb $0, 93(%esi)
    jne bad
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jnz bad

    // NSSearchPathForDirectoriesInDomains returns a bridged CFArray.
    pushl $1
    pushl $1
    pushl $9
    calll *0x3078
    addl $12, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    calll *0x3080
    movl %eax, %edi
    pushl %ebx
    calll *0x3064
    addl $4, %esp
    cmpl %edi, %eax
    jne bad
    pushl %ebx
    calll *0x3070
    addl $4, %esp
    testl %eax, %eax
    jle bad
    pushl $0
    pushl %ebx
    calll *0x3074
    addl $8, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %edi
    pushl %edi
    calll *0x3068
    addl $4, %esp
    testl %eax, %eax
    jle bad
    pushl %edi
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jne bad

    // Guest heap: malloc/memset/realloc/free, calloc, strdup.
    pushl $57
    calll *0x3084
    addl $4, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl $8
    pushl $0x41
    pushl %ebx
    calll *0x3034
    addl $12, %esp
    testl %eax, %eax
    jz bad
    cmpl $0x41414141, (%ebx)
    jne bad
    // Source uses the capacity returned by malloc_size before growing.
    pushl %ebx
    calll *0x31bc
    addl $4, %esp
    cmpl $64, %eax
    jb bad
    movl $0x12345678, 60(%ebx)
    pushl $128
    pushl %ebx
    calll *0x3090
    addl $8, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %edi
    cmpl $0x12345678, 60(%edi)
    jne bad
    cmpl $0x41414141, (%edi)
    jne bad
    pushl %edi
    calll *0x31bc
    cmpl $128, %eax
    jb bad
    calll *0x3088
    calll *0x31bc
    testl %eax, %eax
    jne bad
    addl $4, %esp

    pushl $4
    pushl $8
    calll *0x308c
    addl $8, %esp
    testl %eax, %eax
    jz bad
    movl (%eax), %edx
    orl 4(%eax), %edx
    jnz bad
    pushl %eax
    calll *0x3088
    addl $4, %esp

    pushl $1
    pushl $16
    calll *0x3090
    addl $8, %esp
    testl %eax, %eax
    jnz bad

    pushl %esi
    calll *0x3094
    addl $4, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    movl (%ebx), %eax
    cmpl $0x6c6c6568, %eax
    jne bad
    cmpb $0x6f, 4(%ebx)
    jne bad
    cmpb $0, 5(%ebx)
    jne bad
    pushl %ebx
    calll *0x3088
    addl $4, %esp

    // setenv/getenv with a legacy $UNIX2003 import.
    movl $0x544d4f4d, 100(%esi)    // "MOMT"
    movb $0, 104(%esi)
    movl $0x00003176, 108(%esi)    // "v1"
    pushl $1
    leal 108(%esi), %eax
    pushl %eax
    leal 100(%esi), %eax
    pushl %eax
    calll *0x309c
    addl $12, %esp
    testl %eax, %eax
    jne bad
    leal 100(%esi), %eax
    pushl %eax
    calll *0x3098
    addl $4, %esp
    testl %eax, %eax
    jz bad
    cmpb $0x76, (%eax)
    jne bad
    cmpb $0x31, 1(%eax)
    jne bad
    cmpb $0, 2(%eax)
    jne bad

    // ___error returns a writable guest errno slot.
    calll *0x30a0
    testl %eax, %eax
    jz bad
    movl $0x12345678, (%eax)
    cmpl $0x12345678, (%eax)
    jne bad
    movl $0, (%eax)

    // gettimeofday fills tv_sec and zeros the timezone.
    leal 112(%esi), %eax
    leal 120(%esi), %edx
    pushl %edx
    pushl %eax
    calll *0x30a4
    addl $8, %esp
    testl %eax, %eax
    jne bad
    cmpl $0, 112(%esi)
    je bad
    movl 120(%esi), %eax
    orl 124(%esi), %eax
    jnz bad

    // sysconf(_SC_ARG_MAX) and nanosleep(1ns).
    pushl $1
    calll *0x30a8
    addl $4, %esp
    testl %eax, %eax
    jle bad
    movl $0, 128(%esi)
    movl $1, 132(%esi)
    pushl $0
    leal 128(%esi), %eax
    pushl %eax
    calll *0x30ac
    addl $8, %esp
    testl %eax, %eax
    jne bad

    // mach_absolute_time returns a 64-bit edx:eax value.
    calll *0x30b0
    movl %eax, %ecx
    orl %edx, %ecx
    jz bad

    // CFAbsoluteTimeGetCurrent returns a double in ST0.
    calll *0x30b4
    fstpl 144(%esi)
    cmpl $0, 148(%esi)
    je bad

    // sin(0.0) and sinf(0.0f) return x87 doubles/floats.
    pushl $0
    pushl $0
    calll *0x30b8
    addl $8, %esp
    fstpl 144(%esi)
    movl 144(%esi), %eax
    orl 148(%esi), %eax
    jnz bad
    pushl $0
    calll *0x30bc
    addl $4, %esp
    fstps 156(%esi)
    cmpl $0, 156(%esi)
    jne bad

    // pow(2.0, 3.0) == 8.0 and scalbn(2.0, 3) == 16.0.
    pushl $0x40080000
    pushl $0
    pushl $0x40000000
    pushl $0
    calll *0x30c0
    addl $16, %esp
    fstpl 144(%esi)
    cmpl $0, 144(%esi)
    jne bad
    cmpl $0x40200000, 148(%esi)
    jne bad
    pushl $3
    pushl $0x40000000
    pushl $0
    calll *0x30c4
    addl $12, %esp
    fstpl 144(%esi)
    cmpl $0, 144(%esi)
    jne bad
    cmpl $0x40300000, 148(%esi)
    jne bad

    // atof / strtod$UNIX2003("2.5") and endptr.
    leal 160(%esi), %eax
    pushl %eax
    calll *0x30c8
    addl $4, %esp
    fstpl 144(%esi)
    cmpl $0, 144(%esi)
    jne bad
    cmpl $0x40040000, 148(%esi)
    jne bad
    leal 236(%esi), %eax
    pushl %eax
    leal 160(%esi), %eax
    pushl %eax
    calll *0x30cc
    addl $8, %esp
    fstpl 144(%esi)
    cmpl $0, 144(%esi)
    jne bad
    cmpl $0x40040000, 148(%esi)
    jne bad
    leal 163(%esi), %eax
    cmpl %eax, 236(%esi)
    jne bad

    // strtoll("-42") sign-extends and strtoull carries high word.
    pushl $10
    pushl $0
    leal 40(%esi), %eax
    pushl %eax
    calll *0x30d0
    addl $12, %esp
    cmpl $-42, %eax
    jne bad
    cmpl $-1, %edx
    jne bad
    pushl $10
    pushl $0
    leal 168(%esi), %eax
    pushl %eax
    calll *0x30d4
    addl $12, %esp
    cmpl $1, %eax
    jne bad
    cmpl $1, %edx
    jne bad

    // OSAtomicCompareAndSwap32Barrier updates only when expected matches.
    movl $5, 240(%esi)
    leal 240(%esi), %eax
    pushl %eax
    pushl $7
    pushl $5
    calll *0x30d8
    addl $12, %esp
    cmpl $1, %eax
    jne bad
    cmpl $7, 240(%esi)
    jne bad
    leal 240(%esi), %eax
    pushl %eax
    pushl $9
    pushl $5
    calll *0x30d8
    addl $12, %esp
    testl %eax, %eax
    jnz bad
    cmpl $7, 240(%esi)
    jne bad

    // sched_get_priority_max/min.
    pushl $0
    calll *0x30dc
    addl $4, %esp
    testl %eax, %eax
    js bad
    movl %eax, %ebx
    pushl $0
    calll *0x30e0
    addl $4, %esp
    testl %eax, %eax
    js bad
    cmpl %eax, %ebx
    jl bad

    // sysctl(CTL_HW, HW_MACHINE) and sysctlbyname("hw.machine").
    movl $6, 224(%esi)
    movl $1, 228(%esi)
    movl $8, 232(%esi)
    movl $0, 248(%esi)
    movl $0, 252(%esi)
    pushl $0
    pushl $0
    leal 232(%esi), %eax
    pushl %eax
    leal 248(%esi), %eax
    pushl %eax
    pushl $2
    leal 224(%esi), %eax
    pushl %eax
    calll *0x30e4
    addl $24, %esp
    testl %eax, %eax
    jne bad
    cmpl $5, 232(%esi)
    jne bad
    cmpl $0x36383369, 248(%esi)
    jne bad
    cmpb $0, 252(%esi)
    jne bad
    movl $8, 232(%esi)
    movl $0, 248(%esi)
    movl $0, 252(%esi)
    pushl $0
    pushl $0
    leal 232(%esi), %eax
    pushl %eax
    leal 248(%esi), %eax
    pushl %eax
    leal 344(%esi), %eax
    pushl %eax
    calll *0x30e8
    addl $20, %esp
    testl %eax, %eax
    jne bad
    cmpl $5, 232(%esi)
    jne bad
    cmpl $0x36383369, 248(%esi)
    jne bad
    cmpb $0, 252(%esi)
    jne bad

    // mkdir("/tmp") fails with EEXIST through the guest errno slot.
    leal 216(%esi), %eax
    pushl $493
    pushl %eax
    calll *0x30ec
    addl $8, %esp
    cmpl $-1, %eax
    jne bad
    calll *0x30a0
    cmpl $17, (%eax)
    jne bad

    // fopen/fread/fseek/ftell/fgets/ferror/fclose on /etc/hosts.
    leal 356(%esi), %eax
    pushl %eax
    leal 184(%esi), %eax
    pushl %eax
    calll *0x30f0
    addl $8, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl %ebx
    pushl $1
    pushl $1
    leal 248(%esi), %eax
    pushl %eax
    calll *0x3104
    addl $16, %esp
    cmpl $1, %eax
    jne bad
    pushl $0
    pushl $0
    pushl %ebx
    calll *0x30fc
    addl $12, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x3100
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    pushl $16
    leal 312(%esi), %eax
    pushl %eax
    calll *0x3108
    addl $12, %esp
    leal 312(%esi), %edx
    cmpl %edx, %eax
    jne bad
    pushl %ebx
    calll *0x310c
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x3110
    addl $4, %esp
    testl %eax, %eax
    jne bad

    // fopen/fwrite/fflush/fclose on /dev/null.
    leal 358(%esi), %eax
    pushl %eax
    leal 200(%esi), %eax
    pushl %eax
    calll *0x30f0
    addl $8, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl %ebx
    pushl $3
    pushl $1
    leal 360(%esi), %eax
    pushl %eax
    calll *0x30f4
    addl $16, %esp
    cmpl $3, %eax
    jne bad
    pushl %ebx
    calll *0x30f8
    addl $4, %esp
    testl %eax, %eax
    jne bad
    pushl %ebx
    calll *0x3110
    addl $4, %esp
    testl %eax, %eax
    jne bad

    // 64-bit division helpers use cdecl 64-bit args and edx:eax returns.
    pushl $0
    pushl $2
    pushl $2
    pushl $1
    calll *0x311c
    addl $16, %esp
    testl %eax, %eax
    jne bad
    cmpl $1, %edx
    jne bad
    pushl $0
    pushl $2
    pushl $2
    pushl $1
    calll *0x3120
    addl $16, %esp
    cmpl $1, %eax
    jne bad
    testl %edx, %edx
    jnz bad
    pushl $0
    pushl $5
    pushl $-1
    pushl $-42
    calll *0x3114
    addl $16, %esp
    cmpl $-8, %eax
    jne bad
    cmpl $-1, %edx
    jne bad
    pushl $0
    pushl $5
    pushl $-1
    pushl $-42
    calll *0x3118
    addl $16, %esp
    cmpl $-2, %eax
    jne bad
    cmpl $-1, %edx
    jne bad

    // CFStringCompare / encoding helpers on a live bridged string handle.
    pushl $0x08000100
    pushl %esi
    pushl $0
    calll *0x3060
    addl $12, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl $0
    pushl %ebx
    pushl %ebx
    calll *0x313c
    addl $12, %esp
    testl %eax, %eax
    jnz bad
    pushl $0x08000100
    pushl $5
    calll *0x3144
    addl $8, %esp
    cmpl $5, %eax
    jl bad
    calll *0x3140
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad

    // CFRunLoopGetCurrent returns a bridged CFType handle.
    calll *0x3138
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    pushl %ebx
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jz bad
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad

    // CFDictionary lookups on the process-lifetime main bundle.
    calll *0x3134
    testl %eax, %eax
    jz bad
    movl %eax, 376(%esi)
    calll *0x3124
    testl %eax, %eax
    jz skip_bundle
    movl %eax, %ebx
    pushl %ebx
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jz bad
    pushl %ebx
    calll *0x3128
    addl $4, %esp
    testl %eax, %eax
    jz release_bundle
    movl %eax, %edi
    pushl %edi
    calll *0x3064
    addl $4, %esp
    cmpl 376(%esi), %eax
    jne bad
    pushl $0x08000100
    pushl %esi
    pushl $0
    calll *0x3060
    addl $12, %esp
    testl %eax, %eax
    jz bad
    movl %eax, 380(%esi)
    pushl %eax
    pushl %edi
    calll *0x312c
    addl $8, %esp
    testl %eax, %eax
    jnz bad
    movl $0xdeadbeef, 240(%esi)
    leal 240(%esi), %eax
    pushl %eax
    pushl 380(%esi)
    pushl %edi
    calll *0x3130
    addl $12, %esp
    testl %eax, %eax
    jnz bad
    cmpl $0, 240(%esi)
    jne bad
    pushl 380(%esi)
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad
    pushl %edi
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad
release_bundle:
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad
skip_bundle:

    // CFNumberCreate / CFNumberGetValue round-trip a 32-bit guest value.
    movl $0x12345678, 248(%esi)
    leal 248(%esi), %eax
    pushl %eax
    pushl $3
    pushl $0
    calll *0x3148
    addl $12, %esp
    testl %eax, %eax
    jz bad
    movl %eax, %ebx
    movl $0, 252(%esi)
    leal 252(%esi), %eax
    pushl %eax
    pushl $3
    pushl %ebx
    calll *0x314c
    addl $12, %esp
    cmpl $1, %eax
    jne bad
    cmpl $0x12345678, 252(%esi)
    jne bad
    pushl %ebx
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jnz bad

    // Forged, freed, and unaligned handle tokens are rejected.
    pushl $0xdeadbeef
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jnz bad
    pushl $0xdeadbeef
    calll *0x3070
    addl $4, %esp
    testl %eax, %eax
    jnz bad
    pushl $0xdeadbeef
    calll *0x307c
    addl $4, %esp
    testl %eax, %eax
    jz bad
    pushl $0x71000f01
    calll *0x3064
    addl $4, %esp
    testl %eax, %eax
    jnz bad

    movl 0x3150, %eax
    cmpl $97, 1336(%eax) // maplower['A']
    jne bad
    pushl $0x100
    pushl $97
    calll *0x3154
    addl $8, %esp
    cmpl $0x100, %eax
    jne bad
    movl 0x3164, %eax
    cmpl $0, (%eax)
    je bad
    // A worker yields back to main, then returns through pthread_join.
    leal 256(%esi), %eax
    pushl $0
    pushl %eax
    calll *0x3170
    addl $8, %esp
    testl %eax, %eax
    jnz bad
    pushl $42
    pushl 256(%esi)
    calll *0x3174
    addl $8, %esp
    calll 2f
2:  popl %eax
    addl $(worker-2b), %eax
    pushl %esi
    pushl %eax
    pushl $0
    leal 260(%esi), %eax
    pushl %eax
    calll *0x3168
    addl $16, %esp
    testl %eax, %eax
    jnz bad
    pushl 256(%esi)
    calll *0x3178
    addl $4, %esp
    cmpl $42, %eax
    jne bad
    leal 264(%esi), %eax
    pushl %eax
    pushl 260(%esi)
    calll *0x316c
    addl $8, %esp
    testl %eax, %eax
    jnz bad
    cmpl $77, 264(%esi)
    jne bad
    movl $0x006425, 268(%esi)
    pushl $123
    leal 268(%esi), %eax
    pushl %eax
    pushl $3
    leal 272(%esi), %eax
    pushl %eax
    calll *0x3180
    addl $16, %esp
    cmpl $3, %eax
    jne bad
    cmpw $0x3231, 272(%esi)
    jne bad
    cmpb $0, 274(%esi)
    jne bad
    movl $3, 276(%esi)
    movl $-1, 280(%esi)
    movl $2, 284(%esi)
    calll 1f
1:  popl %eax
    addl $(compare-1b), %eax
    pushl %eax
    pushl $4
    pushl $3
    leal 276(%esi), %eax
    pushl %eax
    calll *0x3184
    addl $16, %esp
    cmpl $-1, 276(%esi)
    jne bad
    cmpl $2, 280(%esi)
    jne bad
    cmpl $3, 284(%esi)
    jne bad
    leal 288(%esi), %eax
    pushl %eax
    calll *0x3188
    addl $4, %esp
    testl %eax, %eax
    jnz 2f
    pushl $0
    leal 288(%esi), %eax
    pushl %eax
    calll *0x318c
    ud2
2:  cmpl $1, %eax
    jne bad
    // A shader's two hex digits must not consume the next field.
    movl $0x78323025, 320(%esi) // %02x
    movb $0, 324(%esi)
    movl $0x64636261, 328(%esi) // abcd
    movb $0, 332(%esi)
    leal 336(%esi), %eax
    pushl %eax
    leal 320(%esi), %eax
    pushl %eax
    leal 328(%esi), %eax
    pushl %eax
    calll *0x3190
    addl $12, %esp
    cmpl $1, %eax
    jne bad
    cmpl $0xab, 336(%esi)
    jne bad
    // A non-context token must fail before touching the output buffer.
    movl $42, 268(%esi)
    leal 268(%esi), %eax
    pushl %eax
    pushl $222 // kCGLCPSwapInterval
    pushl $1
    calll *0x3194
    addl $12, %esp
    cmpl $10004, %eax // kCGLBadContext
    jne bad
    cmpl $42, 268(%esi)
    jne bad
    // Cross-cast from the second public base (+8) to the first (+0).
    movl 0x319c, %eax
    addl $8, %eax
    movl %eax, 272(%esi)
    movl %eax, 280(%esi)
    movl $0, 276(%esi)
    movl $0, 284(%esi)
    movl 0x31a0, %eax
    addl $8, %eax
    movl %eax, 288(%esi)
    movl $0, 292(%esi)
    movl $0, 296(%esi)
    movl $2, 300(%esi)
    leal 272(%esi), %eax
    movl %eax, 304(%esi)
    movl $2, 308(%esi)
    leal 280(%esi), %eax
    movl %eax, 312(%esi)
    movl $0x802, 316(%esi)
    movl $-8, 320(%esi)
    leal 288(%esi), %eax
    movl %eax, 324(%esi)
    leal 328(%esi), %eax
    movl %eax, 344(%esi)
    pushl $-2
    pushl 304(%esi)
    pushl 312(%esi)
    leal 344(%esi), %eax
    pushl %eax
    calll *0x3198
    leal 336(%esi), %ecx
    cmpl %ecx, %eax
    jne bad
    movl $0x800, 316(%esi) // private source base
    calll *0x3198
    addl $16, %esp
    testl %eax, %eax
    jnz bad
    // FSRef occupies 80 bytes; isDirectory is a single Darwin Boolean.
    movl $0x2f, 268(%esi)
    movl $0x12345600, 352(%esi)
    leal 352(%esi), %eax
    pushl %eax
    leal 272(%esi), %eax
    pushl %eax
    leal 268(%esi), %eax
    pushl %eax
    calll *0x31a4
    testl %eax, %eax
    jne bad
    cmpl $0x12345601, 352(%esi)
    jne bad
    movl $0, 8(%esp)
    calll *0x31a4
    testl %eax, %eax
    jne bad
    movl $1, 4(%esp)
    calll *0x31a4
    addl $12, %esp
    cmpl $-50, %eax
    jne bad
    // Convert UTF-8 to UTF-16LE in two calls. E2BIG must advance both cursors.
    movl $0x2d465455, 268(%esi)
    movl $0x38, 272(%esi)
    movl $0x2d465455, 276(%esi)
    movl $0x454c3631, 280(%esi)
    movl $0, 284(%esi)
    leal 268(%esi), %eax
    pushl %eax
    leal 276(%esi), %eax
    pushl %eax
    calll *0x31a8
    addl $8, %esp
    cmpl $-1, %eax
    je bad
    movl %eax, %edi
    movl $0x00a9c341, 288(%esi)
    leal 288(%esi), %eax
    movl %eax, 292(%esi)
    movl $3, 296(%esi)
    leal 320(%esi), %eax
    movl %eax, 300(%esi)
    movl $2, 304(%esi)
    leal 304(%esi), %eax
    pushl %eax
    leal 300(%esi), %eax
    pushl %eax
    leal 296(%esi), %eax
    pushl %eax
    leal 292(%esi), %eax
    pushl %eax
    pushl %edi
    calll *0x31ac
    cmpl $-1, %eax
    jne bad
    cmpl $2, 296(%esi)
    jne bad
    cmpl $0, 304(%esi)
    jne bad
    movl $2, 304(%esi)
    calll *0x31ac
    testl %eax, %eax
    jne bad
    cmpl $0x00e90041, 320(%esi)
    jne bad
    calll *0x31b0
    addl $20, %esp
    testl %eax, %eax
    jne bad
    // Darwin i386 timeval has two 32-bit fields. stdout is writable.
    movl $0, 268(%esi)
    movl $0, 272(%esi)
    movl $2, 276(%esi)
    leal 268(%esi), %eax
    pushl %eax
    pushl $0
    leal 276(%esi), %eax
    pushl %eax
    pushl $0
    pushl $2
    calll *0x31b4
    addl $20, %esp
    cmpl $1, %eax
    jne bad
    cmpl $2, 276(%esi)
    jne bad
    movl $0x2e373231, 268(%esi)
    movl $0x2e302e30, 272(%esi)
    movl $0x31, 276(%esi)
    leal 268(%esi), %eax
    pushl %eax
    calll *0x31b8
    addl $4, %esp
    cmpl $0x0100007f, %eax
    jne bad
    // Format a wide string with a non-ASCII suffix. Check the guest endptr.
    movl $37, 268(%esi)
    movl $100, 272(%esi)
    movl $37, 276(%esi)
    movl $108, 280(%esi)
    movl $115, 284(%esi)
    movl $0, 288(%esi)
    movl $0xe9, 292(%esi)
    movl $0, 296(%esi)
    leal 292(%esi), %eax
    pushl %eax
    pushl $42
    leal 268(%esi), %eax
    pushl %eax
    pushl $4
    leal 300(%esi), %eax
    pushl %eax
    calll *0x31c0
    addl $20, %esp
    cmpl $3, %eax
    jne bad
    cmpl $0xe9, 308(%esi)
    jne bad
    cmpl $0, 312(%esi)
    jne bad
    leal 316(%esi), %eax
    pushl %eax
    leal 300(%esi), %eax
    pushl %eax
    calll *0x31c4
    addl $8, %esp
    fistpl 320(%esi)
    cmpl $42, 320(%esi)
    jne bad
    leal 308(%esi), %eax
    cmpl %eax, 316(%esi)
    jne bad
    pushl $0x7ff00000
    pushl $0
    calll *0x31c8
    addl $8, %esp
    testl %eax, %eax
    jne bad
    pushl $0x7fc00000
    calll *0x31cc
    addl $4, %esp
    testl %eax, %eax
    jz bad
    // Select one DSO below another one in the list; never call it twice.
    movl $0, 324(%esi)
    movl $0, 328(%esi)
    calll 1f
1:  popl %edi
    addl $(increment-1b), %edi
    pushl $11
    leal 324(%esi), %eax
    pushl %eax
    pushl %edi
    calll *0x3158
    addl $12, %esp
    pushl $22
    leal 328(%esi), %eax
    pushl %eax
    pushl %edi
    calll *0x3158
    addl $12, %esp
    pushl $11
    calll *0x31d0
    calll *0x31d0
    addl $4, %esp
    cmpl $1, 324(%esi)
    jne bad
    cmpl $0, 328(%esi)
    jne bad
    pushl $22
    calll *0x31d0
    addl $4, %esp
    cmpl $1, 328(%esi)
    jne bad
    // exit(3) must invoke the guest destructor with argument 0.
    calll 1f
1:  popl %eax
    addl $(cleanup-1b), %eax
    pushl $0
    pushl $0
    pushl %eax
    calll *0x3158
    addl $12, %esp
    testl %eax, %eax
    jnz bad
    pushl $3
    calll *0x315c
    ud2
compare:
    movl 4(%esp), %eax
    movl 8(%esp), %ecx
    movl (%eax), %eax
    subl (%ecx), %eax
    retl
increment:
    movl 4(%esp), %eax
    incl (%eax)
    retl
cleanup:
    pushl 4(%esp)
    calll *0x3160
    ud2
worker:
    movl 4(%esp), %esi
    pushl $77
    pushl 256(%esi)
    calll *0x3174
    addl $8, %esp
    calll *0x317c
    pushl 256(%esi)
    calll *0x3178
    addl $4, %esp
    retl
bad:
    movl $2, %ebx
done:
    movl %ebx, %eax
    addl $384, %esp
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    retl
