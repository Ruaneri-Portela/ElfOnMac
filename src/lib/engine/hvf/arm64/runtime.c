/* Experimental hardware-trap runner for bounded, static ARM64 ELF files.
 * No guest instruction rewriting. Not yet a general Linux ABI backend. */
#include "runtime.h"
#include "trap.h"
#include "memory.h"
#include "image.h"
#include "descriptors.h"
#include "elfonmac.h"
#include <time.h>
#include "elf.h"
#include "guest_stack.h"
#include <Hypervisor/Hypervisor.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <limits.h>
#include <unistd.h>

#define PAGE HVF_PAGE
#define RAM HVF_RAM
#define USER_BASE HVF_USER_BASE
#define STACK_SIZE HVF_STACK_SIZE
#define STACK_BASE HVF_STACK_BASE
#define VECTOR 0x8000ULL
#define BOOT 0x9000ULL
#define L0 0x10000ULL
#define L1 0x11000ULL
#define L2 0x12000ULL
#define L3 HVF_L3
#define SYNC (VECTOR + 0x400)
#define SCTLR_RES1 0x30d00980ULL
#define UXN (1ULL << 54)

struct guest {
    struct hvf_memory memory;
    struct hvf_descriptors descriptors;
    int root;
    uint64_t entry, start_pc, interp_base, phdr, phnum, sp;
};

static int load_elf(struct guest *g, const char *path)
{
    struct hvf_image image;
    int loaded;
    if (g->root >= 0) {
        long fd = hook_openat(-100, path, 0x80000 | 0x800, 0);
        if (fd < 0) {
            fprintf(stderr, "hvf: cannot open guest ELF %s\n", path);
            return -1;
        }
        loaded = hvf_image_load_fd(&g->memory, (int)fd, &image);
        hook_close_fd((int)fd);
    } else loaded = hvf_image_load(&g->memory, path, &image);
    if (loaded) {
        fprintf(stderr, "hvf: unsupported or malformed static ARM64 ELF\n");
        return -1;
    }
    g->entry = image.entry;
    g->phdr = image.phdr;
    g->phnum = image.phnum;
    g->start_pc = image.entry;
    uint64_t end = image.end;
    if (image.interpreter[0]) {
        /* Mesmo VFS do backend native (g_chroot_dir vem de --root). */
        int fd = (int)hook_openat(-100 /* AT_FDCWD */, image.interpreter, 0, 0);
        if (fd < 0) {
            fprintf(stderr, "hvf: cannot open guest interpreter %s (configure EOM_HVF_ROOT)\n",
                    image.interpreter);
            return -1;
        }
        struct hvf_image interp;
        /* Keep the initial image and interpreter disjoint, including pages. */
        int rc = hvf_interpreter_load(&g->memory, fd, image.end, &interp);
        hook_close_fd(fd);
        if (rc) {
            fprintf(stderr, "hvf: unsupported or malformed guest interpreter\n");
            return -1;
        }
        g->start_pc = interp.entry;
        g->interp_base = interp.bias;
        end = interp.end > end ? interp.end : end;
    }
    hvf_memory_init(&g->memory, end);
    return 0;
}

static int build_stack(struct guest *g, int argc, const char **argv)
{
    uint64_t aux[] = {6, PAGE, 9, g->entry, 3, g->phdr, 4, sizeof(Elf64_Phdr),
                      5, g->phnum, 7, g->interp_base, 17, 100,
                      11, (uint64_t)hook_getuid(), 12, (uint64_t)hook_geteuid(),
                      13, (uint64_t)hook_getgid(), 14, (uint64_t)hook_getegid(), 23, 0};
    unsigned char random[16];
    arc4random_buf(random, sizeof(random));
    if (eom_stack_build_at(g->memory.ram + STACK_BASE, STACK_SIZE,
                           STACK_BASE, argc, argv, NULL, 0, aux,
                           sizeof(aux) / sizeof(aux[0]) / 2,
                           random, argv[0], &g->sp)) return -1;
    for (uint64_t p = STACK_BASE / PAGE; p < RAM / PAGE; p++)
        g->memory.flags[p] = PF_R | PF_W;
    return 0;
}

