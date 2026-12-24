/* Experimental hardware-trap runner for bounded, static ARM64 ELF files.
 * No guest instruction rewriting. Not yet a general Linux ABI backend. */
#include "eom/engine/hvf/arm64/runtime.h"
#include "eom/engine/hvf/arm64/trap.h"
#include "eom/engine/hvf/arm64/memory.h"
#include "eom/engine/hvf/arm64/image.h"
#include "eom/engine/hvf/arm64/descriptors.h"
#include "eom/guest_limits.h"
#include "eom/guest_cred.h"
#include "eom/guest_root_session.h"
#include "eom/guest_paths.h"
#include "eom/guest_process.h"
#include "eom/linuxfs.h"
#include "eom/elfonmac.h"
#include "eom/threading.h"
#include <time.h>
#include "eom/elf.h"
#include "eom/guest_stack.h"
#include <Hypervisor/Hypervisor.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <signal.h>
#include <pthread.h>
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
    char **exec_argv, **exec_envp;
    int exec_requested;
    char execfn[EOM_PATH_CAP];
};

static int checkpoint_io(int fd, void *buffer, size_t length, int writing);
static int fd_table_export(struct guest *g, char *path, size_t cap);
static int64_t signal_action(struct guest *g, int sig, uint64_t act_ptr,
                             uint64_t old_ptr, uint64_t sigsetsize);

