#ifndef MRC_HARDWARE_H
#define MRC_HARDWARE_H

#include <stdint.h>

/* CPU/GPU-independent hardware discovery. Feature bits are normalized
 * across Darwin sysctl, x86 CPUID and Linux auxv/procfs sources. */
typedef enum mrc_hw_feature {
    MRC_HW_FEATURE_NEON = 1u << 0,
    MRC_HW_FEATURE_CRC32 = 1u << 1,
    MRC_HW_FEATURE_AES = 1u << 2,
    MRC_HW_FEATURE_SHA1 = 1u << 3,
    MRC_HW_FEATURE_SHA2 = 1u << 4,
    MRC_HW_FEATURE_ATOMICS = 1u << 5,
    MRC_HW_FEATURE_FP16 = 1u << 6,
    MRC_HW_FEATURE_DOTPROD = 1u << 7,
    MRC_HW_FEATURE_LSE = 1u << 8,
    MRC_HW_FEATURE_JSCVT = 1u << 9,
    MRC_HW_FEATURE_SVE = 1u << 10,
    MRC_HW_FEATURE_SSE4_2 = 1u << 11,
    MRC_HW_FEATURE_AVX2 = 1u << 12,
    MRC_HW_FEATURE_AVX512F = 1u << 13,
    MRC_HW_FEATURE_FMA = 1u << 14,
    MRC_HW_FEATURE_POPCNT = 1u << 15
} mrc_hw_feature_t;

typedef struct mrc_hardware_info {
    char cpu_brand[128];
    unsigned physical_cores;
    unsigned logical_cores;
    uint64_t memory_bytes;
    uint32_t feature_bits;
} mrc_hardware_info_t;

/* Lazily probed once; the returned pointer is valid for the process
 * lifetime and must not be modified by callers. */
const mrc_hardware_info_t *mrc_hardware(void);
int mrc_hardware_has(mrc_hw_feature_t feature);
const char *mrc_hardware_feature_name(mrc_hw_feature_t feature);

#endif
