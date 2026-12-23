#include "mrc/platform.h"

#include "mrc/guest_memory.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

#if defined(__linux__)
#include <sys/auxv.h>
#endif

#define MRC_NS_PER_SECOND UINT64_C(1000000000)

static pthread_once_t g_platform_once = PTHREAD_ONCE_INIT;
static mrc_platform_info_t g_platform;

static int host_little_endian(void) {
    const uint16_t probe = 1;
    return *(const uint8_t *)&probe == 1;
}

static void platform_init(void) {
#if defined(__APPLE__)
    g_platform.os = MRC_OS_DARWIN;
    g_platform.os_name = "darwin";
#elif defined(__linux__)
    g_platform.os = MRC_OS_LINUX;
    g_platform.os_name = "linux";
#else
    g_platform.os = MRC_OS_UNKNOWN;
    g_platform.os_name = "unknown";
#endif
#if defined(__aarch64__) || defined(__arm64__)
    g_platform.arch = MRC_ARCH_ARM64;
    g_platform.arch_name = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    g_platform.arch = MRC_ARCH_X86_64;
    g_platform.arch_name = "x86_64";
#elif defined(__i386__)
    g_platform.arch = MRC_ARCH_I386;
    g_platform.arch_name = "i386";
#else
    g_platform.arch = MRC_ARCH_UNKNOWN;
    g_platform.arch_name = "unknown";
#endif
    g_platform.little_endian = host_little_endian();
    long page = sysconf(_SC_PAGESIZE);
    g_platform.host_page_size = page > 0 ? (size_t)page : 4096u;
    g_platform.guest_page_size = MRC_GUEST_PAGE_SIZE;
}

const mrc_platform_info_t *mrc_platform(void) {
    pthread_once(&g_platform_once, platform_init);
    return &g_platform;
}

size_t mrc_host_page_size(void) { return mrc_platform()->host_page_size; }
size_t mrc_guest_page_size(void) { return MRC_GUEST_PAGE_SIZE; }

uint64_t mrc_monotonic_ns(void) {
#if defined(__APPLE__)
    static mach_timebase_info_data_t timebase;
    if (timebase.denom == 0 && mach_timebase_info(&timebase) != KERN_SUCCESS)
        return UINT64_MAX;
    uint64_t ticks = mach_absolute_time();
    /* numer/denom converts ticks to nanoseconds; avoid overflow. */
    uint64_t seconds = ticks / timebase.denom;
    uint64_t remainder = ticks % timebase.denom;
    if (seconds > UINT64_MAX / timebase.numer) return UINT64_MAX;
    uint64_t ns = seconds * timebase.numer;
    uint64_t frac = (remainder * timebase.numer) / timebase.denom;
    return ns > UINT64_MAX - frac ? UINT64_MAX : ns + frac;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return UINT64_MAX;
    if (ts.tv_sec < 0) return UINT64_MAX;
    uint64_t sec = (uint64_t)ts.tv_sec;
    if (sec > (UINT64_MAX - (uint64_t)ts.tv_nsec) / MRC_NS_PER_SECOND)
        return UINT64_MAX;
    return sec * MRC_NS_PER_SECOND + (uint64_t)ts.tv_nsec;
#endif
}

int mrc_deadline_from(uint64_t now, const struct timespec *timeout,
                      uint64_t *deadline) {
    if (!timeout || !deadline || timeout->tv_sec < 0 ||
        timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L) {
        errno = EINVAL;
        return -1;
    }
    uint64_t sec = (uint64_t)timeout->tv_sec;
    uint64_t ns = (uint64_t)timeout->tv_nsec;
    if (sec > (UINT64_MAX - ns) / MRC_NS_PER_SECOND) {
        *deadline = UINT64_MAX;
        return 0;
    }
    ns += sec * MRC_NS_PER_SECOND;
    *deadline = ns > UINT64_MAX - now ? UINT64_MAX : now + ns;
    return 0;
}

int mrc_deadline_start(const struct timespec *timeout, uint64_t *deadline) {
    uint64_t now = mrc_monotonic_ns();
    if (now == UINT64_MAX) {
        errno = EAGAIN;
        return -1;
    }
    return mrc_deadline_from(now, timeout, deadline);
}

int mrc_deadline_remaining(uint64_t deadline, uint64_t *remaining) {
    if (!remaining) {
        errno = EINVAL;
        return -1;
    }
    uint64_t now = mrc_monotonic_ns();
    if (now == UINT64_MAX) {
        errno = EAGAIN;
        return -1;
    }
    *remaining = deadline <= now ? 0 : deadline - now;
    return 0;
}

int mrc_poll_milliseconds(uint64_t nanoseconds) {
    uint64_t ms = nanoseconds / UINT64_C(1000000);
    if (nanoseconds % UINT64_C(1000000)) ms++;
    return ms > (uint64_t)0x7fffffff ? 0x7fffffff : (int)ms;
}
