#ifndef ELF_ON_MAC_H
#define ELF_ON_MAC_H

#define _GNU_SOURCE

/* logs informativos apenas com ELFONMAC_VERBOSE=1 */
extern int elfonmac_verbose;

#define EOM_LOG(...)                                                          \
  do {                                                                        \
    if (getenv("ELFONMAC_VERBOSE")) printf(__VA_ARGS__);                      \
  } while (0)

#ifndef _ELF_ON_MAC
#define _ELF_ON_MAC 1


#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/*  API publica do ElfOnMac                                            */
/* ------------------------------------------------------------------ */
/* Entrada do launcher: processa argumentos e executa o convidado.
 * O executavel (src/bin/eom/main.c) so chama esta funcao; toda a emulacao
 * fica na biblioteca ElfOnMacCore. */
int eom_main(int argc, const char **argv);
/* 1 quando a engine HVF esta executando o convidado. */
extern int g_engine_is_hvf;
/* Restaura o termios original do host na saida/crash do convidado. */
void eom_tty_save(void);
void eom_tty_restore(void);
/* Install a private crash-handler altstack for the calling thread. */
void eom_crash_altstack_install(void);

/* ------------------------------------------------------------------ */
/*  Interface da camada especifica por arquitetura                     */
/* ------------------------------------------------------------------ */
int arch_machine(void);                   /* EM_AARCH64 / EM_X86_64 */
void arch_patch_segment(void *seg, size_t size);
void arch_enter(void *entry, int argc, const char **argv);
void arch_set_load_info(uint64_t vmin, uint64_t vmax, int64_t bias, int is_dyn);
void arch_add_exec_range(uint64_t addr, size_t size);
void arch_reset_exec_ranges(void);
int arch_is_exec_addr(uint64_t vaddr);
int eom_hw_watch(uintptr_t addr);
int eom_hw_watch_all(uintptr_t addr);
int eom_hw_watch_clear(void);
int eom_hw_singlestep(int enable);
void arch_add_imm_addr(uint64_t vaddr);
void arch_add_fs_addr(uint64_t vaddr);
void arch_add_gs_addr(uint64_t vaddr);
void arch_reset_isa_lists(void);
/* Popula as listas de instrucoes %fs:/immediatos a partir do objdump. */
void eom_auto_instruction_lists(const char *path, uint64_t vmin,
                                uint64_t vmax, int collect_imm);
/* Renomeia o processo host (ps/Activity Monitor) com o nome do binario
 * convidado. Precisa do argv original ainda intacto. */
void eom_set_process_title(int argc, const char **argv, const char *guest_path);
/* Reexecuta o launcher por um hardlink com o nome do convidado para que o
 * p_comm do macOS tambem mude; best-effort. */
void eom_title_reexec(const char *guest_path, int argc, const char **argv);
/* Caminho real do launcher (sobrevive ao reexec de titulo). */
const char *eom_launcher_path(void);
uint64_t guest_to_host(uint64_t a);
int64_t guest_bias(void);
void arch_image_range(uint64_t *lo, uint64_t *hi);
void arch_set_auxv(uint64_t phdr, uint64_t phent, uint64_t phnum,
                   uint64_t entry);
void arch_get_guest_args(const char ***argv, int *argc);
uint64_t elfonmac_get_fsbase(void); /* TLS do convidado (por thread) */
uint64_t elfonmac_get_hook_stack(void);
uint64_t elfonmac_enter_hook_scope(void);
void elfonmac_leave_hook_scope(uint64_t saved); /* stack de hook por thread */

/* Registo de modulos carregados: usado pelo crash handler para dar
 * nome+offset a enderecos do host no meio do convidado. */
#define EOM_MODULE_MAX 160
typedef struct {
  uintptr_t base;
  size_t size;
  char name[128];
} eom_module_t;
extern eom_module_t g_eom_modules[EOM_MODULE_MAX];
extern int g_eom_nmodules;
void eom_add_module(uintptr_t base, size_t size, const char *name);
const char *eom_module_name(uintptr_t addr, uintptr_t *offset);

/* netlink emulado (netlink.c): sockets AF_NETLINK para ip/ifconfig */
int nl_socket(void);
int nl_is_fd(int fd);
int nl_close(int fd);
long nl_sendto(int fd, const void *buf, size_t len);
size_t nl_pending(int fd);
void nl_consumed(int fd, size_t n);
long nl_getsockname(void *sa, int *salen);

