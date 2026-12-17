#ifndef EOM_STUB_ALLOC_H
#define EOM_STUB_ALLOC_H
#include <stddef.h>
int eom_stub_alloc_init(size_t total,size_t single);
void *eom_stub_malloc(size_t size);
void *eom_stub_aligned_alloc(size_t alignment,size_t size);
void *eom_stub_memalign(size_t alignment,size_t size);
void *eom_stub_calloc(size_t count,size_t size);
void *eom_stub_realloc(void *ptr,size_t size);
int eom_stub_free(void *ptr);
char *eom_stub_strdup(const char *str);
size_t eom_stub_alloc_bytes(void);
size_t eom_stub_malloc_usable_size(const void *ptr);
#endif