static void setup_tables(struct guest *g)
{
    uint64_t *l0 = (uint64_t *)(g->memory.ram + L0);
    uint64_t *l1 = (uint64_t *)(g->memory.ram + L1);
    uint64_t *l2 = (uint64_t *)(g->memory.ram + L2);
    l0[0] = L1 | 3;
    l1[0] = L2 | 3;
    for (uint64_t i = 0; i < RAM / (512 * PAGE); i++) {
        uint64_t table = L3 + i * PAGE;
        l2[i] = table | 3;
        uint64_t *l3 = (uint64_t *)(g->memory.ram + table);
        for (uint64_t j = 0; j < 512; j++) {
            uint64_t addr = (i * 512 + j) * PAGE;
            unsigned f = g->memory.flags[addr / PAGE];
            uint64_t desc = addr | 3 | (1ULL << 10) | (3ULL << 8);
            if (addr == VECTOR || addr == BOOT) {
                /* Privileged RX only, inaccessible at EL0. */
                l3[j] = desc | (2ULL << 6) | UXN;
            } else if (f) {
                /* User RX/R/RW; never executable at EL1. */
                l3[j] = hvf_user_descriptor(addr, f);
            }
        }
    }
    uint32_t *vec = (uint32_t *)(g->memory.ram + VECTOR);
    for (unsigned i = 0; i < 16; i++) {
        vec[i * 32] = 0xd4000042; /* hvc #2: unsupported exception */
        vec[i * 32 + 1] = 0x14000000; /* b . */
    }
    vec[0x400 / 4] = 0xd40000a2; /* hvc #5: lower EL AArch64 synchronous */
    vec[0x404 / 4] = 0xd69f03e0; /* eret */
    /* Page-table changes take this return path; no guest GPR is clobbered. */
    vec[0x408 / 4] = 0xd5033a9f; /* dsb ishst */
    vec[0x40c / 4] = 0xd508831f; /* tlbi vmalle1is */
    vec[0x410 / 4] = 0xd5033b9f; /* dsb ish */
    vec[0x414 / 4] = 0xd5033fdf; /* isb */
    vec[0x418 / 4] = 0xd69f03e0; /* eret */
    /* Executable mappings also need guest instruction cache maintenance. */
    vec[0x420 / 4] = 0xd5033a9f; /* dsb ishst */
    vec[0x424 / 4] = 0xd508831f; /* tlbi vmalle1is */
    vec[0x428 / 4] = 0xd5033b9f; /* dsb ish */
    vec[0x42c / 4] = 0xd508751f; /* ic iallu */
    vec[0x430 / 4] = 0xd5033b9f; /* dsb ish */
    vec[0x434 / 4] = 0xd5033fdf; /* isb */
    vec[0x438 / 4] = 0xd69f03e0; /* eret */
    uint32_t *boot = (uint32_t *)(g->memory.ram + BOOT);
    boot[0] = 0xd4000082; /* hvc #4: enable stage-1 translation */
    boot[1] = 0xd5033fdf; /* isb */
    boot[2] = 0xd69f03e0; /* eret */
}

static int64_t host_result(int64_t result)
{
    return result < 0 ? -to_linux_errno(errno) : result;
}

/* The native ABI hooks consume host pointers and host descriptors.
 * Marshal only supported syscall shapes, never invoke arbitrary hooks. */
static int guest_fd(struct guest *g, uint64_t fd)
{
    return hvf_fd_get(&g->descriptors, fd);
}