/* ------------------------------------------------------------------ */
/*  Hooks de syscall — implementados em os.c (ABI C do macOS).         */
/*  O codigo convidado nunca os chama diretamente: o JIT faz o         */
/*  transporte de contexto Linux -> macOS -> Linux.                    */
/* ------------------------------------------------------------------ */
ssize_t os_read(long fd, long buf, long len);
ssize_t os_write(long fd, long buf, long len);
int os_open(long dirfd, long path, long flags, long mode);
int os_close(long fd);
int os_stat(long path, long buf);
int os_uname(long buf);
long os_getcwd(long buf, long size);
int os_fstatat(long dirfd, long path, long buf, long flags);
int os_fstat(long fd, long buf);
long os_getdents64(long fd, long buf, long count);
int os_clock_gettime(long id, long tp);
off_t os_lseek(long fd, long off, long whence);
int os_ioctl(long fd, long cmd, long arg);
int os_chdir(long path);
void *os_mmap(long addr, long len, long prot, long flags, long fd, long off);
int os_mprotect(long addr, long len, long prot);
int os_munmap(long addr, long len);
void *os_brk(long addr);
int os_fcntl(long fd, long cmd, long arg);
long os_getpid(void);
void os_exit(int code) __attribute__((noreturn));

/* ------------------------------------------------------------------ */
/*  ARM64: trampolines em assembly (arquivo movido para src/lib/eom/core/arch/arm64)    */
/* ------------------------------------------------------------------ */
#ifdef __aarch64__
ssize_t hook_read(int fd, void *buf, size_t sz);
ssize_t hook_write(int fd, const void *buf, size_t len);
int hook_open(const char *path, int flags, mode_t mode);
int hook_close(int fd);
void hook_exit(int code) __attribute__((noreturn));
void *hook_mmap(void *addr, size_t len, int prot, int flags, int fildes,
                off_t off);
int hook_mprotect(void *addr, size_t len, int prot);
int hook_munmap(void *addr, size_t len);
void *hook_brk(void *addr);
int hook_fcntl(int fd, int cmd, long arg);

uint64_t hook_syscall_dispatch(uint64_t x0, uint64_t x1, uint64_t x2,
                               uint64_t x3, uint64_t x4, uint64_t x5,
                               uint64_t x8);
#endif

/* --- Linux -> macOS syscall translation layer --- */
long hook_syscall_enosys(void);
uintptr_t eom_host_tls_enter(void);
void eom_host_tls_leave(uintptr_t guest_tp);
long hook_personality(unsigned long persona);
long hook_ioprio_get(int which, int who);
long hook_ioprio_set(int which, int who, int priority);
struct linux_stat;
struct linux_sigaction;
struct linux_rlimit;
struct linux_dirent64;
struct linux_rusage;
struct linux_sysinfo;

long hook_exit_group(int code);
long hook_set_tid_address(void *tidptr);
long hook_set_robust_list(void *head, size_t len);
long hook_get_robust_list(int tid, void **head, size_t *len);
long hook_getpid(void);
long hook_getppid(void);
long hook_gettid(void);
int eom_allocate_guest_tid(void);
void eom_guest_threads_init(void);
void eom_guest_cred_init(void);
long hook_setuid(unsigned uid);
long hook_setgid(unsigned gid);
long hook_setreuid(unsigned ruid, unsigned euid);
long hook_setregid(unsigned rgid, unsigned egid);
long hook_setresuid(unsigned ruid, unsigned euid, unsigned suid);
long hook_getresuid(unsigned *ruid, unsigned *euid, unsigned *suid);
long hook_setresgid(unsigned rgid, unsigned egid, unsigned sgid);
long hook_getresgid(unsigned *rgid, unsigned *egid, unsigned *sgid);
long hook_setfsuid(unsigned uid);
long hook_setfsgid(unsigned gid);
long hook_setgroups(size_t size, const unsigned *groups);
long hook_time(long *tloc);
long hook_truncate(const char *path, int64_t length);
long hook_ftruncate(int fd, int64_t length);
long hook_getuid(void);
long hook_geteuid(void);
long hook_getgid(void);
long hook_getegid(void);
long hook_getsid(int pid);
long hook_setsid(void);
long hook_getgroups(int size, int *list);
long hook_getpgid(int pid);
long hook_setpgid(int pid, int pgid);
long hook_umask(int mask);
long hook_sched_yield(void);
long hook_sched_getscheduler(int pid);
long hook_sched_setscheduler(int pid, int policy, void *param);
long hook_sched_getparam(int pid, void *param);
long hook_sched_get_priority_max(int policy);
long hook_sched_get_priority_min(int policy);
long hook_sched_getaffinity(int pid, size_t cpusetsize, void *mask);
long hook_futex(void *uaddr, int op, int val, void *timeout, void *uaddr2,
                int val3);
