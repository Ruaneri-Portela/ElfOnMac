/* Persistent AOT metadata cache for the native JIT.
 *
 * The cache stores verified patch metadata (currently the syscall site
 * vaddrs found by disassembly) keyed by the SHA-256 of the ELF file content,
 * the ISA and a schema version. Entries are validated against the loaded
 * bytes before use; a corrupt, stale or foreign entry is ignored and normal
 * discovery runs. Publication is atomic (mkstemp + write + rename).
 */
#ifndef EOM_AOT_CACHE_H
#define EOM_AOT_CACHE_H

#include <stddef.h>
#include <stdint.h>

#define EOM_AOT_SCHEMA 1u
#define EOM_AOT_DIGEST_LEN 32

/* 0 when EOM_AOT_CACHE=0 or no cache directory can be used. */
int eom_aot_enabled(void);
/* SHA-256 of the whole file behind fd (from offset 0, does not move it). */
int eom_sha256_fd(int fd, uint8_t out[EOM_AOT_DIGEST_LEN]);
/* SHA-256 of a memory buffer. */
void eom_sha256(const void *data, size_t len, uint8_t out[EOM_AOT_DIGEST_LEN]);
/* Load the entry for digest and isa. On success *data is malloc'd and the
 * caller frees it. Returns 0 on a hit. */
int eom_aot_load(const uint8_t digest[EOM_AOT_DIGEST_LEN], uint32_t isa,
                 void **data, size_t *len);
/* Atomically publish one entry; failures are not fatal for the caller. */
int eom_aot_store(const uint8_t digest[EOM_AOT_DIGEST_LEN], uint32_t isa,
                  const void *data, size_t len);
/* Keep the entries whose runtime address still starts with the expected
 * opcode inside the loaded executable range. Returns the kept count. */
size_t eom_aot_validate(uint64_t *sites, size_t count, uintptr_t seg_base,
                        uint64_t seg_vaddr, size_t seg_size,
                        const uint8_t *opcode, size_t opcode_len);

#endif
