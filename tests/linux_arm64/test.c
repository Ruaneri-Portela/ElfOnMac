// linux_syscall_test.c
// Compilar com: -nostdlib -nostartfiles -ffreestanding

typedef unsigned long  u64;
typedef long           s64;

static inline s64 syscall6(
    s64 n,
    s64 a0, s64 a1, s64 a2,
    s64 a3, s64 a4, s64 a5
) {
    register s64 x8 asm("x8") = n;
    register s64 x0 asm("x0") = a0;
    register s64 x1 asm("x1") = a1;
    register s64 x2 asm("x2") = a2;
    register s64 x3 asm("x3") = a3;
    register s64 x4 asm("x4") = a4;
    register s64 x5 asm("x5") = a5;

    asm volatile (
        "svc #0"
        : "+r"(x0)
        : "r"(x8), "r"(x1), "r"(x2),
          "r"(x3), "r"(x4), "r"(x5)
        : "memory"
    );
    return x0;
}

/* wrappers */
static inline s64 sys_write(int fd, const void *buf, u64 len) {
    return syscall6(64, fd, (s64)buf, len, 0, 0, 0);
}

static inline s64 sys_read(int fd, void *buf, u64 len) {
    return syscall6(63, fd, (s64)buf, len, 0, 0, 0);
}

static inline s64 sys_open(const char *path, int flags) {
    return syscall6(56, -100, (s64)path, flags, 0, 0, 0); // AT_FDCWD
}

static inline s64 sys_close(int fd) {
    return syscall6(57, fd, 0, 0, 0, 0, 0);
}

static inline void *sys_mmap(
    void *addr, u64 len, int prot, int flags, int fd, u64 off
) {
    return (void *) syscall6(222, (s64)addr, len, prot, flags, fd, off);
}

static inline s64 sys_munmap(void *addr, u64 len) {
    return syscall6(215, (s64)addr, len, 0, 0, 0, 0);
}

static inline void sys_exit(int code) {
    syscall6(93, code, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

/* entry point */
void _start(void) {
    s64 argc;
    char **argv;
    // mensagem inicial
    const char msg[] = "Hello from raw Linux AArch64 syscall!\n";
    sys_write(1, msg, sizeof(msg)-1);

    // leitura do /etc/hosts
    char buf[64];
    int fd = sys_open("/etc/hosts", 0);
    if (fd >= 0) {
        s64 n = sys_read(fd, buf, sizeof(buf));
        if (n > 0)
            sys_write(1, buf, n);
        sys_close(fd);
    }

    // mmap anônimo
    void *mem = sys_mmap(
        0, 4096,
        3,              // PROT_READ | PROT_WRITE
        0x22,           // MAP_PRIVATE | MAP_ANONYMOUS
        -1, 0
    );

    if ((s64)mem > 0) {
        char *p = (char *)mem;
        p[0] = 'O';
        p[1] = 'K';
        p[2] = '\n';
        sys_write(1, p, 3);
        sys_munmap(mem, 4096);
    }

    sys_exit(0);
}