long hook_tgkill(int tgid, int tid, int sig);
long hook_kill(int pid, int sig);
long hook_fork_safe(void);
long hook_tkill(int tid, int sig);
long hook_prctl(int option, unsigned long a2, unsigned long a3,
                unsigned long a4, unsigned long a5);
long hook_rt_sigaction(int sig, const struct linux_sigaction *act,
                       struct linux_sigaction *old, size_t sigsetsize);
long hook_rt_sigprocmask(int how, const uint64_t *set, uint64_t *old,
                         size_t sigsetsize);
long hook_rt_sigreturn(void);
long hook_sigaltstack(const void *ss, void *old);
long hook_clock_gettime(int id, struct timespec *tp);
/* Register the backend's pending-signal query (HVF); NULL disables it. */
void eom_set_guest_sig_interrupt(int (*fn)(void));
long hook_clock_settime(int id, const struct timespec *tp);
long hook_adjtimex(void *utx);
long hook_clock_adjtime(int id, void *utx);
long hook_clock_getres(int id, struct timespec *tp);
long hook_clock_nanosleep(int id, int flags, const struct timespec *req,
                          struct timespec *rem);
long hook_nanosleep(const struct timespec *req, struct timespec *rem);
struct itimerval;
long hook_setitimer(int which, const struct itimerval *nw,
                    struct itimerval *old);
long hook_getitimer(int which, struct itimerval *cur);
long hook_gettimeofday(struct timeval *tv, void *tz);
long hook_settimeofday(const struct timeval *tv, void *tz);
long hook_getrandom(void *buf, size_t len, unsigned int flags);
long hook_times(void *buf);
long hook_sysinfo(void *buf);
long hook_sendfile(int out_fd, int in_fd, long *offset, size_t count);
long hook_getrusage(int who, struct linux_rusage *buf);
long hook_wait4(int pid, int *status, int options, void *rusage);
long hook_capget(void *header, void *data);
long hook_capset(void *header, void *data);
long hook_getpriority(int which, int who);
long hook_setpriority(int which, int who, int niceval);
/* Linux clone namespace bits. NEWTIME shares the legacy clone exit-signal
 * field, so it is checked separately for clone3. */
#define EOM_CLONE_NAMESPACE_FLAGS 0x7e020000UL
#define EOM_CLONE_NEWTIME 0x80UL
long hook_unshare(int flags);
long hook_reboot(int magic1, int magic2, int cmd, void *arg);
/* ARM64 trampoline diagnostic: frame bookkeeping mismatch on release. */
void eom_frame_violation(uint64_t frame_top, uint64_t frame);
/* ARM64: dump the per-thread ring of recent syscall entries (crash handler). */
void eom_syscall_ring_dump(void);
/* Dump the per-thread ring of failed opens (path + errno). */
void eom_open_fail_dump(void);
long hook_sethostname(const char *name, size_t len);
long hook_getcpu(unsigned *cpu, unsigned *node, void *cache);
long hook_fallocate(int fd, int mode, long off, long len);
long hook_mknodat(int dirfd, const char *path, int mode, unsigned dev);
long hook_memfd_create(const char *name, unsigned flags);
long hook_pselect6(int nfds, void *readfds, void *writefds, void *exceptfds,
                   const struct timespec *timeout, const void *sigmask);
long hook_poll(void *fds, unsigned nfds, int timeout);
long hook_ppoll(void *fds, unsigned nfds, const struct timespec *timeout,
                const void *sigmask, size_t sigsetsize);
long hook_rt_sigsuspend(const uint64_t *mask, size_t sz);
long hook_rt_sigpending(uint64_t *set, size_t sz);
long hook_execve(const char *path, const char **argv, const char **envp);
extern const char *g_loader_path;
extern const char *g_loader_abs;
extern const char *g_guest_elf;
extern char *g_busybox_path;
extern void *g_guest_entry;
extern void **g_applet_main;
extern const char *g_applet_names;
extern const char *g_applet_names_end;
extern uintptr_t g_guest_tp;
/* Linux clone ABI: clone(flags, stack, ptid, tls, ctid). The trampoline
 * passes two extra args: resume_pc (svc+4, child's PC) in x6 and the
 * save-frame base in x7. */
long hook_clone(unsigned long flags, void *stack, int *ptid,
                unsigned long tls, int *ctid, unsigned long unused_x5,
                unsigned long resume_pc, void *frame);
