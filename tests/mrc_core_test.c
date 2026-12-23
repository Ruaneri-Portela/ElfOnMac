#include "mrc/mrc.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int g_sink_calls;
static char g_last_message[256];
static char g_last_category[64];
static mrc_log_level_t g_last_level;

static void capture_sink(void *user, mrc_log_level_t level,
                         const char *category, const char *message) {
    (void)user;
    g_sink_calls++;
    g_last_level = level;
    snprintf(g_last_category, sizeof(g_last_category), "%s", category);
    snprintf(g_last_message, sizeof(g_last_message), "%s", message);
}

static void test_version(void) {
    assert(mrc_version_string() != NULL);
    assert(strcmp(mrc_version_string(), MRC_VERSION_STRING) == 0);
}

static void test_status(void) {
    assert(strcmp(mrc_status_name(MRC_OK), "ok") == 0);
    assert(strcmp(mrc_status_name(MRC_ERR_UNSUPPORTED), "unsupported") == 0);
    assert(mrc_status_to_errno(MRC_OK) == 0);
    assert(mrc_status_to_errno(MRC_ERR_INVALID) == EINVAL);
    assert(mrc_status_from_errno(EINVAL) == MRC_ERR_INVALID);
    assert(mrc_status_from_errno(ENOMEM) == MRC_ERR_NOMEM);
    assert(mrc_status_from_errno(0) == MRC_OK);
}

static void test_platform(void) {
    const mrc_platform_info_t *info = mrc_platform();
    assert(info != NULL);
    assert(info->os != MRC_OS_UNKNOWN);
    assert(info->arch != MRC_ARCH_UNKNOWN);
    assert(info->os_name != NULL && info->arch_name != NULL);
    assert(info->host_page_size >= 4096);
    assert((info->host_page_size & (info->host_page_size - 1)) == 0);
    assert(info->guest_page_size == 4096);
    assert(mrc_host_page_size() == info->host_page_size);
    assert(mrc_guest_page_size() == 4096);
}

static void test_monotonic(void) {
    uint64_t first = mrc_monotonic_ns();
    assert(first != UINT64_MAX);
    uint64_t second = mrc_monotonic_ns();
    assert(second != UINT64_MAX);
    assert(second >= first);
}

static void test_deadlines(void) {
    const struct timespec good = {.tv_sec = 1, .tv_nsec = 500000000};
    const struct timespec bad_nsec = {.tv_sec = 0, .tv_nsec = 1000000000};
    const struct timespec bad_sec = {.tv_sec = -1, .tv_nsec = 0};
    uint64_t deadline = 0;

    assert(mrc_deadline_from(100, &good, &deadline) == 0);
    assert(deadline == 100 + 1500000000ull);
    assert(mrc_deadline_from(100, &bad_nsec, &deadline) == -1);
    assert(errno == EINVAL);
    assert(mrc_deadline_from(100, &bad_sec, &deadline) == -1);
    assert(errno == EINVAL);

    const struct timespec huge = {.tv_sec = (time_t)INT64_MAX, .tv_nsec = 999999999};
    assert(mrc_deadline_from(1, &huge, &deadline) == 0);
    assert(deadline == UINT64_MAX);

    uint64_t started = 0;
    assert(mrc_deadline_start(&good, &started) == 0);
    assert(started != 0);
    uint64_t remaining = 0;
    assert(mrc_deadline_remaining(started, &remaining) == 0);
    assert(remaining <= 1500000000ull);
    assert(mrc_deadline_remaining(0, &remaining) == 0);
    assert(remaining == 0);

    assert(mrc_poll_milliseconds(0) == 0);
    assert(mrc_poll_milliseconds(1) == 1);
    assert(mrc_poll_milliseconds(1000000) == 1);
    assert(mrc_poll_milliseconds(1000001) == 2);
    assert(mrc_poll_milliseconds(UINT64_MAX) == 0x7fffffff);
}

static void test_hardware(void) {
    const mrc_hardware_info_t *info = mrc_hardware();
    assert(info != NULL);
    assert(info->logical_cores > 0);
    assert(info->cpu_brand[0] != '\0');
#if defined(__APPLE__)
    assert(info->memory_bytes > 0);
#endif
#if defined(__aarch64__) || defined(__arm64__)
    assert(mrc_hardware_has(MRC_HW_FEATURE_NEON));
#endif
    assert(mrc_hardware_feature_name(MRC_HW_FEATURE_NEON) != NULL);
    assert(strcmp(mrc_hardware_feature_name(MRC_HW_FEATURE_NEON), "neon") == 0);
}

static void test_logging(void) {
    mrc_log_init();
    mrc_log_set_level(MRC_LOG_DEBUG);
    assert(mrc_log_level() == MRC_LOG_DEBUG);
    assert(strcmp(mrc_log_level_name(MRC_LOG_WARN), "warn") == 0);

    mrc_log_set_sink(capture_sink, NULL);
    g_sink_calls = 0;
    MRC_LOGI("test", "value=%d", 42);
    assert(g_sink_calls == 1);
    assert(g_last_level == MRC_LOG_INFO);
    assert(strcmp(g_last_category, "test") == 0);
    assert(strcmp(g_last_message, "value=42") == 0);

    MRC_LOGT("test", "hidden");
    assert(g_sink_calls == 1);

    mrc_log_set_level(MRC_LOG_OFF);
    MRC_LOGE("test", "hidden too");
    assert(g_sink_calls == 1);

    mrc_log_set_sink(NULL, NULL);
    mrc_log_set_level(MRC_LOG_WARN);
}

int main(void) {
    test_version();
    test_status();
    test_platform();
    test_monotonic();
    test_deadlines();
    test_hardware();
    test_logging();
    printf("mrc_core: ok\n");
    return 0;
}
