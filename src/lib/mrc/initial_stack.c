#include "mrc/initial_stack.h"

#define MAX_ITEMS 4096u

static int string_size(const char *s, uint64_t cap, uint64_t *size) {
    if (!s) return -1;
    for (uint64_t n = 0; n < cap; ++n) {
        if (!s[n]) { *size = n + 1; return 0; }
    }
    return -1;
}

static int word(const mrc_initial_stack_t *s, uint64_t *at, uint64_t value) {
    uint8_t bytes[8];
    for (unsigned i = 0; i < s->word_size; ++i)
        bytes[s->big_endian ? s->word_size - 1 - i : i] = (uint8_t)(value >> (8*i));
    if (s->write(s->context, *at, bytes, s->word_size)) return -1;
    *at += s->word_size;
    return 0;
}

int mrc_initial_stack_build(const mrc_initial_stack_t *s, uint64_t *sp) {
    if (!s || !sp || !s->write || s->low >= s->top ||
        (s->word_size != 4 && s->word_size != 8) || s->big_endian > 1 ||
        s->argc > MAX_ITEMS || s->envc > MAX_ITEMS || s->tail_count > MAX_ITEMS ||
        (s->argc && !s->argv) || (s->envc && !s->envp) ||
        (s->tail_count && !s->tail)) return -1;
    if (s->word_size == 4 && s->top > UINT64_C(0x100000000)) return -1;
    for (size_t i = 0; i < s->tail_count; ++i)
        if (s->word_size == 4 && s->tail[i] > UINT32_MAX) return -1;
    uint64_t table = (3 + s->argc + s->envc + s->tail_count) * s->word_size;
    uint64_t available = s->top - s->low;
    if (table > available) return -1;
    uint64_t total = 0;
    for (unsigned group = 0; group < 2; ++group) {
        const char *const *v = group ? s->envp : s->argv;
        size_t count = group ? s->envc : s->argc;
        for (size_t i = 0; i < count; ++i) {
            uint64_t n;
            if (string_size(v[i], available - table - total, &n)) return -1;
            total += n;
        }
    }
    uint64_t strings = s->top - total;
    uint64_t start = (strings - table) & ~UINT64_C(15);
    if (start < s->low) return -1;
    uint64_t at = start;
    if (word(s, &at, s->argc)) return -1;
    for (unsigned group = 0; group < 2; ++group) {
        const char *const *v = group ? s->envp : s->argv;
        size_t count = group ? s->envc : s->argc;
        for (size_t i = 0; i < count; ++i) {
            uint64_t n;
            if (string_size(v[i], s->top - strings, &n) || n > SIZE_MAX ||
                word(s, &at, strings) ||
                s->write(s->context, strings, v[i], (size_t)n)) return -1;
            strings += n;
        }
        if (word(s, &at, 0)) return -1;
    }
    for (size_t i = 0; i < s->tail_count; ++i)
        if (word(s, &at, s->tail[i])) return -1;
    *sp = start;
    return 0;
}