void run_guest_thread(void *stack_top, uint64_t tls, uint64_t *regs);
long hook_socket(int domain, int type, int protocol);
long hook_socket_stub(void);
long hook_shutdown(int fd, int how);
long hook_connect(int fd, const void *sa, long salen);
long hook_bind(int fd, const void *sa, long salen);
long hook_accept(int fd, void *sa, void *salenp);
long hook_accept4(int fd, void *sa, void *salenp, int flags);
long hook_listen(int fd, int backlog);
long hook_getsockname(int fd, void *sa, void *salenp);
long hook_getpeername(int fd, void *sa, void *salenp);
long hook_sendto(int fd, const void *buf, size_t len, int flags,
                 const void *sa, long salen);
long hook_recvfrom(int fd, void *buf, size_t len, int flags, void *sa,
                   void *salenp);
long hook_sendmsg(int fd, const void *msg, int flags);
long hook_sendmmsg(int fd, void *vec, unsigned vlen, int flags);
long hook_recvmsg(int fd, void *msg, int flags);
long hook_socketpair(int domain, int type, int protocol, int *sv);
long hook_setsockopt(int fd, int level, int opt, const void *val, long len);
long hook_getsockopt(int fd, int level, int opt, void *val, void *lenp);
long hook_shutdown(int fd, int how);
long hook_openat(int dirfd, const char *path, int flags, int mode);
long hook_creat(const char *path, int mode);
long hook_close_fd(int fd);
long hook_read_g(int fd, void *buf, size_t n);
long hook_write_g(int fd, const void *buf, size_t n);
struct iovec;
long hook_pread64(int fd, void *buf, size_t count, long off);
long hook_pwrite64(int fd, const void *buf, size_t count, long off);
long hook_readv(int fd, const struct iovec *iov, int iovcnt);
long hook_writev(int fd, const struct iovec *iov, int iovcnt);
long hook_preadv(int fd, const struct iovec *iov, int iovcnt, long off);
long hook_pwritev(int fd, const struct iovec *iov, int iovcnt, long off);
long hook_pipe2(int fds[2], int flags);
long hook_eventfd2(unsigned int initval, int flags);
long hook_timerfd_create(int clockid, int flags);
long hook_timerfd_settime(int fd, int flags, const void *new_value,
                          void *old_value);
long hook_timerfd_gettime(int fd, void *value);
long hook_inotify_init1(int flags);
long hook_inotify_init(void);
long hook_inotify_add_watch(int fd, const char *path, uint32_t mask);
long hook_inotify_rm_watch(int fd, int wd);
long hook_io_setup(unsigned nr_events, void *ctxp);
long hook_io_destroy(unsigned long ctx);
long hook_io_submit(unsigned long ctx, long nr, void *iocbpp);
long hook_io_getevents(unsigned long ctx, long min_nr, long nr, void *events,
                       struct timespec *timeout);
long hook_io_cancel(unsigned long ctx, void *iocb, void *result);
long hook_io_pgetevents(unsigned long ctx, long min_nr, long nr, void *events,
                        struct timespec *timeout, void *sigmask);
long hook_epoll_create1(int flags);
long hook_epoll_ctl(int epfd, int op, int fd, void *event);
long hook_epoll_pwait(int epfd, void *events, int maxevents, int timeout,
                      const void *sigmask, size_t sigsetsize);
long hook_epoll_pwait2(int epfd, void *events, int maxevents,
                       const struct timespec *timeout, const void *sigmask,
                       size_t sigsetsize);
long hook_dup(int fd);
long hook_dup3(int oldfd, int newfd, int flags);
long hook_dup2(int oldfd, int newfd);
long hook_fcntl_cmd(int fd, int cmd, long arg);
long hook_flock(int fd, int operation);
long hook_ioctl(int fd, unsigned long req, unsigned long arg);
long hook_lseek(int fd, long offset, int whence);
long hook_faccessat(int dirfd, const char *path, int mode, int flags);
long hook_faccessat2(int dirfd, const char *path, int mode, int flags);
long hook_readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz);
long hook_chdir(const char *path);
long hook_chroot(const char *path);
extern const char *g_chroot_dir;
/* --no-root: o convidado ve a identidade do usuario que iniciou o launcher
 * em vez de uid/gid 0 dentro do chroot. */
extern int g_guest_forward_user;
uint32_t eom_guest_uid(void);
uint32_t eom_guest_gid(void);
extern int g_prefer_low_mmap;
/* Faixa de vaddrs da imagem principal em runtime (para recuperacao de
 * ponteiros absolutos nao rebaseados de ET_EXEC). */
