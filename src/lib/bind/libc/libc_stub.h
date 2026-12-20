#ifndef EOM_LIBC_STUB_H
#define EOM_LIBC_STUB_H
#include <stddef.h>
#include <stdint.h>
#define EOM_LIBC_NR_BASE 0x3000
#define EOM_LIBC_CODE_SIZE 65536
typedef long (*eom_libc_fn)(long,long,long,long,long,long);
eom_libc_fn eom_libc_hook(long nr);
int eom_libc_stub_active(void);
int eom_libc_prepare(void *storage, size_t size);
uint64_t eom_libc_resolve(const char *name);
int eom_libc_relocate(int fd, const void *header, void *base,
                      uint64_t lo, uint64_t hi);
int eom_libc_missing(int fd, const void *header, const char *interp,
                     const char *elf_path);
#endif
