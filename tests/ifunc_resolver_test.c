/* Host regression for the IFUNC resolver hook: a machine-code stub placed in
 * a plain RW page must be made executable for the call, executed in the guest
 * x18 context, and the page restored to writable afterwards. */
#include "src/lib/core/loader/ifunc_resolver.h"
#include "x18_abi.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* The hook target normally lives in dynamic_loader.c; this test links only
 * the resolver unit. */
int (*elf_ifunc_resolve)(uint64_t resolver, uint64_t *value);

/* The standalone x18 unit reads the platform register through these. */
uintptr_t eom_read_x18(void) { return 0; }
uintptr_t eom_read_tpidr(void) { return 0; }

int main(void) {
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  unsigned char *p = mmap(NULL, page, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(p != MAP_FAILED);
#if defined(__arm64__) || defined(__aarch64__)
  uint32_t code[] = {0xd2800540u /* mov x0, #42 */, 0xd65f03c0u /* ret */};
#else
  unsigned char code[] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3}; /* mov eax,42; ret */
#endif
  memcpy(p, code, sizeof(code));
  __builtin___clear_cache((char *)p, (char *)p + sizeof(code));
  eom_ifunc_resolver_install();
  assert(elf_ifunc_resolve);
  uint64_t value = 0;
  assert(elf_ifunc_resolve((uint64_t)(uintptr_t)p, &value) == 0);
  assert(value == 42);
  /* The page must be writable again after the resolver ran. */
  p[0] = p[0];
  puts("ifunc resolver ok");
  munmap(p, page);
  return 0;
}