static int load_elf(struct guest *g, const char *path)
{
    struct hvf_image image;
    int loaded;
    if (g->root >= 0) {
        long fd;
        /* EOM_HVF_EXEC may already carry the host-mapped path (root
         * included): opening it through the chroot-aware hook would prefix
         * the root a second time. */
        const char *root = getenv("EOM_HVF_ROOT");
        size_t rl = root ? strlen(root) : 0;
        while (rl > 1 && root[rl - 1] == '/')
            rl--;
        if (rl && !strncmp(path, root, rl) && path[rl] == '/')
            fd = open(path, O_RDONLY | O_CLOEXEC);
        else
            fd = hook_openat(-100, path, 0x80000 | 0x800, 0);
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

static int build_stack(struct guest *g, int argc, const char **argv,
                       const char **envp, int envc)
{
    uint64_t aux[] = {6, PAGE, 9, g->entry, 3, g->phdr, 4, sizeof(Elf64_Phdr),
                      5, g->phnum, 7, g->interp_base, 17, 100,
                      11, (uint64_t)hook_getuid(), 12, (uint64_t)hook_geteuid(),
                      13, (uint64_t)hook_getgid(), 14, (uint64_t)hook_getegid(), 23, 0};
    unsigned char random[16];
    arc4random_buf(random, sizeof(random));
    if (eom_stack_build_at(g->memory.ram + STACK_BASE, STACK_SIZE,
                           STACK_BASE, argc, argv, envp, (size_t)envc, aux,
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

#define GUEST_SOCKADDR_MAX 128
#define GUEST_SOCKOPT_MAX 512
#define GUEST_EXEC_COUNT 256
#define GUEST_EXEC_STORE 65536

static int64_t guest_sockaddr_in(struct guest *g, uint64_t address,
                                 uint64_t length, void *buffer,
                                 socklen_t *out_length)
{
    if (length > GUEST_SOCKADDR_MAX) return -22;
    if (!address) { *out_length = 0; return 0; }
    void *p = hvf_span(&g->memory, address, length, HVF_PAGE_R);
    if (!p) return -14;
    memcpy(buffer, p, (size_t)length);
    *out_length = (socklen_t)length;
    return 0;
}

/* Le a capacidade que o convidado oferece em *length_ptr. */
static int64_t guest_socklen_in(struct guest *g, uint64_t length_ptr,
                                int *capacity)
{
    if (!length_ptr) { *capacity = 0; return 0; }
    int *p = hvf_span(&g->memory, length_ptr, sizeof(int), HVF_PAGE_R);
    if (!p) return -14;
    if (*p < 0) return -22;
    *capacity = *p > GUEST_SOCKADDR_MAX ? GUEST_SOCKADDR_MAX : *p;
    return 0;
}

/* Devolve um sockaddr escrito pelo hook ao convidado, truncando pela
 * capacidade original como o kernel Linux faz. */
static int64_t guest_sockaddr_out(struct guest *g, uint64_t address,
                                  uint64_t length_ptr, int capacity,
                                  const void *buffer, socklen_t length)
{
    if (!length_ptr) return 0;
    int *guest_len = hvf_span(&g->memory, length_ptr, sizeof(int),
                              HVF_PAGE_R | HVF_PAGE_W);
    if (!guest_len) return -14;
    if (address && capacity > 0 && length > 0) {
        size_t copy = (size_t)length < (size_t)capacity ? (size_t)length
                                                       : (size_t)capacity;
        void *p = hvf_span(&g->memory, address, copy, HVF_PAGE_W);
        if (!p) return -14;
        memcpy(p, buffer, copy);
    }
    *guest_len = (int)length;
    return 0;
}

/* Copia um vetor de ponteiros para strings do convidado (argv/envp). */
static int64_t guest_string_array(struct guest *g, uint64_t array,
                                  char *store, size_t capacity,
                                  char **out, size_t *count)
{
    size_t used = 0, n = 0;
    if (!array) { *count = 0; return 0; }
    for (;;) {
        uint64_t pointer;
        void *slot = hvf_span(&g->memory, array + n * 8, 8, HVF_PAGE_R);
        if (!slot) return -14;
        memcpy(&pointer, slot, 8);
        if (!pointer) break;
        if (n >= GUEST_EXEC_COUNT || used >= capacity) return -7;
        if (hvf_string(&g->memory, pointer, store + used, capacity - used) < 0)
            return -14;
        out[n++] = store + used;
        used += strlen(store + used) + 1;
    }
    *count = n;
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Threads e futex                                                   */
/* ------------------------------------------------------------------ */
#define HVF_THREAD_MAX 64
struct hvf_thread_slot {
    int used;
    int tid;
    pthread_t thread;
    hv_vcpu_t vcpu;
};
static struct hvf_thread_slot g_threads[HVF_THREAD_MAX];
static pthread_mutex_t g_thread_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_tid_next;
static pthread_t g_main_thread;
static __thread int g_thread_tid;
static __thread int g_thread_slot = -1;
static __thread uint32_t *g_clear_child_tid;
static struct guest *g_dbg_guest;
/* Guest sigaltstack of this thread (Linux layout) and whether the current
 * handler frame was placed on it. */
static __thread struct {
    uint64_t sp, size;
    int flags, onstack;
} g_altstack;

static struct hvf_thread_slot *thread_by_tid(int tid) {
    for (int i = 0; i < HVF_THREAD_MAX; i++)
        if (g_threads[i].used && g_threads[i].tid == tid)
            return &g_threads[i];
    return NULL;
}

static int hvf_allocate_tid(void) {
    const int tid_max = 0x3fffffff;
    if (g_tid_next < 0x100000 || g_tid_next > tid_max)
        g_tid_next = 0x100000;
    for (int i = 0; i < HVF_THREAD_MAX + 1; i++) {
        int tid = g_tid_next++;
        if (g_tid_next > tid_max)
            g_tid_next = 0x100000;
        if (tid != getpid() && !thread_by_tid(tid))
            return tid;
    }
    return -1;
}

static int hvf_rt_enqueue(int sig, int tid, int code, int pid, int uid,
                          uint64_t value);
/* tkill/tgkill: tid sintetico de thread -> pthread_kill na thread certa. */
static int64_t guest_tkill(int tid, int sig) {
    if (sig >= 32 && sig <= 64) {
        if (tid != getpid()) {
            pthread_mutex_lock(&g_thread_lock);
            int known = thread_by_tid(tid) != NULL;
            pthread_mutex_unlock(&g_thread_lock);
            if (!known) return -3; /* ESRCH */
        }
        return hvf_rt_enqueue(sig, tid, -6 /* SI_TKILL */, getpid(), getuid(), 0);
    }
    int host_sig = eom_signal_to_host(sig);
    if (host_sig < 0) return -22;
    if (host_sig == SIGKILL || host_sig == SIGSTOP)
        return kill(getpid(), host_sig) ? -to_linux_errno(errno) : 0;
    if (tid == getpid())
        return pthread_kill(g_main_thread, host_sig) ? -3 : 0;
    pthread_mutex_lock(&g_thread_lock);
    struct hvf_thread_slot *slot = thread_by_tid(tid);
    int rc = slot ? pthread_kill(slot->thread, host_sig) : ESRCH;
    pthread_mutex_unlock(&g_thread_lock);
    if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[THR] tkill tid=%d host_sig=%d slot=%p rc=%d\n", tid,
                host_sig, (void *)slot, rc);
    return rc ? -rc : 0;
}

/* pidfd: tabela propria do HVF sobre um kqueue; aceita tids sinteticos. */
#define HVF_PIDFD_MAX 64
static struct {
    int used;
    int fd;
    int id;
} g_pidfds[HVF_PIDFD_MAX];
static int pidfd_add(int id) {
    int fd = kqueue();
    if (fd < 0) return -to_linux_errno(errno);
    for (int i = 0; i < HVF_PIDFD_MAX; i++) {
        if (g_pidfds[i].used) continue;
        g_pidfds[i].used = 1;
        g_pidfds[i].fd = fd;
        g_pidfds[i].id = id;
        return fd;
    }
    close(fd);
    return -24;
}
static int pidfd_id(int fd) {
    for (int i = 0; i < HVF_PIDFD_MAX; i++)
        if (g_pidfds[i].used && g_pidfds[i].fd == fd) return g_pidfds[i].id;
    return -1;
}
static void pidfd_close(int fd) {
    for (int i = 0; i < HVF_PIDFD_MAX; i++)
        if (g_pidfds[i].used && g_pidfds[i].fd == fd) {
            g_pidfds[i].used = 0;
            return;
        }
}

typedef struct hvf_waiter {
    struct hvf_waiter *next;
    uint32_t *address;
    int woken;
    pthread_cond_t cond;
} hvf_waiter_t;
static pthread_mutex_t g_futex_lock = PTHREAD_MUTEX_INITIALIZER;
static hvf_waiter_t *g_futex_waiters;

static int futex_wait(uint32_t *address, uint32_t value,
                      const struct timespec *timeout) {
    hvf_waiter_t waiter;
    memset(&waiter, 0, sizeof(waiter));
    waiter.address = address;
    if (pthread_cond_init(&waiter.cond, NULL)) return -12;
    pthread_mutex_lock(&g_futex_lock);
    if (__atomic_load_n(address, __ATOMIC_ACQUIRE) != value) {
        pthread_mutex_unlock(&g_futex_lock);
        pthread_cond_destroy(&waiter.cond);
        return -11; /* EAGAIN */
    }
    waiter.next = g_futex_waiters;
    g_futex_waiters = &waiter;
    int result = 0;
    while (!waiter.woken) {
        if (!timeout) {
            pthread_cond_wait(&waiter.cond, &g_futex_lock);
        } else if (pthread_cond_timedwait_relative_np(&waiter.cond, &g_futex_lock,
                                                      timeout)) {
            result = -110; /* ETIMEDOUT */
            break;
        }
    }
    hvf_waiter_t **link = &g_futex_waiters;
    while (*link && *link != &waiter) link = &(*link)->next;
    if (*link) *link = waiter.next;
    pthread_mutex_unlock(&g_futex_lock);
    pthread_cond_destroy(&waiter.cond);
    return result;
}

/* Clear a CLONE_CHILD_CLEARTID word and wake its waiters under one lock: a
 * joiner can then neither miss the wake nor sleep through the clear. */
static void futex_clear_and_wake(uint32_t *address) {
    pthread_mutex_lock(&g_futex_lock);
    __atomic_store_n(address, 0, __ATOMIC_RELEASE);
    for (hvf_waiter_t *w = g_futex_waiters; w; w = w->next) {
        if (w->address != address) continue;
        w->woken = 1;
        pthread_cond_signal(&w->cond);
    }
    pthread_mutex_unlock(&g_futex_lock);
}
static int futex_wake(uint32_t *address, int count) {
    int woken = 0;
    pthread_mutex_lock(&g_futex_lock);
    for (hvf_waiter_t *w = g_futex_waiters; w && woken < count; w = w->next) {
        if (w->address != address) continue;
        w->woken = 1;
        pthread_cond_signal(&w->cond);
        woken++;
    }
    pthread_mutex_unlock(&g_futex_lock);
    return woken;
}

/* Saida de uma thread convidada (exit, nao exit_group). */
static void hvf_thread_finish(hv_vcpu_t vcpu) {
    if (getenv("ELFONMAC_DEBUG")) {
        uint64_t elr = 0;
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, &elr);
        fprintf(stderr, "[THR] finish tid=%d clear=%p elr=%#llx\n", g_thread_tid,
                (void *)g_clear_child_tid, (unsigned long long)elr);
        if (g_dbg_guest && elr > 0x40) {
            uint32_t words[6] = {0};
            void *m = hvf_span(&g_dbg_guest->memory, elr - 0x30, sizeof(words),
                               HVF_PAGE_R);
            if (m) {
                memcpy(words, m, sizeof(words));
                fprintf(stderr, "[THR] before-exit:");
                for (int i = 0; i < 6; i++)
                    fprintf(stderr, " %08x", words[i]);
                fprintf(stderr, "\n");
            }
        }
    }
    if (g_clear_child_tid)
        futex_clear_and_wake(g_clear_child_tid);
    hv_vcpu_destroy(vcpu);
    pthread_mutex_lock(&g_thread_lock);
    if (g_thread_slot >= 0 && g_thread_slot < HVF_THREAD_MAX)
        g_threads[g_thread_slot].used = 0;
    pthread_mutex_unlock(&g_thread_lock);
    pthread_exit(NULL);
}

/* Linux AArch64 time structures contain two 64-bit fields. Darwin's
 * timeval has a narrower microseconds field; never expose its padding.
 * Aligned locals also avoid unaligned typed accesses in shared hooks. */
static int64_t guest_clock(struct hvf_memory *m, uint64_t nr, uint64_t id,
                            uint64_t address)
{
    if (id > 7) return -22;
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

/* getitimer/setitimer (102/103): Linux and Darwin share the two-timeval
 * layout on 64-bit. The timer is a host timer, so SIGALRM reaches the process
 * and the signal machinery above delivers it to the guest. */
static int64_t guest_itimer(struct hvf_memory *m, uint64_t nr, uint64_t which,
                            uint64_t nv, uint64_t ov) {
    struct itimerval newv, oldv;
    struct itimerval *np = NULL, *op = ov ? &oldv : NULL;
    if (which > 2)
        return -22;
    if (nr == 103 && nv) {
        void *p = hvf_span(m, nv, sizeof(newv), HVF_PAGE_R);
        if (!p)
            return -14;
        memcpy(&newv, p, sizeof(newv));
        if (newv.it_value.tv_sec < 0 || newv.it_value.tv_usec < 0 ||
            newv.it_value.tv_usec >= 1000000 || newv.it_interval.tv_sec < 0 ||
            newv.it_interval.tv_usec < 0 || newv.it_interval.tv_usec >= 1000000)
            return -22;
        np = &newv;
    }
    long r = nr == 103 ? hook_setitimer((int)which, np, op)
                       : hook_getitimer((int)which, op);
    if (r == 0 && ov) {
        void *p = hvf_span(m, ov, sizeof(oldv), HVF_PAGE_W);
        if (!p)
            return -14;
        memcpy(p, &oldv, sizeof(oldv));
    }
    return r;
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
            if (!p) return -14;
            /* The JVM's launcher derives java.home from /proc/self/exe; the
             * materialized proc tree does not expose it under HVF. */
            if (!strcmp(path, "/proc/self/exe") || !strcmp(path, "/proc/thread-self/exe")) {
                size_t n = strlen(g->execfn);
                if (n > a3) n = a3;
                memcpy(p, g->execfn, n);
                return (long)n;
            }
            return hook_readlinkat(dir, path, p, (size_t)a3);
        }
        p = hvf_span(m, a2, 128, HVF_PAGE_W);
        return p ? hook_newfstatat(dir, path, p, (int)a3) : -14;
    case 34: case 35: case 53: case 54: { /* mkdirat, unlinkat, fchmodat, fchownat */
        r = hvf_string(m, a1, path, sizeof(path));
        if (r < 0) return r;
        dir = guest_dirfd(g, a0, path);
        if (dir == -1) return -9;
        if (nr == 34) return hook_mkdirat(dir, path, (int)a2);
        if (nr == 35) return hook_unlinkat(dir, path, (int)a2);
        if (nr == 53) return hook_fchmodat(dir, path, (int)a2, 0);
        return hook_fchownat(dir, path, (int)a2, (int)a3, (int)a4);
    }
    case 36: { /* symlinkat */
        char target[4096];
        r = hvf_string(m, a0, target, sizeof(target));
        if (r < 0) return r;
        r = hvf_string(m, a2, path, sizeof(path));
        if (r < 0) return r;
        dir = guest_dirfd(g, a1, path);
        return dir == -1 ? -9 : hook_symlinkat(target, dir, path);
    }
    case 37: case 38: { /* linkat, renameat */
        char other[4096];
        r = hvf_string(m, a1, path, sizeof(path));
        if (r < 0) return r;
        r = hvf_string(m, a3, other, sizeof(other));
        if (r < 0) return r;
        dir = guest_dirfd(g, a0, path);
        if (dir == -1) return -9;
        int newdir = guest_dirfd(g, a2, other);
        if (newdir == -1) return -9;
        return nr == 37 ? hook_linkat(dir, path, newdir, other, (int)a4)
                        : hook_renameat(dir, path, newdir, other);
    }
    case 45: /* truncate */
        r = hvf_string(m, a0, path, sizeof(path));
        return r < 0 ? r : hook_truncate(path, (int64_t)a1);
    case 46: /* ftruncate */
        fd = guest_fd(g, a0);
        return fd < 0 ? -9 : hook_ftruncate(fd, (int64_t)a1);
    case 49: case 50: /* chdir, fchdir */
        if (nr == 50) {
            fd = guest_fd(g, a0);
            return fd < 0 ? -9 : hook_fchdir(fd);
        }
        r = hvf_string(m, a0, path, sizeof(path));
        return r < 0 ? r : hook_chdir(path);
    case 51: /* chroot */
        r = hvf_string(m, a0, path, sizeof(path));
        return r < 0 ? r : hook_chroot(path);
    case 57:
        if (a0 >= HVF_FD_MAX) return -9;
        hvf_fd_lock();
        fd = g->descriptors.host[a0];
        if (fd >= 0) {
            g->descriptors.host[a0] = -1;
            g->descriptors.cloexec[a0] = 0;
        }
        hvf_fd_unlock();
        if (fd < 0) return -9;
        pidfd_close(fd);
        return hook_close_fd(fd);
    case 59: {
        p = hvf_span(m, a0, 8, HVF_PAGE_W);
        if (!p) return -14;
        int pair[2];
        r = host_result(hvf_fd_pipe(&g->descriptors, pair, a1));
        if (!r) memcpy(p, pair, 8);
        return r;
    }
    /* ---- sockets (asm-generic AArch64 numbers) ---- */
    case 198: { /* socket */
        long s = hook_socket((int)a0, (int)a1, (int)a2);
        return s < 0 ? s : guest_adopt(g, s, 0);
    }
    case 200: case 203: { /* bind, connect */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        char sa[GUEST_SOCKADDR_MAX];
        socklen_t salen;
        r = guest_sockaddr_in(g, a1, a2, sa, &salen);
        if (r) return r;
        return nr == 200 ? hook_bind(fd, sa, (long)salen)
                         : hook_connect(fd, sa, (long)salen);
    }
    case 201: /* listen */
        fd = guest_fd(g, a0);
        return fd < 0 ? -9 : hook_listen(fd, (int)a1);
    case 202: case 242: { /* accept, accept4 */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        char sa[GUEST_SOCKADDR_MAX];
        int capacity = 0;
        r = guest_socklen_in(g, a1 ? a2 : 0, &capacity);
        if (r) return r;
        int len = capacity;
        long client = nr == 202
            ? hook_accept(fd, a1 ? sa : NULL, a1 ? &len : NULL)
            : hook_accept4(fd, a1 ? sa : NULL, a1 ? &len : NULL, (int)a3);
        if (client < 0) return client;
        r = guest_sockaddr_out(g, a1, a2, capacity, sa, (socklen_t)len);
        if (r) { hook_close_fd((int)client); return r; }
        return guest_adopt(g, client, 0);
    }
    case 204: case 205: { /* getsockname, getpeername */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        if (!a1 || !a2) return -14;
        char sa[GUEST_SOCKADDR_MAX];
        int capacity = 0;
        r = guest_socklen_in(g, a2, &capacity);
        if (r) return r;
        int len = capacity;
        r = nr == 204 ? hook_getsockname(fd, sa, &len)
                      : hook_getpeername(fd, sa, &len);
        if (r < 0) return r;
        return guest_sockaddr_out(g, a1, a2, capacity, sa, (socklen_t)len);
    }
    case 206: { /* sendto */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        p = hvf_span(m, a1, a2, HVF_PAGE_R);
        if (!p && a2) return -14;
        char sa[GUEST_SOCKADDR_MAX];
        socklen_t salen;
        r = guest_sockaddr_in(g, a4, a5, sa, &salen);
        if (r) return r;
        return hook_sendto(fd, p, (size_t)a2, (int)a3, a4 ? sa : NULL,
                           (long)salen);
    }
    case 207: { /* recvfrom */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        p = hvf_span(m, a1, a2, HVF_PAGE_W);
        if (!p && a2) return -14;
        char sa[GUEST_SOCKADDR_MAX];
        int capacity = 0;
        r = guest_socklen_in(g, a4 ? a5 : 0, &capacity);
        if (r) return r;
        int len = capacity;
        r = hook_recvfrom(fd, p, (size_t)a2, (int)a3, a4 ? sa : NULL,
                          a4 ? &len : NULL);
        if (r < 0) return r;
        int64_t copied = guest_sockaddr_out(g, a4, a5, capacity, sa,
                                            (socklen_t)len);
        return copied ? copied : r;
    }
    case 208: { /* setsockopt */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        if (a4 > GUEST_SOCKOPT_MAX) return -22;
        p = hvf_span(m, a3, a4, HVF_PAGE_R);
        if (!p && a4) return -14;
        return hook_setsockopt(fd, (int)a1, (int)a2, p, (long)a4);
    }
    case 209: { /* getsockopt */
        fd = guest_fd(g, a0);
        if (fd < 0) return -9;
        int *guest_len = hvf_span(m, a4, sizeof(int),
                                  HVF_PAGE_R | HVF_PAGE_W);
        if (!guest_len) return -14;
        int len = *guest_len;
        if (len < 0 || len > GUEST_SOCKOPT_MAX) return -22;
        p = hvf_span(m, a3, (uint64_t)len, HVF_PAGE_W);
        if (!p && len) return -14;
        r = hook_getsockopt(fd, (int)a1, (int)a2, p, &len);
        if (r < 0) return r;
        *guest_len = len;
        return 0;
    }
    case 210: /* shutdown */
        fd = guest_fd(g, a0);
        return fd < 0 ? -9 : hook_shutdown(fd, (int)a1);
    case 221: { /* execve: derruba a VM e reexecuta o launcher */
        if (hvf_string(m, a0, path, sizeof(path)) < 0 || !path[0]) return -14;
        static char arg_store[GUEST_EXEC_STORE], env_store[GUEST_EXEC_STORE];
        char *guest_argv[GUEST_EXEC_COUNT], *guest_env[GUEST_EXEC_COUNT];
        size_t guest_argc = 0, guest_envc = 0;
        r = guest_string_array(g, a1, arg_store, sizeof(arg_store), guest_argv,
                               &guest_argc);
        if (r) return r;
        r = guest_string_array(g, a2, env_store, sizeof(env_store), guest_env,
                               &guest_envc);
        if (r) return r;
        const char *root = getenv("EOM_HVF_ROOT");
        char mapped[EOM_PATH_CAP];
        /* /proc/self/exe: reexecuta a imagem atual (o VFS nao esta no
         * caminho do exec deste runtime). */
        if (!strcmp(path, "/proc/self/exe") ||
            !strcmp(path, "/proc/thread-self/exe"))
            snprintf(path, sizeof(path), "%s", g->execfn);
        const char *elf = path;
        if (root && *root && path[0] == '/') {
            if (!eom_path_map(root, NULL, -100, path, 1, mapped, sizeof(mapped)) &&
                !access(mapped, R_OK))
                elf = mapped;
        }
        if (elf == path && path[0] != '/') return -2;
        if (access(elf, R_OK)) return errno == EACCES ? -13 : -2;
        const char *self = eom_launcher_path();
        if (!self) return -2;
        char **host_argv = calloc(guest_argc + 10, sizeof(char *));
        char **host_env = calloc(guest_envc + 4, sizeof(char *));
        if (!host_argv || !host_env) { free(host_argv); free(host_env); return -12; }
        char fds_path[EOM_PATH_CAP];
        if (fd_table_export(g, fds_path, sizeof(fds_path))) {
            free(host_argv); free(host_env); return -5;
        }
        size_t hn = 0;
        host_argv[hn++] = (char *)self;
        host_argv[hn++] = "--backend=hvf";
        if (root && *root) { host_argv[hn++] = "--root"; host_argv[hn++] = (char *)root; }
        if (g_guest_forward_user) host_argv[hn++] = "--no-root";
        const char *net = lfs_net_spec();
        if (net && *net) { host_argv[hn++] = "--net"; host_argv[hn++] = (char *)net; }
        host_argv[hn++] = guest_argc ? guest_argv[0] : path;
        for (size_t i = 1; i < guest_argc; i++) host_argv[hn++] = guest_argv[i];
        host_argv[hn] = NULL;
        size_t en = 0;
        for (size_t i = 0; i < guest_envc; i++) {
            if (!strncmp(guest_env[i], "EOM_HVF_EXEC=", 13) ||
                !strncmp(guest_env[i], "EOM_HVF_EXECFN=", 15) ||
                !strncmp(guest_env[i], "EOM_HVF_FDS=", 12) ||
                !strncmp(guest_env[i], "EOM_TITLE_REEXEC=", 17) ||
                !strncmp(guest_env[i], "EOM_LAUNCHER_PATH=", 18))
                continue;
            host_env[en++] = guest_env[i];
        }
        static char exec_env[EOM_PATH_CAP + 16];
        snprintf(exec_env, sizeof(exec_env), "EOM_HVF_EXEC=%s", elf);
        host_env[en++] = exec_env;
        static char execfn_env[EOM_PATH_CAP + 16];
        snprintf(execfn_env, sizeof(execfn_env), "EOM_HVF_EXECFN=%s", path);
        host_env[en++] = execfn_env;
        static char fds_env[EOM_PATH_CAP + 16];
        snprintf(fds_env, sizeof(fds_env), "EOM_HVF_FDS=%s", fds_path);
        host_env[en++] = fds_env;
        host_env[en] = NULL;
        g->exec_argv = host_argv;
        g->exec_envp = host_env;
        g->exec_requested = 1;
        return 0;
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
    case 32: case 47: case 82: case 83:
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
    case 158: /* getgroups */
        if (a0 > EOM_GROUP_MAX) return -22;
        if (!a0) return hook_getgroups(0, NULL);
        p = hvf_span(m, a1, a0 * sizeof(uint32_t), HVF_PAGE_W);
        return p ? hook_getgroups((int)a0, p) : -14;
    case 115: { /* clock_nanosleep */
        if (a0 > 7 || a1 > 1) return -22;
        int absolute = a1 & 1;
        struct timespec request = {0, 0}, remaining = {0, 0};
        if (a2) {
            p = hvf_span(m, a2, 16, HVF_PAGE_R);
            if (!p) return -14;
            int64_t wire[2];
            memcpy(wire, p, 16);
            request.tv_sec = (time_t)wire[0];
            request.tv_nsec = (long)wire[1];
        }
        void *out = NULL;
        if (a3 && !absolute) {
            out = hvf_span(m, a3, 16, HVF_PAGE_W);
            if (!out) return -14;
        }
        r = hook_clock_nanosleep((int)a0, (int)a1, a2 ? &request : NULL,
                                 out ? &remaining : NULL);
        if (r == -4 && out) {
            int64_t wire[2] = {remaining.tv_sec, remaining.tv_nsec};
            memcpy(out, wire, 16);
        }
        return r;
    }
    case 101: return guest_sleep(m, a0, a1);
    case 102: case 103: return guest_itimer(m, nr, a0, a1, a2);
    case 113: case 114: return guest_clock(m, nr, a0, a1);
    case 123: return guest_affinity(m, a0, a1, a2);
    case 124: return hook_sched_yield();
    case 160:
        p = hvf_span(m, a0, 390, HVF_PAGE_W);
        return p ? hook_uname(p) : -14;
    case 163: return guest_limits(m, a0, a1);
    case 169: { /* gettimeofday */
        struct timeval tv = {0, 0};
        r = hook_gettimeofday(a0 ? &tv : NULL, NULL);
        if (!r && a0) {
            p = hvf_span(m, a0, 16, HVF_PAGE_W);
            if (!p) return -14;
            memcpy(p, &tv, 16);
        }
        if (!r && a1) {
            /* struct timezone is two ints (8 bytes), not a timeval. */
            p = hvf_span(m, a1, 8, HVF_PAGE_W);
            if (!p) return -14;
            memset(p, 0, 8);
        }
        return r;
    }
    case 261: /* prlimit64: query-only, no host resource-limit mutation */
        if (a0 > 1) return -3;
        if (a2) return -95;
        return a3 ? guest_limits(m, a1, a3) : 0;
    /* One host process backs the VM: expose its PID/TID so /proc/self and
     * the shared root-session registry agree with the guest's getpid(). */
    case 172: return getpid();
    case 173: return getppid();
    case 178: return g_thread_tid ? g_thread_tid : getpid();
    case 96: /* set_tid_address */
        g_clear_child_tid = a0 ? hvf_span(m, a0, 4, HVF_PAGE_R | HVF_PAGE_W) : NULL;
        return g_thread_tid ? g_thread_tid : getpid();
    case 98: { /* futex: WAIT/WAKE (e BITSET) na memoria compartilhada */
        uint32_t *address = hvf_span(m, a0, 4, HVF_PAGE_R | HVF_PAGE_W);
        if (!address) {
            if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[FUTEX] span failed a0=%#llx tid=%d\n",
                        (unsigned long long)a0, g_thread_tid);
            return -14;
        }
        int op = (int)a1 & ~0x180; /* sem PRIVATE/CLOCK_REALTIME */
        struct timespec ts;
        const struct timespec *timeout = NULL;
        if ((op == FUTEX_LOCK_PI || op == FUTEX_WAIT_REQUEUE_PI) && a3) {
            p = hvf_span(m, a3, 16, HVF_PAGE_R);
            if (!p) return -14;
            int64_t wire[2];
            memcpy(wire, p, sizeof(wire));
            if (wire[0] < 0 || wire[1] < 0 || wire[1] >= 1000000000)
                return -22;
            ts.tv_sec = (time_t)wire[0];
            ts.tv_nsec = (long)wire[1];
            timeout = &ts;
        }
        int tid = g_thread_tid ? g_thread_tid : getpid();
        elf_futex_set_tid(tid);
        if (op == FUTEX_LOCK_PI || op == FUTEX_UNLOCK_PI ||
            op == FUTEX_TRYLOCK_PI)
            return elf_futex_pi(address, op, timeout, tid);
        if (op == FUTEX_WAIT_REQUEUE_PI || op == FUTEX_CMP_REQUEUE_PI) {
            uint32_t *target =
                hvf_span(m, a4, 4, HVF_PAGE_R | HVF_PAGE_W);
            if (!target) return -14;
            if (op == FUTEX_WAIT_REQUEUE_PI)
                return elf_futex_wait_requeue_pi(address, (uint32_t)a2, timeout,
                                                 target, tid);
            return elf_futex_requeue_pi(address, (int)a2, (int)a3, target,
                                        (uint32_t)a5, tid);
        }
        /* The timeout only exists for WAIT/WAIT_BITSET; Linux ignores x3 for
         * wake ops and musl does not clear it, so parsing it there would
         * reject a valid wake with EFAULT. */
        if ((op == 0 || op == 9) && a3) {
            p = hvf_span(m, a3, 16, HVF_PAGE_R);
            if (!p) return -14;
            int64_t wire[2];
            memcpy(wire, p, 16);
            ts.tv_sec = (time_t)wire[0];
            ts.tv_nsec = (long)wire[1];
            timeout = &ts;
        }
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[FUTEX] op=%d addr=%p val=%u cur=%u tid=%d\n", op,
                    (void *)address, (uint32_t)a2,
                    __atomic_load_n(address, __ATOMIC_RELAXED), g_thread_tid);
        if (op == 0 || op == 9)
            return futex_wait(address, (uint32_t)a2, timeout);
        if (op == 1 || op == 10) {
            int count = (int)a2;
            if (count < 0) count = INT32_MAX;
            return futex_wake(address, count);
        }
        return -38;
    }
    case 174: return hook_getuid();
    case 175: return hook_geteuid();
    case 176: return hook_getgid();
    case 177: return hook_getegid();
    case 260: { /* wait4 */
        int host_options;
        if (eom_wait_options((int)a2, &host_options)) return -22;
        int status = 0;
        errno = 0;
        r = waitpid((pid_t)a0, &status, host_options);
        if (r < 0) return -to_linux_errno(errno);
        if (a1) {
            p = hvf_span(m, a1, 4, HVF_PAGE_W);
            if (!p) return -14;
            *(int *)p = eom_wait_status(status);
        }
        if (a3) {
            p = hvf_span(m, a3, 144, HVF_PAGE_W);
            if (p) memset(p, 0, 144); /* struct rusage AArch64 */
        }
        return r;
    }
    case 129: {
        int sig = (int)a1;
        if (sig >= 32 && sig <= 64) {
            int pid = (int)a0;
            if (pid != 0 && pid != getpid()) return -1; /* EPERM */
            return hvf_rt_enqueue(sig, 0, 0 /* SI_USER */, getpid(), getuid(), 0);
        }
        return hook_kill((int)a0, (int)a1);
    }
    case 130: return guest_tkill((int)a0, (int)a1);
    case 131: /* tgkill */
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[THR] tgkill tgid=%d tid=%d sig=%d self=%d\n",
                    (int)a0, (int)a1, (int)a2, getpid());
        if ((int)a0 != getpid()) return -1;
        return guest_tkill((int)a1, (int)a2);
    case 434: { /* pidfd_open */
        if (a1) return -22;
        int id = (int)a0;
        if (id <= 0) return -22;
        if (id != getpid() && !thread_by_tid(id) && !eom_guest_pid_visible(id))
            return -3;
        int pfd = pidfd_add(id);
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[THR] pidfd_open id=%d host=%d\n", id, pfd);
        return pfd < 0 ? pfd : guest_adopt(g, pfd, 0);
    }
    case 424: { /* pidfd_send_signal */
        int host = guest_fd(g, a0);
        if (host < 0) return -9;
        int id = pidfd_id(host);
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[THR] pidfd_send host=%d id=%d sig=%d\n", host, id,
                    (int)a1);
        if (id < 0) return -9;
        if (a3) return -22;
        if ((int)a1 >= 32 && (int)a1 <= 64)
            return hvf_rt_enqueue((int)a1, id, 0, getpid(), getuid(), 0);
        int host_sig = eom_signal_to_host((int)a1);
        if (host_sig < 0) return -22;
        if (host_sig == SIGKILL || host_sig == SIGSTOP)
            return kill(getpid(), host_sig) ? -to_linux_errno(errno) : 0;
        pthread_mutex_lock(&g_thread_lock);
        struct hvf_thread_slot *slot = id == getpid() ? NULL : thread_by_tid(id);
        int rc = id == getpid() ? pthread_kill(g_main_thread, host_sig)
                               : slot ? pthread_kill(slot->thread, host_sig)
                                      : kill(id, host_sig);
        pthread_mutex_unlock(&g_thread_lock);
        return rc ? -rc : 0;
    }
    /* Disposicao/mascara de sinais: DFL/IGN funcionam; handlers do convidado
     * ainda nao sao despachados (a entrega dentro da VM exigiria um frame
     * de sinal proprio), entao sao recusados com ENOSYS. */
    case 132: { /* sigaltstack */
        struct { uint64_t sp; int flags; int pad; uint64_t size; } ss, old;
        if (a0) {
            p = hvf_span(m, a0, sizeof(ss), HVF_PAGE_R);
            if (!p) return -14;
            memcpy(&ss, p, sizeof(ss));
            if (ss.flags & ~2) return -22;
            if (ss.flags & 2) {
                g_altstack.sp = g_altstack.size = 0;
                g_altstack.flags = 2;
            } else {
                if (ss.size < 2048) return -12; /* ENOMEM */
                g_altstack.sp = ss.sp;
                g_altstack.size = ss.size;
                g_altstack.flags = 0;
            }
        }
        if (a1) {
            old.sp = g_altstack.sp;
            old.flags = g_altstack.flags | (g_altstack.onstack ? 1 : 0);
            old.pad = 0;
            old.size = g_altstack.size;
            p = hvf_span(m, a1, sizeof(old), HVF_PAGE_W);
            if (!p) return -14;
            memcpy(p, &old, sizeof(old));
        }
        return 0;
    }
    case 138: { /* rt_sigqueueinfo(pid, sig, siginfo) */
        int sig = (int)a1;
        if (sig <= 0 || sig > 64) return -22;
        if ((int)a0 != getpid() && (int)a0 != 0 && !eom_guest_pid_visible((int)a0))
            return -1;
        if (sig >= 32) {
            uint8_t info[128];
            p = hvf_span(m, a2, sizeof(info), HVF_PAGE_R);
            if (!p) return -14;
            memcpy(info, p, sizeof(info));
            int32_t code, spid, suid;
            uint64_t value;
            memcpy(&code, info + 8, 4);
            memcpy(&spid, info + 16, 4);
            memcpy(&suid, info + 20, 4);
            memcpy(&value, info + 24, 8);
            return hvf_rt_enqueue(sig, 0, code, spid, suid, value);
        }
        return hook_rt_sigqueueinfo((int)a0, sig, (void *)(uintptr_t)a2);
    }
    case 240: { /* rt_tgsigqueueinfo(tgid, tid, sig, siginfo) */
        int sig = (int)a2;
        if (sig <= 0 || sig > 64) return -22;
        if ((int)a0 != getpid()) return -1;
        if (sig >= 32) {
            uint8_t info[128];
            p = hvf_span(m, a3, sizeof(info), HVF_PAGE_R);
            if (!p) return -14;
            memcpy(info, p, sizeof(info));
            int32_t code, spid, suid;
            uint64_t value;
            memcpy(&code, info + 8, 4);
            memcpy(&spid, info + 16, 4);
            memcpy(&suid, info + 20, 4);
            memcpy(&value, info + 24, 8);
            return hvf_rt_enqueue(sig, (int)a1, code, spid, suid, value);
        }
        return hook_rt_tgsigqueueinfo((int)a0, (int)a1, sig,
                                      (void *)(uintptr_t)a3);
    }
    case 134: /* rt_sigaction */
        return signal_action(g, (int)a0, a1, a2, a3);
    case 135: { /* rt_sigprocmask */
        if (a3 != 8) return -22;
        uint64_t set = 0, old = 0;
        if (a1) {
            p = hvf_span(m, a1, 8, HVF_PAGE_R);
            if (!p) return -14;
            memcpy(&set, p, 8);
        }
        r = hook_rt_sigprocmask((int)a0, a1 ? &set : NULL, a2 ? &old : NULL,
                                (size_t)a3);
        if (!r && a2) {
            p = hvf_span(m, a2, 8, HVF_PAGE_W);
            if (!p) return -14;
            memcpy(p, &old, 8);
        }
        return r;
    }
    case 136: { /* rt_sigpending */
        uint64_t set = 0;
        r = hook_rt_sigpending(&set, (size_t)a1);
        if (!r) {
            p = hvf_span(m, a0, 8, HVF_PAGE_W);
            if (!p) return -14;
            memcpy(p, &set, 8);
        }
        return r;
    }
    case 278:
        if (a2 & ~3ULL) return -22;
        p = hvf_span(m, a0, a1, HVF_PAGE_W);
        return p ? hook_getrandom(p, (size_t)a1, (unsigned)a2) : -14;
    case 233: { /* madvise: the shadow is host memory, just drop contents */
        uint64_t len = (a1 + HVF_PAGE - 1) & ~(HVF_PAGE - 1);
        if ((a0 & (HVF_PAGE - 1)) || a0 < HVF_USER_BASE || len > RAM - a0) return -22;
        if ((int)a2 == 4 /* MADV_DONTNEED */ || (int)a2 == 8 /* MADV_FREE */)
            for (uint64_t p = a0; p < a0 + len; p += HVF_PAGE)
                if (g->memory.flags[p / HVF_PAGE] & HVF_PAGE_DYNAMIC)
                    memset(g->memory.ram + p, 0, HVF_PAGE);
        return 0;
    }
    case 283: return hook_membarrier((int)a0, (unsigned)a1, (int)a2); /* membarrier */
    default:
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[HVF] unhandled syscall nr=%llu\n", (unsigned long long)nr);
        return -38;
    }
}