extern uint64_t g_main_image_vmin, g_main_image_vmax;
/* Contadores de progresso (EOM_PROGRESS_REPORT). */
extern unsigned long g_eom_syscalls, g_eom_ro_repairs, g_eom_slot_repairs;
void eom_fault_summary(void);
/* Slots de .rodata da imagem principal cujo valor aponta para dentro dela:
 * candidatos a ponteiro absoluto nao rebaseado de ET_EXEC. */
typedef struct { uint64_t value; uintptr_t slot; } eom_ro_ptr_t;
extern eom_ro_ptr_t *g_ro_ptrs;
extern size_t g_ro_ptr_count;
const char *map_guest_path(const char *path, char *tmp, size_t n);
const char *map_guest_path_at(int dirfd, const char *path, int follow_final, char *tmp, size_t n);
extern void *jit_region_external;
extern size_t jit_region_external_size;
/* O arm64 sobrescreve os valores do asm-generic (arch/arm64/asm/fcntl.h):
 * O_DIRECTORY=0x4000, O_NOFOLLOW=0x8000, O_LARGEFILE=0x20000. O x86-64 usa
 * os valores genericos. O_LARGEFILE nao e flag real no Darwin e e ignorado
 * (a musl o passa em todo open). */
#if defined(__x86_64__)
#define LINUX_O_DIRECTORY 0x10000
#define LINUX_O_NOFOLLOW 0x20000
/* x86-64 argument frame exposed by eom_cur_frame() while a syscall hook
 * runs: the six SysV GP argument registers in ABI order
 * (rdi, rsi, rdx, rcx, r8, r9) followed by the guest stack pointer at the
 * call site (stack arguments start at sp + 8). */
typedef struct {
  uint64_t gp[6];
  uint64_t sp;
  uint64_t xmm[8][2]; /* xmm0-7, low then high half */
} eom_amd64_arg_frame_t;
void *eom_cur_frame(void);
/* Per-thread JIT W^X state (0 = writable). Records the caller of the last
 * enable for crash diagnostics. */
void eom_jit_protect(int enable);
int eom_jit_protect_state(uintptr_t *caller);
int eom_jit_protect_history(uintptr_t *out, int max);
void eom_jit_reset_after_fork(void);
void *hook_brk_g(void *addr);
int eom_hw_watch_extra(uintptr_t addr);
void arch_reset_jit_region(void);
#else
#define LINUX_O_DIRECTORY 0x4000
#define LINUX_O_NOFOLLOW 0x8000
#endif
extern uint64_t g_guest_page_size;
int to_linux_errno(int error);
/* ARM64: retoma em uc->pc restaurando x18 (perdido no sigreturn do Darwin). */
int arch_restore_x18_on_resume(void *ucontext);
extern int jit_region_external_plain;
long hook_fchdir(int fd);
long hook_getcwd(char *buf, size_t size);
long hook_mkdirat(int dirfd, const char *path, int mode);
long hook_unlinkat(int dirfd, const char *path, int flags);
long hook_renameat(int olddir, const char *oldpath, int newdir,
                   const char *newpath);
long hook_renameat2(int olddir, const char *oldpath, int newdir,
                    const char *newpath, unsigned flags);
long hook_fadvise64(int fd, long long off, long long len, int advice);
long hook_syncfs(int fd);
long hook_mlock(const void *addr, size_t len);
long hook_mlock2(const void *addr, size_t len, int flags);
long hook_munlock(const void *addr, size_t len);
long hook_mlockall(int flags);
long hook_munlockall(void);
long hook_membarrier(int cmd, unsigned flags, int cpu);
long hook_pkey_mprotect(void *addr, size_t len, int prot, int pkey);
long hook_pkey_alloc(unsigned flags, unsigned long init_val);
long hook_pkey_free(int pkey);
long hook_symlinkat(const char *target, int dirfd, const char *linkpath);
long hook_linkat(int olddir, const char *oldpath, int newdir,
                 const char *newpath, int flags);
long hook_fchmod(int fd, int mode);
long hook_fchmodat(int dirfd, const char *path, int mode, int flags);
long hook_fchown(int fd, int uid, int gid);
long hook_fchownat(int dirfd, const char *path, int uid, int gid, int flags);
struct linux_statfs;
long hook_statfs(const char *path, struct linux_statfs *buf);
long hook_fstatfs(int fd, struct linux_statfs *buf);
long hook_utimensat(int dirfd, const char *path, const struct timespec *ts,
                    int flags);
long hook_sync(void);
long hook_setxattr(const char *path, const char *name, const void *value,
                   size_t size, int flags);
