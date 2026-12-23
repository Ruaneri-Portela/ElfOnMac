#ifndef EOM_ELF_RELOC_H
#define EOM_ELF_RELOC_H
#include <stddef.h>
#include <stdint.h>
/* Input is a bounded readable ELF64 little-endian DT_GNU_HASH range. */
int eom_gnu_hash_count(const void *table,size_t bytes,size_t max_symbols,size_t *count);
/* Map each relocation target after checking the image's writable segments. */
typedef void *(*eom_relr_slot)(void *ctx,uint64_t addr);
int eom_relr_apply(const void *table,size_t bytes,uint64_t table_va,uint64_t bias,
                   eom_relr_slot slot,void *ctx);
#endif
