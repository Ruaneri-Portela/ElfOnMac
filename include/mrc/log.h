#ifndef MRC_LOG_H
#define MRC_LOG_H

/* Leveled, thread-safe diagnostics. Disabled levels cost one atomic load.
 *
 * Environment (read once by mrc_log_init, also applied lazily on first log):
 *   MRC_LOG_LEVEL=off|error|warn|info|debug|trace
 *   MRC_LOG=<same values>                 (compatibility alias)
 *   MRC_LOG_CATEGORIES=a,b,c             (optional allow-list)
 */
typedef enum mrc_log_level {
    MRC_LOG_TRACE = 0,
    MRC_LOG_DEBUG,
    MRC_LOG_INFO,
    MRC_LOG_WARN,
    MRC_LOG_ERROR,
    MRC_LOG_OFF
} mrc_log_level_t;

typedef void (*mrc_log_sink_fn)(void *user, mrc_log_level_t level,
                                const char *category, const char *message);

void mrc_log_init(void);
void mrc_log_set_level(mrc_log_level_t level);
mrc_log_level_t mrc_log_level(void);
const char *mrc_log_level_name(mrc_log_level_t level);
/* NULL restores the default stderr sink. */
void mrc_log_set_sink(mrc_log_sink_fn sink, void *user);

void mrc_log_write(mrc_log_level_t level, const char *category,
                   const char *format, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

#define MRC_LOGT(category, ...) mrc_log_write(MRC_LOG_TRACE, (category), __VA_ARGS__)
#define MRC_LOGD(category, ...) mrc_log_write(MRC_LOG_DEBUG, (category), __VA_ARGS__)
#define MRC_LOGI(category, ...) mrc_log_write(MRC_LOG_INFO, (category), __VA_ARGS__)
#define MRC_LOGW(category, ...) mrc_log_write(MRC_LOG_WARN, (category), __VA_ARGS__)
#define MRC_LOGE(category, ...) mrc_log_write(MRC_LOG_ERROR, (category), __VA_ARGS__)

#endif
