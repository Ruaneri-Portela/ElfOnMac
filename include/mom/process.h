#ifndef MOM_PROCESS_H
#define MOM_PROCESS_H

#include <stddef.h>
#include <stdint.h>

#include "mom/macho.h"
#include "mrc/guest_memory.h"
#include "mrc/status.h"

/* MachOnMac guest process: maps a Mach-O image and prepares entry.
 *
 * The image is flattened into one host reservation covering the whole guest
 * address span. On 16 KiB hosts this keeps 4 KiB guest segments that share a
 * host page correct: the page receives the union of the segment protections
 * and no segment is silently dropped. Per-host-page protection is recorded
 * so a later software-check layer can refine it. */

typedef struct mom_process mom_process_t;
typedef struct mom_personality mom_personality_t;

typedef struct mom_process_options {
    /* 0 chooses a free slide automatically. */
    uint64_t slide;
    /* Keep writable pages writable after loading (data segments). */
    int apply_protections;
    /* Rewrite guest syscall instructions to trap into the personality. */
    int patch_syscalls;
    /* 32-bit guests: back guest memory with a 4 GiB host window instead of
     * mapping the low 4 GiB (reserved by arm64 macOS). */
    int use_window;
    /* Map an auxiliary 32-bit image into an existing guest window. This
     * creates an image-only mapping; the owner retains the window. */
    uint64_t shared_window_base;
    /* Diagnostic/prototype: enter at this guest address instead of the image
     * entry, with a raw kernel-style initial stack. */
    uint64_t entry_override;
    int kernel_entry;
} mom_process_options_t;

mrc_status_t mom_process_create(const mom_macho_t *image,
                                const mom_process_options_t *options,
                                mom_process_t **out);
void mom_process_destroy(mom_process_t *process);

uint64_t mom_process_base(const mom_process_t *process);
uint64_t mom_process_slide(const mom_process_t *process);
/* Non-zero when 32-bit guests are backed by a 4 GiB host window. */
uint64_t mom_process_window_base(const mom_process_t *process);
const char *mom_process_image_path(const mom_process_t *process);
/* Translate a guest pointer to the host address backing it. */
uint64_t mom_process_guest_to_host(const mom_process_t *process,
                                  uint64_t address);
uint64_t mom_process_entry(const mom_process_t *process);
const char *mom_process_engine(const mom_process_t *process);
uint64_t mom_process_patched_syscalls(const mom_process_t *process);
/* The image needs dyld/libSystem, which MOM does not implement yet. */
int mom_process_requires_dyld(const mom_process_t *process);
/* The image is a dyld-style executable whose entry is main(argc, argv, envp). */
int mom_process_main_entry(const mom_process_t *process);
/* Raw kernel-style entry (argc/argv/envp/apple on the stack, no register ABI). */
int mom_process_kernel_entry(const mom_process_t *process);
uint32_t mom_process_cpu_type(const mom_process_t *process);
uint64_t mom_process_image_size(const mom_process_t *process);

/* Copy the loaded image bytes for a guest address range. */
mrc_status_t mom_process_read(const mom_process_t *process, uint64_t address,
                              void *buffer, size_t size);
/* Write into a mapped, writable guest range (image pages or guest stack). */
mrc_status_t mom_process_write(const mom_process_t *process, uint64_t address,
                               const void *buffer, size_t size);
/* Darwin initial-stack pointer prepared for the guest entry. */
uint64_t mom_process_stack_top(const mom_process_t *process);
/* Guest virtual address of the top of the process stack region. */
uint64_t mom_process_user_stack_top(const mom_process_t *process);
uint64_t mom_process_stack_size(const mom_process_t *process);
/* Temporarily change host-page protection inside the image (used by dyld
 * binding). Restoring uses the recorded per-page guest protection. */
mrc_status_t mom_process_set_writable(mom_process_t *process, uint64_t address,
                                      size_t size, int writable);
/* Executable return stub used by dyld-less leaf entries. */
uint64_t mom_process_return_stub(const mom_process_t *process);
uint64_t mom_process_return_stub_size(const mom_process_t *process);
/* Guest address of the initializer-completion stub (x86-64 only). */
uint64_t mom_process_initializer_stub(const mom_process_t *process);
/* Base of the dyld shared cache mapped into this process (0 if none). */
void mom_process_set_shared_cache_base(mom_process_t *process, uint64_t base);
uint64_t mom_process_shared_cache_base(const mom_process_t *process);
/* Per-thread TLS block (FS base) and bump allocator for guest modules. */
uint64_t mom_process_tls_base(const mom_process_t *process);
uint64_t mom_process_tls_alloc(mom_process_t *process, uint64_t size,
                               uint64_t alignment, uint64_t *offset);
/* Extra executable ranges in the guest address space (for example the
 * libSystem shim mapped by dyld). */
mrc_status_t mom_process_add_exec_range(mom_process_t *process, uint64_t base,
                                        uint64_t size);
/* Register an auxiliary guest range with its MRC protection bits. */
mrc_status_t mom_process_add_aux_range(mom_process_t *process, uint64_t base,
                                       uint64_t size, uint32_t prot);
/* Remove auxiliary ranges overlapping [base, base + size). */
void mom_process_remove_aux_range(mom_process_t *process, uint64_t base,
                                  uint64_t size);
int mom_process_aux_range_at(const mom_process_t *process, uint64_t address,
                             uint64_t *base, uint64_t *size);
int mom_process_range_available(const mom_process_t *process, uint64_t base,
                                uint64_t size);
mrc_status_t mom_process_register_aux_image(mom_process_t *process,
                                            const mom_process_t *image);
void mom_process_unregister_aux_image(mom_process_t *process,
                                      const mom_process_t *image);
int mom_process_executable_range(const mom_process_t *process, uint64_t address,
                                 uint64_t *base, uint64_t *size);

/* Guest-page permissions for translated engines, independent of host page size. */
int mom_process_guest_page_prot(const mom_process_t *process,uint64_t page,uint32_t *prot);

/* Range check for the personality: image pages and the guest stack. */
int mom_process_check_range(void *context, uint64_t address, size_t size,
                            int write);

/* Execute the image in a forked child when a matching execution engine is
 * available (native same-ISA today; FEX is a later backend). When personality
 * is non-NULL its syscall bridge is installed in the child. The parent's
 * mappings are untouched. */
mrc_status_t mom_process_run(mom_process_t *process,
                             mom_personality_t *personality,
                             int *exit_status);

#endif
