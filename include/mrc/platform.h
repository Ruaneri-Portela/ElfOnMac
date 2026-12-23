#ifndef MRC_PLATFORM_H
#define MRC_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef enum mrc_host_os {
    MRC_OS_UNKNOWN = 0,
    MRC_OS_DARWIN,
    MRC_OS_LINUX
} mrc_host_os_t;

typedef enum mrc_host_arch {
    MRC_ARCH_UNKNOWN = 0,
    MRC_ARCH_ARM64,
    MRC_ARCH_X86_64,
    MRC_ARCH_I386
} mrc_host_arch_t;

typedef struct mrc_platform_info {
    mrc_host_os_t os;
    mrc_host_arch_t arch;
    const char *os_name;
    const char *arch_name;
    int little_endian;
    size_t host_page_size;
    size_t guest_page_size; /* always 4096: the guest ABI page */
} mrc_platform_info_t;

const mrc_platform_info_t *mrc_platform(void);
size_t mrc_host_page_size(void);
size_t mrc_guest_page_size(void);

/* Monotonic nanoseconds. Returns UINT64_MAX if the clock is unavailable. */
uint64_t mrc_monotonic_ns(void);

/* Deadline helpers used by timeout-driven guest ABI code. Saturating. */
int mrc_deadline_from(uint64_t now, const struct timespec *timeout,
                      uint64_t *deadline);
int mrc_deadline_start(const struct timespec *timeout, uint64_t *deadline);
int mrc_deadline_remaining(uint64_t deadline, uint64_t *remaining);
int mrc_poll_milliseconds(uint64_t nanoseconds);

#endif
