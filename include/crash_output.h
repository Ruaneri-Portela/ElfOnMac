#ifndef EOM_CRASH_OUTPUT_H
#define EOM_CRASH_OUTPUT_H

/* Async-signal-safe formatting for the crash handler: no stdio, no locale,
 * no allocation. Output goes to stderr with write(2). */

#include <stdarg.h>
#include <stddef.h>

/* snprintf-compatible return value (the length the full output would need),
 * always NUL-terminating when cap > 0. */
int eom_crash_formatv(char *out, size_t cap, const char *fmt, va_list ap);
int eom_crash_format(char *out, size_t cap, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
void eom_crash_write(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