/* ------------------------------------------------------------------ */
/*  Fork por checkpoint/restore                                       */
/* ------------------------------------------------------------------ */
#define HVF_CHECKPOINT_MAGIC UINT64_C(0x454f4d43504b5431)
#define HVF_CHECKPOINT_VERSION 1u
#define HVF_PAGES (HVF_RAM / HVF_PAGE)
typedef struct {
    uint64_t magic;
    uint32_t version, uid;
    int32_t pid;
    uint32_t nfds, reserved;
    uint64_t pc, sp, cpsr, tpidr_el0, tpidrro_el0, fpcr, fpsr;
    uint64_t x[31];
    uint8_t q[32][16];
    int32_t fd_guest[HVF_FD_MAX];
    int32_t fd_host[HVF_FD_MAX];
    uint8_t fd_cloexec[HVF_FD_MAX];
    uint8_t flags[HVF_PAGES];
    char execfn[EOM_PATH_CAP];
} hvf_checkpoint_t;

static int checkpoint_io(int fd, void *buffer, size_t length, int writing) {
    unsigned char *p = buffer;
    while (length) {
        ssize_t n = writing ? write(fd, p, length) : read(fd, p, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        length -= (size_t)n;
    }
    return 0;
}

/* Copia o estado da vCPU no ponto do SVC (o PC do convidado esta em
 * ELR_EL1 e o PSTATE de EL0 em SPSR_EL1). */
static int checkpoint_snapshot(hv_vcpu_t vcpu, struct guest *g,
                               hvf_checkpoint_t *cp) {
    memset(cp, 0, sizeof(*cp));
    for (int i = 0; i <= 30; i++)
        if (hv_vcpu_get_reg(vcpu, (hv_reg_t)(HV_REG_X0 + i), &cp->x[i])) return -1;
    if (hv_vcpu_get_reg(vcpu, HV_REG_FPCR, &cp->fpcr) ||
        hv_vcpu_get_reg(vcpu, HV_REG_FPSR, &cp->fpsr) ||
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SP_EL0, &cp->sp) ||
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, &cp->pc) ||
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SPSR_EL1, &cp->cpsr) ||
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_TPIDR_EL0, &cp->tpidr_el0) ||
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_TPIDRRO_EL0, &cp->tpidrro_el0))
        return -1;
    for (int i = 0; i < 32; i++) {
        hv_simd_fp_uchar16_t value;
        if (hv_vcpu_get_simd_fp_reg(vcpu, (hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0 + i),
                                   &value))
            return -1;
        memcpy(cp->q[i], &value, 16);
    }
    snprintf(cp->execfn, sizeof(cp->execfn), "%s", g->execfn);
    return 0;
}

