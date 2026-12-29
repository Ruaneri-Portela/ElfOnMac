#include "mom/darwin.h"

#include "mom/macho.h"
#include "mrc/log.h"

#include <mach/host_info.h>
#include <mach/mach.h>
#include <mach/vm_prot.h>
#include <mach/vm_statistics.h>
#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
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
  MOM_SYS_sysctl = 202,
  MOM_SYS_shared_region_check_np = 294,
  MOM_SYS___pthread_sigmask = 329,
  MOM_SYS_bsdthread_register = 366,
  MOM_SYS_thread_selfid = 372,
  MOM_SYS_bsdthread_ctl = 478,
  MOM_SYS_getentropy = 500,
  MOM_SYS_ulock_wait = 515,
  MOM_SYS_ulock_wake = 516,
  MOM_SYS_terminate_with_payload = 520,
  MOM_SYS_abort_with_payload = 521,
  MOM_SYS_ulock_wait2 = 544
};

#define MOM_MACH_TASK_RESTARTABLE_RANGES_REGISTER 8000
#define MOM_MACH_TASK_RESTARTABLE_RANGES_SYNCHRONIZE 8001

#define MOM_BSD_CLASS 0x02000000u
#define MOM_MACH_CLASS 0x01000000u
#define MOM_CLASS_MASK 0xff000000u

struct mom_personality {
  uint32_t guest_cpu_type;
  int virtual_pid;
  uint64_t shared_cache_base;
  uint64_t guest_stack_top;
  uint64_t bsdthread_start;
  uint64_t bsdthread_wqthread;
  uint64_t bsdthread_stack_hint;
  uint64_t bsdthread_targetconc;
  uint32_t bsdthread_flags;
  uint32_t bsdthread_dispatchqueue_offset;
  uint32_t bsdthread_tsd_offset;
  int bsdthread_registered;
  uint32_t clock_service_ports[2];
  uint32_t semaphore_ports[MOM_MACH_PORT_LIMIT];
  int32_t semaphore_values[MOM_MACH_PORT_LIMIT];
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
  void (*handler)(mom_personality_t *, const uint64_t args[8], mom_syscall_result_t *);
} mom_mach_trap_entry_t;

