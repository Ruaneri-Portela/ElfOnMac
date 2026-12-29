#include "mom/process.h"

#include "i386_frameworks.h"
#include "mom/trap.h"
#include "mrc/log.h"
#include "mrc/platform.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct mom_page {
    uint32_t prot; /* union of the segment protections covering the page */
} mom_page_t;

typedef struct mom_aux_range {
    uint64_t base;
    uint64_t size;
    uint32_t prot;
} mom_aux_range_t;

struct mom_process {
    char *image_path;
    void *reservation;
    uint64_t host_base;
    uint64_t host_span;
    uint64_t slide;
    uint64_t entry;
    uint64_t guest_base;
    uint64_t guest_span;
    uint64_t window_base; /* 4 GiB guest window, 0 when identity mapped */
    int owns_window;
    uint64_t window_size;
    uint64_t patched_syscalls;
    int requires_dyld;
    int entry_returns;
    int main_entry;
    int kernel_entry;
    uint32_t cpu_type;
    mom_segment_t *segments;
    size_t segment_count;
    mom_page_t *pages;
    size_t page_count;
    void *stack;
    size_t stack_size;
    void *return_stub;
    size_t return_stub_size;
    void *tls;
    size_t tls_size;
    uint64_t tls_used;
    uint64_t shared_cache_base;
    mom_aux_range_t *aux_ranges;
    size_t aux_range_count;
    size_t aux_range_capacity;
    const char *engine;
};

static uint64_t round_up(uint64_t value, uint64_t alignment) {
    uint64_t mask = alignment - 1;
    if (value > UINT64_MAX - mask) return UINT64_MAX;
    return (value + mask) & ~mask;
}

static void release_reservation(void *reservation, uint64_t host_span,
                                void *window_mapping, uint64_t window_size) {
    if (reservation && reservation != MAP_FAILED)
        munmap(reservation, (size_t)host_span);
    if (window_mapping && window_mapping != MAP_FAILED)
        munmap(window_mapping, window_size);
}

static int host_cpu_type(void) {
#if defined(__aarch64__) || defined(__arm64__)
    return MOM_CPU_TYPE_ARM64;
#elif defined(__x86_64__)
    return MOM_CPU_TYPE_X86_64;
#else
    return MOM_CPU_TYPE_I386;
#endif
}

#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
/* Assembly handoff: switches to the guest stack and never returns to C. */
extern void mom_enter_guest(void *stack_pointer, uint64_t entry)
    __attribute__((noreturn));
/* Variant for entries that return like a function (dyld-less leaf images). */
extern void mom_enter_guest_call(void *stack_pointer, uint64_t entry)
    __attribute__((noreturn));
#endif

static const char *select_engine(uint32_t cpu_type) {
    if ((int)cpu_type == host_cpu_type()) return "native";
    if (cpu_type == MOM_CPU_TYPE_POWERPC || cpu_type == MOM_CPU_TYPE_POWERPC64) return "unicorn";
    if (cpu_type == MOM_CPU_TYPE_X86_64 || cpu_type == MOM_CPU_TYPE_I386)
        return "fex";
    return "none";
}

/* Rewrites guest syscall sites to trap into the personality. Runs while the
 * reservation is still writable, before the final page protections. */
static uint64_t patch_syscall_sites(const mom_macho_t *image, uint64_t slide,
                                    uint32_t cpu_type) {
    uint64_t count = 0;
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (!(segment->initprot & 4) || !segment->filesize) continue;
        uint8_t *base = (uint8_t *)(uintptr_t)(segment->vmaddr + slide);
        if (cpu_type == MOM_CPU_TYPE_ARM64) {
            for (uint64_t offset = 0; offset + 4 <= segment->filesize;
                 offset += 4) {
                uint32_t word;
                memcpy(&word, base + offset, sizeof(word));
                if (word != UINT32_C(0xd4001001)) continue; /* svc #0x80 */
                word = UINT32_C(0xd4200000);                /* brk #0 */
                memcpy(base + offset, &word, sizeof(word));
                count++;
            }
        } else if (cpu_type == MOM_CPU_TYPE_X86_64) {
            for (uint64_t offset = 0; offset + 1 < segment->filesize; offset++) {
                if (base[offset] != 0x0f || base[offset + 1] != 0x05) continue;
                base[offset] = 0xcc; /* int3 */
                base[offset + 1] = 0x90;
                count++;
                offset++;
            }
        } else if (cpu_type == MOM_CPU_TYPE_I386) {
            for (uint64_t offset = 0; offset + 1 < segment->filesize; offset++) {
                if (base[offset] != 0xcd || base[offset + 1] != 0x80) continue;
                base[offset] = 0xcc; /* int3 */
                base[offset + 1] = 0x90;
                count++;
                offset++;
            }
        }
    }
    return count;
}