static int checkpoint_save(struct guest *g, hvf_checkpoint_t *cp) {
    if (!eom_tmp_root() || !*eom_tmp_root()) {
        if (eom_tmp_init(NULL)) return -1;
    }
    const char *tmp = eom_tmp_root();
    if (!tmp || !*tmp) return -1;
    char path[EOM_PATH_CAP];
    if (snprintf(path, sizeof(path), "%s/fork-%d.cp", tmp, getpid()) >=
        (int)sizeof(path))
        return -1;
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    cp->magic = HVF_CHECKPOINT_MAGIC;
    cp->version = HVF_CHECKPOINT_VERSION;
    cp->uid = (uint32_t)getuid();
    cp->pid = getpid();
    cp->nfds = 0;
    int ok = 1;
    hvf_fd_lock();
    for (int i = 0; i < HVF_FD_MAX && ok; i++) {
        int host = g->descriptors.host[i];
        if (host < 0) continue;
        /* O exec interno do fork nao pode fechar fds do convidado. */
        if (fcntl(host, F_SETFD, 0) < 0) { ok = 0; break; }
        cp->fd_guest[cp->nfds] = i;
        cp->fd_host[cp->nfds] = host;
        cp->fd_cloexec[cp->nfds] = g->descriptors.cloexec[i];
        cp->nfds++;
    }
    hvf_fd_unlock();
    memcpy(cp->flags, g->memory.flags, sizeof(cp->flags));
    if (ok && checkpoint_io(fd, cp, sizeof(*cp), 1)) ok = 0;
    for (uint64_t page = 0; ok && page < HVF_PAGES; page++)
        if (cp->flags[page] &&
            checkpoint_io(fd, g->memory.ram + page * HVF_PAGE, HVF_PAGE, 1))
            ok = 0;
    close(fd);
    if (!ok) { unlink(path); return -1; }
    if (setenv("EOM_HVF_RESTORE", path, 1)) { unlink(path); return -1; }
    return 0;
}

