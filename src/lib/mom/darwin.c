#include "mom/darwin.h"

#include "mom/macho.h"
#include "mrc/log.h"

#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Darwin BSD syscall numbers, shared by ARM64 and the x86-64 base class. */
enum {
    MOM_SYS_exit = 1,
    MOM_SYS_fork = 2,
    MOM_SYS_read = 3,
    MOM_SYS_write = 4,
    MOM_SYS_open = 5,
    MOM_SYS_close = 6,
    MOM_SYS_unlink = 10,
    MOM_SYS_chdir = 12,
    MOM_SYS_getpid = 20,
    MOM_SYS_getuid = 24,
    MOM_SYS_geteuid = 25,
    MOM_SYS_access = 33,
    MOM_SYS_kill = 37,
    MOM_SYS_getppid = 39,
    MOM_SYS_execve = 59,
    MOM_SYS_mkdir = 136,
    MOM_SYS_rmdir = 137,
    MOM_SYS_sigprocmask = 48,
    MOM_SYS_munmap = 73,
    MOM_SYS_mprotect = 74,
    MOM_SYS_mmap = 197,
    MOM_SYS_lseek = 199,
    MOM_SYS_shared_region_check_np = 294,
    MOM_SYS_thread_selfid = 372,
    MOM_SYS_getentropy = 500,
    MOM_SYS_ulock_wait = 515,
    MOM_SYS_ulock_wake = 516,
    MOM_SYS_terminate_with_payload = 520,
    MOM_SYS_abort_with_payload = 521,
    MOM_SYS_ulock_wait2 = 544
};

#define MOM_BSD_CLASS 0x02000000u
#define MOM_MACH_CLASS 0x01000000u
#define MOM_CLASS_MASK 0xff000000u

struct mom_personality {
    uint32_t guest_cpu_type;
    int virtual_pid;
    uint64_t shared_cache_base;
    mom_fd_table_t *fds;
    mom_mach_space_t *mach_space;
    mom_range_check_fn check_range;
    mom_address_translate_fn translate_address;
    mom_range_register_fn register_range;
    mom_range_unregister_fn unregister_range;
    void *range_context;
};

typedef struct mom_mach_trap_entry {
    int64_t number;
    const char *name;
    int kern_result;
    void (*handler)(mom_personality_t *, const uint64_t args[8],
                    mom_syscall_result_t *);
} mom_mach_trap_entry_t;

