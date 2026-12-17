/* Experimental hardware-trap runner for bounded, static ARM64 ELF files.
 * No guest instruction rewriting. Not yet a general Linux ABI backend. */
#include "runtime.h"
#include "memory.h"
#include "image.h"
#include "descriptors.h"
#include "filesystem.h"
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
    if (hvf_image_load(&g->memory, path, &image)) {
        fprintf(stderr, "hvf: unsupported or malformed static ARM64 ELF\n");
        return -1;
    }
    g->entry = image.entry;
    g->phdr = image.phdr;
    g->phnum = image.phnum;
    g->start_pc = image.entry;
    uint64_t end = image.end;
    if (image.interpreter[0]) {
        int fd = hvf_fs_open(g->root, image.interpreter, 0);
        if (fd < 0) {
            fprintf(stderr, "hvf: cannot open guest interpreter %s (configure EOM_HVF_ROOT)\n",
                    image.interpreter);
            return -1;
        }
        struct hvf_image interp;
        /* Keep the initial image and interpreter disjoint, including pages. */
        int rc = hvf_interpreter_load(&g->memory, fd, image.end, &interp);
        close(fd);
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
                      5, g->phnum, 7, g->interp_base, 17, 100};
    unsigned char random[16];
    arc4random_buf(random, sizeof(random));
    uintptr_t sp;
    if (eom_stack_build(g->memory.ram + STACK_BASE, STACK_SIZE, argc, argv,
                        NULL, 0, aux, sizeof(aux) / sizeof(aux[0]) / 2,
                        random, argv[0], &sp)) return -1;
    /* The common builder emits host pointers; the guest uses identity GVA/IPA. */
    uint64_t *v = (uint64_t *)sp;
    uintptr_t bias = (uintptr_t)g->memory.ram;
    for (int i = 0; i < argc; i++) v[1+i] -= bias;
    for (size_t i = (size_t)argc + 3; v[i]; i += 2)
        if (v[i] == 25 || v[i] == 31) v[i+1] -= bias;
    g->sp = sp - bias;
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
    uint32_t *boot = (uint32_t *)(g->memory.ram + BOOT);
    boot[0] = 0xd4000082; /* hvc #4: enable stage-1 translation */
    boot[1] = 0xd5033fdf; /* isb */
    boot[2] = 0xd69f03e0; /* eret */
}

static int64_t host_result(int64_t result)
{
    return result < 0 ? -to_linux_errno(errno) : result;
}

static int64_t guest_io(struct guest *g, uint64_t fd, uint64_t a, uint64_t n,
                        int writing)
{
    int host = hvf_fd_get(&g->descriptors, fd);
    if (host < 0) return host_result(-1);
    if (!hvf_access(&g->memory, a, n, writing ? HVF_PAGE_R : HVF_PAGE_W))
        return -14;
    /* Never form a host pointer from an unchecked zero-length guest address. */
    unsigned char *p = n ? g->memory.ram + a : g->memory.ram;
    return host_result(writing ? write(host, p, (size_t)n) : read(host, p, (size_t)n));
}

/* Linux ELF64 iovec contains two 64-bit fields. Decode into native
 * iovecs only after checking the entire guest vector and all data ranges. */
static int64_t guest_iov(struct guest *g, uint64_t fd, uint64_t a,
                         uint64_t count, int writing)
{
    int host = hvf_fd_get(&g->descriptors, fd);
    if (host < 0) return host_result(-1);
    if (count > 1024) return -22;
    if (!count) return 0;
    if (!hvf_access(&g->memory, a, count * 16, HVF_PAGE_R)) return -14;
    struct iovec v[1024];
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t wire[2];
        memcpy(wire, g->memory.ram + a + i * 16, sizeof(wire));
        if (wire[1] > (uint64_t)SSIZE_MAX - total) return -22;
        if (!hvf_access(&g->memory, wire[0], wire[1],
                        writing ? HVF_PAGE_R : HVF_PAGE_W)) return -14;
        v[i].iov_base = wire[1] ? g->memory.ram + wire[0] : g->memory.ram;
        v[i].iov_len = (size_t)wire[1];
        total += wire[1];
    }
    return host_result(writing ? writev(host, v, (int)count)
                               : readv(host, v, (int)count));
}

static int64_t guest_path(struct guest *g, uint64_t a, char path[HVF_PATH_MAX])
{
    for (size_t i = 0; i < HVF_PATH_MAX; i++) {
        if (a >= RAM || i >= RAM - a ||
            !hvf_access(&g->memory, a + i, 1, HVF_PAGE_R)) return -14;
        path[i] = (char)g->memory.ram[a + i];
        if (!path[i]) return 0;
    }
    return -36;
}