/* Reexecuta o launcher; o processo restaurado retoma a VM pelo checkpoint. */
static void checkpoint_launch(void) {
    const char *self = eom_launcher_path();
    const char *root = getenv("EOM_HVF_ROOT");
    const char *net = lfs_net_spec();
    const char *name = getprogname();
    char *host_argv[10];
    int n = 0;
    host_argv[n++] = (char *)self;
    host_argv[n++] = "--backend=hvf";
    if (root && *root) { host_argv[n++] = "--root"; host_argv[n++] = (char *)root; }
    if (g_guest_forward_user) host_argv[n++] = "--no-root";
    if (net && *net) { host_argv[n++] = "--net"; host_argv[n++] = (char *)net; }
    host_argv[n++] = (char *)(name && *name ? name : "restore");
    host_argv[n] = NULL;
    extern char **environ;
    execve(self, host_argv, environ);
}

static int checkpoint_restore(struct guest *g, const char *path,
                              hvf_checkpoint_t *cp) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int ok = checkpoint_io(fd, cp, sizeof(*cp), 0) == 0 &&
             cp->magic == HVF_CHECKPOINT_MAGIC &&
             cp->version == HVF_CHECKPOINT_VERSION &&
             cp->uid == (uint32_t)getuid() && cp->pid == getpid() &&
             cp->nfds <= HVF_FD_MAX;
    if (ok) memcpy(g->memory.flags, cp->flags, sizeof(cp->flags));
    for (uint64_t page = 0; ok && page < HVF_PAGES; page++)
        if (cp->flags[page] &&
            checkpoint_io(fd, g->memory.ram + page * HVF_PAGE, HVF_PAGE, 0))
            ok = 0;
    close(fd);
    unlink(path);
    if (!ok) return -1;
    hvf_fd_destroy(&g->descriptors);
    for (int i = 0; i < HVF_FD_MAX; i++) {
        g->descriptors.host[i] = -1;
        g->descriptors.cloexec[i] = 0;
    }
    hvf_fd_lock();
    for (uint32_t i = 0; i < cp->nfds; i++) {
        int guest = cp->fd_guest[i], host = cp->fd_host[i];
        if (guest < 0 || guest >= HVF_FD_MAX || host < 0 ||
            fcntl(host, F_GETFD) < 0 || fcntl(host, F_SETFD, FD_CLOEXEC) < 0) {
            hvf_fd_unlock();
            return -1;
        }
        g->descriptors.host[guest] = host;
        g->descriptors.cloexec[guest] = cp->fd_cloexec[i];
    }
    hvf_fd_unlock();
    snprintf(g->execfn, sizeof(g->execfn), "%s", cp->execfn);
    return 0;
}

/* Exporta/importa a tabela de descritores atraves de um exec interno. */
static int fd_table_export(struct guest *g, char *path, size_t cap) {
    if (!eom_tmp_root() || !*eom_tmp_root()) {
        if (eom_tmp_init(NULL)) return -1;
    }
    if (snprintf(path, cap, "%s/fds-%d.txt", eom_tmp_root(), getpid()) >=
        (int)cap)
        return -1;
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    char line[64];
    int ok = 1;
    hvf_fd_lock();
    for (int i = 0; i < HVF_FD_MAX && ok; i++) {
        int host = g->descriptors.host[i];
        if (host < 0) continue;
        /* O exec interno do launcher nao pode fechar fds do convidado. */
        if (fcntl(host, F_SETFD, 0) < 0) { ok = 0; break; }
        int n = snprintf(line, sizeof(line), "%d %d %d\n", i, host,
                         g->descriptors.cloexec[i]);
        if (n <= 0 || checkpoint_io(fd, line, (size_t)n, 1)) ok = 0;
    }
    hvf_fd_unlock();
    close(fd);
    if (!ok) unlink(path);
    return ok ? 0 : -1;
}

static int fd_table_import(struct guest *g, const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buffer[8192];
    size_t used = 0;
    while (used < sizeof(buffer) - 1) {
        ssize_t n = read(fd, buffer + used, sizeof(buffer) - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    unlink(path);
    if (!used) return -1;
    buffer[used] = 0;
    hvf_fd_destroy(&g->descriptors);
    for (int i = 0; i < HVF_FD_MAX; i++) {
        g->descriptors.host[i] = -1;
        g->descriptors.cloexec[i] = 0;
    }
    char *cursor = buffer;
    hvf_fd_lock();
    while (*cursor) {
        char *end = NULL;
        int guest = (int)strtol(cursor, &end, 10);
        if (end == cursor) return -1;
        cursor = end;
        int host = (int)strtol(cursor, &end, 10);
        if (end == cursor) return -1;
        cursor = end;
        int cloexec = (int)strtol(cursor, &end, 10);
        if (end == cursor) return -1;
        cursor = end;
        while (*cursor == '\n') cursor++;
        if (guest < 0 || guest >= HVF_FD_MAX || host < 0) return -1;
        if (fcntl(host, F_GETFD) < 0 || fcntl(host, F_SETFD, FD_CLOEXEC) < 0) {
            if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[HVF] fd import failed guest=%d host=%d errno=%d\n",
                        guest, host, errno);
            return -1;
        }
        g->descriptors.host[guest] = host;
        g->descriptors.cloexec[guest] = (unsigned char)cloexec;
    }
    hvf_fd_unlock();
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Entrega de sinais ao convidado                                     */
/* ------------------------------------------------------------------ */
#define HVF_SIG_MAX 65
#define HVF_SIGFRAME_MAGIC UINT64_C(0x454f4d5349474631)
#define LINUX_SA_RESTART 0x10000000UL
#define LINUX_SA_NODEFER 0x40000000UL
#define LINUX_SA_ONSTACK 0x08000000UL
typedef struct {
    uint64_t magic;
    uint64_t x[31];
    uint64_t sp, pc, pstate;
    uint64_t tpidr_el0, tpidrro_el0, fpcr, fpsr;
    uint64_t saved_mask;
    uint8_t q[32][16];
    /* ABI aarch64 (musl/glibc): siginfo_t 128 bytes e ucontext_t 4560 bytes
     * com uc_sigmask em 40 e mcontext em 176. */
    uint8_t siginfo[128];
    uint8_t ucontext[4560];
} hvf_sigframe_t;
#define HVF_UC_SIGMASK 40
#define HVF_UC_MCONTEXT 176
#define HVF_MC_REGS 8
#define HVF_MC_SP 256
#define HVF_MC_PC 264
#define HVF_MC_PSTATE 272
#define HVF_SA_SIGINFO 4

static struct {
    uint64_t handler, flags, restorer, mask;
} g_sigaction[HVF_SIG_MAX];
static volatile sig_atomic_t g_sig_pending[HVF_SIG_MAX];
static __thread hv_vcpu_t g_running_vcpu;
static hv_vcpu_t g_main_vcpu;

/* Darwin has no real-time signals. 32-64 are queued here and delivered to the
 * target vCPU through the same Linux signal frame as host signals. */
#define HVF_RT_MAX 128
struct hvf_rt_sig {
    int sig, tid, code;
    int32_t pid;
    uint32_t uid;
    uint64_t value;
};
static struct hvf_rt_sig g_rt[HVF_RT_MAX];
static int g_rt_count;
static pthread_mutex_t g_rt_lock = PTHREAD_MUTEX_INITIALIZER;

static void hvf_poke(int tid) {
    hv_vcpu_t target = 0;
    pthread_mutex_lock(&g_thread_lock);
    if (tid == 0 || tid == getpid())
        target = g_main_vcpu;
    else {
        struct hvf_thread_slot *slot = thread_by_tid(tid);
        if (slot)
            target = slot->vcpu;
    }
    pthread_mutex_unlock(&g_thread_lock);
    if (target)
        hv_vcpus_exit(&target, 1);
}
static int hvf_rt_enqueue(int sig, int tid, int code, int pid, int uid,
                          uint64_t value) {
    if (sig < 32 || sig > 64)
        return -22;
    pthread_mutex_lock(&g_rt_lock);
    if (g_rt_count >= HVF_RT_MAX) {
        pthread_mutex_unlock(&g_rt_lock);
        return -11;
    }
    g_rt[g_rt_count++] = (struct hvf_rt_sig){sig, tid, code, pid, (uint32_t)uid, value};
    pthread_mutex_unlock(&g_rt_lock);
    hvf_poke(tid);
    return 0;
}
static int hvf_rt_take(int tid, uint64_t blocked, struct hvf_rt_sig *out) {
    int found = 0;
    pthread_mutex_lock(&g_rt_lock);
    for (int i = 0; i < g_rt_count; i++) {
        if ((g_rt[i].tid == 0 || g_rt[i].tid == tid) &&
            !(blocked & (UINT64_C(1) << (g_rt[i].sig - 1)))) {
            if (out)
                *out = g_rt[i];
            memmove(&g_rt[i], &g_rt[i + 1],
                    (size_t)(g_rt_count - i - 1) * sizeof(g_rt[0]));
            g_rt_count--;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_rt_lock);
    return found;
}
static int hvf_rt_pending(int tid) {
    int pending = 0;
    pthread_mutex_lock(&g_rt_lock);
    for (int i = 0; i < g_rt_count && !pending; i++)
        if (g_rt[i].tid == 0 || g_rt[i].tid == tid)
            pending = 1;
    pthread_mutex_unlock(&g_rt_lock);
    return pending;
}

static void hvf_signal_handler(int host_sig) {
    int sig = eom_signal_from_host(host_sig);
    if (sig <= 0 || sig >= HVF_SIG_MAX) return;
    g_sig_pending[sig] = 1;
    hv_vcpu_t vcpu = g_running_vcpu;
    if (vcpu) hv_vcpus_exit(&vcpu, 1);
}

/* Exposed to the shared blocking hooks: a pending guest signal whose action
 * does not ask for SA_RESTART must make the interrupted syscall return
 * EINTR. Native engines never set g_sig_pending. */
int eom_guest_sig_interrupt(void) {
    for (int i = 1; i < HVF_SIG_MAX; i++)
        if (g_sig_pending[i] && !(g_sigaction[i].flags & LINUX_SA_RESTART))
            return 1;
    return 0;
}
static int signal_pending(void) {
    if (hvf_rt_pending(g_thread_tid ? g_thread_tid : getpid()))
        return 1;
    for (int i = 1; i < HVF_SIG_MAX; i++)
        if (g_sig_pending[i]) return 1;
    return 0;
}

static int signal_action_set(int sig, uint64_t handler, uint64_t restorer,
                             uint64_t mask, uint64_t flags) {
    /* Fault signals are delivered by the HVF runtime for stage-2 faults: keep
     * the guest action but leave the host's crash handler installed. */
    if (sig == 11 || sig == 7) {
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[HVF-SIG] guest sig=%d handler=%#llx flags=%#llx restorer=%#llx\n",
                    sig, (unsigned long long)handler, (unsigned long long)flags,
                    (unsigned long long)restorer);
        g_sigaction[sig].handler = handler;
        g_sigaction[sig].flags = flags;
        g_sigaction[sig].restorer = restorer;
        g_sigaction[sig].mask = mask;
        return 0;
    }
    int host = eom_signal_to_host(sig);
    if (host <= 0) {
        /* Linux-only signals (real-time 32-64 among them) have no Darwin
         * handler: the runtime delivers them from its own queue. */
        g_sigaction[sig].handler = handler;
        g_sigaction[sig].flags = flags;
        g_sigaction[sig].restorer = restorer;
        g_sigaction[sig].mask = mask;
        return 0;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    if (handler == 1) {
        sa.sa_handler = SIG_IGN;
        g_sig_pending[sig] = 0;
    } else if (handler == 0) {
        sa.sa_handler = SIG_DFL;
    } else {
        /* O crash handler do runtime e dono destes sinais. */
        if (sig == 4 || sig == 5 || sig == 6 || sig == 7 || sig == 8 ||
            sig == 11 || sig == 31)
            return -38;
        sa.sa_handler = hvf_signal_handler;
        sigemptyset(&sa.sa_mask);
        if (flags & LINUX_SA_RESTART) sa.sa_flags |= SA_RESTART;
        if (flags & LINUX_SA_NODEFER) sa.sa_flags |= SA_NODEFER;
    }
    if (sigaction(host, &sa, NULL)) return -to_linux_errno(errno);
    g_sigaction[sig].handler = handler;
    g_sigaction[sig].flags = flags;
    g_sigaction[sig].restorer = restorer;
    g_sigaction[sig].mask = mask;
    return 0;
}

/* Copia a acao de sinal do convidado e devolve a antiga. */
static int64_t signal_action(struct guest *g, int sig, uint64_t act_ptr,
                             uint64_t old_ptr, uint64_t sigsetsize) {
    if (sigsetsize != 8) return -22;
    if (sig <= 0 || sig >= HVF_SIG_MAX || sig == 9 || sig == 19) return -22;
    struct { uint64_t handler, flags, restorer, mask; } act, old;
    void *p;
    if (act_ptr) {
        p = hvf_span(&g->memory, act_ptr, sizeof(act), HVF_PAGE_R);
        if (!p) return -14;
        memcpy(&act, p, sizeof(act));
    }
    old.handler = g_sigaction[sig].handler;
    old.flags = g_sigaction[sig].flags;
    old.restorer = g_sigaction[sig].restorer;
    old.mask = g_sigaction[sig].mask;
    if (old_ptr) {
        p = hvf_span(&g->memory, old_ptr, sizeof(old), HVF_PAGE_W);
        if (!p) return -14;
        memcpy(p, &old, sizeof(old));
    }
    if (!act_ptr) return 0;
    return signal_action_set(sig, act.handler, act.restorer, act.mask, act.flags);
}

/* Monta o frame na stack do convidado e desvia para o handler. Funciona
 * tanto num exit CANCELED em EL0 quanto no topo do loop (estado EL1, com o
 * contexto interrompido em ELR_EL1/SPSR_EL1). fault/fault_code preenchem o
 * siginfo de um fault sincrono (si_addr) em vez do layout SI_USER. */
static int signal_deliver_one(struct guest *g, hv_vcpu_t vcpu, int sig,
                              uint64_t fault, int fault_code,
                              const struct hvf_rt_sig *rt) {
    uint64_t handler = g_sigaction[sig].handler;
    uint64_t restorer = g_sigaction[sig].restorer;
    if (handler <= 1 || !restorer) {
        g_sig_pending[sig] = 0;
        return 0;
    }
    hvf_sigframe_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.magic = HVF_SIGFRAME_MAGIC;
    for (int i = 0; i <= 30; i++)
        hv_vcpu_get_reg(vcpu, (hv_reg_t)(HV_REG_X0 + i), &frame.x[i]);
    hv_vcpu_get_reg(vcpu, HV_REG_PC, &frame.pc);
    hv_vcpu_get_reg(vcpu, HV_REG_CPSR, &frame.pstate);
    hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SP_EL0, &frame.sp);
    hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_TPIDR_EL0, &frame.tpidr_el0);
    hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_TPIDRRO_EL0, &frame.tpidrro_el0);
    hv_vcpu_get_reg(vcpu, HV_REG_FPCR, &frame.fpcr);
    hv_vcpu_get_reg(vcpu, HV_REG_FPSR, &frame.fpsr);
    for (int i = 0; i < 32; i++) {
        hv_simd_fp_uchar16_t value;
        if (!hv_vcpu_get_simd_fp_reg(vcpu, (hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0 + i),
                                    &value))
            memcpy(frame.q[i], &value, 16);
    }
    if ((frame.pstate & 0xf) != 0) {
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, &frame.pc);
        hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SPSR_EL1, &frame.pstate);
    }
    uint64_t old_mask = 0;
    if (hook_rt_sigprocmask(2, NULL, &old_mask, 8)) return 0;
    frame.saved_mask = old_mask;
    /* siginfo_t/sigcontext completos para handlers SA_SIGINFO. */
    {
        int32_t signo = sig, err = 0, code = fault_code;
        memcpy(frame.siginfo + 0, &signo, 4);
        memcpy(frame.siginfo + 4, &err, 4);
        memcpy(frame.siginfo + 8, &code, 4);
        if (rt) {
            memcpy(frame.siginfo + 8, &rt->code, 4);
            memcpy(frame.siginfo + 16, &rt->pid, 4);
            memcpy(frame.siginfo + 20, &rt->uid, 4);
            memcpy(frame.siginfo + 24, &rt->value, 8);
        } else if (fault_code) {
            memcpy(frame.siginfo + 16, &fault, 8); /* _sigfault.si_addr */
        } else {
            int32_t sender_pid = getpid(), sender_uid = (int32_t)getuid();
            memcpy(frame.siginfo + 16, &sender_pid, 4);
            memcpy(frame.siginfo + 20, &sender_uid, 4);
        }
        memcpy(frame.ucontext + HVF_UC_SIGMASK, &old_mask, 8);
        uint64_t fault_ctx = fault;
        memcpy(frame.ucontext + HVF_UC_MCONTEXT, &fault_ctx, 8);
        for (int i = 0; i <= 30; i++)
            memcpy(frame.ucontext + HVF_UC_MCONTEXT + HVF_MC_REGS + (size_t)i * 8,
                   &frame.x[i], 8);
        memcpy(frame.ucontext + HVF_UC_MCONTEXT + HVF_MC_SP, &frame.sp, 8);
        memcpy(frame.ucontext + HVF_UC_MCONTEXT + HVF_MC_PC, &frame.pc, 8);
        memcpy(frame.ucontext + HVF_UC_MCONTEXT + HVF_MC_PSTATE, &frame.pstate, 8);
    }
    uint64_t frame_addr;
    int use_alt = (g_sigaction[sig].flags & LINUX_SA_ONSTACK) && g_altstack.size &&
                  !(frame.sp > g_altstack.sp &&
                    frame.sp <= g_altstack.sp + g_altstack.size);
    if (use_alt)
        frame_addr = (g_altstack.sp + g_altstack.size - sizeof(frame) - 16) &
                     ~UINT64_C(15);
    else
        frame_addr = (frame.sp - sizeof(frame) - 16) & ~UINT64_C(15);
    g_altstack.onstack = use_alt;
    void *p = hvf_span(&g->memory, frame_addr, sizeof(frame),
                       HVF_PAGE_R | HVF_PAGE_W);
    if (!p) return 0;
    memcpy(p, &frame, sizeof(frame));
    uint64_t new_mask = old_mask | g_sigaction[sig].mask;
    if (!(g_sigaction[sig].flags & LINUX_SA_NODEFER))
        new_mask |= UINT64_C(1) << (sig - 1);
    if (hook_rt_sigprocmask(2, &new_mask, NULL, 8)) return 0;
    if (!rt)
        g_sig_pending[sig] = 0;
    hv_vcpu_set_reg(vcpu, HV_REG_X0, (uint64_t)sig);
    hv_vcpu_set_reg(vcpu, HV_REG_X1,
                    (g_sigaction[sig].flags & HVF_SA_SIGINFO)
                        ? frame_addr + ((uint8_t *)frame.siginfo - (uint8_t *)&frame)
                        : 0);
    hv_vcpu_set_reg(vcpu, HV_REG_X2,
                    (g_sigaction[sig].flags & HVF_SA_SIGINFO)
                        ? frame_addr + ((uint8_t *)frame.ucontext - (uint8_t *)&frame)
                        : 0);
    hv_vcpu_set_reg(vcpu, HV_REG_X30, restorer);
    hv_vcpu_set_reg(vcpu, HV_REG_PC, handler);
    hv_vcpu_set_reg(vcpu, HV_REG_CPSR, frame.pstate);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SP_EL0, frame_addr);
    return 1;
}

