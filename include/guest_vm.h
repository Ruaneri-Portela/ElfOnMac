#ifndef EOM_GUEST_VM_H
#define EOM_GUEST_VM_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#define EOM_VM_MAX_IMAGE (256ULL * 1024 * 1024)
/* The main executable spans more than the branch-trampoline window. */
#define EOM_VM_MAX_MAIN_IMAGE (512ULL * 1024 * 1024)
/* All dynamic guest mappings must enter this registry. Loader/JIT/host
 * allocations must not. This prevents accidental destructive syscalls,
 * not arbitrary native guest instructions (ElfOnMac is not a sandbox). */
int eom_vm_init(size_t budget, size_t single);
void *eom_vm_map_code_image(size_t len);
int eom_vm_register_image(void *addr, size_t len);
void eom_vm_erase_images(void);
void *eom_vm_map(void *addr,size_t len,int prot,int flags,int fd,off_t off,
                 int noreplace);
int eom_vm_unmap(void *addr,size_t len);
int eom_vm_unmap_guest(void *addr,size_t len,size_t guest_page);
int eom_vm_protect(void *addr,size_t len,int prot);
int eom_vm_advise(void *addr,size_t len,int advice);
int eom_vm_advise_guest(void *addr,size_t len,int advice,size_t guest_page);
int eom_vm_mincore_guest(void *addr,size_t len,unsigned char *vec,size_t guest_page);
int eom_vm_sync(void *addr,size_t len,int flags);
int eom_vm_mincore(void *addr,size_t len,unsigned char *vec);
int eom_vm_can_read(void *addr,size_t len);
int eom_vm_can_write(void *addr,size_t len);
/* Real address-space check (mach_vm_region) for a range, read or write. */
int eom_proc_vm_addr_ok(uintptr_t addr, size_t len, int write);
#if defined(__aarch64__) || defined(__arm64__)
int eom_vm_jit_store(uintptr_t pc, uintptr_t addr, const void *src, size_t size, int release,
                     void (*write_protect)(int));
#endif
int eom_vm_overlaps_registered_except(uintptr_t lo,uintptr_t hi,uintptr_t ex_lo,uintptr_t ex_hi);
size_t eom_vm_bytes(void);
int eom_vm_futex_shared(const void *addr);
int eom_vm_query(const void *addr,uintptr_t *,uintptr_t *,int *,int *,int *);
int eom_vm_query_try(const void *addr,uintptr_t *,uintptr_t *,int *,int *,int *);
size_t eom_vm_find_word(uint64_t needle,uintptr_t *out,size_t max,size_t budget);
#endif