static int64_t guest_open(struct guest *g, uint64_t dirfd, uint64_t a, uint64_t flags)
{
    char path[HVF_PATH_MAX];
    int64_t r = guest_path(g, a, path);
    if (r < 0) return r;
    /* CWD is the configured root for now. Directory-relative openat
     * needs directory provenance and is deliberately not forwarded. */
    if (path[0] != '/' && (int32_t)dirfd != -100) return -9;
    int fd = hvf_fs_open(g->root, path, flags);
    if (fd < 0) return host_result(-1);
    int guest = hvf_fd_adopt(&g->descriptors, fd, (flags & 0x80000ULL) != 0);
    if (guest < 0) {
        int64_t e = host_result(-1);
        close(fd);
        return e;
    }
    return guest;
}

static int64_t guest_pread(struct guest *g, uint64_t fd, uint64_t a,
                           uint64_t n, uint64_t off)
{
    int host = hvf_fd_get(&g->descriptors, fd);
    if (host < 0) return host_result(-1);
    if (off > INT64_MAX) return -22;
    if (!hvf_access(&g->memory, a, n, HVF_PAGE_W)) return -14;
    return host_result(pread(host, n ? g->memory.ram + a : g->memory.ram,
                            (size_t)n, (off_t)off));
}

static int64_t guest_seek(struct guest *g, uint64_t fd, uint64_t off, uint64_t whence)
{
    int host = hvf_fd_get(&g->descriptors, fd);
    if (host < 0) return host_result(-1);
    if (whence > 2) return -22;
    return host_result(lseek(host, (off_t)(int64_t)off, (int)whence));
}

/* Linux generic ELF64 stat wire layout; do not copy Darwin struct stat. */
struct hvf_stat_wire {
    uint64_t dev, ino;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev, pad;
    int64_t size;
    int32_t blksize, pad2;
    int64_t blocks, atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    uint32_t reserved[2];
};
_Static_assert(sizeof(struct hvf_stat_wire) == 128, "Linux AArch64 stat");

static int64_t guest_fstat(struct guest *g, uint64_t fd, uint64_t a)
{
    int host = hvf_fd_get(&g->descriptors, fd);
    if (host < 0) return host_result(-1);
    if (!hvf_access(&g->memory, a, sizeof(struct hvf_stat_wire), HVF_PAGE_W))
        return -14;
    struct stat st;
    if (fstat(host, &st)) return host_result(-1);
    struct hvf_stat_wire v = {0};
    v.dev = st.st_dev; v.ino = st.st_ino; v.mode = st.st_mode;
    v.nlink = st.st_nlink; v.uid = st.st_uid; v.gid = st.st_gid;
    v.rdev = st.st_rdev; v.size = st.st_size; v.blksize = st.st_blksize;
    v.blocks = st.st_blocks;
    v.atime = st.st_atimespec.tv_sec; v.atime_nsec = st.st_atimespec.tv_nsec;
    v.mtime = st.st_mtimespec.tv_sec; v.mtime_nsec = st.st_mtimespec.tv_nsec;
    v.ctime = st.st_ctimespec.tv_sec; v.ctime_nsec = st.st_ctimespec.tv_nsec;
    memcpy(g->memory.ram + a, &v, sizeof(v));
    return 0;
}

static int64_t guest_ppoll(struct guest *g, uint64_t a, uint64_t count,
                           uint64_t timeout, uint64_t mask)
{
    if (count > HVF_FD_MAX) return -22;
    if (mask) return -95; /* guest signal masks are not integrated yet */
    size_t bytes = (size_t)count * sizeof(struct hvf_pollfd);
    if (!hvf_access(&g->memory, a, bytes, HVF_PAGE_R | HVF_PAGE_W))
        return -14;
    struct timespec ts, *tp = NULL;
    if (timeout) {
        if (!hvf_access(&g->memory, timeout, 16, HVF_PAGE_R)) return -14;
        int64_t wire[2];
        memcpy(wire, g->memory.ram + timeout, sizeof(wire));
        ts.tv_sec = (time_t)wire[0]; ts.tv_nsec = (long)wire[1];
        tp = &ts;
    }
    struct hvf_pollfd fds[HVF_FD_MAX];
    if (bytes) memcpy(fds, g->memory.ram + a, bytes);
    int64_t r = host_result(hvf_fd_poll(&g->descriptors, fds, (unsigned)count, tp));
    if (r >= 0 && bytes) memcpy(g->memory.ram + a, fds, bytes);
    return r;
}

