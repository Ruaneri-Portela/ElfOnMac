/* A guest page (4 KiB on Linux) is smaller than a host page (16 KiB on Apple
 * Silicon). Protecting one guest page must not take access away from its
 * neighbours in the same host page: Darwin's mprotect() only works on whole
 * host pages, so eom_vm_protect() applies the union of the protections
 * requested inside each page while the registry keeps the exact intent. */
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_vm.h"
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void) {
  size_t p = (size_t)sysconf(_SC_PAGESIZE);
  /* Exercise a real Linux guest page, never a fraction of a 4 KiB page.
   * On hosts exposing 4 KiB pages this checks adjacent host pages instead. */
  size_t sub = 4096;
  size_t span = p > 4 * sub ? p : 4 * sub;
  assert(!eom_vm_init(8 * span, 4 * span));
  unsigned char *m =
    eom_vm_map(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0, 0);
  assert(m != MAP_FAILED);
  m[0] = 1;
  m[sub] = 2;
  m[span - 1] = 3;
  assert(!eom_vm_protect(m, sub, PROT_NONE));
  /* The neighbour sub-ranges must still be writable. */
  m[sub] = 4;
  m[2 * sub] = 5;
  m[span - 1] = 6;
  uintptr_t lo = 0, hi = 0;
  int prot = -1, sh = 0, an = 0;
  assert(eom_vm_query(m, &lo, &hi, &prot, &sh, &an) && prot == PROT_NONE);
  assert(eom_vm_query(m + sub, &lo, &hi, &prot, &sh, &an) &&
         prot == (PROT_READ | PROT_WRITE));
  /* Giving the whole page back its permissions keeps the contents. */
  assert(!eom_vm_protect(m, span, PROT_READ | PROT_WRITE));
  assert(m[0] == 1 && m[sub] == 4 && m[span - 1] == 6);
  assert(!eom_vm_advise_guest(m, sub, 4, sub));
  assert(m[0] == 0 && m[sub] == 4 && m[span - 1] == 6);
  memset(m, 7, span);
  assert(!eom_vm_protect(m + sub, sub, PROT_READ));
  if (p > sub) {
    /* Reject unsupported partial read-only discard before modifying
     * any part of the requested interval. */
    assert(eom_vm_advise_guest(m, 2 * sub, 4, sub) == -1 && errno == ENOTSUP);
    assert(m[0] == 7 && m[sub] == 7 && m[2 * sub] == 7);
  }
  assert(!eom_vm_protect(m, span, PROT_READ | PROT_WRITE));
  unsigned char vec[5] = {0xff,0xff,0xff,0xff,0xaa};
  assert(!eom_vm_mincore_guest(m,4*sub,vec,sub));
  for (int i=0;i<4;i++) assert(vec[i] <= 1);
  assert(vec[4] == 0xaa);
  unsigned char one[2] = {0xff,0xaa};
  assert(!eom_vm_mincore_guest(m+sub,sub,one,sub));
  assert(one[0] <= 1 && one[1] == 0xaa);
  if (p > sub) {
    m[0] = 19; m[sub] = 29;
    assert(eom_vm_unmap_guest(m,sub,sub) == -1 && errno == ENOTSUP);
    assert(eom_vm_unmap_guest(m+sub,sub,sub) == -1 && errno == ENOTSUP);
    assert(m[0] == 19 && m[sub] == 29);
  }
  assert(!eom_vm_unmap_guest(m, span, sub));
  puts("sub-page protection keeps neighbours accessible");
  return 0;
}
