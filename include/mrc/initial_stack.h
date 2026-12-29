#ifndef MRC_INITIAL_STACK_H
#define MRC_INITIAL_STACK_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Guest addresses, not host pointers. A caller owns the mapped stack and
 * supplies a checked copy callback. tail follows the environment NULL:
 * Linux auxv pairs (including AT_NULL), or Darwin apple vector. */
typedef int (*mrc_stack_write_fn)(void *, uint64_t, const void *, size_t);
typedef struct {
    uint64_t low, top;
    unsigned word_size, big_endian;
    size_t argc, envc, tail_count;
    const char *const *argv, *const *envp;
    const uint64_t *tail;
    mrc_stack_write_fn write;
    void *context;
} mrc_initial_stack_t;
/* 0 on success; -1 invalid layout or write failure. The guest is never
 * entered after failure. All layout arithmetic is validated before writing. */
int mrc_initial_stack_build(const mrc_initial_stack_t *, uint64_t *sp);
#ifdef __cplusplus
}
#endif
#endif