static void mach_trap_port_allocate(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_port_destroy(mom_personality_t *p, const uint64_t args[8],
                                   mom_syscall_result_t *out);
static void mach_trap_port_deallocate(mom_personality_t *p, const uint64_t args[8],
                                      mom_syscall_result_t *out);
static void mach_trap_port_mod_refs(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_port_move_member(mom_personality_t *p, const uint64_t args[8],
                                       mom_syscall_result_t *out);
static void mach_trap_port_insert_right(mom_personality_t *p, const uint64_t args[8],
                                        mom_syscall_result_t *out);
static void mach_trap_port_construct(mom_personality_t *p,
                                     const uint64_t args[8],
                                     mom_syscall_result_t *out);
static void mach_trap_port_destruct(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_vm_allocate(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out);
static void mach_trap_vm_deallocate(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out);
static void mach_trap_vm_protect(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out);
static void mach_trap_vm_map(mom_personality_t *p, const uint64_t args[8],
                             mom_syscall_result_t *out);
static void mach_trap_reply_port(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out);
static void mach_trap_thread_self(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out);
static void mach_trap_task_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out);
static void mach_trap_host_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out);
static void mach_trap_msg(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out);
static void mach_trap_msg2(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out);

static const mom_mach_trap_entry_t g_mach_traps[] = {
    {-10, "mach_vm_allocate_trap", 0, mach_trap_vm_allocate},
    {-12, "mach_vm_deallocate_trap", 0, mach_trap_vm_deallocate},
    {-14, "mach_vm_protect_trap", 0, mach_trap_vm_protect},
    {-15, "mach_vm_map_trap", 0, mach_trap_vm_map},
    {-16, "mach_port_allocate_trap", 0, mach_trap_port_allocate},
    {-17, "mach_port_destroy_trap", 0, mach_trap_port_destroy},
    {-18, "mach_port_deallocate_trap", 0, mach_trap_port_deallocate},
    {-19, "mach_port_mod_refs_trap", 0, mach_trap_port_mod_refs},
    {-20, "mach_port_move_member_trap", 0, mach_trap_port_move_member},
    {-21, "mach_port_insert_right_trap", 0, mach_trap_port_insert_right},
    {-22, "mach_port_insert_member_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-23, "mach_port_extract_member_trap", MOM_KERN_NOT_SUPPORTED, NULL},
    {-24, "mach_port_construct_trap", 0, mach_trap_port_construct},
    {-25, "mach_port_destruct_trap", 0, mach_trap_port_destruct},
    {-26, "mach_reply_port", 0, mach_trap_reply_port},
    {-27, "thread_self_trap", 0, mach_trap_thread_self},
    {-28, "task_self_trap", 0, mach_trap_task_self},
    {-29, "host_self_trap", 0, mach_trap_host_self},
    {-31, "mach_msg_trap", 0, mach_trap_msg},
    {-32, "mach_msg_overwrite_trap", 0, mach_trap_msg},
    {-47, "mach_msg2_trap", 0, mach_trap_msg2},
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
    {MOM_SYS___pthread_sigmask, "__pthread_sigmask"},
    {MOM_SYS_sysctl, "sysctl"},
    {MOM_SYS_munmap, "munmap"},
    {MOM_SYS_mprotect, "mprotect"},
    {MOM_SYS_mmap, "mmap"},
    {MOM_SYS_lseek, "lseek"},
    {MOM_SYS_shared_region_check_np, "shared_region_check_np"},
    {MOM_SYS_bsdthread_register, "bsdthread_register"},
    {MOM_SYS_bsdthread_ctl, "bsdthread_ctl"},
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
    if (g_mach_traps[i].number == trap)
      return g_mach_traps[i].name;
  return "?";
}

static const char *bsd_name(uint32_t number) {
  for (size_t i = 0; i < sizeof(g_bsd_names) / sizeof(g_bsd_names[0]); i++)
    if (g_bsd_names[i].number == number)
      return g_bsd_names[i].name;
  return "?";
}

/* Splits a raw guest trap number into a BSD syscall or a canonical negative
 * Mach trap. Returns 0 for BSD, 1 for Mach, -1 for an unrepresentable value. */
static int normalize_number(uint32_t cpu, uint64_t raw, uint32_t *bsd, int64_t *trap) {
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
  if (cpu == MOM_CPU_TYPE_ARM64 || cpu == MOM_CPU_TYPE_POWERPC || cpu == MOM_CPU_TYPE_POWERPC64) {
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
  if (kind == 1)
    return mom_mach_trap_name(trap);
  if (kind == 0)
    return bsd_name(bsd);
  return "?";
}

mrc_status_t mom_personality_create(const mom_personality_config_t *config,
                                    mom_personality_t **out) {
  if (!config || !out)
    return MRC_ERR_INVALID;
  *out = NULL;
  if (config->guest_cpu_type != MOM_CPU_TYPE_ARM64 &&
      config->guest_cpu_type != MOM_CPU_TYPE_X86_64 &&
      config->guest_cpu_type != MOM_CPU_TYPE_I386 && config->guest_cpu_type != MOM_CPU_TYPE_POWERPC &&
      config->guest_cpu_type != MOM_CPU_TYPE_POWERPC64)
    return MRC_ERR_INVALID;
  mom_personality_t *personality = calloc(1, sizeof(*personality));
  if (!personality)
    return MRC_ERR_NOMEM;
  personality->guest_cpu_type = config->guest_cpu_type;
  personality->virtual_pid = config->virtual_pid > 0 ? config->virtual_pid : (int)getpid();
  personality->shared_cache_base = config->shared_cache_base;
  personality->guest_stack_top = config->guest_stack_top;
  personality->check_range = config->check_range;
  personality->translate_address = config->translate_address;
  personality->register_range = config->register_range;
  personality->unregister_range = config->unregister_range;
  personality->range_context = config->range_context;
  mrc_status_t status = mom_fd_table_create(config->install_stdio, &personality->fds);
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
  if (!personality)
    return;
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

static int guest_string(mom_personality_t *personality, uint64_t address, char *out,
                        size_t capacity) {
  if (!personality->check_range)
    return EFAULT;
  for (size_t i = 0; i < capacity; i++) {
    if (address > UINT64_MAX - i)
      return EFAULT;
    if (!personality->check_range(personality->range_context, address + i, 1, 0))
      return EFAULT;
    uint64_t host = personality->translate_address
                        ? personality->translate_address(personality->range_context, address + i)
                        : address + i;
    char value = *(const char *)(uintptr_t)host;
    out[i] = value;
    if (!value)
      return 0;
  }
  return ENAMETOOLONG;
}

static uint64_t guest_host(mom_personality_t *personality, uint64_t address) {
  return personality->translate_address
             ? personality->translate_address(personality->range_context, address)
             : address;
}

static void result_error(mom_syscall_result_t *out, int error) {
  out->error = error;
  out->value = -1;
}

static void bsd_exit(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  (void)p;
  out->exited = 1;
  out->exit_code = (int)(args[0] & 0xff);
  out->value = 0;
}

static void bsd_read(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  int host = mom_fd_table_get(p->fds, (int)args[0]);
  if (host < 0)
    return result_error(out, EBADF);
  size_t count = (size_t)args[2];
  if (count && (!p->check_range || !p->check_range(p->range_context, args[1], count, 1)))
    return result_error(out, EFAULT);
  ssize_t got = read(host, (void *)(uintptr_t)guest_host(p, args[1]), count);
  if (got < 0)
    return result_error(out, errno);
  out->value = got;
}

static void bsd_write(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  int host = mom_fd_table_get(p->fds, (int)args[0]);
  if (host < 0)
    return result_error(out, EBADF);
  size_t count = (size_t)args[2];
  if (count && (!p->check_range || !p->check_range(p->range_context, args[1], count, 0)))
    return result_error(out, EFAULT);
  ssize_t wrote = write(host, (const void *)(uintptr_t)guest_host(p, args[1]), count);
  if (wrote < 0)
    return result_error(out, errno);
  out->value = wrote;
}

static void bsd_open(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  char path[PATH_MAX];
  int error = guest_string(p, args[0], path, sizeof(path));
  if (error)
    return result_error(out, error);
  int flags = (int)args[1];
  int host = open(path, flags, (mode_t)args[2]);
  if (host < 0)
    return result_error(out, errno);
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

static void bsd_close(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  if (mom_fd_table_close(p->fds, (int)args[0]) < 0)
    return result_error(out, errno);
  out->value = 0;
}

static void bsd_getpid(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  (void)args;
  out->value = p->virtual_pid;
}

static void bsd_lseek(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  int host = mom_fd_table_get(p->fds, (int)args[0]);
  if (host < 0)
    return result_error(out, EBADF);
  off_t offset = lseek(host, (off_t)(int64_t)args[1], (int)args[2]);
  if (offset < 0)
    return result_error(out, errno);
  out->value = offset;
}

static void bsd_path1(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out,
                      int which) {
  char path[PATH_MAX];
  int error = guest_string(p, args[0], path, sizeof(path));
  if (error)
    return result_error(out, error);
  int rc = -1;
  switch (which) {
  case MOM_SYS_unlink:
    rc = unlink(path);
    break;
  case MOM_SYS_chdir:
    rc = chdir(path);
    break;
  case MOM_SYS_rmdir:
    rc = rmdir(path);
    break;
  default:
    break;
  }
  if (rc < 0)
    return result_error(out, errno);
  out->value = 0;
}

static void bsd_access(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  char path[PATH_MAX];
  int error = guest_string(p, args[0], path, sizeof(path));
  if (error)
    return result_error(out, error);
  if (access(path, (int)args[1]) < 0)
    return result_error(out, errno);
  out->value = 0;
}

static void bsd_mkdir(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  char path[PATH_MAX];
  int error = guest_string(p, args[0], path, sizeof(path));
  if (error)
    return result_error(out, error);
  if (mkdir(path, (mode_t)args[1]) < 0)
    return result_error(out, errno);
  out->value = 0;
}

static int guest_range(mom_personality_t *p, uint64_t address, size_t size, int write);

static void log_guest_bytes(mom_personality_t *p, uint64_t address, uint64_t length,
                            const char *tag) {
  if (!length || length > 1024)
    return;
  if (!p->check_range || !p->check_range(p->range_context, address, (size_t)length, 0))
    return;
  const char *text = (const char *)(uintptr_t)guest_host(p, address);
  MRC_LOGE("darwin", "%s: %.*s", tag, (int)length, text);
}

static void bsd_shared_region_check_np(mom_personality_t *p, const uint64_t args[8],
                                       mom_syscall_result_t *out) {
  if (!guest_range(p, args[0], sizeof(uint64_t), 1))
    return result_error(out, EFAULT);
  *(uint64_t *)(uintptr_t)guest_host(p, args[0]) = p->shared_cache_base;
  out->value = 0;
}

static void bsd_getentropy(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
  if (args[1] > 256)
    return result_error(out, EIO);
  if (args[1] && !guest_range(p, args[0], (size_t)args[1], 1))
    return result_error(out, EFAULT);
  if (args[1])
    arc4random_buf((void *)(uintptr_t)guest_host(p, args[0]), (size_t)args[1]);
  out->value = 0;
}

static void bsd_sigprocmask(mom_personality_t *p, const uint64_t args[8],
                            mom_syscall_result_t *out) {
  sigset_t *set = NULL;
  sigset_t *old_set = NULL;
  if (args[1]) {
    if (!guest_range(p, args[1], sizeof(*set), 0))
      return result_error(out, EFAULT);
    set = (sigset_t *)(uintptr_t)guest_host(p, args[1]);
  }
  if (args[2]) {
    if (!guest_range(p, args[2], sizeof(*old_set), 1))
      return result_error(out, EFAULT);
    old_set = (sigset_t *)(uintptr_t)guest_host(p, args[2]);
  }
  int error = pthread_sigmask((int)args[0], set, old_set);
  if (error)
    return result_error(out, error);
  out->value = 0;
}

static void bsd_sysctl(mom_personality_t *p, const uint64_t args[8],
                       mom_syscall_result_t *out) {
  if (!args[1] || args[1] > CTL_MAXNAME)
    return result_error(out, EINVAL);
  if (!guest_range(p, args[0], (size_t)args[1] * sizeof(int), 0))
    return result_error(out, EFAULT);
  if (!args[3] || !guest_range(p, args[3], sizeof(size_t), 1))
    return result_error(out, EFAULT);
  if (args[4] || args[5])
    return result_error(out, EPERM);

  int mib[CTL_MAXNAME];
  memcpy(mib, (const void *)(uintptr_t)guest_host(p, args[0]),
         (size_t)args[1] * sizeof(int));
  size_t capacity = 0;
  memcpy(&capacity, (const void *)(uintptr_t)guest_host(p, args[3]),
         sizeof(capacity));
  if (capacity > 1024 * 1024)
    return result_error(out, ENOMEM);

  if (args[1] == 2 && mib[0] == CTL_HW && mib[1] == HW_MACHINE) {
    const char *machine =
        p->guest_cpu_type == MOM_CPU_TYPE_X86_64 ? "x86_64"
        : p->guest_cpu_type == MOM_CPU_TYPE_I386 ? "i386"
                                                  : "arm64";
    size_t length = strlen(machine) + 1;
    if (args[2]) {
      if (capacity < length)
        return result_error(out, ENOMEM);
      if (!guest_range(p, args[2], length, 1))
        return result_error(out, EFAULT);
      memcpy((void *)(uintptr_t)guest_host(p, args[2]), machine, length);
    }
    memcpy((void *)(uintptr_t)guest_host(p, args[3]), &length, sizeof(length));
    out->value = 0;
    return;
  }

  if (args[1] == 2 && mib[0] == CTL_KERN && mib[1] == KERN_USRSTACK64) {
    if (!p->guest_stack_top)
      return result_error(out, ENOENT);
    size_t length = sizeof(p->guest_stack_top);
    if (args[2]) {
      if (capacity < length)
        return result_error(out, ENOMEM);
      if (!guest_range(p, args[2], length, 1))
        return result_error(out, EFAULT);
      memcpy((void *)(uintptr_t)guest_host(p, args[2]), &p->guest_stack_top,
             length);
    }
    memcpy((void *)(uintptr_t)guest_host(p, args[3]), &length, sizeof(length));
    out->value = 0;
    return;
  }

  uint8_t *old_value = NULL;
  size_t old_length = capacity;
  if (args[2]) {
    if (capacity && !guest_range(p, args[2], capacity, 1))
      return result_error(out, EFAULT);
    old_value = malloc(capacity ? capacity : 1);
    if (!old_value)
      return result_error(out, ENOMEM);
  }
  int error = sysctl(mib, (u_int)args[1], old_value, &old_length, NULL, 0);
  int sysctl_error = error ? errno : 0;
  if (getenv("MOM_DEBUG")) {
    fprintf(stderr, "[mom] sysctl mib=%d.%d oldlen=%zu error=%d\n",
            mib[0], args[1] > 1 ? mib[1] : -1, old_length, sysctl_error);
  }
  if (!error && old_value && old_length > capacity) {
    free(old_value);
    return result_error(out, ENOMEM);
  }
  if (!error && old_value && old_length)
    memcpy((void *)(uintptr_t)guest_host(p, args[2]), old_value, old_length);
  free(old_value);
  memcpy((void *)(uintptr_t)guest_host(p, args[3]), &old_length,
         sizeof(old_length));
  if (error)
    return result_error(out, sysctl_error);
  out->value = 0;
}

static void bsd_bsdthread_ctl(const uint64_t args[8], mom_syscall_result_t *out) {
  enum { MOM_BSDTHREAD_CTL_WORKQ_ALLOW_KILL = 0x1000 };
  if (args[0] != MOM_BSDTHREAD_CTL_WORKQ_ALLOW_KILL)
    return result_error(out, EINVAL);
  if (args[1] > 1 || args[2] || args[3])
    return result_error(out, EINVAL);

  long result = syscall(MOM_SYS_bsdthread_ctl, args[0], args[1], args[2], args[3]);
  if (result < 0)
    return result_error(out, errno);
  out->value = result;
}

static void bsd_bsdthread_register(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out) {
  if (!args[0] || !args[1])
    return result_error(out, EINVAL);
  if (p->bsdthread_registered)
    return result_error(out, EBUSY);
  p->bsdthread_start = args[0];
  p->bsdthread_wqthread = args[1];
  p->bsdthread_flags = (uint32_t)args[2];
  p->bsdthread_stack_hint = args[3];
  p->bsdthread_targetconc = args[4];
  p->bsdthread_dispatchqueue_offset = (uint32_t)args[5];
  p->bsdthread_tsd_offset = (uint32_t)args[6];
  p->bsdthread_registered = 1;
  out->value = 0;
}

/* Darwin ulock operations (XNU bsd/sys/ulock.h). */
#define MOM_UL_COMPARE_AND_WAIT 1
#define MOM_UL_UNFAIR_LOCK 2
#define MOM_UL_COMPARE_AND_WAIT_SHARED 3
#define MOM_UL_UNFAIR_LOCK64_SHARED 4
#define MOM_UL_COMPARE_AND_WAIT64 5
#define MOM_UL_COMPARE_AND_WAIT64_SHARED 6
#define MOM_ULF_WAKE_ALL 0x00000100u
#define MOM_ULF_WAKE_THREAD 0x00000200u
#define MOM_ULF_WAKE_ALLOW_NON_OWNER 0x00000400u
#define MOM_ULF_WAIT_WORKQ_DATA_CONTENTION 0x00010000u
#define MOM_ULF_WAIT_CANCEL_POINT 0x00020000u
#define MOM_ULF_WAIT_ADAPTIVE_SPIN 0x00040000u
#define MOM_ULF_NO_ERRNO 0x01000000u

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
    fprintf(stderr, "[mom] ulock_wait op=%#x addr=%#llx value=%#llx timeout=%u\n", operation,
            (unsigned long long)addr, (unsigned long long)value, timeout);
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
  if (rc == -1)
    return result_error(out, errno ? errno : EFAULT);
  out->value = rc;
}

static void bsd_ulock_wake(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
  uint32_t operation = (uint32_t)args[0];
  uint64_t addr = args[1];
  uint64_t wake_value = args[2];
  if (getenv("MOM_DEBUG"))
    fprintf(stderr, "[mom] ulock_wake op=%#x addr=%#llx value=%#llx\n", operation,
            (unsigned long long)addr, (unsigned long long)wake_value);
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
  if (rc == -1)
    return result_error(out, errno ? errno : EFAULT);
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
  long rc = syscall(SYS_ulock_wait2, operation, host_addr, value, timeout, value2);
  if (operation & MOM_ULF_NO_ERRNO) {
    out->error = 0;
    out->value = (int64_t)rc;
    return;
  }
  if (rc == -1)
    return result_error(out, errno ? errno : EFAULT);
  out->value = rc;
}

static void bsd_terminate(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out,
                          int aborting) {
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
  if (reason)
    (void)guest_string(p, reason, text, sizeof(text));
  MRC_LOGE("darwin", "%s ns=%llu code=%#llx payload=%#llx+%#llx reason='%s' flags=%#llx",
           aborting ? "abort_with_payload" : "terminate_with_payload",
           (unsigned long long)namespace_id, (unsigned long long)reason_code,
           (unsigned long long)payload, (unsigned long long)payload_size, text,
           (unsigned long long)flags);
  out->exited = 1;
  out->exit_code = 134;
  out->value = 0;
}

static void bsd_mmap(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  if (guest_host(p,0)!=0) return result_error(out,ENOSYS);
  uint64_t address = args[0];
  size_t length = (size_t)args[1];
  int prot = (int)args[2];
  int flags = (int)args[3];
  int guest_fd = (int)args[4];
  int64_t offset = (int64_t)args[5];
  if (!length)
    return result_error(out, EINVAL);
  int host_fd = -1;
  if (!(flags & MAP_ANON)) {
    host_fd = mom_fd_table_get(p->fds, guest_fd);
    if (host_fd < 0)
      return result_error(out, EBADF);
  }
  /* Never pass MAP_FIXED to the host: it would clobber MOM's own mappings.
   * A hint plus an exact-result check gives the same contract safely. */
  int host_flags = flags & ~MAP_FIXED;
  void *mapped = mmap((void *)(uintptr_t)address, length, prot, host_flags, host_fd, (off_t)offset);
  if (mapped == MAP_FAILED)
    return result_error(out, errno);
  if ((flags & MAP_FIXED) && (uint64_t)(uintptr_t)mapped != address) {
    munmap(mapped, length);
    return result_error(out, ENOMEM);
  }
  if (p->register_range) {
    mrc_status_t status =
        p->register_range(p->range_context, (uint64_t)(uintptr_t)mapped,
                          length, (uint32_t)prot);
    if (status != MRC_OK) {
      munmap(mapped, length);
      return result_error(out, mrc_status_to_errno(status));
    }
  }
  out->value = (uint64_t)(uintptr_t)mapped;
}

static void bsd_munmap(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  if (guest_host(p,0)!=0) return result_error(out,ENOSYS);
  if (munmap((void *)(uintptr_t)args[0], (size_t)args[1]) != 0)
    return result_error(out, errno);
  if (p->unregister_range)
    p->unregister_range(p->range_context, args[0], args[1]);
  out->value = 0;
}

static void bsd_mprotect(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  if (guest_host(p,0)!=0) return result_error(out,ENOSYS);
  uint64_t address = args[0];
  uint64_t length = args[1];
  int prot = (int)args[2];
  if (mprotect((void *)(uintptr_t)address, (size_t)length, prot) != 0)
    return result_error(out, errno);
  if (p->unregister_range)
    p->unregister_range(p->range_context, address, length);
  if (p->register_range)
    (void)p->register_range(p->range_context, address, length, (uint32_t)prot);
  out->value = 0;
}

void mom_personality_bsd_syscall(mom_personality_t *p, uint32_t number, const uint64_t args[8],
                                 mom_syscall_result_t *out) {
  out->is_mach = 0;
  switch (number) {
  case MOM_SYS_exit:
    return bsd_exit(p, args, out);
  case MOM_SYS_read:
    return bsd_read(p, args, out);
  case MOM_SYS_write:
    return bsd_write(p, args, out);
  case MOM_SYS_open:
    return bsd_open(p, args, out);
  case MOM_SYS_close:
    return bsd_close(p, args, out);
  case MOM_SYS_lseek:
    return bsd_lseek(p, args, out);
  case MOM_SYS_access:
    return bsd_access(p, args, out);
  case MOM_SYS_mkdir:
    return bsd_mkdir(p, args, out);
  case MOM_SYS_unlink:
  case MOM_SYS_chdir:
  case MOM_SYS_rmdir:
    return bsd_path1(p, args, out, (int)number);
  case MOM_SYS_getpid:
    return bsd_getpid(p, args, out);
  case MOM_SYS_getuid:
    out->value = getuid();
    return;
  case MOM_SYS_geteuid:
    out->value = geteuid();
    return;
  case MOM_SYS_getppid:
    out->value = getppid();
    return;
  case 43: out->value = getegid(); return;
  case 47: out->value = getgid(); return;
  case MOM_SYS_shared_region_check_np:
    return bsd_shared_region_check_np(p, args, out);
  case MOM_SYS_getentropy:
    return bsd_getentropy(p, args, out);
  case MOM_SYS_ulock_wait:
    return bsd_ulock_wait(p, args, out);
  case MOM_SYS_ulock_wake:
    return bsd_ulock_wake(p, args, out);
  case MOM_SYS_ulock_wait2:
    return bsd_ulock_wait2(p, args, out);
  case MOM_SYS_thread_selfid:
    /* Opaque unique id, not a host pointer (XNU returns a thread id). */
    out->value = (uint64_t)(uint32_t)getpid();
    return;
  case MOM_SYS_fork:
  case MOM_SYS_execve:
  case MOM_SYS_kill:
    return result_error(out, ENOSYS);
  case MOM_SYS_sigprocmask:
  case MOM_SYS___pthread_sigmask:
    return bsd_sigprocmask(p, args, out);
  case MOM_SYS_sysctl:
    return bsd_sysctl(p, args, out);
  case MOM_SYS_bsdthread_ctl:
    return bsd_bsdthread_ctl(args, out);
  case MOM_SYS_bsdthread_register:
    return bsd_bsdthread_register(p, args, out);
  case MOM_SYS_abort_with_payload:
  case MOM_SYS_terminate_with_payload:
    return bsd_terminate(p, args, out, number == MOM_SYS_abort_with_payload);
  case MOM_SYS_mmap:
    return bsd_mmap(p, args, out);
  case MOM_SYS_munmap:
    return bsd_munmap(p, args, out);
  case MOM_SYS_mprotect:
    return bsd_mprotect(p, args, out);
  default:
    return result_error(out, ENOSYS);
  }
}

static int guest_range(mom_personality_t *p, uint64_t address, size_t size, int write) {
  return p->check_range && p->check_range(p->range_context, address, size, write);
}

static void mach_trap_port_allocate(mom_personality_t *p, const uint64_t args[8],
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

static void mach_trap_port_destroy(mom_personality_t *p, const uint64_t args[8],
                                   mom_syscall_result_t *out) {
  out->value =
      (int)mom_mach_port_destruct(p->mach_space, (uint32_t)args[1], 0, MOM_MACH_RIGHT_RECEIVE);
}

static void mach_trap_port_deallocate(mom_personality_t *p, const uint64_t args[8],
                                      mom_syscall_result_t *out) {
  if ((uint32_t)args[0] != mom_mach_task_self(p->mach_space)) {
    out->value = MOM_KERN_INVALID_NAME;
    return;
  }
  uint32_t name = (uint32_t)args[1];
  uint32_t right = mom_mach_port_has_right(p->mach_space, name,
                                           MOM_MACH_RIGHT_SEND)
                       ? MOM_MACH_RIGHT_SEND
                       : MOM_MACH_RIGHT_DEAD_NAME;
  out->value = (int)mom_mach_port_deallocate(p->mach_space, name, right);
}

static void mach_trap_port_mod_refs(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out) {
  uint32_t right = mom_mach_right_from_guest((uint32_t)args[2]);
  out->value =
      (int)mom_mach_port_mod_refs(p->mach_space, (uint32_t)args[1], right, (int)(int32_t)args[3]);
}

static void mach_trap_port_move_member(mom_personality_t *p, const uint64_t args[8],
                                       mom_syscall_result_t *out) {
  out->value = (int)mom_mach_port_move_member(p->mach_space, (uint32_t)args[1], (uint32_t)args[2]);
}

static void mach_trap_port_insert_right(mom_personality_t *p, const uint64_t args[8],
                                        mom_syscall_result_t *out) {
  uint32_t right = mom_mach_right_from_guest((uint32_t)args[2]);
  out->value = (int)mom_mach_port_insert_right(p->mach_space, (uint32_t)args[1], right);
}

static void mach_trap_port_construct(mom_personality_t *p,
                                     const uint64_t args[8],
                                     mom_syscall_result_t *out) {
  enum {
    MOM_MPO_INSERT_SEND_RIGHT = 0x10,
    MOM_MPO_REPLY_PORT = 0x1000,
    MOM_MPO_PORT_TYPE_MASK = 0x1dc00
  };
  typedef struct mom_mach_port_options {
    uint32_t flags;
    uint32_t qlimit;
    uint64_t reserved[2];
  } mom_mach_port_options_t;
  _Static_assert(sizeof(mom_mach_port_options_t) == 24,
                 "mach_port_options_t ABI");

  if ((uint32_t)args[0] != mom_mach_task_self(p->mach_space)) {
    out->value = MOM_KERN_INVALID_NAME;
    return;
  }
  if (!guest_range(p, args[1], sizeof(mom_mach_port_options_t), 0) ||
      !guest_range(p, args[3], sizeof(uint32_t), 1)) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }

  mom_mach_port_options_t options;
  memcpy(&options, (const void *)(uintptr_t)guest_host(p, args[1]),
         sizeof(options));
  uint32_t supported_flags = MOM_MPO_INSERT_SEND_RIGHT | MOM_MPO_REPLY_PORT;
  if ((options.flags & ~MOM_MPO_PORT_TYPE_MASK & ~supported_flags) ||
      (options.flags & MOM_MPO_PORT_TYPE_MASK & ~MOM_MPO_REPLY_PORT) ||
      options.qlimit > MOM_MACH_PORT_QUEUE || options.reserved[0] ||
      options.reserved[1]) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }

  uint32_t name =
      mom_mach_port_allocate(p->mach_space, MOM_MACH_RIGHT_RECEIVE);
  if (!name) {
    out->value = MOM_KERN_NO_SPACE;
    return;
  }
  if (options.flags & MOM_MPO_INSERT_SEND_RIGHT) {
    int status =
        mom_mach_port_insert_right(p->mach_space, name, MOM_MACH_RIGHT_SEND);
    if (status != MOM_KERN_SUCCESS) {
      (void)mom_mach_port_destruct(p->mach_space, name, 0,
                                   MOM_MACH_RIGHT_RECEIVE);
      out->value = status;
      return;
    }
  }

  memcpy((void *)(uintptr_t)guest_host(p, args[3]), &name, sizeof(name));
  out->value = MOM_KERN_SUCCESS;
}

static void mach_trap_port_destruct(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out) {
  uint32_t right = mom_mach_right_from_guest((uint32_t)args[3]);
  out->value =
      (int)mom_mach_port_destruct(p->mach_space, (uint32_t)args[1], (int)(int32_t)args[2], right);
}

static void mach_trap_reply_port(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out) {
  (void)args;
  out->value = mom_mach_reply_port(p->mach_space);
}

static void mach_trap_thread_self(mom_personality_t *p, const uint64_t args[8],
                                  mom_syscall_result_t *out) {
  (void)args;
  uint32_t port = mom_mach_thread_self(p->mach_space);
  out->value = port &&
                       mom_mach_port_insert_right(
                           p->mach_space, port, MOM_MACH_RIGHT_SEND) ==
                           MOM_KERN_SUCCESS
                   ? port
                   : MOM_MACH_PORT_NULL;
}

static void mach_trap_task_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out) {
  (void)args;
  uint32_t port = mom_mach_task_self(p->mach_space);
  out->value = port &&
                       mom_mach_port_insert_right(
                           p->mach_space, port, MOM_MACH_RIGHT_SEND) ==
                           MOM_KERN_SUCCESS
                   ? port
                   : MOM_MACH_PORT_NULL;
}

static void mach_trap_host_self(mom_personality_t *p, const uint64_t args[8],
                                mom_syscall_result_t *out) {
  (void)args;
  uint32_t port = mom_mach_host_self(p->mach_space);
  out->value = port &&
                       mom_mach_port_insert_right(
                           p->mach_space, port, MOM_MACH_RIGHT_SEND) ==
                           MOM_KERN_SUCCESS
                   ? port
                   : MOM_MACH_PORT_NULL;
}

static void mach_trap_msg(mom_personality_t *p, const uint64_t args[8], mom_syscall_result_t *out) {
  uint64_t message = args[0];
  uint32_t options = (uint32_t)args[1];
  size_t send_size = (size_t)args[2];
  size_t receive_size = (size_t)args[3];
  uint32_t receive_name = (uint32_t)args[4];

  if ((options & MOM_MACH_SEND_MSG) &&
      (send_size < sizeof(mom_mach_msg_header_t) || send_size > MOM_MACH_MESSAGE_MAX ||
       !guest_range(p, message, send_size, 0))) {
    out->value = MOM_MACH_SEND_INVALID_DATA;
    return;
  }
  if ((options & MOM_MACH_RCV_MSG) &&
      (receive_size < sizeof(mom_mach_msg_header_t) || receive_size > MOM_MACH_MESSAGE_MAX ||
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
    int result =
        mom_mach_msg_receive(p->mach_space, receive_name, local, receive_size, &received, options);
    size_t copy = received < receive_size ? received : receive_size;
    if (copy)
      memcpy((void *)(uintptr_t)guest_host(p, message), local, copy);
    out->value = result;
    return;
  }
  out->value = MOM_MACH_MSG_SUCCESS;
}

static void mach_trap_msg2(mom_personality_t *p, const uint64_t args[8],
                           mom_syscall_result_t *out) {
  enum {
    MOM_MACH64_SEND_KOBJECT_CALL = 0x2,
    MOM_MACH64_SEND_MQ_CALL = 0x4,
    MOM_MACH64_SEND_ANY = 0x8,
    MOM_MACH64_OPTIONS_MASK = 0xfull,
  };
  uint64_t options = args[1];
  uint32_t send_size = (uint32_t)(args[2] >> 32);
  uint32_t receive_size = (uint32_t)args[6];
  uint32_t receive_name = (uint32_t)(args[5] >> 32);
  int send = (options & MOM_MACH_SEND_MSG) != 0;
  int receive = (options & MOM_MACH_RCV_MSG) != 0;
  uint64_t supported_options =
      MOM_MACH_SEND_MSG | MOM_MACH_RCV_MSG | MOM_MACH_SEND_TIMEOUT |
      MOM_MACH_SEND_INTERRUPT | MOM_MACH_RCV_INTERRUPT | MOM_MACH_RCV_TIMEOUT |
      MOM_MACH_RCV_LARGE |
      ((uint64_t)MOM_MACH64_OPTIONS_MASK << 32);

  if ((options & ~supported_options) ||
      ((options >> 32) & MOM_MACH64_OPTIONS_MASK &
       ~(MOM_MACH64_SEND_KOBJECT_CALL | MOM_MACH64_SEND_MQ_CALL |
         MOM_MACH64_SEND_ANY))) {
    out->value = send ? MOM_MACH_SEND_INVALID_DATA : MOM_MACH_RCV_INVALID_DATA;
    return;
  }
  if (!send && !receive) {
    out->value = MOM_MACH_MSG_SUCCESS;
    return;
  }

  uint8_t message[MOM_MACH_MESSAGE_MAX];
  if (send) {
    if (send_size < sizeof(mom_mach_msg_header_t) ||
        send_size > sizeof(message) ||
        !guest_range(p, args[0], send_size, 0)) {
      out->value = MOM_MACH_SEND_INVALID_DATA;
      return;
    }
    memcpy(message, (const void *)(uintptr_t)guest_host(p, args[0]), send_size);
    mom_mach_msg_header_t *header = (mom_mach_msg_header_t *)(void *)message;
    header->bits = (uint32_t)args[2];
    header->size = send_size;
    header->remote_port = (uint32_t)args[3];
    header->local_port = (uint32_t)(args[3] >> 32);
    header->voucher_port = (uint32_t)args[4];
    header->id = (int32_t)(args[4] >> 32);

    int result;
    if (header->remote_port == mom_mach_host_self(p->mach_space) &&
        header->id == 200) {
      typedef struct {
        mom_mach_msg_header_t header;
        uint8_t ndr[8];
        int32_t return_code;
        uint32_t info_count;
        integer_t info[HOST_PRIORITY_INFO_COUNT];
      } host_info_reply_t;
      _Static_assert(sizeof(host_info_reply_t) == 72,
                     "host_info reply ABI");

      uint32_t flavor = 0;
      uint32_t info_count = 0;
      if (send_size != sizeof(*header) + 16 ||
          MOM_MACH_MSGH_BITS_LOCAL(header->bits) !=
              MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }
      memcpy(&flavor, message + sizeof(*header) + 8, sizeof(flavor));
      memcpy(&info_count, message + sizeof(*header) + 12,
             sizeof(info_count));
      if (flavor != HOST_PRIORITY_INFO ||
          info_count != HOST_PRIORITY_INFO_COUNT ||
          !mom_mach_port_has_right(p->mach_space, header->local_port,
                                   MOM_MACH_RIGHT_RECEIVE)) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }

      host_info_reply_t reply = {0};
      reply.header.bits =
          MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
      reply.header.size = sizeof(reply);
      reply.header.remote_port = header->local_port;
      reply.header.id = header->id + 100;
      memcpy(reply.ndr, message + sizeof(*header), sizeof(reply.ndr));
      reply.info_count = HOST_PRIORITY_INFO_COUNT;

      host_t host = mach_host_self();
      mach_msg_type_number_t actual_count = HOST_PRIORITY_INFO_COUNT;
      reply.return_code =
          host_info(host, HOST_PRIORITY_INFO, reply.info, &actual_count);
      (void)mach_port_deallocate(mach_task_self(), host);
      if (reply.return_code == KERN_SUCCESS &&
          actual_count <= HOST_PRIORITY_INFO_COUNT) {
        reply.info_count = actual_count;
      } else {
        reply.info_count = 0;
        if (reply.return_code == KERN_SUCCESS)
          reply.return_code = KERN_FAILURE;
      }

      result = mom_mach_port_insert_right(
          p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
      if (result == MOM_KERN_SUCCESS) {
        result = mom_mach_msg_send(p->mach_space, &reply, sizeof(reply));
        if (result != MOM_MACH_MSG_SUCCESS) {
          (void)mom_mach_port_deallocate(
              p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
        }
      }
    } else if (header->remote_port == mom_mach_host_self(p->mach_space) &&
             header->id == 206) {
      typedef struct {
        mom_mach_msg_header_t header;
        uint32_t descriptor_count;
        struct {
        uint32_t name;
        uint32_t pad1;
        uint16_t pad2;
        uint8_t disposition;
        uint8_t type;
        } clock_service;
      } host_clock_reply_t;
      _Static_assert(sizeof(host_clock_reply_t) == 40,
                   "host_get_clock_service reply ABI");

      uint32_t clock_id = UINT32_MAX;
      if (send_size != sizeof(*header) + 12 ||
        MOM_MACH_MSGH_BITS_LOCAL(header->bits) !=
            MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }
      memcpy(&clock_id, message + sizeof(*header) + 8, sizeof(clock_id));
      if (clock_id > 1 ||
        !mom_mach_port_has_right(p->mach_space, header->local_port,
                                 MOM_MACH_RIGHT_RECEIVE)) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }

      uint32_t clock_port = p->clock_service_ports[clock_id];
      if (!clock_port) {
        clock_port = mom_mach_port_allocate(p->mach_space,
                                          MOM_MACH_RIGHT_RECEIVE);
        if (clock_port) {
        result = mom_mach_port_insert_right(
            p->mach_space, clock_port, MOM_MACH_RIGHT_SEND);
        if (result != MOM_KERN_SUCCESS) {
          (void)mom_mach_port_deallocate(
              p->mach_space, clock_port, MOM_MACH_RIGHT_RECEIVE);
          clock_port = 0;
        } else {
          p->clock_service_ports[clock_id] = clock_port;
        }
        }
      }
      if (!clock_port) {
        out->value = MOM_MACH_SEND_NO_BUFFER;
        return;
      }

      host_clock_reply_t reply = {0};
      reply.header.bits = MOM_MACH_MSGH_BITS(
                            MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) |
                        MOM_MACH_MSGH_BITS_COMPLEX;
      reply.header.size = sizeof(reply);
      reply.header.remote_port = header->local_port;
      reply.header.id = header->id + 100;
      reply.descriptor_count = 1;
      reply.clock_service.name = clock_port;
      reply.clock_service.disposition = MOM_MACH_MSG_TYPE_MOVE_SEND;
      result = mom_mach_port_insert_right(
        p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
      if (result == MOM_KERN_SUCCESS) {
        result = mom_mach_msg_send(p->mach_space, &reply, sizeof(reply));
        if (result != MOM_MACH_MSG_SUCCESS) {
        (void)mom_mach_port_deallocate(
            p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
        }
      }
    } else if (header->id == 1000 &&
             ((p->clock_service_ports[0] &&
               header->remote_port == p->clock_service_ports[0]) ||
              (p->clock_service_ports[1] &&
               header->remote_port == p->clock_service_ports[1]))) {
      typedef struct {
        mom_mach_msg_header_t header;
        uint8_t ndr[8];
        int32_t return_code;
        int32_t seconds;
        int32_t nanoseconds;
      } clock_get_time_reply_t;
      _Static_assert(sizeof(clock_get_time_reply_t) == 44,
                   "clock_get_time reply ABI");

      if (send_size != sizeof(*header) ||
        MOM_MACH_MSGH_BITS_LOCAL(header->bits) !=
            MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE ||
        !mom_mach_port_has_right(p->mach_space, header->local_port,
                                 MOM_MACH_RIGHT_RECEIVE)) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }
      clockid_t native_clock =
        header->remote_port == p->clock_service_ports[0] ? CLOCK_MONOTONIC
                                                         : CLOCK_REALTIME;
      struct timespec now;
      clock_get_time_reply_t reply = {0};
      reply.header.bits =
        MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
      reply.header.size = sizeof(reply);
      reply.header.remote_port = header->local_port;
      reply.header.id = header->id + 100;
      reply.ndr[4] = 1;
      if (clock_gettime(native_clock, &now) == 0) {
        reply.seconds = (int32_t)now.tv_sec;
        reply.nanoseconds = (int32_t)now.tv_nsec;
      } else {
        reply.return_code = MOM_KERN_FAILURE;
      }
      result = mom_mach_port_insert_right(
        p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
      if (result == MOM_KERN_SUCCESS) {
        result = mom_mach_msg_send(p->mach_space, &reply, sizeof(reply));
        if (result != MOM_MACH_MSG_SUCCESS) {
        (void)mom_mach_port_deallocate(
            p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
        }
      }
    } else if (header->remote_port == mom_mach_task_self(p->mach_space) &&
               header->id == 3418) {
      typedef struct {
        mom_mach_msg_header_t header;
        uint32_t descriptor_count;
        struct {
          uint32_t name;
          uint32_t pad1;
          uint16_t pad2;
          uint8_t disposition;
          uint8_t type;
        } semaphore;
      } semaphore_create_reply_t;
      _Static_assert(sizeof(semaphore_create_reply_t) == 40,
                     "semaphore_create reply ABI");

      int32_t initial_value = 0;
      if (send_size != sizeof(*header) + 16 ||
          MOM_MACH_MSGH_BITS_LOCAL(header->bits) !=
              MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE ||
          !mom_mach_port_has_right(p->mach_space, header->local_port,
                                   MOM_MACH_RIGHT_RECEIVE)) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }
      memcpy(&initial_value, message + sizeof(*header) + 12,
             sizeof(initial_value));
      if (initial_value < 0) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }

      uint32_t semaphore_port = mom_mach_port_allocate(
          p->mach_space, MOM_MACH_RIGHT_RECEIVE);
      if (!semaphore_port) {
        out->value = MOM_MACH_SEND_NO_BUFFER;
        return;
      }
      result = mom_mach_port_insert_right(
          p->mach_space, semaphore_port, MOM_MACH_RIGHT_SEND);
      if (result != MOM_KERN_SUCCESS) {
        (void)mom_mach_port_deallocate(
            p->mach_space, semaphore_port, MOM_MACH_RIGHT_RECEIVE);
        out->value = MOM_MACH_SEND_NO_BUFFER;
        return;
      }
      p->semaphore_ports[semaphore_port - 1] = semaphore_port;
      p->semaphore_values[semaphore_port - 1] = initial_value;

      semaphore_create_reply_t reply = {0};
      reply.header.bits = MOM_MACH_MSGH_BITS(
                              MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) |
                          MOM_MACH_MSGH_BITS_COMPLEX;
      reply.header.size = sizeof(reply);
      reply.header.remote_port = header->local_port;
      reply.header.id = header->id + 100;
      reply.descriptor_count = 1;
      reply.semaphore.name = semaphore_port;
      reply.semaphore.disposition = MOM_MACH_MSG_TYPE_MOVE_SEND;
      result = mom_mach_port_insert_right(
          p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
      if (result == MOM_KERN_SUCCESS) {
        result = mom_mach_msg_send(p->mach_space, &reply, sizeof(reply));
        if (result != MOM_MACH_MSG_SUCCESS) {
          (void)mom_mach_port_deallocate(
              p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
        }
      }
    } else if (header->remote_port == mom_mach_task_self(p->mach_space) &&
               (header->id == MOM_MACH_TASK_RESTARTABLE_RANGES_REGISTER ||
                header->id ==
                    MOM_MACH_TASK_RESTARTABLE_RANGES_SYNCHRONIZE)) {
      typedef struct {
        mom_mach_msg_header_t header;
        uint8_t ndr[8];
        int32_t return_code;
      } task_restartable_reply_t;
      _Static_assert(sizeof(task_restartable_reply_t) == 36,
                     "task_restartable reply ABI");

      size_t minimum_size = sizeof(*header);
      if (header->id == MOM_MACH_TASK_RESTARTABLE_RANGES_REGISTER)
        minimum_size += sizeof(uint64_t);
      if (send_size < minimum_size ||
          MOM_MACH_MSGH_BITS_LOCAL(header->bits) !=
              MOM_MACH_MSG_TYPE_MAKE_SEND_ONCE ||
          !mom_mach_port_has_right(p->mach_space, header->local_port,
                                   MOM_MACH_RIGHT_RECEIVE)) {
        out->value = MOM_MACH_SEND_INVALID_DATA;
        return;
      }

      task_restartable_reply_t reply = {0};
      reply.header.bits =
          MOM_MACH_MSGH_BITS(MOM_MACH_MSG_TYPE_MOVE_SEND_ONCE, 0);
      reply.header.size = sizeof(reply);
      reply.header.remote_port = header->local_port;
      reply.header.id = header->id + 100;
      if (send_size >= sizeof(*header) + sizeof(reply.ndr))
        memcpy(reply.ndr, message + sizeof(*header), sizeof(reply.ndr));
      reply.return_code = MOM_KERN_SUCCESS;
      result = mom_mach_port_insert_right(
          p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
      if (result == MOM_KERN_SUCCESS) {
        result = mom_mach_msg_send(p->mach_space, &reply, sizeof(reply));
        if (result != MOM_MACH_MSG_SUCCESS) {
          (void)mom_mach_port_deallocate(
              p->mach_space, header->local_port, MOM_MACH_RIGHT_SEND_ONCE);
        }
      }
    } else {
      result = mom_mach_msg_send(p->mach_space, message, send_size);
    }
    if (result != MOM_MACH_MSG_SUCCESS) {
      out->value = result;
      return;
    }
  }
  if (receive) {
    if (receive_size < sizeof(mom_mach_msg_header_t) ||
        receive_size > sizeof(message) ||
        !guest_range(p, args[0], receive_size, 1)) {
      out->value = MOM_MACH_RCV_INVALID_DATA;
      return;
    }
    size_t received = 0;
    int result = mom_mach_msg_receive(p->mach_space, receive_name, message,
                                      receive_size, &received,
                                      (uint32_t)options);
    if (received)
      memcpy((void *)(uintptr_t)guest_host(p, args[0]), message, received);
    out->value = result;
    return;
  }
  out->value = MOM_MACH_MSG_SUCCESS;
}

static void mach_trap_vm_allocate(mom_personality_t *p, const uint64_t args[8],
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
  void *mapped =
      mmap(hint, (size_t)size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapped == MAP_FAILED) {
    out->value = MOM_KERN_NO_SPACE;
    return;
  }
  if (!anywhere && (uint64_t)(uintptr_t)mapped != requested) {
    munmap(mapped, (size_t)size);
    out->value = MOM_KERN_NO_SPACE;
    return;
  }
  MRC_LOGD("vm", "allocate %#llx size=%#llx flags=%d -> %#llx", (unsigned long long)requested,
           (unsigned long long)size, anywhere, (unsigned long long)(uintptr_t)mapped);
  *address_out = (uint64_t)(uintptr_t)mapped;
  out->value = MOM_KERN_SUCCESS;
}

static void mach_trap_vm_deallocate(mom_personality_t *p, const uint64_t args[8],
                                    mom_syscall_result_t *out) {
  uint64_t address = args[1];
  uint64_t size = args[2];
  if (!address || !size) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }
  uint64_t page = (uint64_t)getpagesize();
  size = (size + page - 1) & ~(page - 1);
  MRC_LOGD("vm", "deallocate %#llx size=%#llx", (unsigned long long)address,
           (unsigned long long)size);
  out->value = munmap((void *)(uintptr_t)address, (size_t)size) == 0 ? MOM_KERN_SUCCESS
                                                                     : MOM_KERN_INVALID_ARGUMENT;
}

static void mach_trap_vm_protect(mom_personality_t *p, const uint64_t args[8],
                                 mom_syscall_result_t *out) {
  (void)p;
  uint64_t address = args[1];
  uint64_t size = args[2];
  uint32_t prot = (uint32_t)args[4] & 7;
  int host = 0;
  if (prot & 1)
    host |= PROT_READ;
  if (prot & 2)
    host |= PROT_WRITE;
  if (prot & 4)
    host |= PROT_EXEC;
  out->value = mprotect((void *)(uintptr_t)address, (size_t)size, host) == 0
                   ? MOM_KERN_SUCCESS
                   : MOM_KERN_INVALID_ARGUMENT;
}

static void mach_trap_vm_map(mom_personality_t *p, const uint64_t args[8],
                             mom_syscall_result_t *out) {
  if ((uint32_t)args[0] != mom_mach_task_self(p->mach_space)) {
    out->value = MOM_MACH_SEND_INVALID_DEST;
    return;
  }
  if (p->guest_cpu_type == MOM_CPU_TYPE_I386 || !guest_range(p, args[1], sizeof(uint64_t), 1)) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }

  uint64_t size = args[2];
  uint64_t mask = args[3];
  uint32_t flags = (uint32_t)args[4];
  uint32_t protection = (uint32_t)args[5];
  uint32_t supported_flags = VM_FLAGS_ANYWHERE | VM_FLAGS_RANDOM_ADDR | VM_FLAGS_ALIAS_MASK |
                             VM_FLAGS_RETURN_DATA_ADDR | VM_FLAGS_RETURN_4K_DATA_ADDR;
  uint64_t page = (uint64_t)getpagesize();
  if (!size || (mask & (mask + 1)) != 0 || (flags & ~supported_flags) ||
      (protection & ~(VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE))) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }
  if (size > UINT64_MAX - (page - 1)) {
    out->value = MOM_KERN_NO_SPACE;
    return;
  }
  uint64_t mapped_size = (size + page - 1) & ~(page - 1);
  uint64_t reserve_size = mapped_size;
  int anywhere = (flags & VM_FLAGS_ANYWHERE) != 0;
  if (anywhere && mask > page - 1) {
    if (mapped_size > UINT64_MAX - mask) {
      out->value = MOM_KERN_NO_SPACE;
      return;
    }
    reserve_size += mask;
  }

  uint64_t address_slot = guest_host(p, args[1]);
  uint64_t requested = 0;
  memcpy(&requested, (const void *)(uintptr_t)address_slot, sizeof(requested));
  if (!anywhere && (!requested || (requested & (page - 1)) || (requested & mask))) {
    out->value = MOM_KERN_INVALID_ARGUMENT;
    return;
  }

  int host_protection = 0;
  if (protection & VM_PROT_READ)
    host_protection |= PROT_READ;
  if (protection & VM_PROT_WRITE)
    host_protection |= PROT_WRITE;
  if (protection & VM_PROT_EXECUTE)
    host_protection |= PROT_EXEC;
  void *hint = (flags & VM_FLAGS_RANDOM_ADDR) ? NULL : (void *)(uintptr_t)requested;
  void *reservation =
      mmap(hint, (size_t)reserve_size, host_protection, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (reservation == MAP_FAILED) {
    out->value = MOM_KERN_NO_SPACE;
    return;
  }

  uint64_t base = (uint64_t)(uintptr_t)reservation;
  uint64_t mapped_address = base;
  if (anywhere && mask > page - 1)
    mapped_address = (base + mask) & ~mask;
  uint64_t reservation_end = base + reserve_size;
  uint64_t mapped_end = mapped_address + mapped_size;
  if (mapped_address < base || mapped_end < mapped_address || mapped_end > reservation_end ||
      (!anywhere && mapped_address != requested)) {
    munmap(reservation, (size_t)reserve_size);
    out->value = MOM_KERN_NO_SPACE;
    return;
  }

  if (mapped_address > base)
    munmap((void *)(uintptr_t)base, (size_t)(mapped_address - base));
  if (mapped_end < reservation_end)
    munmap((void *)(uintptr_t)mapped_end, (size_t)(reservation_end - mapped_end));
  if (p->register_range &&
      p->register_range(p->range_context, mapped_address, mapped_size, protection) != MRC_OK) {
    munmap((void *)(uintptr_t)mapped_address, (size_t)mapped_size);
    out->value = MOM_KERN_NO_SPACE;
    return;
  }
  memcpy((void *)(uintptr_t)address_slot, &mapped_address, sizeof(mapped_address));
  out->value = MOM_KERN_SUCCESS;
}

void mom_personality_mach_trap(mom_personality_t *p, int64_t trap, const uint64_t args[8],
                               mom_syscall_result_t *out) {
  out->is_mach = 1;
  out->value = MOM_KERN_INVALID_ARGUMENT;
  if(guest_host(p,0)!=0&&(trap==-10||trap==-12||trap==-14||trap==-15)){
    out->value=MOM_KERN_NOT_SUPPORTED;return;
  }
  for (size_t i = 0; i < sizeof(g_mach_traps) / sizeof(g_mach_traps[0]); i++) {
    if (g_mach_traps[i].number != trap)
      continue;
    if (g_mach_traps[i].handler)
      g_mach_traps[i].handler(p, args, out);
    else
      out->value = g_mach_traps[i].kern_result;
    return;
  }
}

void mom_personality_dispatch(mom_personality_t *personality, uint64_t number,
                              const uint64_t args[8], mom_syscall_result_t *out) {
  if (!personality || !out)
    return;
  memset(out, 0, sizeof(*out));
  uint32_t bsd = 0;
  int64_t trap = 0;
  int kind = normalize_number(personality->guest_cpu_type, number, &bsd, &trap);
  if (kind == 1)
    mom_personality_mach_trap(personality, trap, args, out);
  else if (kind == 0)
    mom_personality_bsd_syscall(personality, bsd, args, out);
  else {
    out->is_mach = 0;
    out->error = ENOSYS;
    out->value = -1;
  }
}