static int64_t guest_adopt(struct guest *g, long fd, int cloexec)
{
    if (fd < 0) return fd;
    int guest = hvf_fd_adopt(&g->descriptors, (int)fd, cloexec);
    if (guest < 0) {
        int saved = errno;
        hook_close_fd((int)fd);
        return -to_linux_errno(saved);
    }
    return guest;
}

static int guest_dirfd(struct guest *g, uint64_t fd, const char *path)
{
    if (*path == '/' || (int32_t)fd == -100) return -100;
    return guest_fd(g, fd);
}

static int64_t guest_iov(struct guest *g, uint64_t fd, uint64_t a,
                         uint64_t count, int writing)
{
    int host = guest_fd(g, fd);
    if (host < 0) return -9;
    if (count > 1024) return -22;
    if (!count) return 0;
    void *wire = hvf_span(&g->memory, a, count * 16, HVF_PAGE_R);
    if (!wire) return -14;
    struct iovec v[1024];
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t item[2];
        memcpy(item, (unsigned char *)wire + i * 16, 16);
        if (item[1] > (uint64_t)SSIZE_MAX - total) return -22;
        v[i].iov_base = hvf_span(&g->memory, item[0], item[1],
                                  writing ? HVF_PAGE_R : HVF_PAGE_W);
        if (!v[i].iov_base) return -14;
        v[i].iov_len = (size_t)item[1];
        total += item[1];
    }
    return writing ? hook_writev(host, v, (int)count)
                   : hook_readv(host, v, (int)count);
}

static int64_t guest_ppoll(struct guest *g, uint64_t a, uint64_t count,
                           uint64_t timeout, uint64_t mask)
{
    if (count > HVF_FD_MAX) return -22;
    if (mask) return -95;
    size_t bytes = (size_t)count * sizeof(struct hvf_pollfd);
    void *out = hvf_span(&g->memory, a, bytes, HVF_PAGE_R | HVF_PAGE_W);
    if (!out) return -14;
    struct timespec ts, *tp = NULL;
    if (timeout) {
        void *p = hvf_span(&g->memory, timeout, 16, HVF_PAGE_R);
        if (!p) return -14;
        int64_t wire[2];
        memcpy(wire, p, 16);
        ts.tv_sec = (time_t)wire[0]; ts.tv_nsec = (long)wire[1];
        tp = &ts;
    }
    struct hvf_pollfd fds[HVF_FD_MAX];
    if (bytes) memcpy(fds, out, bytes);
    int64_t r = host_result(hvf_fd_poll(&g->descriptors, fds, (unsigned)count, tp));
    if (r >= 0 && bytes) memcpy(out, fds, bytes);
    return r;
}

/* Linux AArch64 time structures contain two 64-bit fields. Darwin's
 * timeval has a narrower microseconds field; never expose its padding.
 * Aligned locals also avoid unaligned typed accesses in shared hooks. */
static int64_t guest_clock(struct hvf_memory *m, uint64_t nr, uint64_t id,
                            uint64_t address)
{
    if (id > 4) return -22;
    void *out = address ? hvf_span(m, address, 16, HVF_PAGE_W) : NULL;
    if (!out && (address || nr == 113)) return -14;
    struct timespec ts = {0};
    long rc = nr == 113 ? hook_clock_gettime((int)id, &ts)
                        : hook_clock_getres((int)id, &ts);
    if (!rc && out) {
        int64_t wire[2] = {ts.tv_sec, ts.tv_nsec};
        memcpy(out, wire, sizeof(wire));
    }
    return rc;
}

static int64_t guest_sleep(struct hvf_memory *m, uint64_t req, uint64_t rem)
{
    const void *in = hvf_span(m, req, 16, HVF_PAGE_R);
    void *out = rem ? hvf_span(m, rem, 16, HVF_PAGE_W) : NULL;
    if (!in || (rem && !out)) return -14;
    int64_t wire[2];
    memcpy(wire, in, sizeof(wire));
    if (wire[0] < 0 || wire[1] < 0 || wire[1] >= 1000000000) return -22;
    struct timespec ts = {wire[0], wire[1]}, left = {0};
    long rc = hook_nanosleep(&ts, out ? &left : NULL);
    if (rc == -4 && out) {
        wire[0] = left.tv_sec; wire[1] = left.tv_nsec;
        memcpy(out, wire, sizeof(wire));
    }
    return rc;
}

