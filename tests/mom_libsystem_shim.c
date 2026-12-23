// Minimal x86-64 libSystem shim used by the MOM dyld regression.
// Freestanding: every function talks to the kernel through raw syscalls that
// the MOM Darwin personality services. Exported names are the libSystem ABI
// that /bin/echo imports.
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
#define MOM_SYS_exit 0x2000001

int err;
int __mb_cur_max = 1;
void *__stdoutp;

size_t strlen(const char *text) {
    size_t length = 0;
    while (text[length]) length++;
    return length;
}

long shim_write(const char *text) {
    return raw3(MOM_SYS_write, 1, (long)text, (long)strlen(text));
}

int putchar(int c) {
    char byte = (char)c;
    return raw3(MOM_SYS_write, 1, (long)&byte, 1) == 1 ? c : -1;
}

int putwchar(int c) {
    char byte = (char)c;
    return raw3(MOM_SYS_write, 1, (long)&byte, 1) == 1 ? c : -1;
}

int fflush(void *stream) {
    (void)stream;
    return 0;
}

char *getenv(const char *name) {
    (void)name;
    return 0;
}

int mbtowc(int *pwc, const char *text, size_t size) {
    if (!text || !size) return 0;
    unsigned char byte = (unsigned char)text[0];
    if (pwc) *pwc = byte;
    return byte ? 1 : 0;
}

void exit(int code) __attribute__((noreturn));
void exit(int code) {
    raw3(MOM_SYS_exit, code, 0, 0);
    __builtin_unreachable();
}

/* Lazy-binding entry. MOM binds lazy pointers eagerly, so reaching this means
 * a slot was missed. */
void dyld_stub_binder(void) __attribute__((noreturn));
void dyld_stub_binder(void) {
    raw3(MOM_SYS_exit, 127, 0, 0);
    __builtin_unreachable();
}

/* Guest TLS: the dyld assigns this module's block offset into each TLV
 * descriptor; __tls_get_addr recovers the thread base from fs:0. */
int __thread shim_tls = 7;

void *__tls_get_addr(void *descriptor) {
    unsigned long base = 0;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(base));
    unsigned long offset = ((unsigned long *)descriptor)[2];
    return (void *)(base + offset);
}

int shim_tls_get(void) { return shim_tls; }