static int signal_deliver(struct guest *g, hv_vcpu_t vcpu) {
    int self = g_thread_tid ? g_thread_tid : getpid();
    uint64_t blocked = 0;
    struct hvf_rt_sig rt;
    if (hook_rt_sigprocmask(2, NULL, &blocked, 8) == 0 &&
        hvf_rt_take(self, blocked, &rt))
        return signal_deliver_one(g, vcpu, rt.sig, rt.value, rt.code, &rt);
    int sig = -1;
    for (int i = 1; i < HVF_SIG_MAX; i++)
        if (g_sig_pending[i]) { sig = i; break; }
    if (sig < 0) return 0;
    return signal_deliver_one(g, vcpu, sig, 0, 0, NULL);
}

/* rt_sigreturn: restaura o frame; devolve o x0 salvo para o loop gravar. */
static int64_t signal_return(struct guest *g, hv_vcpu_t vcpu) {    uint64_t sp = 0;
    if (hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SP_EL0, &sp)) return -14;
    void *p = hvf_span(&g->memory, sp, sizeof(hvf_sigframe_t), HVF_PAGE_R);
    if (!p) return -14;
    hvf_sigframe_t frame;
    memcpy(&frame, p, sizeof(frame));
    if (frame.magic != HVF_SIGFRAME_MAGIC) return -14;
    for (int i = 1; i <= 30; i++)
        hv_vcpu_set_reg(vcpu, (hv_reg_t)(HV_REG_X0 + i), frame.x[i]);
    hv_vcpu_set_reg(vcpu, HV_REG_FPCR, frame.fpcr);
    hv_vcpu_set_reg(vcpu, HV_REG_FPSR, frame.fpsr);
    for (int i = 0; i < 32; i++) {
        hv_simd_fp_uchar16_t value;
        memcpy(&value, frame.q[i], 16);
        hv_vcpu_set_simd_fp_reg(vcpu, (hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0 + i),
                               value);
    }
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SP_EL0, frame.sp);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TPIDR_EL0, frame.tpidr_el0);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TPIDRRO_EL0, frame.tpidrro_el0);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, frame.pc);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SPSR_EL1, frame.pstate);
    hook_rt_sigprocmask(2, &frame.saved_mask, NULL, 8);
    g_altstack.onstack = 0;
    return (int64_t)frame.x[0];
}

#define CHECK(call) do { hv_return_t status = (call); if (status != HV_SUCCESS) { \
    fprintf(stderr, "hvf: %s failed: 0x%x\n", #call, (unsigned)status); \
    goto cleanup; } } while (0)
#define SYS(reg, value) CHECK(hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_##reg, value))
#define REG(reg, value) CHECK(hv_vcpu_set_reg(vcpu, HV_REG_##reg, value))

struct hvf_thread_start {
    hvf_checkpoint_t state;
    struct guest *g;
    uint64_t stack, tls, flags, child_tid;
    int tid, slot;
};

static void *hvf_thread_entry(void *arg);