static int64_t guest_timeofday(struct hvf_memory *m, uint64_t tv, uint64_t tz)
{
    void *out = tv ? hvf_span(m, tv, 16, HVF_PAGE_W) : NULL;
    void *zone = tz ? hvf_span(m, tz, 8, HVF_PAGE_W) : NULL;
    if ((tv && !out) || (tz && !zone)) return -14;
    struct timeval now = {0};
    if (gettimeofday(&now, NULL) < 0) return host_result(-1);
    if (out) {
        int64_t wire[2] = {now.tv_sec, now.tv_usec};
        memcpy(out, wire, sizeof(wire));
    }
    if (zone) memset(zone, 0, 8); /* obsolete Linux timezone fields */
    return 0;
}

static int64_t guest_affinity(struct hvf_memory *m, uint64_t pid,
                               uint64_t length, uint64_t address)
{
    if (pid > 1) return -3;
    if (length < 8 || (length & 7)) return -22;
    /* One vCPU, one unsigned long in the Linux kernel mask. */
    void *out = hvf_span(m, address, 8, HVF_PAGE_W);
    if (!out) return -14;
    uint64_t mask = 1;
    memcpy(out, &mask, sizeof(mask));
    return sizeof(mask);
}

static int64_t guest_limits(struct hvf_memory *m, uint64_t resource,
                             uint64_t address)
{
    uint64_t wire[2];
    switch (resource) {
    case 3: wire[0] = wire[1] = STACK_SIZE; break; /* RLIMIT_STACK */
    case 7: wire[0] = wire[1] = HVF_FD_MAX; break; /* RLIMIT_NOFILE */
    case 9: wire[0] = wire[1] = RAM - USER_BASE; break; /* RLIMIT_AS */
    default: return -22;
    }
    void *out = hvf_span(m, address, sizeof(wire), HVF_PAGE_W);
    if (!out) return -14;
    memcpy(out, wire, sizeof(wire));
    return 0;
}