long hook_lsetxattr(const char *path, const char *name, const void *value,
                    size_t size, int flags);
long hook_fsetxattr(int fd, const char *name, const void *value, size_t size,
                    int flags);
long hook_getxattr(const char *path, const char *name, void *value,
                   size_t size);
long hook_lgetxattr(const char *path, const char *name, void *value,
                    size_t size);
long hook_fgetxattr(int fd, const char *name, void *value, size_t size);
long hook_listxattr(const char *path, char *list, size_t size);
long hook_llistxattr(const char *path, char *list, size_t size);
long hook_flistxattr(int fd, char *list, size_t size);
long hook_removexattr(const char *path, const char *name);
long hook_lremovexattr(const char *path, const char *name);
long hook_fremovexattr(int fd, const char *name);
long hook_splice(int fd_in, long long *off_in, int fd_out, long long *off_out,
                 size_t len, unsigned flags);
long hook_tee(int fd_in, int fd_out, size_t len, unsigned flags);
long hook_vmsplice(int fd, const void *iov, unsigned long nr,
                   unsigned flags);
long hook_seccomp(unsigned op, unsigned flags, const void *args);
long hook_waitid(int idtype, int id, void *infop, int options);
long hook_execveat(int dirfd, const char *path, const char **argv,
                   const char **envp, int flags);
long hook_openat2(int dirfd, const char *path, const void *how, size_t size);
long hook_eperm(void);
long hook_mount(const char *source, const char *target, const char *type,
                unsigned long flags, const void *data);
long hook_umount2(const char *target, int flags);
long hook_noop(void);
long hook_close_range(unsigned first, unsigned last, unsigned flags);
long hook_name_to_handle_at(int dirfd, const char *path, void *handle,
                            int *mount_id, int flags);
long hook_open_by_handle_at(int mount_fd, void *handle, int flags);
long hook_process_vm_readv(int pid, const struct iovec *liov,
                           unsigned long liovcnt, const struct iovec *riov,
                           unsigned long riovcnt, unsigned long flags);
long hook_process_vm_writev(int pid, const struct iovec *liov,
                            unsigned long liovcnt, const struct iovec *riov,
                            unsigned long riovcnt, unsigned long flags);
long hook_get_mempolicy(int *mode, unsigned long *nodemask,
                        unsigned long maxnode, void *addr,
                        unsigned long flags);
long hook_sched_getattr(int pid, void *attr, unsigned size, unsigned flags);
long hook_sched_setattr(int pid, void *attr, unsigned flags);
long hook_pidfd_open(int pid, unsigned flags);
long hook_pidfd_send_signal(int pidfd, int sig, void *info, unsigned flags);
long hook_pidfd_getfd(int pidfd, int targetfd, unsigned flags);
int eom_pidfd_make(int pid);
long hook_clone3(void *uargs, size_t size, unsigned long unused_x2, unsigned long unused_x3,
                 unsigned long unused_x4, unsigned long unused_x5, unsigned long resume_pc,
                 void *frame);
long hook_sync_file_range(int fd, long long off, long long nbytes,
                          unsigned flags);
long hook_remap_file_pages(void *addr, size_t size, int prot, size_t pgoff,
                           int flags);
long hook_sched_rr_get_interval(int pid, struct timespec *tp);
long hook_kcmp(int pid1, int pid2, int type, unsigned long idx1,
               unsigned long idx2);
long hook_mbind(void *addr, unsigned long len, int mode,
                unsigned long *nodemask, unsigned long maxnode,
                unsigned flags);
long hook_set_mempolicy(int mode, unsigned long *nodemask,
                        unsigned long maxnode);
long hook_select(int nfds, void *rfds, void *wfds, void *efds,
                 struct timeval *tv);
long hook_utime(const char *path, const void *times);
long hook_copy_file_range(int fd_in, long long *off_in, int fd_out,
                          long long *off_out, size_t len, unsigned flags);
long hook_preadv2(int fd, const struct iovec *iov, int iovcnt, long off,
                  long off_hi, int flags);
long hook_pwritev2(int fd, const struct iovec *iov, int iovcnt, long off,
                   long off_hi, int flags);
long hook_recvmmsg(int fd, void *vec, unsigned vlen, unsigned flags,
                   struct timespec *timeout);
long hook_fchmodat2(int dirfd, const char *path, int mode, int flags);
long hook_cachestat(int fd, unsigned long cstart, unsigned long clen,
                    void *cstat, unsigned flags);
long hook_mseal(void *addr, size_t len, unsigned long flags);
long hook_process_madvise(int pidfd, const struct iovec *iov, size_t vlen,
                          int advice, unsigned flags);
