#define _GNU_SOURCE
#ifndef _ELF_ON_MAC
#define _ELF_ON_MAC 1

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

ssize_t hook_write(int fd, const void *buf, size_t len);
ssize_t hook_read(int fd, void *buf, size_t sz);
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

void scan_for_syscalls(void *seg, size_t size, void * stack);

extern uint8_t trampoline_defined_syscall[];
extern uint8_t trampoline_undefined_syscall_patch_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_stack[];
extern uint8_t trampoline_defined_syscall_patch_point_handler[];
extern uint8_t trampoline_defined_syscall_patch_point_retaddr[];
extern uint8_t trampoline_defined_syscall_end[];

extern uint8_t trampoline_undefined_syscall[];
extern uint8_t trampoline_undefined_syscall_patch_function[];
extern uint8_t trampoline_undefined_syscall_patch_point[];
extern uint8_t trampoline_undefined_syscall_end[];

extern uint8_t run_linux_entry_end[];
#endif