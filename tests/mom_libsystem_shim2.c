// Second x86-64 libSystem shim: proves MOM's dyld resolves exports across
// more than one guest dylib.
typedef unsigned long size_t;

static long raw3(long number, long a, long b, long c) {
    register long rax __asm__("rax") = number;
    register long rdi __asm__("rdi") = a;
    register long rsi __asm__("rsi") = b;
    register long rdx __asm__("rdx") = c;
    __asm__ volatile("syscall"
                     : "+r"(rax)
                     : "r"(rdi), "r"(rsi), "r"(rdx)
                     : "rcx", "r11", "memory");
    return rax;
}

#define MOM_SYS_write 0x2000004

static size_t local_strlen(const char *text) {
    size_t length = 0;
    while (text[length]) length++;
    return length;
}

long shim_write_bang(const char *text) {
    long result = raw3(MOM_SYS_write, 1, (long)text, (long)local_strlen(text));
    static const char bang[] = "!\n";
    raw3(MOM_SYS_write, 1, (long)bang, 2);
    return result;
}