long hook_sched_setparam(int pid, const void *param);
long hook_mq_open(const char *name, int oflag, int mode, void *attr);
long hook_mq_unlink(const char *name);
long hook_mq_timedsend(int mqd, const char *msg, size_t len, unsigned prio,
                      const struct timespec *abs);
long hook_mq_timedreceive(int mqd, char *msg, size_t len, unsigned *prio,
                         const struct timespec *abs);
long hook_mq_getsetattr(int mqd, const void *newattr, void *oldattr);
long hook_mq_notify(int mqd, const void *sevp);
long hook_shmget(uint32_t key, size_t size, int shmflg);
long hook_shmat(int shmid, void *shmaddr, int shmflg);
long hook_shmdt(void *addr);
long hook_shmctl(int shmid, int cmd, void *buf);
long hook_msgget(uint32_t key, int msgflg);
long hook_msgsnd(int msqid, const void *msgp, size_t msgsz, int msgflg);
long hook_msgrcv(int msqid, void *msgp, size_t msgsz, long msgtyp, int msgflg);
long hook_msgctl(int msqid, int cmd, void *buf);
long hook_semget(uint32_t key, int nsems, int semflg);
long hook_semop(int semid, const void *sops, size_t nsops);
long hook_semtimedop(int semid, const void *sops, size_t nsops,
                     const struct timespec *timeout);
long hook_semctl(int semid, int semnum, int cmd, long arg);
long hook_add_key(const char *type, const char *descr,
                   const void *payload, size_t plen, int32_t keyring);
long hook_request_key(const char *type, const char *descr,
                      const char *callout_info, int32_t dest_keyring);
long hook_keyctl(int op, unsigned long a2, unsigned long a3, unsigned long a4,
                 unsigned long a5);
long hook_futex_waitv(void *waiters, unsigned nr, unsigned flags,
                      const struct timespec *timeout, int clkid);
long hook_futex_wake(void *uaddr, unsigned long mask, int nr_wake,
                     unsigned int flags);
long hook_futex_wait(void *uaddr, unsigned long val, unsigned long mask,
                     unsigned int flags, const struct timespec *timeout,
                     int clockid);
long hook_futex_requeue(void *waiters, unsigned int flags, int nr_wake,
                        int nr_requeue);
long hook_vhangup(void);
long hook_restart_syscall(void);
long hook_rt_sigqueueinfo(int pid, int sig, void *info);
long hook_rt_tgsigqueueinfo(int tgid, int tid, int sig, void *info);
long hook_rseq(void *area, uint32_t len, int flags, uint32_t sig);
long hook_bpf(int cmd, void *attr, unsigned int size);
long hook_perf_event_open(void *attr_ptr, int pid, int cpu, int group_fd,
                              unsigned long flags);
long hook_ptrace(int request, int pid, void *addr, void *data,
                 unsigned long unused_x4, unsigned long unused_x5,
                 unsigned long resume_pc, void *frame);
long hook_eopnotsupp(void);
long hook_io_uring_setup(unsigned entries, void *params);
long hook_io_uring_enter(unsigned fd, unsigned to_submit,
                         unsigned min_complete, unsigned flags,
                         const void *sig, size_t sigsz);
long hook_io_uring_register(unsigned fd, unsigned opcode, void *arg,
                            unsigned nr_args);
long hook_rt_sigtimedwait(const uint64_t *set, void *info,
                          const struct timespec *timeout,
                          size_t sigsetsize);
long hook_signalfd4(int fd, const uint64_t *mask, size_t sigsetsize, int flags);
long hook_signalfd(int fd, const uint64_t *mask, size_t sigsetsize);
long hook_fsync(int fd);
long hook_readahead(int fd, int64_t offset, size_t count);
long hook_fdatasync(int fd);
long hook_fstat(int fd, struct linux_stat *buf);
long hook_newfstatat(int dirfd, const char *path, struct linux_stat *buf,
                     int flags);
long hook_statx(int dirfd, const char *path, int flags, unsigned int mask,
                void *buf);
long hook_getdents64(int fd, void *buf, size_t count);
void init_proc_fs(void);
void *hook_mmap2(void *addr, size_t len, int prot, int flags, int fd,
                 off_t off);
long hook_mremap(void *oldaddr, size_t oldsize, size_t newsize, int flags,
                 void *newaddr);