static int64_t dispatch_guest(struct guest *g, uint64_t nr, uint64_t a0,
                              uint64_t a1, uint64_t a2, uint64_t a3,
                              uint64_t a4, uint64_t a5)
{
    (void)a4; (void)a5;
    struct hvf_memory *m = &g->memory;
    char path[4096];
    void *p;
    int fd, dir;
    int64_t r;
    switch (nr) {
    case 23: return host_result(hvf_fd_dup(&g->descriptors, a0));
    case 24: return host_result(hvf_fd_dup3(&g->descriptors, a0, a1, a2));
    case 25: return host_result(hvf_fd_fcntl(&g->descriptors, a0, a1, a2));
    case 17: /* getcwd */
        if (!a1) return -22;
        p = hvf_span(m, a0, a1, HVF_PAGE_W);
        return p ? hook_getcwd(p, (size_t)a1) : -14;
    case 48: case 439: case 56: case 78: case 79: /* path operations */
        r = hvf_string(m, a1, path, sizeof(path));
        if (r < 0) return r;
        dir = guest_dirfd(g, a0, path);
        if (dir == -1) return -9;
        if (nr == 56)
            return guest_adopt(g, hook_openat(dir, path, (int)a2, (int)a3),
                               (a2 & 0x80000) != 0);
        if (nr == 48 || nr == 439)
            return nr == 48 ? hook_faccessat(dir, path, (int)a2, 0)
                            : hook_faccessat2(dir, path, (int)a2, (int)a3);
        if (nr == 78) {
            p = hvf_span(m, a2, a3, HVF_PAGE_W);
            return p ? hook_readlinkat(dir, path, p, (size_t)a3) : -14;
        }
        p = hvf_span(m, a2, 128, HVF_PAGE_W);
        return p ? hook_newfstatat(dir, path, p, (int)a3) : -14;
    case 57:
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        g->descriptors.host[a0] = -1;
        g->descriptors.cloexec[a0] = 0;
        return hook_close_fd(fd);
    case 59: {
        p = hvf_span(m, a0, 8, HVF_PAGE_W);
        if (!p) return -14;
        int pair[2];
        r = host_result(hvf_fd_pipe(&g->descriptors, pair, a1));
        if (!r) memcpy(p, pair, 8);
        return r;
    }
    case 61: case 63: case 64: case 67: case 68:
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        p = hvf_span(m, a1, a2, nr == 64 || nr == 68 ? HVF_PAGE_R : HVF_PAGE_W);
        if (!p) return -14;
        if (nr == 61) return hook_getdents64(fd, p, (size_t)a2);
        if (nr == 63) return hook_read_g(fd, p, (size_t)a2);
        if (nr == 64) return hook_write_g(fd, p, (size_t)a2);
        if (a3 > INT64_MAX) return -22;
        return nr == 67 ? hook_pread64(fd, p, (size_t)a2, (long)a3)
                        : hook_pwrite64(fd, p, (size_t)a2, (long)a3);
    case 62:
        fd = guest_fd(g, a0);
        return fd < 0 ? -9 : a2 > 4 ? -22 : hook_lseek(fd, (long)a1, (int)a2);
    case 32: case 46: case 47: case 82: case 83:
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        if (nr == 32) return hook_flock(fd, (int)a1);
        if (nr == 46) return hook_ftruncate(fd, (int64_t)a1);
        if (nr == 47) return hook_fallocate(fd, (int)a1, (long)a2, (long)a3);
        return nr == 82 ? hook_fsync(fd) : hook_fdatasync(fd);
    case 279: /* memfd_create: shared unlinked-file fallback */
        if (a1 & ~1ULL) return -22;
        r = hvf_string(m, a0, path, 250);
        if (r < 0) return r == -36 ? -22 : r;
        return guest_adopt(g, hook_memfd_create(path, (unsigned)a1), a1 & 1);
    case 65: case 66: return guest_iov(g, a0, a1, a2, nr == 66);
    case 73: return guest_ppoll(g, a0, a1, a2, a3);
    case 80:
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        p = hvf_span(m, a1, 128, HVF_PAGE_W);
        return p ? hook_fstat(fd, p) : -14;
    case 101: case 115: {
        /* nanosleep / clock_nanosleep: copy the Linux timespec wire data. */
        uint64_t req = nr == 101 ? a0 : a2;
        uint64_t rem = nr == 101 ? a1 : a3;
        int absolute = nr == 115 && (a1 & 1);
        p = hvf_span(m, req, 16, HVF_PAGE_R);
        if (!p) return -14;
        int64_t wire[2];
        memcpy(wire, p, 16);
        struct timespec ts = {(time_t)wire[0], (long)wire[1]}, rest = {0};
        void *out = NULL;
        if (rem && !absolute) {
            out = hvf_span(m, rem, 16, HVF_PAGE_W);
            if (!out) return -14;
        }
        r = nr == 101 ? hook_nanosleep(&ts, out ? &rest : NULL) :
            hook_clock_nanosleep((int)a0, (int)a1, &ts, out ? &rest : NULL);
        if (r == -4 && out) {
            int64_t left[2] = {rest.tv_sec, rest.tv_nsec};
            memcpy(out, left, 16);
        }
        return r;
    }
    case 101: return guest_sleep(m, a0, a1);
    case 113: case 114: return guest_clock(m, nr, a0, a1);
    case 123: return guest_affinity(m, a0, a1, a2);
    case 124: return hook_sched_yield();
    case 160:
        p = hvf_span(m, a0, 390, HVF_PAGE_W);
        return p ? hook_uname(p) : -14;
    case 163: return guest_limits(m, a0, a1);
    case 169: return guest_timeofday(m, a0, a1);
    case 261: /* prlimit64: query-only, no host resource-limit mutation */
        if (a0 > 1) return -3;
        if (a2) return -95;
        return a3 ? guest_limits(m, a1, a3) : 0;
    case 172: case 178: return 1;
    case 173: return 0;
    case 174: return hook_getuid();
    case 175: return hook_geteuid();
    case 176: return hook_getgid();
    case 177: return hook_getegid();
    case 278:
        if (a2 & ~3ULL) return -22;
        p = hvf_span(m, a0, a1, HVF_PAGE_W);
        return p ? hook_getrandom(p, (size_t)a1, (unsigned)a2) : -14;
    default: return -38;
    }
}

