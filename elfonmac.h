#ifndef ELF_ON_MAC_H
#define ELF_ON_MAC_H

#define _GNU_SOURCE

/* logs informativos apenas com ELFONMAC_VERBOSE=1 */
extern int elfonmac_verbose;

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
/*  Interface da camada especifica por arquitetura                     */
/* ------------------------------------------------------------------ */
int arch_machine(void);                   /* EM_AARCH64 / EM_X86_64 */
void arch_patch_segment(void *seg, size_t size);
void arch_enter(void *entry, int argc, const char **argv);
void arch_set_load_info(uint64_t vmin, uint64_t vmax, int64_t bias);
void arch_add_exec_range(uint64_t addr, size_t size);
void arch_add_imm_addr(uint64_t vaddr);
void arch_add_fs_addr(uint64_t vaddr);
uint64_t guest_to_host(uint64_t a);
int64_t guest_bias(void);
void arch_set_auxv(uint64_t phdr, uint64_t phent, uint64_t phnum,
                   uint64_t entry);
void arch_get_guest_args(const char ***argv, int *argc);
uint64_t elfonmac_get_fsbase(void); /* TLS do convidado (por thread) */
uint64_t elfonmac_get_hook_stack(void); /* stack de hook por thread */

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
/*  ARM64: trampolines em assembly (arquivo movido para arch/arm64)    */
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

void run_linux_entry(void (*entry)(void), int argc, const char **argv)
    __attribute__((noreturn));
void scan_for_syscalls(void *seg, size_t size, void *stack);

extern uint8_t trampoline_defined_syscall[];
extern uint8_t trampoline_defined_syscall_patch_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_handler[];
extern uint8_t trampoline_defined_syscall_patch_point_retaddr[];
extern uint8_t trampoline_defined_syscall_end[];
extern uint8_t trampoline_undefined_syscall[];
extern uint8_t trampoline_undefined_syscall_patch_stack[];
extern uint8_t trampoline_undefined_syscall_patch_function[];
extern uint8_t trampoline_undefined_syscall_patch_point[];
extern uint8_t trampoline_undefined_syscall_end[];
extern uint8_t run_linux_entry_end[];
#endif

#endif /* ELF_ON_MAC_H */

/* Patch de syscalls em modulo compartilhado carregado. */
void arch_patch_module(void *base, uint64_t vaddr_lo, size_t size);
