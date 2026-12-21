/* AT_RANDOM and AT_EXECFN must point at readable guest memory. */
#define _GNU_SOURCE
#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>

int main(int argc, char **argv) {
  (void)argc;
  int failures = 0;
  const unsigned char *rnd = (const unsigned char *)getauxval(AT_RANDOM);
  if (!rnd) {
    printf("FAIL: no AT_RANDOM\n");
    failures++;
  } else {
    unsigned char copy[16];
    memcpy(copy, rnd, sizeof(copy)); /* crashes if it is a host pointer */
    int nonzero = 0;
    for (size_t i = 0; i < sizeof(copy); i++)
      nonzero |= copy[i];
    if (!nonzero) {
      printf("FAIL: AT_RANDOM is all zero\n");
      failures++;
    }
  }
  const char *execfn = (const char *)getauxval(AT_EXECFN);
  if (!execfn || !*execfn) {
    printf("FAIL: no AT_EXECFN\n");
    failures++;
  } else if (strcmp(execfn, argv[0])) {
    printf("note: AT_EXECFN=%s argv[0]=%s\n", execfn, argv[0]);
  }
  unsigned long pagesz = (unsigned long)getauxval(AT_PAGESZ);
  if (!pagesz || (pagesz & (pagesz - 1))) {
    printf("FAIL: AT_PAGESZ=%lu\n", pagesz);
    failures++;
  }
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
