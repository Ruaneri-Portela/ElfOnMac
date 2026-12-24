#ifndef MOM_DARWIN_H
#define MOM_DARWIN_H

#include <stddef.h>
#include <stdint.h>

#include "mom/fd_table.h"
#include "mom/mach.h"
#include "mrc/status.h"

/* Darwin personality: BSD syscall dispatch and Mach trap table.
 *
 * The dispatcher is ISA aware: ARM64 guests use plain BSD numbers and
 * negative Mach traps, x86-64 guests use the 0x2000000 BSD class and the
 * 0x1000000 Mach class, and i386 guests use plain numbers. */

typedef struct mom_personality mom_personality_t;

typedef struct mom_syscall_result {
    int64_t value;   /* BSD return value, or kern_return_t for Mach traps */
    int error;       /* BSD errno; ignored for Mach traps */
    int is_mach;
    int exited;
    int exit_code;
} mom_syscall_result_t;

/* Returns non-zero when [address, address + size) is accessible in the guest
 * (write != 0 requires write permission). */
typedef int (*mom_range_check_fn)(void *context, uint64_t address,
                                  size_t size, int write);

/* Maps a guest pointer to the host address the personality may dereference.
 * Identity when the guest is mapped 1:1. */
typedef uint64_t (*mom_address_translate_fn)(void *context, uint64_t address);

/* Optional tracking for guest VM regions created by the personality. */
typedef mrc_status_t (*mom_range_register_fn)(void *context, uint64_t address,
                                              uint64_t size, uint32_t prot);
typedef void (*mom_range_unregister_fn)(void *context, uint64_t address,
                                        uint64_t size);

typedef struct mom_personality_config {
    uint32_t guest_cpu_type; /* MOM_CPU_TYPE_* */
    int install_stdio;
    int virtual_pid;
    uint64_t shared_cache_base;
    uint64_t guest_stack_top;
    mom_range_check_fn check_range;
    mom_address_translate_fn translate_address;
    mom_range_register_fn register_range;
    mom_range_unregister_fn unregister_range;
    void *range_context;
} mom_personality_config_t;

mrc_status_t mom_personality_create(const mom_personality_config_t *config,
                                    mom_personality_t **out);
void mom_personality_destroy(mom_personality_t *personality);
mom_fd_table_t *mom_personality_fds(mom_personality_t *personality);
mom_mach_space_t *mom_personality_mach_space(mom_personality_t *personality);

/* Raw guest trap number: normalizes BSD vs Mach from the guest ISA. */
void mom_personality_dispatch(mom_personality_t *personality, uint64_t number,
                              const uint64_t args[8],
                              mom_syscall_result_t *out);
/* Canonical negative Mach trap number (as used by ARM64). */
void mom_personality_mach_trap(mom_personality_t *personality, int64_t trap,
                               const uint64_t args[8],
                               mom_syscall_result_t *out);
/* Normalized BSD number (class prefix stripped). */
void mom_personality_bsd_syscall(mom_personality_t *personality,
                                 uint32_t number, const uint64_t args[8],
                                 mom_syscall_result_t *out);

const char *mom_bsd_syscall_name(uint32_t guest_cpu_type, uint64_t number);
const char *mom_mach_trap_name(int64_t trap);

#endif