static void mach_trap_port_allocate(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_port_destroy(mom_personality_t *p,
                                   const uint64_t args[8],
                                   mom_syscall_result_t *out);
static void mach_trap_port_deallocate(mom_personality_t *p,
                                      const uint64_t args[8],
                                      mom_syscall_result_t *out);
static void mach_trap_port_mod_refs(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_port_move_member(mom_personality_t *p,
                                       const uint64_t args[8],
                                       mom_syscall_result_t *out);
static void mach_trap_port_insert_right(mom_personality_t *p,
                                        const uint64_t args[8],
                                        mom_syscall_result_t *out);
static void mach_trap_port_destruct(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_vm_allocate(mom_personality_t *p,
                                  const uint64_t args[8],
                                  mom_syscall_result_t *out);
static void mach_trap_vm_deallocate(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_vm_protect(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out);
static void mach_trap_reply_port(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out);
static void mach_trap_thread_self(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out);
static void mach_trap_task_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out);
static void mach_trap_host_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out);
static void mach_trap_msg(mom_personality_t *p, const uint64_t args[8],
                          mom_syscall_result_t *out);

static const mom_mach_trap_entry_t g_mach_traps[] = {
    {-10, "mach_vm_allocate_trap", 0, mach_trap_vm_allocate},
    {-12, "mach_vm_deallocate_trap", 0, mach_trap_vm_deallocate},
    {-14, "mach_vm_protect_trap", 0, mach_trap_vm_protect},
    {-15, "mach_vm_map_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-16, "mach_port_allocate_trap", 0, mach_trap_port_allocate},
    {-17, "mach_port_destroy_trap", 0, mach_trap_port_destroy},
    {-18, "mach_port_deallocate_trap", 0, mach_trap_port_deallocate},
    {-19, "mach_port_mod_refs_trap", 0, mach_trap_port_mod_refs},
    {-20, "mach_port_move_member_trap", 0, mach_trap_port_move_member},
    {-21, "mach_port_insert_right_trap", 0, mach_trap_port_insert_right},
    {-22, "mach_port_insert_member_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-23, "mach_port_extract_member_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-24, "mach_port_construct_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-25, "mach_port_destruct_trap", 0, mach_trap_port_destruct},
    {-26, "mach_reply_port", 0, mach_trap_reply_port},
    {-27, "thread_self_trap", 0, mach_trap_thread_self},
    {-28, "task_self_trap", 0, mach_trap_task_self},
    {-29, "host_self_trap", 0, mach_trap_host_self},
    {-31, "mach_msg_trap", 0, mach_trap_msg},
    {-32, "mach_msg_overwrite_trap", 0, mach_trap_msg},
    {-33, "semaphore_signal_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-34, "semaphore_wait_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-35, "semaphore_timedwait_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-36, "semaphore_signal_all_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-37, "semaphore_wait_signal_trap", MOM_KERN_NOT_SUPPORTED, NULL},
};

static const struct {
    uint32_t number;
    const char *name;
} g_bsd_names[] = {
    {MOM_SYS_exit, "exit"},
    {MOM_SYS_fork, "fork"},
    {MOM_SYS_read, "read"},
    {MOM_SYS_write, "write"},
    {MOM_SYS_open, "open"},
    {MOM_SYS_close, "close"},
    {MOM_SYS_unlink, "unlink"},
    {MOM_SYS_chdir, "chdir"},
    {MOM_SYS_getpid, "getpid"},
    {MOM_SYS_getuid, "getuid"},
    {MOM_SYS_geteuid, "geteuid"},
    {MOM_SYS_access, "access"},
    {MOM_SYS_kill, "kill"},
    {MOM_SYS_getppid, "getppid"},
    {MOM_SYS_execve, "execve"},
    {MOM_SYS_mkdir, "mkdir"},
    {MOM_SYS_rmdir, "rmdir"},
    {MOM_SYS_sigprocmask, "sigprocmask"},
    {MOM_SYS_munmap, "munmap"},
    {MOM_SYS_mprotect, "mprotect"},
    {MOM_SYS_mmap, "mmap"},
    {MOM_SYS_lseek, "lseek"},
    {MOM_SYS_shared_region_check_np, "shared_region_check_np"},
    {MOM_SYS_thread_selfid, "thread_selfid"},
    {MOM_SYS_getentropy, "getentropy"},
    {MOM_SYS_ulock_wait, "__ulock_wait"},
    {MOM_SYS_ulock_wake, "__ulock_wake"},
    {MOM_SYS_terminate_with_payload, "terminate_with_payload"},
    {MOM_SYS_abort_with_payload, "abort_with_payload"},
    {MOM_SYS_ulock_wait2, "__ulock_wait2"},
};

const char *mom_mach_trap_name(int64_t trap) {
    for (size_t i = 0; i < sizeof(g_mach_traps) / sizeof(g_mach_traps[0]); i++)
        if (g_mach_traps[i].number == trap) return g_mach_traps[i].name;
    return "?";
}

static const char *bsd_name(uint32_t number) {
    for (size_t i = 0; i < sizeof(g_bsd_names) / sizeof(g_bsd_names[0]); i++)
        if (g_bsd_names[i].number == number) return g_bsd_names[i].name;
    return "?";
}

/* Splits a raw guest trap number into a BSD syscall or a canonical negative
 * Mach trap. Returns 0 for BSD, 1 for Mach, -1 for an unrepresentable value. */
static int normalize_number(uint32_t cpu, uint64_t raw, uint32_t *bsd,
                            int64_t *trap) {
    if (cpu == MOM_CPU_TYPE_X86_64) {
        uint32_t value = (uint32_t)raw;
        uint32_t class = value & MOM_CLASS_MASK;
        if (class == MOM_BSD_CLASS) {
            *bsd = value & ~MOM_CLASS_MASK;
            return 0;
        }
        if (class == MOM_MACH_CLASS) {
            *trap = -(int64_t)(value & ~MOM_CLASS_MASK);
            return 1;
        }
        *bsd = value;
        return 0;
    }
    if (cpu == MOM_CPU_TYPE_ARM64) {
        int32_t signed_value = (int32_t)raw;
        if (signed_value < 0) {
            *trap = signed_value;
            return 1;
        }
        *bsd = (uint32_t)signed_value;
        return 0;
    }
    if (cpu == MOM_CPU_TYPE_I386) {
        uint32_t value = (uint32_t)raw;
        uint32_t class = value & MOM_CLASS_MASK;
        if (class == MOM_BSD_CLASS) {
            *bsd = value & ~MOM_CLASS_MASK;
            return 0;
        }
        if (class == MOM_MACH_CLASS) {
            *trap = -(int64_t)(value & ~MOM_CLASS_MASK);
            return 1;
        }
        int32_t signed_value = (int32_t)value;
        if (signed_value < 0) {
            *trap = signed_value;
            return 1;
        }
        *bsd = value;
        return 0;
    }
    return -1;
}

const char *mom_bsd_syscall_name(uint32_t guest_cpu_type, uint64_t number) {
    uint32_t bsd = 0;
    int64_t trap = 0;
    int kind = normalize_number(guest_cpu_type, number, &bsd, &trap);
    if (kind == 1) return mom_mach_trap_name(trap);
    if (kind == 0) return bsd_name(bsd);
    return "?";
}

mrc_status_t mom_personality_create(const mom_personality_config_t *config,
                                    mom_personality_t **out) {
    if (!config || !out) return MRC_ERR_INVALID;
    *out = NULL;
    if (config->guest_cpu_type != MOM_CPU_TYPE_ARM64 &&
        config->guest_cpu_type != MOM_CPU_TYPE_X86_64 &&
        config->guest_cpu_type != MOM_CPU_TYPE_I386)
        return MRC_ERR_INVALID;
    mom_personality_t *personality = calloc(1, sizeof(*personality));
    if (!personality) return MRC_ERR_NOMEM;
    personality->guest_cpu_type = config->guest_cpu_type;
    personality->virtual_pid = config->virtual_pid > 0 ? config->virtual_pid
                                                       : (int)getpid();
    personality->shared_cache_base = config->shared_cache_base;
    personality->check_range = config->check_range;
    personality->translate_address = config->translate_address;
    personality->register_range = config->register_range;
    personality->unregister_range = config->unregister_range;
    personality->range_context = config->range_context;
    mrc_status_t status = mom_fd_table_create(config->install_stdio,
                                              &personality->fds);
    if (status != MRC_OK) {
        free(personality);
        return status;
    }
    status = mom_mach_space_create(&personality->mach_space);
    if (status != MRC_OK) {
        mom_fd_table_destroy(personality->fds);
        free(personality);
        return status;
    }
    *out = personality;
    return MRC_OK;
}

void mom_personality_destroy(mom_personality_t *personality) {
    if (!personality) return;
    mom_mach_space_destroy(personality->mach_space);
    mom_fd_table_destroy(personality->fds);
    free(personality);
}

mom_fd_table_t *mom_personality_fds(mom_personality_t *personality) {
    return personality ? personality->fds : NULL;
}

mom_mach_space_t *mom_personality_mach_space(mom_personality_t *personality) {
    return personality ? personality->mach_space : NULL;
}

static int guest_string(mom_personality_t *personality, uint64_t address,
                        char *out, size_t capacity) {
    if (!personality->check_range) return EFAULT;
    for (size_t i = 0; i < capacity; i++) {
        if (address > UINT64_MAX - i) return EFAULT;
        if (!personality->check_range(personality->range_context, address + i,
                                      1, 0))
            return EFAULT;
        uint64_t host = personality->translate_address
                            ? personality->translate_address(
                                  personality->range_context, address + i)
                            : address + i;
        char value = *(const char *)(uintptr_t)host;
        out[i] = value;
        if (!value) return 0;
    }
    return ENAMETOOLONG;
}

static uint64_t guest_host(mom_personality_t *personality, uint64_t address) {
    return personality->translate_address
               ? personality->translate_address(personality->range_context,
                                                address)
               : address;
}

static void result_error(mom_syscall_result_t *out, int error) {
    out->error = error;
    out->value = -1;
}

static void bsd_exit(mom_personality_t *p, const uint64_t args[8],
                     mom_syscall_result_t *out) {
    (void)p;
    out->exited = 1;
    out->exit_code = (int)(args[0] & 0xff);
    out->value = 0;
}

static void bsd_read(mom_personality_t *p, const uint64_t args[8],
                     mom_syscall_result_t *out) {
    int host = mom_fd_table_get(p->fds, (int)args[0]);
    if (host < 0) return result_error(out, EBADF);
    size_t count = (size_t)args[2];
    if (count && (!p->check_range ||
                  !p->check_range(p->range_context, args[1], count, 1)))
        return result_error(out, EFAULT);
    ssize_t got = read(host, (void *)(uintptr_t)guest_host(p, args[1]), count);
    if (got < 0) return result_error(out, errno);
    out->value = got;
}

static void bsd_write(mom_personality_t *p, const uint64_t args[8],
                      mom_syscall_result_t *out) {
    int host = mom_fd_table_get(p->fds, (int)args[0]);
    if (host < 0) return result_error(out, EBADF);
    size_t count = (size_t)args[2];
    if (count && (!p->check_range ||
                  !p->check_range(p->range_context, args[1], count, 0)))
        return result_error(out, EFAULT);
    ssize_t wrote = write(host, (const void *)(uintptr_t)guest_host(p, args[1]), count);
    if (wrote < 0) return result_error(out, errno);
    out->value = wrote;
}

static void bsd_open(mom_personality_t *p, const uint64_t args[8],
                     mom_syscall_result_t *out) {
    char path[PATH_MAX];
    int error = guest_string(p, args[0], path, sizeof(path));
    if (error) return result_error(out, error);
    int flags = (int)args[1];
    int host = open(path, flags, (mode_t)args[2]);
    if (host < 0) return result_error(out, errno);
    mom_fd_flags_t fd_flags = {
        .cloexec = (flags & O_CLOEXEC) != 0,
        .nonblock = (flags & O_NONBLOCK) != 0,
    };
    int guest = mom_fd_table_install(p->fds, host, &fd_flags);
    if (guest < 0) {
        int saved = errno;
        close(host);
        return result_error(out, saved);
    }
    out->value = guest;
}

static void bsd_close(mom_personality_t *p, const uint64_t args[8],
                      mom_syscall_result_t *out) {
    if (mom_fd_table_close(p->fds, (int)args[0]) < 0)
        return result_error(out, errno);
    out->value = 0;
}

static void bsd_getpid(mom_personality_t *p, const uint64_t args[8],
                       mom_syscall_result_t *out) {
    (void)args;
    out->value = p->virtual_pid;
}

static void bsd_lseek(mom_personality_t *p, const uint64_t args[8],
                      mom_syscall_result_t *out) {
    int host = mom_fd_table_get(p->fds, (int)args[0]);
    if (host < 0) return result_error(out, EBADF);
    off_t offset = lseek(host, (off_t)(int64_t)args[1], (int)args[2]);
    if (offset < 0) return result_error(out, errno);
    out->value = offset;
}

static void bsd_path1(mom_personality_t *p, const uint64_t args[8],
                      mom_syscall_result_t *out, int which) {
    char path[PATH_MAX];
    int error = guest_string(p, args[0], path, sizeof(path));
    if (error) return result_error(out, error);
    int rc = -1;
    switch (which) {
    case MOM_SYS_unlink: rc = unlink(path); break;
    case MOM_SYS_chdir: rc = chdir(path); break;
    case MOM_SYS_rmdir: rc = rmdir(path); break;
    default: break;
    }
    if (rc < 0) return result_error(out, errno);
    out->value = 0;
}

static void bsd_access(mom_personality_t *p, const uint64_t args[8],
                       mom_syscall_result_t *out) {
    char path[PATH_MAX];
    int error = guest_string(p, args[0], path, sizeof(path));
    if (error) return result_error(out, error);
    if (access(path, (int)args[1]) < 0) return result_error(out, errno);
    out->value = 0;
}

static void bsd_mkdir(mom_personality_t *p, const uint64_t args[8],
                      mom_syscall_result_t *out) {
    char path[PATH_MAX];
    int error = guest_string(p, args[0], path, sizeof(path));
    if (error) return result_error(out, error);
    if (mkdir(path, (mode_t)args[1]) < 0) return result_error(out, errno);
    out->value = 0;
}

static int guest_range(mom_personality_t *p, uint64_t address, size_t size,
                       int write);

static void log_guest_bytes(mom_personality_t *p, uint64_t address,
                            uint64_t length, const char *tag) {
    if (!length || length > 1024) return;
    if (!p->check_range ||
        !p->check_range(p->range_context, address, (size_t)length, 0))
        return;
    const char *text = (const char *)(uintptr_t)guest_host(p, address);
    MRC_LOGE("darwin", "%s: %.*s", tag, (int)length, text);
}

static void bsd_shared_region_check_np(mom_personality_t *p,
                                        const uint64_t args[8],
                                        mom_syscall_result_t *out) {
    if (!guest_range(p, args[0], sizeof(uint64_t), 1))
        return result_error(out, EFAULT);
    *(uint64_t *)(uintptr_t)guest_host(p, args[0]) = p->shared_cache_base;
    out->value = 0;
}

static void bsd_getentropy(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
    if (args[1] > 256) return result_error(out, EIO);
    if (args[1] &&
        !guest_range(p, args[0], (size_t)args[1], 1))
        return result_error(out, EFAULT);
    if (args[1])
        arc4random_buf((void *)(uintptr_t)guest_host(p, args[0]),
                       (size_t)args[1]);
    out->value = 0;
}

static void bsd_sigprocmask(mom_personality_t *p, const uint64_t args[8],
                            mom_syscall_result_t *out) {
    uint32_t *set = NULL;
    uint32_t *old_set = NULL;
    if (args[1]) {
        if (!guest_range(p, args[1], sizeof(uint32_t), 0))
            return result_error(out, EFAULT);
        set = (uint32_t *)(uintptr_t)guest_host(p, args[1]);
    }
    if (args[2]) {
        if (!guest_range(p, args[2], sizeof(uint32_t), 1))
            return result_error(out, EFAULT);
        old_set = (uint32_t *)(uintptr_t)guest_host(p, args[2]);
    }
    int error = pthread_sigmask((int)args[0], (const sigset_t *)set,
                                (sigset_t *)old_set);
    if (error) return result_error(out, error);
    out->value = 0;
}

/* Darwin ulock operations (XNU bsd/sys/ulock.h). */
#define MOM_UL_COMPARE_AND_WAIT            1
#define MOM_UL_UNFAIR_LOCK                 2
#define MOM_UL_COMPARE_AND_WAIT_SHARED     3
#define MOM_UL_UNFAIR_LOCK64_SHARED        4
#define MOM_UL_COMPARE_AND_WAIT64          5
#define MOM_UL_COMPARE_AND_WAIT64_SHARED   6
#define MOM_ULF_WAKE_ALL                   0x00000100u
#define MOM_ULF_WAKE_THREAD                0x00000200u
#define MOM_ULF_WAKE_ALLOW_NON_OWNER       0x00000400u
#define MOM_ULF_WAIT_WORKQ_DATA_CONTENTION 0x00010000u
#define MOM_ULF_WAIT_CANCEL_POINT          0x00020000u
#define MOM_ULF_WAIT_ADAPTIVE_SPIN         0x00040000u
#define MOM_ULF_NO_ERRNO                   0x01000000u

/* Host ulock syscalls (same numbers on Darwin). */
#ifndef SYS_ulock_wait
#define SYS_ulock_wait 515
#endif
#ifndef SYS_ulock_wake
#define SYS_ulock_wake 516
#endif
#ifndef SYS_ulock_wait2
#define SYS_ulock_wait2 544
#endif

static void bsd_ulock_wait(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
    uint32_t operation = (uint32_t)args[0];
    uint64_t addr = args[1];
    uint64_t value = args[2];
    uint32_t timeout = (uint32_t)args[3];
    if (getenv("MOM_DEBUG"))
        fprintf(stderr, "[mom] ulock_wait op=%#x addr=%#llx value=%#llx timeout=%u\n",
                operation, (unsigned long long)addr,
                (unsigned long long)value, timeout);
    if (p->check_range && !p->check_range(p->range_context, addr, 8, 0))
        return result_error(out, EFAULT);
    void *host_addr = (void *)(uintptr_t)guest_host(p, addr);
    errno = 0;
    long rc = syscall(SYS_ulock_wait, operation, host_addr, value, timeout);
    if (operation & MOM_ULF_NO_ERRNO) {
        /* Kernel returns -errno as value; no BSD errno/CF convention. */
        out->error = 0;
        out->value = (int64_t)rc;
        return;
    }
    if (rc == -1) return result_error(out, errno ? errno : EFAULT);
    out->value = rc;
}

static void bsd_ulock_wake(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
    uint32_t operation = (uint32_t)args[0];
    uint64_t addr = args[1];
    uint64_t wake_value = args[2];
    if (getenv("MOM_DEBUG"))
        fprintf(stderr, "[mom] ulock_wake op=%#x addr=%#llx value=%#llx\n",
                operation, (unsigned long long)addr,
                (unsigned long long)wake_value);
    if (p->check_range && !p->check_range(p->range_context, addr, 8, 0))
        return result_error(out, EFAULT);
    void *host_addr = (void *)(uintptr_t)guest_host(p, addr);
    errno = 0;
    long rc = syscall(SYS_ulock_wake, operation, host_addr, wake_value);
    if (operation & MOM_ULF_NO_ERRNO) {
        out->error = 0;
        out->value = (int64_t)rc;
        return;
    }
    if (rc == -1) return result_error(out, errno ? errno : EFAULT);
    out->value = rc;
}

static void bsd_ulock_wait2(mom_personality_t *p, const uint64_t args[8],
                            mom_syscall_result_t *out) {
    uint32_t operation = (uint32_t)args[0];
    uint64_t addr = args[1];
    uint64_t value = args[2];
    uint64_t timeout = args[3];
    uint64_t value2 = args[4];
    if (p->check_range && !p->check_range(p->range_context, addr, 8, 0))
        return result_error(out, EFAULT);
    void *host_addr = (void *)(uintptr_t)guest_host(p, addr);
    errno = 0;
    long rc = syscall(SYS_ulock_wait2, operation, host_addr, value, timeout,
                      value2);
    if (operation & MOM_ULF_NO_ERRNO) {
        out->error = 0;
        out->value = (int64_t)rc;
        return;
    }
    if (rc == -1) return result_error(out, errno ? errno : EFAULT);
    out->value = rc;
}

static void bsd_terminate(mom_personality_t *p, const uint64_t args[8],
                          mom_syscall_result_t *out, int aborting) {
    uint64_t namespace_id, reason_code, payload, payload_size, reason, flags;
    if (aborting) {
        /* abort_with_payload(namespace, code, payload, size, reason, flags) */
        namespace_id = args[0];
        reason_code = args[1];
        payload = args[2];
        payload_size = args[3];
        reason = args[4];
        flags = args[5];
    } else {
        /* terminate_with_payload(pid, namespace, code, payload, size,
         *                        reason, flags) */
        namespace_id = args[1];
        reason_code = args[2];
        payload = args[3];
        payload_size = args[4];
        reason = args[5];
        flags = args[6];
    }
    char text[256] = "";
    if (reason) (void)guest_string(p, reason, text, sizeof(text));
    MRC_LOGE("darwin",
             "%s ns=%llu code=%#llx payload=%#llx+%#llx reason='%s' flags=%#llx",
             aborting ? "abort_with_payload" : "terminate_with_payload",
             (unsigned long long)namespace_id,
             (unsigned long long)reason_code, (unsigned long long)payload,
             (unsigned long long)payload_size, text,
             (unsigned long long)flags);
    out->exited = 1;
    out->exit_code = 134;
    out->value = 0;
}

static void bsd_mmap(mom_personality_t *p, const uint64_t args[8],
                     mom_syscall_result_t *out) {
    uint64_t address = args[0];
    size_t length = (size_t)args[1];
    int prot = (int)args[2];
    int flags = (int)args[3];
    int guest_fd = (int)args[4];
    int64_t offset = (int64_t)args[5];
    if (!length) return result_error(out, EINVAL);
    int host_fd = -1;
    if (!(flags & MAP_ANON)) {
        host_fd = mom_fd_table_get(p->fds, guest_fd);
        if (host_fd < 0) return result_error(out, EBADF);
    }
    /* Never pass MAP_FIXED to the host: it would clobber MOM's own mappings.
     * A hint plus an exact-result check gives the same contract safely. */
    int host_flags = flags & ~MAP_FIXED;
    void *mapped = mmap((void *)(uintptr_t)address, length, prot, host_flags,
                        host_fd, (off_t)offset);
    if (mapped == MAP_FAILED) return result_error(out, errno);
    if ((flags & MAP_FIXED) && address &&
        (uint64_t)(uintptr_t)mapped != address) {
        munmap(mapped, length);
        return result_error(out, ENOMEM);
    }
    if (p->register_range)
        (void)p->register_range(p->range_context,
                                (uint64_t)(uintptr_t)mapped, length,
                                (uint32_t)prot);
    out->value = (uint64_t)(uintptr_t)mapped;
}

static void bsd_munmap(mom_personality_t *p, const uint64_t args[8],
                       mom_syscall_result_t *out) {
    if (munmap((void *)(uintptr_t)args[0], (size_t)args[1]) != 0)
        return result_error(out, errno);
    if (p->unregister_range)
        p->unregister_range(p->range_context, args[0], args[1]);
    out->value = 0;
}

static void bsd_mprotect(mom_personality_t *p, const uint64_t args[8],
                         mom_syscall_result_t *out) {
    uint64_t address = args[0];
    uint64_t length = args[1];
    int prot = (int)args[2];
    if (mprotect((void *)(uintptr_t)address, (size_t)length, prot) != 0)
        return result_error(out, errno);
    if (p->unregister_range) p->unregister_range(p->range_context, address, length);
    if (p->register_range)
        (void)p->register_range(p->range_context, address, length,
                                (uint32_t)prot);
    out->value = 0;
}

void mom_personality_bsd_syscall(mom_personality_t *p, uint32_t number,
                                 const uint64_t args[8],
                                 mom_syscall_result_t *out) {
    out->is_mach = 0;
    switch (number) {
    case MOM_SYS_exit: return bsd_exit(p, args, out);
    case MOM_SYS_read: return bsd_read(p, args, out);
    case MOM_SYS_write: return bsd_write(p, args, out);
    case MOM_SYS_open: return bsd_open(p, args, out);
    case MOM_SYS_close: return bsd_close(p, args, out);
    case MOM_SYS_lseek: return bsd_lseek(p, args, out);
    case MOM_SYS_access: return bsd_access(p, args, out);
    case MOM_SYS_mkdir: return bsd_mkdir(p, args, out);
    case MOM_SYS_unlink:
    case MOM_SYS_chdir:
    case MOM_SYS_rmdir:
        return bsd_path1(p, args, out, (int)number);
    case MOM_SYS_getpid: return bsd_getpid(p, args, out);
    case MOM_SYS_getuid: out->value = getuid(); return;
    case MOM_SYS_geteuid: out->value = geteuid(); return;
    case MOM_SYS_getppid: out->value = getppid(); return;
    case MOM_SYS_shared_region_check_np:
        return bsd_shared_region_check_np(p, args, out);
    case MOM_SYS_getentropy: return bsd_getentropy(p, args, out);
    case MOM_SYS_ulock_wait: return bsd_ulock_wait(p, args, out);
    case MOM_SYS_ulock_wake: return bsd_ulock_wake(p, args, out);
    case MOM_SYS_ulock_wait2: return bsd_ulock_wait2(p, args, out);
    case MOM_SYS_thread_selfid:
        /* Opaque unique id, not a host pointer (XNU returns a thread id). */
        out->value = (uint64_t)(uint32_t)getpid();
        return;
    case MOM_SYS_fork:
    case MOM_SYS_execve:
    case MOM_SYS_kill:
    case MOM_SYS_sigprocmask: return bsd_sigprocmask(p, args, out);
    case MOM_SYS_abort_with_payload:
    case MOM_SYS_terminate_with_payload:
        return bsd_terminate(p, args, out,
                             number == MOM_SYS_abort_with_payload);
    case MOM_SYS_mmap: return bsd_mmap(p, args, out);
    case MOM_SYS_munmap: return bsd_munmap(p, args, out);
    case MOM_SYS_mprotect: return bsd_mprotect(p, args, out);
    default:
        return result_error(out, ENOSYS);
    }
}

static int guest_range(mom_personality_t *p, uint64_t address, size_t size,
                       int write) {
    return p->check_range &&
           p->check_range(p->range_context, address, size, write);
}

static void mach_trap_port_allocate(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out) {
    if (!guest_range(p, args[2], sizeof(uint32_t), 1)) {
        out->value = MOM_KERN_INVALID_ARGUMENT;
        return;
    }
    uint32_t right = mom_mach_right_from_guest((uint32_t)args[1]);
    uint32_t name = mom_mach_port_allocate(p->mach_space, right);
    if (!name) {
        out->value = MOM_KERN_NO_SPACE;
        return;
    }
    *(uint32_t *)(uintptr_t)guest_host(p, args[2]) = name;
    out->value = MOM_KERN_SUCCESS;
}

static void mach_trap_port_destroy(mom_personality_t *p,
                                   const uint64_t args[8],
                                   mom_syscall_result_t *out) {
    out->value = (int)mom_mach_port_destruct(p->mach_space, (uint32_t)args[1], 0,
                                            MOM_MACH_RIGHT_RECEIVE);
}

static void mach_trap_port_deallocate(mom_personality_t *p,
                                      const uint64_t args[8],
                                      mom_syscall_result_t *out) {
    uint32_t right = mom_mach_right_from_guest((uint32_t)args[2]);
    out->value = (int)mom_mach_port_deallocate(p->mach_space, (uint32_t)args[1],
                                              right);
}

static void mach_trap_port_mod_refs(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out) {
    uint32_t right = mom_mach_right_from_guest((uint32_t)args[2]);
    out->value = (int)mom_mach_port_mod_refs(p->mach_space, (uint32_t)args[1],
                                            right, (int)(int32_t)args[3]);
}

static void mach_trap_port_move_member(mom_personality_t *p,
                                       const uint64_t args[8],
                                       mom_syscall_result_t *out) {
    out->value = (int)mom_mach_port_move_member(
        p->mach_space, (uint32_t)args[1], (uint32_t)args[2]);
}

static void mach_trap_port_insert_right(mom_personality_t *p,
                                        const uint64_t args[8],
                                        mom_syscall_result_t *out) {
    uint32_t right = mom_mach_right_from_guest((uint32_t)args[2]);
    out->value = (int)mom_mach_port_insert_right(p->mach_space,
                                                (uint32_t)args[1], right);
}

static void mach_trap_port_destruct(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out) {
    uint32_t right = mom_mach_right_from_guest((uint32_t)args[3]);
    out->value = (int)mom_mach_port_destruct(p->mach_space, (uint32_t)args[1],
                                            (int)(int32_t)args[2], right);
}

static void mach_trap_reply_port(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out) {
    (void)args;
    out->value = mom_mach_reply_port(p->mach_space);
}

static void mach_trap_thread_self(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out) {
    (void)args;
    out->value = mom_mach_thread_self(p->mach_space);
}

static void mach_trap_task_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out) {
    (void)args;
    out->value = mom_mach_task_self(p->mach_space);
}

static void mach_trap_host_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out) {
    (void)args;
    out->value = mom_mach_host_self(p->mach_space);
}

static void mach_trap_msg(mom_personality_t *p, const uint64_t args[8],
                          mom_syscall_result_t *out) {
    uint64_t message = args[0];
    uint32_t options = (uint32_t)args[1];
    size_t send_size = (size_t)args[2];
    size_t receive_size = (size_t)args[3];
    uint32_t receive_name = (uint32_t)args[4];

    if ((options & MOM_MACH_SEND_MSG) &&
        (send_size < sizeof(mom_mach_msg_header_t) ||
         send_size > MOM_MACH_MESSAGE_MAX ||
         !guest_range(p, message, send_size, 0))) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
    }
    if ((options & MOM_MACH_RCV_MSG) &&
        (receive_size < sizeof(mom_mach_msg_header_t) ||
         receive_size > MOM_MACH_MESSAGE_MAX ||
         !guest_range(p, message, receive_size, 1))) {
        out->value = MOM_MACH_RCV_INVALID_DATA;
        return;
    }

    uint8_t local[MOM_MACH_MESSAGE_MAX];
    if (options & MOM_MACH_SEND_MSG)
        memcpy(local, (const void *)(uintptr_t)guest_host(p, message), send_size);
    else
        memset(local, 0, sizeof(mom_mach_msg_header_t));

    if (options & MOM_MACH_SEND_MSG) {
        int result = mom_mach_msg_send(p->mach_space, local, send_size);
        if (result != MOM_MACH_MSG_SUCCESS) {
            out->value = result;
            return;
        }
    }
    if (options & MOM_MACH_RCV_MSG) {
        size_t received = 0;
        int result = mom_mach_msg_receive(p->mach_space, receive_name, local,
                                          receive_size, &received, options);
        size_t copy = received < receive_size ? received : receive_size;
        if (copy) memcpy((void *)(uintptr_t)guest_host(p, message), local, copy);
        out->value = result;
        return;
    }
    out->value = MOM_MACH_MSG_SUCCESS;
}

static void mach_trap_vm_allocate(mom_personality_t *p,
                                  const uint64_t args[8],
                                  mom_syscall_result_t *out) {
    if (p->guest_cpu_type == MOM_CPU_TYPE_I386) {
        out->value = MOM_KERN_NOT_SUPPORTED;
        return;
    }
    if (!guest_range(p, args[1], sizeof(uint64_t), 1)) {
        out->value = MOM_KERN_INVALID_ARGUMENT;
        return;
    }
    uint64_t size = args[2];
    if (!size) {
        out->value = MOM_KERN_INVALID_ARGUMENT;
        return;
    }
    uint64_t page = (uint64_t)getpagesize();
    size = (size + page - 1) & ~(page - 1);
    uint64_t *address_out = (uint64_t *)(uintptr_t)guest_host(p, args[1]);
    uint64_t requested = *address_out;
    int anywhere = ((int)args[3] & 1) != 0;
    void *hint = anywhere ? NULL : (void *)(uintptr_t)requested;
    void *mapped = mmap(hint, (size_t)size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped == MAP_FAILED) {
        out->value = MOM_KERN_NO_SPACE;
        return;
    }
    if (!anywhere && (uint64_t)(uintptr_t)mapped != requested) {
        munmap(mapped, (size_t)size);
        out->value = MOM_KERN_NO_SPACE;
        return;
    }
    MRC_LOGD("vm", "allocate %#llx size=%#llx flags=%d -> %#llx",
             (unsigned long long)requested, (unsigned long long)size, anywhere,
             (unsigned long long)(uintptr_t)mapped);
    *address_out = (uint64_t)(uintptr_t)mapped;
    out->value = MOM_KERN_SUCCESS;
}

static void mach_trap_vm_deallocate(mom_personality_t *p,
                                    const uint64_t args[8],
                                    mom_syscall_result_t *out) {
    uint64_t address = args[1];
    uint64_t size = args[2];
    if (!address || !size) {
        out->value = MOM_KERN_INVALID_ARGUMENT;
        return;
    }
    uint64_t page = (uint64_t)getpagesize();
    size = (size + page - 1) & ~(page - 1);
    MRC_LOGD("vm", "deallocate %#llx size=%#llx",
             (unsigned long long)address, (unsigned long long)size);
    out->value = munmap((void *)(uintptr_t)address, (size_t)size) == 0
                     ? MOM_KERN_SUCCESS
                     : MOM_KERN_INVALID_ARGUMENT;
}

static void mach_trap_vm_protect(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out) {
    (void)p;
    uint64_t address = args[1];
    uint64_t size = args[2];
    uint32_t prot = (uint32_t)args[4] & 7;
    int host = 0;
    if (prot & 1) host |= PROT_READ;
    if (prot & 2) host |= PROT_WRITE;
    if (prot & 4) host |= PROT_EXEC;
    out->value = mprotect((void *)(uintptr_t)address, (size_t)size, host) == 0
                     ? MOM_KERN_SUCCESS
                     : MOM_KERN_INVALID_ARGUMENT;
}

void mom_personality_mach_trap(mom_personality_t *p, int64_t trap,
                               const uint64_t args[8],
                               mom_syscall_result_t *out) {
    out->is_mach = 1;
    out->value = MOM_KERN_INVALID_ARGUMENT;
    for (size_t i = 0; i < sizeof(g_mach_traps) / sizeof(g_mach_traps[0]); i++) {
        if (g_mach_traps[i].number != trap) continue;
        if (g_mach_traps[i].handler)
            g_mach_traps[i].handler(p, args, out);
        else
            out->value = g_mach_traps[i].kern_result;
        return;
    }
}

void mom_personality_dispatch(mom_personality_t *personality, uint64_t number,
                              const uint64_t args[8],
                              mom_syscall_result_t *out) {
    if (!personality || !out) return;
    memset(out, 0, sizeof(*out));
    uint32_t bsd = 0;
    int64_t trap = 0;
    int kind = normalize_number(personality->guest_cpu_type, number, &bsd, &trap);
    if (kind == 1) mom_personality_mach_trap(personality, trap, args, out);
    else if (kind == 0) mom_personality_bsd_syscall(personality, bsd, args, out);
    else {
        out->is_mach = 0;
        out->error = ENOSYS;
        out->value = -1;
    }
}