long hook_munmap_g(void *addr, size_t len);
long hook_mprotect_g(void *addr, size_t len, int prot);
long hook_madvise(void *addr, size_t len, int advice);
long hook_msync(void *addr, size_t len, int flags);
long hook_mincore(void *addr, size_t len, unsigned char *vec);
long hook_prlimit64(int pid, int resource, const struct linux_rlimit *newlim,
                    struct linux_rlimit *oldlim);
long hook_getrlimit(int resource, struct linux_rlimit *buf);
long hook_setrlimit(int resource, const struct linux_rlimit *buf);
long hook_uname(void *buf);

/* These arenas are shared with linux_syscalls.c on both host architectures. */
extern void *guest_heap_base;
extern size_t guest_heap_size;
extern void *guest_brk_cur;
extern void *guest_mmap_arena;
extern size_t guest_mmap_used;

/* Register the loader's PROT_NONE arena so near JIT pools can be carved
 * from it when no free address space exists around a syscall site. */
void arch_set_arena_range(uint64_t base, uint64_t size);
/* Lower bound for JIT pools carved from the arena. */
void arch_set_arena_floor(uintptr_t floor);
#ifdef __aarch64__
void run_linux_entry(void (*entry)(void), int argc, const char **argv,
                     void *stack_top)
    __attribute__((noreturn));
void scan_for_syscalls(void *seg, size_t size, void *stack);
void arch_reset_jit_region(void);
/* Reserve trampoline space adjacent to the module being patched. */
void arch_set_module_jit(void *region, size_t size);

extern uint8_t trampoline_defined_syscall[];
extern uint8_t trampoline_defined_syscall_patch_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_handler[];
extern uint8_t trampoline_defined_syscall_patch_jit_top_fn[];
extern uint8_t trampoline_defined_syscall_patch_fallback_fn[];
extern uint8_t trampoline_defined_syscall_patch_retaddr_arg[];
extern uint8_t trampoline_defined_syscall_patch_x18_enter[];
extern uint8_t trampoline_defined_syscall_patch_exit_tp[];
extern uint8_t trampoline_defined_syscall_patch_point_retaddr[];
extern uint8_t trampoline_defined_syscall_end[];
extern uint8_t trampoline_undefined_syscall[];
extern uint8_t trampoline_undefined_syscall_patch_stack[];
extern uint8_t trampoline_undefined_syscall_patch_function[];
extern uint8_t trampoline_undefined_syscall_patch_x18_enter[];
extern uint8_t trampoline_undefined_syscall_patch_jit_top_fn[];
extern uint8_t trampoline_undefined_syscall_patch_fallback_fn[];
extern uint8_t trampoline_undefined_syscall_patch_retaddr_arg[];
extern uint8_t trampoline_undefined_syscall_patch_exit_tp[];
extern uint8_t trampoline_undefined_syscall_patch_point[];
extern uint8_t trampoline_undefined_syscall_end[];
extern uint8_t run_linux_entry_end[];

/* Per-host-thread JIT stack slices and save frames (src/lib/eom/core/arch/arm64/syscall_hook.c).
 * eom_jit_stack_top() returns the top of the calling host thread's slice
 * (created lazily, stored in pthread-specific storage). The word at
 * top-16 is a cursor: the base of the innermost live save frame. */
void *eom_jit_stack_top(void);
void *eom_cur_frame(void);
/* Per-thread JIT W^X state (0 = writable). Records the caller of the last
 * enable for crash diagnostics. */
void eom_jit_protect(int enable);
int eom_jit_protect_state(uintptr_t *caller);
int eom_jit_protect_history(uintptr_t *out, int max);
void eom_jit_reset_after_fork(void);
uint64_t eom_guest_tp_fallback(void);
extern __thread uintptr_t g_thread_guest_tp_good;

#define GUEST_MMAP_ARENA_SIZE (512ULL * 1024 * 1024)

void *hook_brk_g(void *addr);
long hook_mprotect_g(void *addr, size_t len, int prot);
long hook_munmap_g(void *addr, size_t len);
#endif
#endif

#endif /* ELF_ON_MAC_H */

/* PT_GNU_STACK / PT_GNU_RELRO of the guest executable. The stack accessors
 * report what the guest asked for: an executable stack (rare) or a stack
 * larger than the launcher default. */
int eom_guest_stack_exec(void);
/* Publish the cross-process memory service (started at guest startup). */
void eom_peer_server_start(void);

size_t eom_guest_stack_bytes(size_t fallback);

/* Patch de syscalls em modulo compartilhado carregado. */
void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size, int is_dyn);
#if defined(__aarch64__) || defined(__arm64__)
void arch_patch_module_sections(void *base, uint64_t vaddr_lo, size_t size);
#endif

