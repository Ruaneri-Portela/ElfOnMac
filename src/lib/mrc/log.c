#include "mrc/log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MRC_LOG_STACK_MESSAGE 1024

static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static atomic_int g_level = -1;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static mrc_log_sink_fn g_sink;
static void *g_sink_user;
static char g_categories[512];

static int parse_level(const char *value, mrc_log_level_t *out) {
    if (!value || !*value) return -1;
    if (!strcmp(value, "trace")) *out = MRC_LOG_TRACE;
    else if (!strcmp(value, "debug")) *out = MRC_LOG_DEBUG;
    else if (!strcmp(value, "info")) *out = MRC_LOG_INFO;
    else if (!strcmp(value, "warn") || !strcmp(value, "warning")) *out = MRC_LOG_WARN;
    else if (!strcmp(value, "error")) *out = MRC_LOG_ERROR;
    else if (!strcmp(value, "off") || !strcmp(value, "none")) *out = MRC_LOG_OFF;
    else return -1;
    return 0;
}

static void log_init_once(void) {
    mrc_log_level_t level = MRC_LOG_WARN;
    const char *value = getenv("MRC_LOG_LEVEL");
    if (!value || !*value) value = getenv("MRC_LOG");
    (void)parse_level(value, &level);
    atomic_store(&g_level, (int)level);
    const char *categories = getenv("MRC_LOG_CATEGORIES");
    if (categories) {
        strncpy(g_categories, categories, sizeof(g_categories) - 1);
        g_categories[sizeof(g_categories) - 1] = '\0';
    }
}

void mrc_log_init(void) { pthread_once(&g_init_once, log_init_once); }

static mrc_log_level_t current_level(void) {
    mrc_log_init();
    return (mrc_log_level_t)atomic_load(&g_level);
}

void mrc_log_set_level(mrc_log_level_t level) {
    mrc_log_init();
    atomic_store(&g_level, (int)level);
}

mrc_log_level_t mrc_log_level(void) { return current_level(); }

const char *mrc_log_level_name(mrc_log_level_t level) {
    switch (level) {
    case MRC_LOG_TRACE: return "trace";
    case MRC_LOG_DEBUG: return "debug";
    case MRC_LOG_INFO: return "info";
    case MRC_LOG_WARN: return "warn";
    case MRC_LOG_ERROR: return "error";
    case MRC_LOG_OFF: return "off";
    }
    return "?";
}

void mrc_log_set_sink(mrc_log_sink_fn sink, void *user) {
    pthread_mutex_lock(&g_lock);
    g_sink = sink;
    g_sink_user = user;
    pthread_mutex_unlock(&g_lock);
}

/* Empty allow-list means every category is enabled. */
static int category_enabled(const char *category) {
    if (!g_categories[0]) return 1;
    if (!category || !*category) return 0;
    size_t len = strlen(category);
    const char *p = g_categories;
    while (*p) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n == len && !strncmp(p, category, n)) return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

static void default_sink(void *user, mrc_log_level_t level,
                         const char *category, const char *message) {
    (void)user;
    fprintf(stderr, "[mrc][%s][%s] %s\n", mrc_log_level_name(level),
            category && *category ? category : "-", message);
}

void mrc_log_write(mrc_log_level_t level, const char *category,
                   const char *format, ...) {
    if (level < current_level()) return;
    if (level == MRC_LOG_OFF) return;

    char stack_message[MRC_LOG_STACK_MESSAGE];
    char *message = stack_message;
    va_list args;
    va_start(args, format);
    int needed = vsnprintf(stack_message, sizeof(stack_message), format, args);
    va_end(args);
    if (needed < 0) return;
    if ((size_t)needed >= sizeof(stack_message)) {
        message = malloc((size_t)needed + 1);
        if (!message) return;
        va_start(args, format);
        vsnprintf(message, (size_t)needed + 1, format, args);
        va_end(args);
    }

    pthread_mutex_lock(&g_lock);
    if (category_enabled(category)) {
        mrc_log_sink_fn sink = g_sink ? g_sink : default_sink;
        sink(g_sink_user, level, category, message);
    }
    pthread_mutex_unlock(&g_lock);

    if (message != stack_message) free(message);
}