static int64_t guest_pipe(struct guest *g, uint64_t a, uint64_t flags)
{
    if (!hvf_access(&g->memory, a, 2 * sizeof(int32_t), HVF_PAGE_W)) return -14;
    int out[2];
    if (hvf_fd_pipe(&g->descriptors, out, flags)) return host_result(-1);
    int32_t wire[2] = {out[0], out[1]};
    memcpy(g->memory.ram + a, wire, sizeof(wire));
    return 0;
}

static int64_t guest_clock(struct guest *g, uint64_t id, uint64_t a, int resolution)
{
    if (id > 4) return -22;
    if (a && !hvf_access(&g->memory, a, 16, HVF_PAGE_W)) return -14;
    if (!a && !resolution) return -14;
    struct timespec ts;
    long r = resolution ? hook_clock_getres((int)id, &ts)
                        : hook_clock_gettime((int)id, &ts);
    if (r < 0 || !a) return r;
    int64_t wire[2] = {ts.tv_sec, ts.tv_nsec};
    memcpy(g->memory.ram + a, wire, sizeof(wire));
    return 0;
}

static int64_t guest_random(struct guest *g, uint64_t a, uint64_t n, uint64_t flags)
{
    if (flags & ~3ULL) return -22;
    if (!hvf_access(&g->memory, a, n, HVF_PAGE_W)) return -14;
    if (n) arc4random_buf(g->memory.ram + a, (size_t)n);
    return (int64_t)n;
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
    int rc = 1, vm = 0, mapped = 0, cpu = 0, booted = 0;
    hv_vcpu_t vcpu = 0;
    hv_vcpu_exit_t *info = NULL;
    if (load_elf(g, argv[0]) || build_stack(g, argc, argv)) goto cleanup;
    setup_tables(g);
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
        if (!booted && hvc == 4 && (pc == BOOT || pc == BOOT+4)) {
            SYS(SCTLR_EL1, SCTLR_RES1 | 1 | (1ULL << 2) | (1ULL << 12));
            REG(PC, BOOT + 4);
            booted = 1;
            continue;
        }
        uint64_t esr, nr, a0, a1, a2, a3, a4, a5;
        CHECK(hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ESR_EL1, &esr));
        if (!booted || hvc != 5 || (pc != SYNC && pc != SYNC+4) ||
            (esr >> 26 & 63) != 0x15 || (esr & 0xffff)) {
            fprintf(stderr, "hvf: unsupported guest exception ESR=0x%llx HVC=%u\n",
                    (unsigned long long)esr, hvc);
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
        case 23: result = host_result(hvf_fd_dup(&g->descriptors, a0)); break;
        case 24: result = host_result(hvf_fd_dup3(&g->descriptors, a0, a1, a2)); break;
        case 25: result = host_result(hvf_fd_fcntl(&g->descriptors, a0, a1, a2)); break;
        case 56: result = guest_open(g, a0, a1, a2); break;
        case 62: result = guest_seek(g, a0, a1, a2); break;
        case 67: result = guest_pread(g, a0, a1, a2, a3); break;
        case 73: result = guest_ppoll(g, a0, a1, a2, a3); break;
        case 80: result = guest_fstat(g, a0, a1); break;
        case 57: result = host_result(hvf_fd_close(&g->descriptors, a0)); break;
        case 59: result = guest_pipe(g, a0, a1); break;
        case 63: result = guest_io(g, a0, a1, a2, 0); break;
        case 64: result = guest_io(g, a0, a1, a2, 1); break;
        case 65: result = guest_iov(g, a0, a1, a2, 0); break;
        case 66: result = guest_iov(g, a0, a1, a2, 1); break;
        case 113: result = guest_clock(g, a0, a1, 0); break;
        case 114: result = guest_clock(g, a0, a1, 1); break;
        case 124: result = hook_sched_yield(); break;
        case 278: result = guest_random(g, a0, a1, a2); break;
        case 93: case 94: rc = (int)(a0 & 255); goto cleanup;
        case 172: case 178: result = 1; break; /* single virtual process/thread */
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
        }
        REG(X0, (uint64_t)result);
        REG(PC, SYNC + (g->memory.dirty ? 8 : 4));
        g->memory.dirty = 0; /* ERET resumes after the original SVC. */
    }
cleanup:
    if (cpu) hv_vcpu_destroy(vcpu);
    if (mapped) hv_vm_unmap(0, RAM);
    if (vm) hv_vm_destroy();
    munmap(g->memory.ram, RAM);
    if (g->root >= 0) close(g->root);
    hvf_fd_destroy(&g->descriptors);
    free(g);
    return rc;
}