static int hvf_run_loop(struct guest *g, hv_vcpu_t vcpu,
                        hv_vcpu_exit_t *info, int booted, int thread)
{
    for (;;) {
        if (signal_pending())
            signal_deliver(g, vcpu);
        g_running_vcpu = vcpu;
        CHECK(hv_vcpu_run(vcpu));
        g_running_vcpu = 0;
        if (info->reason == HV_EXIT_REASON_CANCELED) {
            signal_deliver(g, vcpu);
            continue;
        }
        if (info->reason != HV_EXIT_REASON_EXCEPTION) {
            fprintf(stderr, "hvf: unexpected VM exit %u\n", (unsigned)info->reason);
            return 1;
        }
        uint64_t syndrome = info->exception.syndrome;
        uint64_t pc;
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_PC, &pc));
        if ((syndrome >> 26 & 63) != 0x16) {
            fprintf(stderr, "hvf: unsupported exit syndrome 0x%llx pc=%#llx tid=%d\n",
                    (unsigned long long)syndrome, (unsigned long long)pc, g_thread_tid);
            return 1;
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
            uint64_t farv = 0, sp0v = 0, tp0v = 0;
            hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_FAR_EL1, &farv);
            hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_TPIDR_EL0, &tp0v);
            unsigned ec = (unsigned)((esr >> 26) & 63);
            if (ec == 0x24 || ec == 0x20) { /* data/instruction abort from EL0 */
                /* Wine-style W^X: a page that wants both W and X is mapped
                 * with one side; switch it and retry the instruction. */
                uint64_t target = ec == 0x24 ? farv : elr;
                if (hvf_wx_flip(&g->memory, target, ec == 0x20)) {
                    REG(PC, SYNC + (g->memory.icache_dirty ? 0x20
                                    : g->memory.dirty ? 8 : 4));
                    g->memory.dirty = g->memory.icache_dirty = 0;
                    continue;
                }
                unsigned fsc = (unsigned)(esr & 0x3f);
                /* Permission fault -> SEGV_ACCERR, translation -> SEGV_MAPERR. */
                int code = (fsc & 0x3c) == 0x0c ? 2 : 1;
                if (signal_deliver_one(g, vcpu, 11, farv, code, NULL))
                    continue;
            }
            hv_vcpu_get_sys_reg(vcpu, HV_SYS_REG_SP_EL0, &sp0v);
            {
                uint64_t ret = 0;
                if (sp0v + 16 <= RAM)
                    memcpy(&ret, g->memory.ram + sp0v + 8, 8);
                fprintf(stderr, "hvf: caller ret=%#llx\n", (unsigned long long)ret);
                if (ret >= 4096 && ret < RAM) {
                    fprintf(stderr, "hvf: code from %#llx:", (unsigned long long)(ret - 4096));
                    for (uint64_t at = ret - 4096; at < ret + 8 && at < RAM; at += 4) {
                        uint32_t word = 0;
                        memcpy(&word, g->memory.ram + at, 4);
                        fprintf(stderr, " %08x", word);
                    }
                    fprintf(stderr, "\n");
                }
            }
            uint32_t fault_insn = 0;
            uint64_t fault_regs[6] = {0, 0, 0, 0, 0, 0};
            if (elr < RAM)
                memcpy(&fault_insn, g->memory.ram + elr, 4);
            for (int ri = 0; ri < 6; ri++)
                hv_vcpu_get_reg(vcpu, (hv_reg_t)(HV_REG_X0 + ri), &fault_regs[ri]);
            if (elr >= 32 && elr < RAM) {
                uint64_t lo = elr > 1024 ? elr - 1024 : 0;
                fprintf(stderr, "hvf: code from %#llx:", (unsigned long long)lo);
                for (uint64_t at = lo; at < elr + 16 && at < RAM; at += 4) {
                    uint32_t word = 0;
                    memcpy(&word, g->memory.ram + at, 4);
                    fprintf(stderr, " %08x", word);
                }
                fprintf(stderr, "\n");
            }
            if (fault_regs[0] >= HVF_USER_BASE && fault_regs[0] + 0x80 <= RAM) {
                fprintf(stderr, "hvf: object at x0=%#llx:",
                        (unsigned long long)fault_regs[0]);
                for (int q = 0; q < 16; q++) {
                    uint64_t v = 0;
                    memcpy(&v, g->memory.ram + fault_regs[0] + (uint64_t)q * 8, 8);
                    fprintf(stderr, " %016llx", (unsigned long long)v);
                }
                fprintf(stderr, "\n");
            }
            fprintf(stderr,
                    "hvf: fault insn=%08x x0=%#llx x1=%#llx x2=%#llx x3=%#llx x4=%#llx x5=%#llx\n",
                    fault_insn, (unsigned long long)fault_regs[0],
                    (unsigned long long)fault_regs[1], (unsigned long long)fault_regs[2],
                    (unsigned long long)fault_regs[3], (unsigned long long)fault_regs[4],
                    (unsigned long long)fault_regs[5]);
            fprintf(stderr,
                    "hvf: unsupported guest exception ESR=0x%llx HVC=%u SPSR=0x%llx ELR=0x%llx "
                    "FAR=0x%llx SP=0x%llx TPIDR_EL0=0x%llx page_flags=0x%x pte=0x%llx\n",
                    (unsigned long long)esr, hvc, (unsigned long long)spsr,
                    (unsigned long long)elr, (unsigned long long)farv,
                    (unsigned long long)sp0v, (unsigned long long)tp0v,
                    elr < RAM ? g->memory.flags[elr / HVF_PAGE] : 0,
                    elr < RAM
                        ? (unsigned long long)((uint64_t *)(g->memory.ram + HVF_L3))[elr / HVF_PAGE]
                        : 0ULL);
            break;
        }
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X8, &nr));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X0, &a0));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X1, &a1));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X2, &a2));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X3, &a3));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X4, &a4));
        CHECK(hv_vcpu_get_reg(vcpu, HV_REG_X5, &a5));
        if (getenv("ELFONMAC_DEBUG"))
            fprintf(stderr, "[SVC] tid=%d elr=%#llx nr=%llu\n", g_thread_tid,
                    (unsigned long long)elr, (unsigned long long)nr);
        int64_t result = -38; /* ENOSYS */
        switch (nr) {
        case 93: case 94:
            if (thread && nr == 93)
                hvf_thread_finish(vcpu);
            return (int)(a0 & 255);
        case 214: result = (int64_t)hvf_brk(&g->memory, a0); break;
        case 215:
            result = hvf_munmap(&g->memory, a0, a1);
            if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[HVF] munmap(addr=%#llx len=%#llx) -> %lld\n",
                        (unsigned long long)a0, (unsigned long long)a1, (long long)result);
            break;
        case 222:
            if (a3 & 0x20) result = hvf_mmap(&g->memory, a0, a1, a2, a3, a4, a5);
            else {
                int host = hvf_fd_get(&g->descriptors, a4);
                result = host < 0 ? -9 :
                    hvf_mmap_file(&g->memory, a0, a1, a2, a3, host, a5);
            }
            if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[HVF] mmap(addr=%#llx len=%#llx prot=%#llx flags=%#llx fd=%lld off=%#llx) -> %lld\n",
                        (unsigned long long)a0, (unsigned long long)a1,
                        (unsigned long long)a2, (unsigned long long)a3,
                        (long long)a4, (unsigned long long)a5, (long long)result);
            break;
        case 226:
            result = hvf_mprotect(&g->memory, a0, a1, a2);
            if (getenv("ELFONMAC_DEBUG"))
                fprintf(stderr, "[HVF] mprotect(addr=%#llx len=%#llx prot=%#llx) -> %lld\n",
                        (unsigned long long)a0, (unsigned long long)a1,
                        (unsigned long long)a2, (long long)result);
            break;
        case 139: result = signal_return(g, vcpu); break; /* rt_sigreturn */
        case 220: { /* clone: fork simples ou thread (CLONE_VM|CLONE_THREAD) */
            /* Mesmas checagens de argumentos legados do Linux: sinal de saida
             * valido e stack do filho alinhada em 16 bytes. */
            if ((a0 & 0xff) > 64 || (a1 & 15)) {
                result = -22;
                break;
            }
            if (a0 & 0x10000) { /* CLONE_THREAD */
                if (!(a0 & 0x100) || !(a0 & 0x800) || !a1) {
                    result = -22;
                    break;
                }
                static hvf_checkpoint_t thread_state;
                if (checkpoint_snapshot(vcpu, g, &thread_state)) {
                    result = -5;
                    break;
                }
                struct hvf_thread_start *ts = calloc(1, sizeof(*ts));
                if (!ts) {
                    result = -12;
                    break;
                }
                ts->state = thread_state;
                ts->g = g;
                ts->stack = a1;
                ts->tls = a3;
                ts->flags = a0;
                ts->child_tid = a4;
                pthread_mutex_lock(&g_thread_lock);
                int slot = -1;
                for (int i = 0; i < HVF_THREAD_MAX; i++)
                    if (!g_threads[i].used) { slot = i; break; }
                if (slot < 0) {
                    pthread_mutex_unlock(&g_thread_lock);
                    free(ts);
                    result = -11;
                    break;
                }
                ts->tid = hvf_allocate_tid();
                if (ts->tid < 0) {
                    pthread_mutex_unlock(&g_thread_lock);
                    free(ts);
                    result = -11;
                    break;
                }
                ts->slot = slot;
                g_threads[slot].used = 1;
                g_threads[slot].tid = ts->tid;
                if ((a0 & 0x100000) && a2) { /* CLONE_PARENT_SETTID */
                    int *parent_tid =
                        hvf_span(&g->memory, a2, 4, HVF_PAGE_W);
                    if (parent_tid) *parent_tid = ts->tid;
                }
                int tid = ts->tid;
                if (pthread_create(&g_threads[slot].thread, NULL,
                                   hvf_thread_entry, ts)) {
                    g_threads[slot].used = 0;
                    pthread_mutex_unlock(&g_thread_lock);
                    free(ts);
                    result = -11;
                    break;
                }
                pthread_detach(g_threads[slot].thread);
                pthread_mutex_unlock(&g_thread_lock);
                if (getenv("ELFONMAC_DEBUG"))
                    fprintf(stderr, "[THR] create tid=%d slot=%d sp=%#llx flags=%#llx\n",
                            tid, slot, (unsigned long long)a1,
                            (unsigned long long)a0);
                result = tid;
                break;
            }
            if ((a0 & ~0xffULL) != 0 || (a0 & 0xff) != 17 || a1) {
                result = -22;
                break;
            }
            static hvf_checkpoint_t fork_state;
            if (checkpoint_snapshot(vcpu, g, &fork_state)) {
                result = -5;
                break;
            }
            fflush(NULL);
            pid_t child = fork();
            if (child == 0) {
                fork_state.x[0] = 0;
                if (checkpoint_save(g, &fork_state)) _exit(127);
                checkpoint_launch();
                _exit(127);
            }
            if (child < 0) {
                result = -errno;
                break;
            }
            result = child;
            break;
        }
        default: result = dispatch_guest(g, nr, a0, a1, a2, a3, a4, a5); break;
        }
        REG(X0, (uint64_t)result);
        REG(PC, SYNC + (g->memory.icache_dirty ? 0x20 : g->memory.dirty ? 8 : 4));
        g->memory.dirty = g->memory.icache_dirty = 0; /* ERET resumes after the original SVC. */
        if (g->exec_requested)
            return 1;
    }
cleanup:
    return 1;
}

