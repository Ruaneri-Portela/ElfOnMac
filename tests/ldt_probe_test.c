/* Host test for the LDT capability probe. On x86-64 the answer depends on the
 * host (Rosetta may refuse it), so only the range and its stability are
 * asserted; on ARM64 the probe is not applicable. */
#include "eom/fs_ldt.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
  int first = eom_ldt_probe();
  printf("ldt probe: %d (%s)\n", first,
         first > 0 ? "supported" : first == 0 ? "denied" : "not applicable");
#if defined(__x86_64__)
  assert(first == 0 || first == 1);
#else
  assert(first == -1);
#endif
  assert(eom_ldt_probe() == first);
  return 0;
}