#define CHECK(call) do { hv_return_t status = (call); if (status != HV_SUCCESS) { \
    fprintf(stderr, "hvf: %s failed: 0x%x\n", #call, (unsigned)status); \
    goto cleanup; } } while (0)
#define SYS(reg, value) CHECK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_##reg, value))
#define REG(reg, value) CHECK(hv_vcpu_set_reg(vcpu, HV_REG_##reg, value))

int eom_hvf_run(int argc, const char **argv)
{
    if (argc < 1) { fprintf(stderr, "usage: ElfOnMac --backend=hvf ELF [args...]\n"); return 2; }
    struct guest *g = calloc(1, sizeof(*g));
    if (!g) return 1;
    hvf_fd_init(&g->descriptors);
    g->root = -1;
    const char *root = getenv("EOM_HVF_ROOT");
    if (root && *root) {
        g->root = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (g->root < 0) {
            perror("EOM_HVF_ROOT"); hvf_fd_destroy(&g->descriptors); free(g); return 1;
        }
    }
    g->memory.ram = mmap(NULL, RAM, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g->memory.ram == MAP_FAILED) { perror("mmap"); if (g->root >= 0) close(g->root); hvf_fd_destroy(&g->descriptors); free(g); return 1; }
    g_engine_is_hvf = 1;
    int rc = 1, vm = 0, mapped = 0, cpu = 0, booted = 0, cwd = -1;
    hv_vcpu_t vcpu = 0;
    hv_vcpu_exit_t *info = NULL;
    if (g->root >= 0) {
        cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (cwd < 0 || fchdir(g->root) < 0) { perror("hvf root cwd"); goto cleanup; }
    }
    if (load_elf(g, argv[0]) || build_stack(g, argc, argv)) goto cleanup;
    setup_tables(g);
    __builtin___clear_cache((char *)g->memory.ram + VECTOR,
                            (char *)g->memory.ram + BOOT + PAGE);
    for (uint64_t p = USER_BASE; p < RAM; p += PAGE)
        if (g->memory.flags[p / PAGE] & PF_X)
            __builtin___clear_cache((char *)g->memory.ram + p,
                                    (char *)g->memory.ram + p + PAGE);
    CHECK(hv_vm_create(NULL)); vm = 1;
    /* Stage-1 descriptors enforce guest RX/RW permissions; stage-2 backs RAM. */
    CHECK(hv_vm_map(g->memory.ram, 0, RAM, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
    mapped = 1;
    CHECK(hv_vcpu_create(&vcpu, &info, NULL)); cpu = 1;
    SYS(SCTLR_EL1, SCTLR_RES1);
    SYS(TTBR0_EL1, L0);
    SYS(TCR_EL1, 16ULL | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
                  (1ULL << 23) | (2ULL << 30)); /* 48-bit VA, 4K TTBR0 */
    SYS(MAIR_EL1, 0xff);
    SYS(VBAR_EL1, VECTOR);
    SYS(SP_EL0, g->sp);
    SYS(ELR_EL1, g->start_pc);
    SYS(SPSR_EL1, 0);
    SYS(CPACR_EL1, 3ULL << 20);
    REG(CPSR, 0x3c5);
    REG(PC, BOOT);
    for (;;) {
        CHECK(hv_vcpu_run(vcpu));
        if (info->reason != HV_EXIT_REASON_EXCEPTION) {
            fprintf(stderr, "hvf: unexpected VM exit %u\n", (unsigned)info->reason);
            break;
        }
        uint64_t syndrome = info->exception.syndrome;
        uint64_t pc;
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_PC, &pc));
        if ((syndrome >> 26 & 63) != 0x16) {
            fprintf(stderr, "hvf: unsupported exit syndrome 0x%llx\n", (unsigned long long)syndrome);
            break;
        }
        unsigned hvc = (unsigned)(syndrome & 0xffff);
        if (!booted && hvc == 4 && hvf_trap_at(pc, BOOT)) {
            SYS(SCTLR_EL1, SCTLR_RES1 | 1 | (1ULL << 2) | (1ULL << 12));
            REG(PC, BOOT + 4);
            booted = 1;
            continue;
        }
        uint64_t esr, spsr, elr, nr, a0, a1, a2, a3, a4, a5;
        CHECK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ESR_EL1, &esr));
        CHECK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SPSR_EL1, &spsr));
        CHECK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, &elr));
        if (!booted || !hvf_trap_is_syscall(syndrome, pc, SYNC, esr, spsr, elr) ||
            !hvf_access(&g->memory, elr - 4, 4, HVF_PAGE_X)) {
            fprintf(stderr, "hvf: unsupported guest exception ESR=0x%llx HVC=%u SPSR=0x%llx ELR=0x%llx\n",
                    (unsigned long long)esr, hvc, (unsigned long long)spsr,
                    (unsigned long long)elr);
            break;
        }
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X8, &nr));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X0, &a0));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X1, &a1));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X2, &a2));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X3, &a3));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X4, &a4));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X5, &a5));
        int64_t result = -38; /* ENOSYS */
        switch (nr) {
        case 93: case 94: rc = (int)(a0 & 255); goto cleanup;
        case 214: result = (int64_t)hvf_brk(&g->memory, a0); break;
        case 215: result = hvf_munmap(&g->memory, a0, a1); break;
        case 222:
            if (a3 & 0x20) result = hvf_mmap(&g->memory, a0, a1, a2, a3, a4, a5);
            else {
                int host = hvf_fd_get(&g->descriptors, a4);
                result = host < 0 ? -9 :
                    hvf_mmap_file(&g->memory, a0, a1, a2, a3, host, a5);
            }
            break;
        case 226: result = hvf_mprotect(&g->memory, a0, a1, a2); break;
        default: result = dispatch_guest(g, nr, a0, a1, a2, a3, a4, a5); break;
        }
        REG(X0, (uint64_t)result);
        REG(PC, SYNC + (g->memory.icache_dirty ? 0x20 : g->memory.dirty ? 8 : 4));
        g->memory.dirty = g->memory.icache_dirty = 0; /* ERET resumes after the original SVC. */
    }
cleanup:
    if (cpu) hv_vcpu_destroy(vcpu);
    if (mapped) hv_vm_unmap(0, RAM);
    if (vm) hv_vm_destroy();
    munmap(g->memory.ram, RAM);
    if (cwd >= 0) { (void)fchdir(cwd); close(cwd); }
    if (g->root >= 0) close(g->root);
    for (int i = 0; i < HVF_FD_MAX; i++)
        if (g->descriptors.host[i] >= 0)
            hook_close_fd(g->descriptors.host[i]);
    free(g);
    g_engine_is_hvf = 0;
    return rc;
}