mrc_status_t mom_process_create(const mom_macho_t *image,
                                const mom_process_options_t *options,
                                mom_process_t **out) {
    if (!image || !out) return MRC_ERR_INVALID;
    *out = NULL;
    if (mom_macho_segment_count(image) == 0) return MRC_ERR_INVALID;

    uint64_t min_address = UINT64_MAX;
    uint64_t max_address = 0;
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        if (segment->vmaddr < min_address) min_address = segment->vmaddr;
        uint64_t end = segment->vmaddr + segment->vmsize;
        if (end < segment->vmaddr) return MRC_ERR_INVALID;
        if (end > max_address) max_address = end;
    }
    if (min_address == UINT64_MAX || max_address <= min_address)
        return MRC_ERR_INVALID;

    const uint64_t host_page = mrc_host_page_size();
    const uint64_t image_span = max_address - min_address;
    uint64_t requested_slide = options ? options->slide : 0;
    const int guest_ppc = mom_macho_cpu_type(image) == MOM_CPU_TYPE_POWERPC ||
                          mom_macho_cpu_type(image) == MOM_CPU_TYPE_POWERPC64;
    const int guest_32bit = mom_macho_cpu_type(image) == MOM_CPU_TYPE_I386 || guest_ppc;
    /* PPC32 seed uses the same rebased window, without x86 stubs/heap. */
    const int ppc64 = mom_macho_cpu_type(image) == MOM_CPU_TYPE_POWERPC64;
    const uint64_t window_size = ppc64 ? UINT64_C(0x800000000) : UINT64_C(0x100000000);
    const uint64_t stack_guest = ppc64 ? UINT64_C(0x700000000) : UINT64_C(0x70000000);
    const uint64_t stub_guest_base = stack_guest + UINT64_C(0x1000000);
    if (guest_ppc && (!options || !options->use_window || max_address > stack_guest || max_address-min_address > UINT64_C(0x40000000) ||
                      requested_slide || (options && options->shared_window_base)))
        return MRC_ERR_UNSUPPORTED;
    if (guest_ppc) {
        for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
            const mom_segment_t *seg = mom_macho_segment_at(image, i);
            if (seg->filesize > seg->vmsize) return MRC_ERR_INVALID;
        }
    }
    const uint64_t shared_window =
        options ? options->shared_window_base : 0;
    if (shared_window &&
        (!guest_32bit || (options && options->use_window) ||
         (shared_window & UINT64_C(0xffffffff)) != 0))
        return MRC_ERR_INVALID;
    const int window_mode =
        guest_32bit && options &&
        (options->use_window || shared_window != 0);
    const int owns_window = window_mode && shared_window == 0;
    const int image_only = shared_window != 0;

    /* 32-bit guests cannot be mapped in the low 4 GiB on arm64 macOS (the
     * host executable owns that range). Reserve a 4 GiB host window instead;
     * FEX rebases every sub-4 GiB guest access into it. */
    void *window_mapping = MAP_FAILED;
    uint64_t window = 0;
    if (owns_window) {
        static const uint64_t window_hints[] = {
            UINT64_C(0x7000000000), UINT64_C(0x8000000000),
            UINT64_C(0x9000000000), UINT64_C(0xa000000000),
        };
        for (size_t i = 0; i < sizeof(window_hints) / sizeof(window_hints[0]); i++) {
            void *mapped = mmap((void *)(uintptr_t)window_hints[i],
                                window_size, PROT_NONE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapped == MAP_FAILED) continue;
            if ((uint64_t)(uintptr_t)mapped == window_hints[i]) {
                window_mapping = mapped;
                window = window_hints[i];
                break;
            }
            munmap(mapped, window_size);
        }
        if (!window) return MRC_ERR_NOMEM;
    } else if (shared_window) {
        window = shared_window;
    }

    static const uint64_t candidates64[] = {
        UINT64_C(0x1000000000), UINT64_C(0x2000000000),
        UINT64_C(0x3000000000), UINT64_C(0x4000000000),
        UINT64_C(0x5000000000), UINT64_C(0x6000000000),
        UINT64_C(0x7000000000), UINT64_C(0x8000000000),
    };
    /* 32-bit guests can only address below 4 GiB. */
    static const uint64_t candidates32[] = {
        UINT64_C(0x10000000), UINT64_C(0x20000000), UINT64_C(0x30000000),
        UINT64_C(0x40000000), UINT64_C(0x50000000), UINT64_C(0x60000000),
    };
    const uint64_t *candidates = guest_32bit ? candidates32 : candidates64;
    const size_t candidate_count =
        guest_32bit ? sizeof(candidates32) / sizeof(candidates32[0])
                    : sizeof(candidates64) / sizeof(candidates64[0]);

    void *reservation = MAP_FAILED;
    uint64_t chosen_slide = requested_slide;
    uint64_t host_base = 0;
    uint64_t host_span = 0;

    if (window_mode) {
        chosen_slide = owns_window ? 0 : requested_slide;
        if (min_address > UINT64_MAX - chosen_slide ||
            max_address > UINT64_MAX - chosen_slide ||
            max_address + chosen_slide > window_size) {
            if (owns_window)
                munmap(window_mapping, window_size);
            return MRC_ERR_RANGE;
        }
        uint64_t aligned_guest =
            (min_address + chosen_slide) & ~(host_page - 1);
        uint64_t span = round_up(max_address + chosen_slide - aligned_guest,
                                 host_page);
        if (span == UINT64_MAX) {
            if (owns_window)
                munmap(window_mapping, window_size);
            return MRC_ERR_RANGE;
        }
        if (window > UINT64_MAX - aligned_guest ||
            window + aligned_guest > UINT64_MAX - span) {
            if (owns_window)
                munmap(window_mapping, window_size);
            return MRC_ERR_RANGE;
        }
        host_base = window + aligned_guest;
        void *mapped = mmap((void *)(uintptr_t)host_base, (size_t)span,
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (mapped == MAP_FAILED) {
            if (owns_window)
                munmap(window_mapping, window_size);
            return MRC_ERR_NOMEM;
        }
        reservation = mapped;
        host_span = span;
    } else {
        size_t attempts = requested_slide ? 1 : candidate_count;
        for (size_t attempt = 0; attempt < attempts; attempt++) {
            uint64_t slide = requested_slide ? requested_slide : candidates[attempt];
            if (min_address + slide < min_address) continue;
            uint64_t base = min_address + slide;
            uint64_t aligned = base & ~(host_page - 1);
            uint64_t span = round_up(base + image_span - aligned, host_page);
            if (span == UINT64_MAX) continue;
            if (guest_32bit &&
                (base + span < base || base + span > UINT64_C(0x100000000)))
                continue;
            void *hint = (void *)(uintptr_t)aligned;
            void *mapped = mmap(hint, (size_t)span, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapped == MAP_FAILED) continue;
            if ((uint64_t)(uintptr_t)mapped != aligned) {
                munmap(mapped, (size_t)span);
                continue;
            }
            reservation = mapped;
            chosen_slide = slide;
            host_base = aligned;
            host_span = span;
            break;
        }
    }
    if (reservation == MAP_FAILED) {
        if (window_mapping != MAP_FAILED)
            munmap(window_mapping, window_size);
        return MRC_ERR_NOMEM;
    }
    const uint64_t guest_bias =
        window_mode ? window + chosen_slide : chosen_slide;

    /* Copy file-backed segments into the reservation. The address space is
     * identity mapped inside this process, so guest address == host address. */
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (!segment->filesize || !strcmp(segment->name, "__PAGEZERO")) continue;
        void *destination = (void *)(uintptr_t)(segment->vmaddr + guest_bias);
        mrc_status_t status =
            mom_macho_read(image, segment->fileoff, destination,
                           (size_t)segment->filesize);
        if (status != MRC_OK) {
            release_reservation(reservation, host_span, window_mapping, window_size);
            return status;
        }
    }

    /* i386 Mach-O symbol stubs use absolute GOT addresses in __TEXT
     * (`jmp *imm32`). Those operands are unslid in the file; apply the
     * image slide so calls through stubs land in the relocated GOT. */
    if (guest_32bit && !guest_ppc && chosen_slide) {
        const uint32_t section_type_mask = 0x000000ffu;
        const uint32_t symbol_stubs = 0x8u;
        for (size_t i = 0; i < mom_macho_section_count(image); i++) {
            const mom_section_t *section = mom_macho_section_at(image, i);
            if ((section->flags & section_type_mask) != symbol_stubs ||
                !section->reserved2)
                continue;
            uint8_t *base = (uint8_t *)(uintptr_t)(guest_bias +
                                                   section->address);
            for (uint64_t off = 0; off + section->reserved2 <= section->size;
                 off += section->reserved2) {
                uint8_t *stub = base + off;
                if (section->reserved2 < 6 || stub[0] != 0xff ||
                    stub[1] != 0x25)
                    continue;
                uint32_t target = 0;
                memcpy(&target, stub + 2, sizeof(target));
                target += (uint32_t)chosen_slide;
                memcpy(stub + 2, &target, sizeof(target));
            }
        }
    }

    uint64_t patched_syscalls = 0;
    if (options && options->patch_syscalls &&
        mom_macho_cpu_type(image) == (uint32_t)host_cpu_type())
        patched_syscalls = patch_syscall_sites(image, guest_bias,
                                               mom_macho_cpu_type(image));

    /* Per-host-page protection is the union of the segments touching it. */
    size_t page_count = (size_t)(host_span / host_page);
    mom_page_t *pages = calloc(page_count, sizeof(*pages));
    if (!pages) {
        release_reservation(reservation, host_span, window_mapping, window_size);
        return MRC_ERR_NOMEM;
    }
    for (size_t i = 0; i < mom_macho_segment_count(image); i++) {
        const mom_segment_t *segment = mom_macho_segment_at(image, i);
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        uint64_t start = segment->vmaddr + guest_bias;
        uint64_t end = start + segment->vmsize;
        if (end < start) end = UINT64_MAX;
        uint64_t first = (start - host_base) / host_page;
        uint64_t last = (end - 1 - host_base) / host_page;
        if (last >= page_count) last = page_count - 1;
        uint32_t mach = segment->initprot & 7;
        for (uint64_t p = first; p <= last; p++) {
            if (mach & 1) pages[p].prot |= MRC_PROT_READ;
            if (mach & 2) pages[p].prot |= MRC_PROT_WRITE;
            if (mach & 4) pages[p].prot |= MRC_PROT_EXEC;
        }
    }

    if (!options || options->apply_protections) {
        size_t p = 0;
        while (p < page_count) {
            size_t run = p + 1;
            while (run < page_count && pages[run].prot == pages[p].prot) run++;
            int prot = 0;
            if (pages[p].prot & MRC_PROT_READ) prot |= PROT_READ;
            if (pages[p].prot & MRC_PROT_WRITE) prot |= PROT_WRITE;
            if (pages[p].prot & MRC_PROT_EXEC) prot |= PROT_EXEC;
            /* macOS refuses RWX without a JIT entitlement. When 4 KiB guest
             * segments of different kinds share a 16 KiB host page, execute
             * wins and dyld-style binding temporarily requests write access
             * through mom_process_set_writable. */
            /* Cross-architecture guests run through FEX, which reads guest
             * code as data instead of executing it directly. On hosts with
             * larger pages (arm64 16 KiB) a 4 KiB text/data segment boundary
             * can share a host page; keep that page writable so guest data
             * accesses work and drop execute, which FEX does not need. */
            if (prot == (PROT_READ | PROT_WRITE | PROT_EXEC) &&
                (int)mom_macho_cpu_type(image) != (int)host_cpu_type())
                prot = PROT_READ | PROT_WRITE;
            void *start = (void *)(uintptr_t)(host_base + p * host_page);
            if (mprotect(start, (size_t)((run - p) * host_page), prot) != 0) {
                int saved = errno;
                mrc_status_t failure = mrc_status_from_errno(saved);
                if (saved == EACCES && prot == (PROT_READ | PROT_WRITE | PROT_EXEC)) {
                    MRC_LOGE("mom",
                             "guest page %p needs RWX: 4 KiB segments share a "
                             "16 KiB host page; JIT software checks required",
                             start);
                    failure = MRC_ERR_UNSUPPORTED;
                } else {
                    MRC_LOGE("mom", "mprotect %p+%llx prot=%d failed: %s", start,
                             (unsigned long long)((run - p) * host_page), prot,
                             strerror(saved));
                }
                free(pages);
                release_reservation(reservation, host_span, window_mapping, window_size);
                return failure;
            }
            p = run;
        }
    }

    mom_process_t *process = calloc(1, sizeof(*process));
    if (!process) {
        free(pages);
        release_reservation(reservation, host_span, window_mapping, window_size);
        return MRC_ERR_NOMEM;
    }
    process->reservation = reservation;
    process->host_base = host_base;
    process->host_span = host_span;
    process->slide = chosen_slide;
    process->window_base = window_mode ? window : 0;
    process->owns_window = owns_window;
    process->window_size = window_size;
    process->image_path = realpath(mom_macho_path(image), NULL);
    process->guest_base =
        window_mode ? min_address + chosen_slide : min_address;
    process->guest_span = image_span;
    process->cpu_type = mom_macho_cpu_type(image);
    process->patched_syscalls = patched_syscalls;
    int has_dylibs = mom_macho_dylinker(image) != NULL ||
                     mom_macho_dylib_count(image) > 0;
    uint32_t undefined = mom_macho_undefined_symbol_count(image);
    process->requires_dyld = has_dylibs && undefined > 0;
    /* A dynamically linked leaf that imports nothing (for example /usr/bin/true)
     * can run without dyld: its entry is a normal function that returns. */
    process->entry_returns = has_dylibs && undefined == 0;
    process->main_entry = has_dylibs;
    if (process->cpu_type == MOM_CPU_TYPE_I386) {
        process->main_entry = mom_macho_entry_offset(image) != UINT64_MAX;
        process->entry_returns = 0; /* FEX builds the full cdecl frame. */
    }
    process->pages = pages;
    process->page_count = page_count;
    process->engine = select_engine(process->cpu_type);
    process->segment_count = mom_macho_segment_count(image);
    process->segments = calloc(process->segment_count, sizeof(*process->segments));
    if (!process->segments) {
        mom_process_destroy(process);
        return MRC_ERR_NOMEM;
    }
    for (size_t i = 0; i < process->segment_count; i++)
        process->segments[i] = *mom_macho_segment_at(image, i);
    if (!image_only) {
        /* TF2 GameUI uses nearly 1 MiB in a single call chain. Match the
         * Darwin main stack within the 16 MiB gap before the i386 stubs. */
        process->stack_size = guest_32bit && window_mode ? 8u << 20 : 1u << 20;
        void *stack_hint = NULL;
        int stack_fixed = 0;
        if (window_mode) {
            /* Guest stack VA 0x70000000 inside the rebase window. */
            stack_hint =
                (void *)(uintptr_t)(window + stack_guest);
            stack_fixed = 1;
        } else if (guest_32bit) {
            stack_hint = (void *)(uintptr_t)UINT64_C(0x70000000);
        }
        process->stack = mmap(stack_hint, process->stack_size,
                              PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS |
                                  (stack_fixed ? MAP_FIXED : 0),
                              -1, 0);
        if (process->stack == MAP_FAILED ||
            (!window_mode && guest_32bit &&
             (uintptr_t)process->stack + process->stack_size >
                 UINT64_C(0x100000000))) {
            if (process->stack != MAP_FAILED)
                munmap(process->stack, process->stack_size);
            process->stack = NULL;
            mom_process_destroy(process);
            return MRC_ERR_NOMEM;
        }
        /* Executable return stub for dyld-less leaf entries: a returning
         * guest lands here and leaves through the kernel exit syscall. */
        process->return_stub_size = mrc_host_page_size();
        if (guest_32bit && !guest_ppc && window_mode && process->return_stub_size < MOM_I386_STUB_SIZE)
            process->return_stub_size = MOM_I386_STUB_SIZE;
        void *stub_hint = NULL;
        int stub_fixed = 0;
        if (window_mode) {
            stub_hint =
                (void *)(uintptr_t)(window + stub_guest_base);
            stub_fixed = 1;
        } else if (guest_32bit) {
            stub_hint = (void *)(uintptr_t)UINT64_C(0x71000000);
        }
        process->return_stub = mmap(stub_hint, process->return_stub_size,
                                    PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS |
                                        (stub_fixed ? MAP_FIXED : 0),
                                    -1, 0);
        if (process->return_stub == MAP_FAILED ||
            (!window_mode && guest_32bit &&
             (uintptr_t)process->return_stub + process->return_stub_size >
                 UINT64_C(0x100000000))) {
            if (process->return_stub != MAP_FAILED)
                munmap(process->return_stub, process->return_stub_size);
            process->return_stub = NULL;
            mom_process_destroy(process);
            return MRC_ERR_NOMEM;
        }
        if (process->cpu_type == MOM_CPU_TYPE_X86_64) {
            static const uint8_t stub[] = {
                0x89, 0xc7,                  /* mov edi, eax  */
                0xb8, 0x01, 0x00, 0x00, 0x02, /* mov eax, 0x2000001 */
                0x0f, 0x05,                   /* syscall */
                0xf4,                         /* hlt */
            };
            memcpy(process->return_stub, stub, sizeof(stub));
            /* Initializer completion stub at +0x100: magic syscall
             * intercepted by the FEX adapter, which stops the thread. */
            static const uint8_t init_stub[] = {
                0xb8, 0x01, 0x00, 0xff, 0x7f, /* mov eax, 0x7fff0001 */
                0x0f, 0x05,                   /* syscall */
                0xf4,                         /* hlt */
            };
            memcpy((uint8_t *)process->return_stub + 0x100, init_stub,
                   sizeof(init_stub));
        } else if (process->cpu_type == MOM_CPU_TYPE_ARM64) {
            static const uint32_t stub[] = {
                0xd2800030, /* mov x16, #1 */
                0xd4001001, /* svc #0x80 */
            };
            memcpy(process->return_stub, stub, sizeof(stub));
        } else if (process->cpu_type == MOM_CPU_TYPE_I386) {
            static const uint8_t stub[] = {
                0x89, 0xc3,                  /* mov ebx, eax */
                0xb8, 0x01, 0x00, 0x00, 0x02, /* mov eax, 0x2000001 */
                0xcd, 0x80,                   /* int $0x80 */
                0xf4,                         /* hlt */
            };
            memcpy(process->return_stub, stub, sizeof(stub));
            static const uint8_t init_stub[] = {
                0xb8, 0x01, 0x00, 0xff, 0x7f, /* mov eax, 0x7fff0001 */
                0xcd, 0x80,                   /* int $0x80 */
                0xf4,                         /* hlt */
            };
            memcpy((uint8_t *)process->return_stub + 0x100, init_stub,
                   sizeof(init_stub));
            if (window_mode)
                mom_i386_frameworks_init(
                    process->return_stub,
                    (uint32_t)((uintptr_t)process->return_stub - window));
        }
        if (mprotect(process->return_stub, process->return_stub_size,
                     PROT_READ | PROT_EXEC) != 0) {
            mom_process_destroy(process);
            return MRC_ERR_PERM;
        }
        process->tls_size = 64 * 1024;
        process->tls = mmap(NULL, process->tls_size,
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (process->tls == MAP_FAILED) {
            process->tls = NULL;
            mom_process_destroy(process);
            return MRC_ERR_NOMEM;
        }
        /* fs:0 holds the TLS base itself. */
        process->tls_used = 16;
        uint64_t stub_guest = (uint64_t)(uintptr_t)process->return_stub -
                              (window_mode ? window : 0);
        mrc_status_t stub_status = mom_process_add_exec_range(
            process, stub_guest, process->return_stub_size);
        if (stub_status != MRC_OK) {
            mom_process_destroy(process);
            return stub_status;
        }
        if (window_mode && owns_window && guest_32bit && !guest_ppc) {
            void *heap = mmap(
                (void *)(uintptr_t)(window + MOM_I386_BRIDGE_HEAP_BASE),
                MOM_I386_BRIDGE_HEAP_SIZE, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (heap == MAP_FAILED) {
                mom_process_destroy(process);
                return MRC_ERR_NOMEM;
            }
            mrc_status_t heap_status = mom_process_add_aux_range(
                process, MOM_I386_BRIDGE_HEAP_BASE, MOM_I386_BRIDGE_HEAP_SIZE,
                MRC_PROT_READ | MRC_PROT_WRITE);
            if (heap_status != MRC_OK) {
                mom_process_destroy(process);
                return heap_status;
            }
        }
    }
    uint64_t entry = 0;
    if (mom_macho_entry_address(image, chosen_slide, &entry) == MRC_OK)
        process->entry = entry;
    if (options && options->entry_override)
        process->entry = options->entry_override;
    process->kernel_entry = options ? options->kernel_entry : 0;
    if ((process->cpu_type == MOM_CPU_TYPE_I386 || guest_ppc) && !process->main_entry)
        process->kernel_entry = 1;

    MRC_LOGD("mom", "mapped %s slide=%#llx entry=%#llx",
             mom_macho_path(image), (unsigned long long)chosen_slide,
             (unsigned long long)process->entry);
    *out = process;
    return MRC_OK;
}

void mom_process_destroy(mom_process_t *process) {
    if (!process) return;
    if (process->tls) munmap(process->tls, process->tls_size);
    if (process->return_stub) munmap(process->return_stub, process->return_stub_size);
    if (process->stack) munmap(process->stack, process->stack_size);
    if (process->owns_window)
        munmap((void *)(uintptr_t)process->window_base,
               process->window_size);
    else if (process->reservation)
        munmap(process->reservation, (size_t)process->host_span);
    free(process->segments);
    free(process->pages);
    free(process->aux_ranges);
    free(process->image_path);
    free(process);
}

const char *mom_process_image_path(const mom_process_t *process) {
    return process ? process->image_path : NULL;
}

uint64_t mom_process_base(const mom_process_t *process) {
    if (!process) return 0;
    return process->window_base ? process->guest_base : process->host_base;
}
uint64_t mom_process_slide(const mom_process_t *process) {
    return process ? process->slide : 0;
}
uint64_t mom_process_window_base(const mom_process_t *process) {
    return process ? process->window_base : 0;
}
uint64_t mom_process_guest_to_host(const mom_process_t *process,
                                  uint64_t address) {
    if (!process) return address;
    return process->window_base ? process->window_base + address : address;
}
uint64_t mom_process_entry(const mom_process_t *process) {
    return process ? process->entry : 0;
}
const char *mom_process_engine(const mom_process_t *process) {
    return process && process->engine ? process->engine : "none";
}
uint64_t mom_process_patched_syscalls(const mom_process_t *process) {
    return process ? process->patched_syscalls : 0;
}
int mom_process_requires_dyld(const mom_process_t *process) {
    return process ? process->requires_dyld : 0;
}
int mom_process_main_entry(const mom_process_t *process) {
    return process ? process->main_entry : 0;
}
int mom_process_kernel_entry(const mom_process_t *process) {
    return process ? process->kernel_entry : 0;
}
uint32_t mom_process_cpu_type(const mom_process_t *process) {
    return process ? process->cpu_type : 0;
}
uint64_t mom_process_image_size(const mom_process_t *process) {
    if (!process) return 0;
    return process->window_base ? process->guest_span : process->host_span;
}

mrc_status_t mom_process_read(const mom_process_t *process, uint64_t address,
                              void *buffer, size_t size) {
    if (!process || !buffer || !size) return MRC_ERR_INVALID;
    if (process->window_base) {
        if (!mom_process_check_range((void *)process, address, size, 0))
            return MRC_ERR_FAULT;
        memcpy(buffer,
               (const void *)(uintptr_t)(process->window_base + address), size);
        return MRC_OK;
    }
    for (size_t i = 0; i < process->segment_count; i++) {
        const mom_segment_t *segment = &process->segments[i];
        uint64_t start = segment->vmaddr + process->slide;
        uint64_t end = start + segment->vmsize;
        if (address < start || address >= end) continue;
        if (size > end - address) return MRC_ERR_RANGE;
        memcpy(buffer, (const void *)(uintptr_t)address, size);
        return MRC_OK;
    }
    return MRC_ERR_NOT_FOUND;
}

mrc_status_t mom_process_write(const mom_process_t *process, uint64_t address,
                               const void *buffer, size_t size) {
    if (!process || !buffer || !size) return MRC_ERR_INVALID;
    if (!mom_process_check_range((void *)process, address, size, 1))
        return MRC_ERR_FAULT;
    uint64_t host = process->window_base ? process->window_base + address
                                         : address;
    memcpy((void *)(uintptr_t)host, buffer, size);
    return MRC_OK;
}

uint64_t mom_process_stack_top(const mom_process_t *process) {
    if (!process || !process->stack) return 0;
    uintptr_t top =
        ((uintptr_t)process->stack + process->stack_size) & ~(uintptr_t)15;
    uint64_t host_sp = (uint64_t)(top - 64);
    memset((void *)(uintptr_t)host_sp, 0, 64);
    if (process->entry_returns && process->return_stub) {
        uint64_t stub = (uint64_t)(uintptr_t)process->return_stub -
                        process->window_base;
        memcpy((void *)(uintptr_t)host_sp, &stub, sizeof(stub));
    }
    return process->window_base ? host_sp - process->window_base : host_sp;
}

uint64_t mom_process_stack_size(const mom_process_t *process) {
    return process ? process->stack_size : 0;
}

uint64_t mom_process_user_stack_top(const mom_process_t *process) {
    if (!process || !process->stack) return 0;
    uint64_t host_top =
        (uint64_t)(uintptr_t)process->stack + process->stack_size;
    return process->window_base ? host_top - process->window_base : host_top;
}

uint64_t mom_process_return_stub(const mom_process_t *process) {
    return process && process->return_stub
               ? (uint64_t)(uintptr_t)process->return_stub
               : 0;
}

uint64_t mom_process_return_stub_size(const mom_process_t *process) {
    return process && process->return_stub ? process->return_stub_size : 0;
}

uint64_t mom_process_initializer_stub(const mom_process_t *process) {
    if (!process || !process->return_stub ||
        (process->cpu_type != MOM_CPU_TYPE_X86_64 &&
         process->cpu_type != MOM_CPU_TYPE_I386))
        return 0;
    uint64_t stub =
        (uint64_t)(uintptr_t)((uint8_t *)process->return_stub + 0x100);
    return process->window_base ? stub - process->window_base : stub;
}

void mom_process_set_shared_cache_base(mom_process_t *process, uint64_t base) {
    if (process) process->shared_cache_base = base;
}
uint64_t mom_process_shared_cache_base(const mom_process_t *process) {
    return process ? process->shared_cache_base : 0;
}

uint64_t mom_process_tls_base(const mom_process_t *process) {
    return process && process->tls ? (uint64_t)(uintptr_t)process->tls : 0;
}

uint64_t mom_process_tls_alloc(mom_process_t *process, uint64_t size,
                               uint64_t alignment, uint64_t *offset) {
    if (!process || !process->tls || !offset || !size) return 0;
    if (!alignment) alignment = 16;
    if ((alignment & (alignment - 1)) ||
        process->tls_used > UINT64_MAX - (alignment - 1)) return 0;
    uint64_t start = (process->tls_used + alignment - 1) & ~(alignment - 1);
    if (start > process->tls_size || size > process->tls_size - start) return 0;
    process->tls_used = start + size;
    *offset = start;
    return (uint64_t)(uintptr_t)process->tls + start;
}

mrc_status_t mom_process_add_aux_range(mom_process_t *process, uint64_t base,
                                       uint64_t size, uint32_t prot) {
    if (!process || !base || !size) return MRC_ERR_INVALID;
    if (base > UINT64_MAX - size) return MRC_ERR_RANGE;
    if (process->aux_range_count == process->aux_range_capacity) {
        size_t capacity =
            process->aux_range_capacity ? process->aux_range_capacity * 2 : 16;
        mom_aux_range_t *grown =
            realloc(process->aux_ranges, capacity * sizeof(*grown));
        if (!grown) return MRC_ERR_NOMEM;
        process->aux_ranges = grown;
        process->aux_range_capacity = capacity;
    }
    mom_aux_range_t *range = &process->aux_ranges[process->aux_range_count++];
    range->base = base;
    range->size = size;
    range->prot = prot;
    return MRC_OK;
}

int mom_process_aux_range_at(const mom_process_t *process, uint64_t address,
                             uint64_t *base, uint64_t *size) {
    if (!process || !base || !size) return 0;
    for (size_t i = 0; i < process->aux_range_count; i++) {
        const mom_aux_range_t *range = &process->aux_ranges[i];
        if (address >= range->base && address - range->base < range->size) {
            *base = range->base;
            *size = range->size;
            return 1;
        }
    }
    return 0;
}

void mom_process_remove_aux_range(mom_process_t *process, uint64_t base,
                                  uint64_t size) {
    if (!process || !size || base > UINT64_MAX - size) return;
    size_t out = 0;
    for (size_t i = 0; i < process->aux_range_count; i++) {
        const mom_aux_range_t *range = &process->aux_ranges[i];
        int overlaps = range->base < base + size && base < range->base + range->size;
        if (!overlaps) process->aux_ranges[out++] = *range;
    }
    process->aux_range_count = out;
}

static int ranges_overlap(uint64_t a, uint64_t a_size, uint64_t b,
                          uint64_t b_size) {
    if (!a_size || !b_size || a > UINT64_MAX - a_size ||
        b > UINT64_MAX - b_size)
        return 1;
    uint64_t page = mrc_host_page_size();
    uint64_t a_start = a & ~(page - 1);
    uint64_t b_start = b & ~(page - 1);
    uint64_t a_end = round_up(a + a_size, page);
    uint64_t b_end = round_up(b + b_size, page);
    if (a_end == UINT64_MAX || b_end == UINT64_MAX) return 1;
    return a_start < b_end && b_start < a_end;
}

int mom_process_range_available(const mom_process_t *process, uint64_t base,
                                uint64_t size) {
    if (!process || !size || base > UINT64_MAX - size) return 0;
    for (size_t i = 0; i < process->segment_count; i++) {
        const mom_segment_t *segment = &process->segments[i];
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        uint64_t start = segment->vmaddr + process->slide;
        if (start < segment->vmaddr ||
            ranges_overlap(base, size, start, segment->vmsize))
            return 0;
    }
    for (size_t i = 0; i < process->aux_range_count; i++) {
        const mom_aux_range_t *range = &process->aux_ranges[i];
        if (ranges_overlap(base, size, range->base, range->size)) return 0;
    }
    if (process->stack) {
        uint64_t stack = (uint64_t)(uintptr_t)process->stack;
        if (process->window_base) stack -= process->window_base;
        if (ranges_overlap(base, size, stack, process->stack_size)) return 0;
    }
    if (process->return_stub) {
        uint64_t stub = (uint64_t)(uintptr_t)process->return_stub;
        if (process->window_base) stub -= process->window_base;
        if (ranges_overlap(base, size, stub, process->return_stub_size))
            return 0;
    }
    return 1;
}

mrc_status_t mom_process_register_aux_image(mom_process_t *process,
                                            const mom_process_t *image) {
    if (!process || !image || process == image ||
        process->cpu_type != MOM_CPU_TYPE_I386 ||
        image->cpu_type != MOM_CPU_TYPE_I386 ||
        !process->window_base ||
        process->window_base != image->window_base)
        return MRC_ERR_INVALID;

    size_t registered = 0;
    for (size_t i = 0; i < image->segment_count; i++) {
        const mom_segment_t *segment = &image->segments[i];
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        uint64_t base = segment->vmaddr + image->slide;
        if (base < segment->vmaddr) {
            mom_process_unregister_aux_image(process, image);
            return MRC_ERR_RANGE;
        }
        uint32_t prot = 0;
        if (segment->initprot & 1) prot |= MRC_PROT_READ;
        if (segment->initprot & 2) prot |= MRC_PROT_WRITE;
        if (segment->initprot & 4) prot |= MRC_PROT_EXEC;
        mrc_status_t status =
            mom_process_add_aux_range(process, base, segment->vmsize, prot);
        if (status != MRC_OK) {
            for (size_t j = 0; j < i; j++) {
                const mom_segment_t *registered_segment = &image->segments[j];
                if (!registered_segment->vmsize ||
                    !strcmp(registered_segment->name, "__PAGEZERO"))
                    continue;
                mom_process_remove_aux_range(
                    process, registered_segment->vmaddr + image->slide,
                    registered_segment->vmsize);
            }
            return status;
        }
        registered++;
    }
    return registered ? MRC_OK : MRC_ERR_INVALID;
}

void mom_process_unregister_aux_image(mom_process_t *process,
                                      const mom_process_t *image) {
    if (!process || !image) return;
    for (size_t i = 0; i < image->segment_count; i++) {
        const mom_segment_t *segment = &image->segments[i];
        if (!segment->vmsize || !strcmp(segment->name, "__PAGEZERO")) continue;
        uint64_t base = segment->vmaddr + image->slide;
        if (base >= segment->vmaddr)
            mom_process_remove_aux_range(process, base, segment->vmsize);
    }
}

mrc_status_t mom_process_add_exec_range(mom_process_t *process, uint64_t base,
                                        uint64_t size) {
    return mom_process_add_aux_range(process, base, size,
                                     MRC_PROT_READ | MRC_PROT_EXEC);
}

int mom_process_executable_range(const mom_process_t *process, uint64_t address,
                                 uint64_t *base, uint64_t *size) {
    if (!process || !base || !size) return 0;
    if (process->cpu_type == MOM_CPU_TYPE_POWERPC || process->cpu_type == MOM_CPU_TYPE_POWERPC64) {
        for (size_t i = 0; i < process->segment_count; i++) {
            const mom_segment_t *seg = &process->segments[i];
            if ((seg->initprot & 4) && address >= seg->vmaddr &&
                address - seg->vmaddr < seg->vmsize) {
                *base = seg->vmaddr; *size = seg->vmsize; return 1;
            }
        }
        return 0;
    }
    if (process->window_base) {
        if (address >= process->guest_base &&
            address < process->guest_base + process->guest_span) {
            *base = process->guest_base;
            *size = process->guest_span;
            return 1;
        }
    } else if (address >= process->host_base &&
               address < process->host_base + process->host_span) {
        *base = process->host_base;
        *size = process->host_span;
        return 1;
    }
    for (size_t i = 0; i < process->aux_range_count; i++) {
        const mom_aux_range_t *range = &process->aux_ranges[i];
        if (!(range->prot & MRC_PROT_EXEC)) continue;
        if (address >= range->base && address < range->base + range->size) {
            *base = range->base;
            *size = range->size;
            return 1;
        }
    }
    return 0;
}

mrc_status_t mom_process_set_writable(mom_process_t *process, uint64_t address,
                                      size_t size, int writable) {
    if (!process || !size) return MRC_ERR_INVALID;
    if (address > UINT64_MAX - size) return MRC_ERR_RANGE;
    uint64_t host_address = mom_process_guest_to_host(process, address);
    if (host_address < address || host_address > UINT64_MAX - size)
        return MRC_ERR_RANGE;
    uint64_t end = host_address + size;
    uint64_t page = mrc_host_page_size();
    if (host_address < process->host_base ||
        end > process->host_base + process->host_span)
        return MRC_ERR_RANGE;
    uint64_t first = (host_address - process->host_base) / page;
    uint64_t last = (end - 1 - process->host_base) / page;
    for (uint64_t p = first; p <= last; p++) {
        int prot = 0;
        if (writable) {
            prot = PROT_READ | PROT_WRITE;
        } else {
            uint32_t bits = process->pages[p].prot;
            if (bits & MRC_PROT_READ) prot |= PROT_READ;
            if (bits & MRC_PROT_WRITE) prot |= PROT_WRITE;
            if (bits & MRC_PROT_EXEC) prot |= PROT_EXEC;
            if (prot == (PROT_READ | PROT_WRITE | PROT_EXEC) &&
                (int)process->cpu_type != (int)host_cpu_type())
                prot = PROT_READ | PROT_WRITE;
        }
        void *start = (void *)(uintptr_t)(process->host_base + p * page);
        if (mprotect(start, (size_t)page, prot) != 0)
            return mrc_status_from_errno(errno);
    }
    return MRC_OK;
}

/* A guest 4 KiB page may have different permissions from its 16 KiB host
 * backing. Derive them from guest Mach-O segments, not the host-page union. */
int mom_process_guest_page_prot(const mom_process_t *process,uint64_t page,uint32_t *prot) {
    if(!process||!prot||(page&4095)||page>UINT64_MAX-4096)return 0;
    *prot=0;uint64_t end=page+4096;
    if(process->window_base&&end>process->window_size)return 0;
    for(size_t i=0;i<process->aux_range_count;i++){
        const mom_aux_range_t *r=&process->aux_ranges[i];
        if(page>=r->base&&page-r->base<=r->size&&4096<=r->size-(page-r->base)){
            *prot=r->prot;return 1;
        }
    }
    uint64_t stack_top=mom_process_user_stack_top(process);
    if(process->stack&&page>=stack_top-process->stack_size&&end<=stack_top){
        *prot=MRC_PROT_READ|MRC_PROT_WRITE;return 1;
    }
    if(process->return_stub){
        uint64_t stub=(uint64_t)(uintptr_t)process->return_stub-process->window_base;
        if(page>=stub&&page-stub<=process->return_stub_size&&4096<=process->return_stub_size-(page-stub)){
            *prot=MRC_PROT_READ|MRC_PROT_EXEC;return 1;
        }
    }
    int found=0;
    for(size_t i=0;i<process->segment_count;i++){
        const mom_segment_t *s=&process->segments[i];
        if(!s->vmsize||!strcmp(s->name,"__PAGEZERO")||s->vmaddr>UINT64_MAX-process->slide)continue;
        uint64_t lo=s->vmaddr+process->slide;
        if(s->vmsize>UINT64_MAX-lo)continue;
        if(page<lo+s->vmsize&&end>lo){*prot|=s->initprot&7;found=1;}
    }
    return found;
}

int mom_process_check_range(void *context, uint64_t address, size_t size,
                            int write) {
    mom_process_t *process = context;
    if (!process) return 0;
    if (!size) return 1;
    if (address > UINT64_MAX - size) return 0;
    uint64_t end = address + size;
    if(process->cpu_type==MOM_CPU_TYPE_POWERPC||process->cpu_type==MOM_CPU_TYPE_POWERPC64){
        for(uint64_t at=address&~UINT64_C(4095);at<end;at+=4096){
            uint32_t prot=0;
            if(!mom_process_guest_page_prot(process,at,&prot)||!(prot&(write?MRC_PROT_WRITE:MRC_PROT_READ)))return 0;
            if(at>UINT64_MAX-4096)return 0;
        }
        return 1;
    }
    /* Auxiliary ranges are expressed in the guest address space. */
    for (size_t i = 0; i < process->aux_range_count; i++) {
        const mom_aux_range_t *range = &process->aux_ranges[i];
        uint64_t start = range->base;
        uint64_t stop = start + range->size;
        if (address >= start && end <= stop)
            return write ? !!(range->prot & MRC_PROT_WRITE)
                         : !!(range->prot & MRC_PROT_READ);
    }
    /* A 16 KiB host page can include both __PAGEZERO and i386 __TEXT. */
    if (process->window_base && address < process->guest_base &&
        address < 4096 && process->owns_window) return 0;
    uint64_t host_address =
        process->window_base ? process->window_base + address : address;
    if (host_address < address) return 0;
    uint64_t host_end = host_address + size;
    if (host_end < host_address) return 0;
    uint64_t stack_start = (uint64_t)(uintptr_t)process->stack;
    uint64_t stack_end = stack_start + process->stack_size;
    if (host_address >= stack_start && host_end <= stack_end) return 1;
    uint64_t stub_start = (uint64_t)(uintptr_t)process->return_stub;
    uint64_t stub_end = stub_start + process->return_stub_size;
    if (stub_start && host_address >= stub_start && host_end <= stub_end)
        return write ? 0 : 1;
    uint64_t page = mrc_host_page_size();
    if (host_address < process->host_base ||
        host_end > process->host_base + process->host_span) {
        MRC_LOGD("mom",
                 "range miss addr=%#llx size=%#zx write=%d host=%#llx base=%#llx span=%#llx",
                 (unsigned long long)address, size, write,
                 (unsigned long long)host_address,
                 (unsigned long long)process->host_base,
                 (unsigned long long)process->host_span);
        return 0;
    }
    uint64_t first = (host_address - process->host_base) / page;
    uint64_t last = (host_end - 1 - process->host_base) / page;
    uint32_t need = write ? MRC_PROT_WRITE : MRC_PROT_READ;
    if (first == last) {
        uint32_t prot = process->pages[first].prot;
        if ((prot & need) != need) {
            MRC_LOGD("mom", "prot miss addr=%#llx page=%llu prot=%u write=%d",
                     (unsigned long long)address, (unsigned long long)first, prot,
                     write);
            return 0;
        }
        return 1;
    }
    for (uint64_t p = first; p <= last; p++) {
        uint32_t prot = process->pages[p].prot;
        if ((prot & need) != need) {
            MRC_LOGD("mom", "prot miss addr=%#llx page=%llu prot=%u write=%d",
                     (unsigned long long)address, (unsigned long long)p, prot,
                     write);
            return 0;
        }
    }
    return 1;
}

mrc_status_t mom_process_run(mom_process_t *process,
                             mom_personality_t *personality,
                             int *exit_status) {
    if (!process || !exit_status) return MRC_ERR_INVALID;
    if (!process->entry) return MRC_ERR_NOT_FOUND;
    if (process->requires_dyld) return MRC_ERR_UNSUPPORTED;
    if (process->patched_syscalls && !personality) return MRC_ERR_INVALID;
    if ((int)process->cpu_type != host_cpu_type()) return MRC_ERR_UNSUPPORTED;

    pid_t pid = fork();
    if (pid < 0) return mrc_status_from_errno(errno);
    if (pid == 0) {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
        if (personality && mom_trap_install(personality) != MRC_OK) _exit(127);
        uint64_t sp = mom_process_stack_top(process);
        if (!sp) _exit(127);
        if (process->entry_returns)
            mom_enter_guest_call((void *)(uintptr_t)sp, process->entry);
        else
            mom_enter_guest((void *)(uintptr_t)sp, process->entry);
        _exit(127);
#else
        _exit(127);
#endif
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return mrc_status_from_errno(errno);
    }
    if (WIFEXITED(status)) *exit_status = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) *exit_status = 128 + WTERMSIG(status);
    else *exit_status = 1;
    return MRC_OK;
}