static void *hvf_thread_entry(void *arg) {
    struct hvf_thread_start *ts = arg;
    hvf_checkpoint_t state = ts->state;
    struct guest *g = ts->g;
    uint64_t stack = ts->stack, tls = ts->tls;
    uint64_t flags = ts->flags, child_tid = ts->child_tid;
    hv_vcpu_t vcpu = 0;
    hv_vcpu_exit_t *info = NULL;
    g_thread_tid = ts->tid;
    g_thread_slot = ts->slot;
    if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[THR] start tid=%d pc=%#llx sp=%#llx tls=%#llx\n",
                g_thread_tid, (unsigned long long)state.pc,
                (unsigned long long)stack, (unsigned long long)tls);
    free(ts);
    if (hv_vcpu_create(&vcpu, &info, NULL)) goto done;
    pthread_mutex_lock(&g_thread_lock);
    if (g_thread_slot >= 0 && g_thread_slot < HVF_THREAD_MAX)
        g_threads[g_thread_slot].vcpu = vcpu;
    pthread_mutex_unlock(&g_thread_lock);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SCTLR_EL1,
                        SCTLR_RES1 | 1 | (1ULL << 2) | (1ULL << 12));
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TTBR0_EL1, L0);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TCR_EL1,
                        16ULL | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
                            (1ULL << 23) | (2ULL << 30));
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_MAIR_EL1, 0xff);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_VBAR_EL1, VECTOR);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_CPACR_EL1, 3ULL << 20);
    for (int i = 0; i <= 30; i++)
        hv_vcpu_set_reg(vcpu, (hv_reg_t)(HV_REG_X0 + i),
                        i == 0 ? 0 : state.x[i]);
    hv_vcpu_set_reg(vcpu, HV_REG_FPCR, state.fpcr);
    hv_vcpu_set_reg(vcpu, HV_REG_FPSR, state.fpsr);
    for (int i = 0; i < 32; i++) {
        hv_simd_fp_uchar16_t value;
        memcpy(&value, state.q[i], 16);
        hv_vcpu_set_simd_fp_reg(vcpu, (hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0 + i),
                               value);
    }
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SP_EL0, stack);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_ELR_EL1, state.pc);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_SPSR_EL1, state.cpsr);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TPIDR_EL0,
                        (flags & 0x80000) ? tls : state.tpidr_el0);
    hv_vcpu_set_sys_reg(vcpu, HV_SYS_REG_TPIDRRO_EL0, state.tpidrro_el0);
    hv_vcpu_set_reg(vcpu, HV_REG_CPSR, 0x3c5);
    hv_vcpu_set_reg(vcpu, HV_REG_PC, BOOT + 4);
    if ((flags & 0x1000000) && child_tid) { /* CLONE_CHILD_SETTID */
        void *p = hvf_span(&g->memory, child_tid, 4, HVF_PAGE_R | HVF_PAGE_W);
        if (p) *(int *)p = g_thread_tid;
    }
    if ((flags & 0x200000) && child_tid) /* CLONE_CHILD_CLEARTID */
        g_clear_child_tid =
            hvf_span(&g->memory, child_tid, 4, HVF_PAGE_R | HVF_PAGE_W);
    int code = hvf_run_loop(g, vcpu, info, 1, 1);
    hv_vcpu_destroy(vcpu);
    _exit(code); /* exit_group pedido por uma thread */
done:
    if (vcpu) hv_vcpu_destroy(vcpu);
    pthread_mutex_lock(&g_thread_lock);
    if (g_thread_slot >= 0 && g_thread_slot < HVF_THREAD_MAX)
        g_threads[g_thread_slot].used = 0;
    pthread_mutex_unlock(&g_thread_lock);
    pthread_exit(NULL);
}

int eom_hvf_run(int argc, const char **argv)
{
    g_engine_is_hvf = 1;
    g_main_thread = pthread_self();
    eom_set_guest_sig_interrupt(eom_guest_sig_interrupt);
    if (argc < 1) { fprintf(stderr, "usage: ElfOnMac --backend=hvf ELF [args...]\n"); return 2; }
    /* exec de um convidado: o caminho da nova imagem vem por EOM_HVF_EXEC
     * (o argv[0] continua sendo o nome visivel ao convidado). */
    const char *elf_override = getenv("EOM_HVF_EXEC");
    char elf_path[EOM_PATH_CAP];
    if (elf_override && *elf_override) {
        snprintf(elf_path, sizeof(elf_path), "%s", elf_override);
        unsetenv("EOM_HVF_EXEC");
        elf_override = elf_path;
    } else {
        elf_override = NULL;
    }
    /* The guest's /proc is the same materialized tree used by the native
     * engine; without this, openat("/proc/...") falls through to the root.
     * The session registry decides which host PIDs that tree exposes. */
    init_proc_fs();
    if (eom_session_init()) { fprintf(stderr, "hvf: guest session limits\n"); return 1; }
    struct guest *g = calloc(1, sizeof(*g));
    if (!g) return 1;
    g_dbg_guest = g;
    hvf_fd_init(&g->descriptors);
    g->root = -1;
    const char *root = getenv("EOM_HVF_ROOT");
    int session = 0;
    if (root && *root) {
        g->root = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (g->root < 0) {
            perror("EOM_HVF_ROOT"); hvf_fd_destroy(&g->descriptors); free(g); return 1;
        }
        /* Same shared process registry as the native engine: independent
         * sessions using one root see each other's host PIDs. */
        if (eom_root_session_open(root)) {
            perror("root process registry");
            close(g->root); hvf_fd_destroy(&g->descriptors); free(g); return 1;
        }
        /* Same synthetic /dev as the native engine: it lives under the
         * session tmp root and the shared path resolver maps it. */
        eom_launcher_exec_set(eom_launcher_path());
        if (eom_tmp_init(NULL) || eom_dev_init(root)) {
            perror("hvf: init /dev");
            eom_root_session_close(); close(g->root);
            hvf_fd_destroy(&g->descriptors); free(g); return 1;
        }
        session = 1;
    }
    g->memory.ram = mmap(NULL, RAM, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g->memory.ram == MAP_FAILED) { perror("mmap"); if (session) eom_root_session_close(); if (g->root >= 0) close(g->root); hvf_fd_destroy(&g->descriptors); free(g); return 1; }
    int rc = 1, vm = 0, mapped = 0, cpu = 0, booted = 0, cwd = -1;
    hv_vcpu_t vcpu = 0;
    hv_vcpu_exit_t *info = NULL;
    if (getenv("ELFONMAC_DEBUG"))
        fprintf(stderr, "[HVF] pid=%d argv0=%s exec=%s restore=%s\n", getpid(),
                argv[0], elf_override ? elf_override : "-",
                getenv("EOM_HVF_RESTORE") ? "yes" : "no");
    static hvf_checkpoint_t checkpoint;
    int restored = 0;
    {
        const char *restore_path = getenv("EOM_HVF_RESTORE");
        if (restore_path && *restore_path) {
            if (checkpoint_restore(g, restore_path, &checkpoint)) {
                fprintf(stderr, "hvf: restore checkpoint\n");
                goto cleanup;
            }
            unsetenv("EOM_HVF_RESTORE");
            restored = 1;
        }
    }
    if (!restored) {
        const char *fds_path = getenv("EOM_HVF_FDS");
        if (fds_path && *fds_path) {
            if (fd_table_import(g, fds_path)) {
                fprintf(stderr, "hvf: restore fd table\n");
                goto cleanup;
            }
            unsetenv("EOM_HVF_FDS");
        }
    }
    if (!restored) {
        const char *execfn = getenv("EOM_HVF_EXECFN");
        if (execfn && *execfn) {
            snprintf(g->execfn, sizeof(g->execfn), "%s", execfn);
            unsetenv("EOM_HVF_EXECFN");
        } else {
            snprintf(g->execfn, sizeof(g->execfn), "%s",
                     elf_override ? elf_override : argv[0]);
        }
        /* The guest runs with the launcher environment (minus the HVF
         * bookkeeping), like the native backend; without it LD_LIBRARY_PATH
         * and friends never reach the guest's own dynamic loader. */
        extern char **environ;
        int host_envc = 0;
        while (environ && environ[host_envc]) host_envc++;
        const char **guest_envp = calloc((size_t)host_envc + 1, sizeof(*guest_envp));
        int guest_envc = 0;
        if (!guest_envp) goto cleanup;
        for (int i = 0; i < host_envc; i++)
            if (strncmp(environ[i], "EOM_HVF_", 8))
                guest_envp[guest_envc++] = environ[i];
        int stack_rc = load_elf(g, elf_override ? elf_override : argv[0]) ||
                       build_stack(g, argc, argv, guest_envp, guest_envc);
        free(guest_envp);
        if (stack_rc)
            goto cleanup;
    }
    /* Mesmo CWD do nativo: o convidado enxerga "/" como a raiz do chroot. */
    if (root && *root) {
        cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (cwd < 0 || chdir(root)) {
            perror("hvf: chdir root");
            goto cleanup;
        }
    }
    setup_tables(g);
    CHECK(hv_vm_create(NULL)); vm = 1;
    /* Stage-1 descriptors enforce guest RX/RW permissions; stage-2 backs RAM. */
    CHECK(hv_vm_map(g->memory.ram, 0, RAM, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
    mapped = 1;
    CHECK(hv_vcpu_create(&vcpu, &info, NULL)); cpu = 1;
    g_main_vcpu = vcpu;
    SYS(SCTLR_EL1, SCTLR_RES1);
    SYS(TTBR0_EL1, L0);
    SYS(TCR_EL1, 16ULL | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
                  (1ULL << 23) | (2ULL << 30)); /* 48-bit VA, 4K TTBR0 */
    SYS(MAIR_EL1, 0xff);
    SYS(VBAR_EL1, VECTOR);
    SYS(CPACR_EL1, 3ULL << 20);
    if (restored) {
        for (int i = 0; i <= 30; i++)
            CHECK(hv_vcpu_set_reg(vcpu, (hv_reg_t)(HV_REG_X0 + i), checkpoint.x[i]));
        CHECK(hv_vcpu_set_reg(vcpu, HV_REG_FPCR, checkpoint.fpcr));
        CHECK(hv_vcpu_set_reg(vcpu, HV_REG_FPSR, checkpoint.fpsr));
        for (int i = 0; i < 32; i++) {
            hv_simd_fp_uchar16_t value;
            memcpy(&value, checkpoint.q[i], 16);
            CHECK(hv_vcpu_set_simd_fp_reg(
                vcpu, (hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0 + i), value));
        }
        SYS(SP_EL0, checkpoint.sp);
        SYS(ELR_EL1, checkpoint.pc);
        SYS(SPSR_EL1, checkpoint.cpsr);
        SYS(TPIDR_EL0, checkpoint.tpidr_el0);
        SYS(TPIDRRO_EL0, checkpoint.tpidrro_el0);
        SYS(SCTLR_EL1, SCTLR_RES1 | 1 | (1ULL << 2) | (1ULL << 12));
        REG(CPSR, 0x3c5);
        REG(PC, BOOT + 4); /* isb; eret para o ponto salvo */
        booted = 1;
    } else {
        SYS(SP_EL0, g->sp);
        SYS(ELR_EL1, g->start_pc);
        SYS(SPSR_EL1, 0);
        REG(CPSR, 0x3c5);
        REG(PC, BOOT);
    }
    rc = hvf_run_loop(g, vcpu, info, booted, 0);
    goto cleanup;
cleanup:
    g_running_vcpu = 0;
    {
    char **exec_argv = g->exec_argv, **exec_envp = g->exec_envp;
    int do_exec = g->exec_requested;
    if (cpu) hv_vcpu_destroy(vcpu);
    if (mapped) hv_vm_unmap(0, RAM);
    if (vm) hv_vm_destroy();
    munmap(g->memory.ram, RAM);
    if (cwd >= 0) { (void)fchdir(cwd); close(cwd); }
    if (session) eom_root_session_close();
    if (g->root >= 0) close(g->root);
    /* Num exec pendente os fds da tabela sao herdados pela nova imagem
     * (a tabela e reimportada); fecha-los aqui os perderia. */
    if (!do_exec) {
        hvf_fd_lock();
        for (int i = 0; i < HVF_FD_MAX; i++)
            if (g->descriptors.host[i] >= 0)
                hook_close_fd(g->descriptors.host[i]);
        hvf_fd_unlock();
    }
    free(g);
    g_engine_is_hvf = 0;
    if (do_exec) {
        execve(exec_argv[0], exec_argv, exec_envp);
        perror("hvf: execve");
        free(exec_argv);
        free(exec_envp);
        return 1;
    }
    }
    return rc;
}
