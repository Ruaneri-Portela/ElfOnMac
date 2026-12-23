#include "mrc/hardware.h"

#include <pthread.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

static pthread_once_t g_hardware_once = PTHREAD_ONCE_INIT;
static mrc_hardware_info_t g_hardware;

#if defined(__APPLE__)
static int darwin_int(const char *name) {
    int value = 0;
    size_t size = sizeof(value);
    if (sysctlbyname(name, &value, &size, NULL, 0) != 0 || size != sizeof(value))
        return -1;
    return value;
}

static uint64_t darwin_u64(const char *name) {
    uint64_t value = 0;
    size_t size = sizeof(value);
    if (sysctlbyname(name, &value, &size, NULL, 0) != 0 || size != sizeof(value))
        return 0;
    return value;
}

static void darwin_brand(char *out, size_t capacity) {
    size_t size = capacity;
    if (sysctlbyname("machdep.cpu.brand_string", out, &size, NULL, 0) != 0)
        out[0] = '\0';
    out[capacity - 1] = '\0';
}
#endif

static void set_feature(uint32_t *bits, mrc_hw_feature_t feature, int present) {
    if (present) *bits |= (uint32_t)feature;
}

static void hardware_init(void) {
    memset(&g_hardware, 0, sizeof(g_hardware));

#if defined(__APPLE__)
    darwin_brand(g_hardware.cpu_brand, sizeof(g_hardware.cpu_brand));
    int physical = darwin_int("hw.physicalcpu");
    int logical = darwin_int("hw.logicalcpu");
    g_hardware.physical_cores = physical > 0 ? (unsigned)physical : 0;
    g_hardware.logical_cores = logical > 0 ? (unsigned)logical : 0;
    g_hardware.memory_bytes = darwin_u64("hw.memsize");

#if defined(__aarch64__) || defined(__arm64__)
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_NEON,
                darwin_int("hw.optional.neon") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_CRC32,
                darwin_int("hw.optional.armv8_crc32") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_AES,
                darwin_int("hw.optional.arm.FEAT_AES") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_SHA1,
                darwin_int("hw.optional.arm.FEAT_SHA1") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_SHA2,
                darwin_int("hw.optional.arm.FEAT_SHA256") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_ATOMICS,
                darwin_int("hw.optional.armv8_1_atomics") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_FP16,
                darwin_int("hw.optional.arm.FEAT_FP16") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_DOTPROD,
                darwin_int("hw.optional.arm.FEAT_DotProd") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_LSE,
                darwin_int("hw.optional.arm.FEAT_LSE") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_JSCVT,
                darwin_int("hw.optional.arm.FEAT_JSCVT") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_SVE,
                darwin_int("hw.optional.arm.FEAT_SVE") == 1);
#elif defined(__x86_64__)
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_SSE4_2,
                darwin_int("hw.optional.sse4_2") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_AVX2,
                darwin_int("hw.optional.avx2_0") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_AVX512F,
                darwin_int("hw.optional.avx512f") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_FMA,
                darwin_int("hw.optional.fma") == 1);
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_POPCNT,
                darwin_int("hw.optional.popcnt") == 1);
#endif
#else
    long logical = sysconf(_SC_NPROCESSORS_ONLN);
    g_hardware.logical_cores = logical > 0 ? (unsigned)logical : 0;
    g_hardware.physical_cores = g_hardware.logical_cores;
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0)
        g_hardware.memory_bytes = (uint64_t)pages * (uint64_t)page_size;
    strncpy(g_hardware.cpu_brand, "unknown", sizeof(g_hardware.cpu_brand) - 1);
    /* Compile-time guarantees still hold on hosts without a probe. */
#if defined(__aarch64__) || defined(__arm64__)
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_NEON, 1);
#endif
#if defined(__x86_64__)
    set_feature(&g_hardware.feature_bits, MRC_HW_FEATURE_SSE4_2, 1);
#endif
#endif
    g_hardware.cpu_brand[sizeof(g_hardware.cpu_brand) - 1] = '\0';
}

const mrc_hardware_info_t *mrc_hardware(void) {
    pthread_once(&g_hardware_once, hardware_init);
    return &g_hardware;
}

int mrc_hardware_has(mrc_hw_feature_t feature) {
    return (mrc_hardware()->feature_bits & (uint32_t)feature) != 0;
}

const char *mrc_hardware_feature_name(mrc_hw_feature_t feature) {
    switch (feature) {
    case MRC_HW_FEATURE_NEON: return "neon";
    case MRC_HW_FEATURE_CRC32: return "crc32";
    case MRC_HW_FEATURE_AES: return "aes";
    case MRC_HW_FEATURE_SHA1: return "sha1";
    case MRC_HW_FEATURE_SHA2: return "sha2";
    case MRC_HW_FEATURE_ATOMICS: return "atomics";
    case MRC_HW_FEATURE_FP16: return "fp16";
    case MRC_HW_FEATURE_DOTPROD: return "dotprod";
    case MRC_HW_FEATURE_LSE: return "lse";
    case MRC_HW_FEATURE_JSCVT: return "jscvt";
    case MRC_HW_FEATURE_SVE: return "sve";
    case MRC_HW_FEATURE_SSE4_2: return "sse4.2";
    case MRC_HW_FEATURE_AVX2: return "avx2";
    case MRC_HW_FEATURE_AVX512F: return "avx512f";
    case MRC_HW_FEATURE_FMA: return "fma";
    case MRC_HW_FEATURE_POPCNT: return "popcnt";
    }
    return "?";
}
