/* TLS hooks normally provided by the libc stub linker; the dynload test does
 * not link that subsystem, so provide the inert versions. */
#include <stddef.h>
#include <stdint.h>

int eom_libc_stub_active(void) { return 0; }

unsigned eom_tls_module_add(const uint8_t *image, size_t filesz, size_t memsz,
                            size_t align, const uint8_t *init, const uint8_t *fini,
                            uint64_t offset) {
  (void)image; (void)filesz; (void)memsz; (void)align; (void)init; (void)fini;
  (void)offset;
  return 0;
}

int eom_tls_relocate(uint32_t type, uint64_t *site, unsigned self_id,
                     uint64_t value, const char *name, int flags,
                     uint64_t addend) {
  (void)type; (void)site; (void)self_id; (void)value; (void)name; (void)flags;
  (void)addend;
  return -1;
}
