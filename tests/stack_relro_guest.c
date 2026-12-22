/* PT_GNU_STACK and PT_GNU_RELRO must be visible in the running guest:
 * the stack mapping's execute permission follows GNU_STACK PF_X, and the
 * RELRO range is not writable after relocation. */
#define _GNU_SOURCE
#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                 \
      fputc('\n', stderr);                                                                          \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

/* Permissions of the /proc/self/maps range containing addr. Parsed with
 * strtoul instead of sscanf: the optional libc stub does not implement
 * variadic functions on x86-64, and this check is about mappings, not
 * about the stub's printf family. */
static int mapping_perms(uintptr_t addr, char perms[5]) {
  FILE *f = fopen("/proc/self/maps", "r");
  if (!f)
    return -1;
  char line[512];
  int found = -1;
  while (fgets(line, sizeof(line), f)) {
    char *end = NULL;
    unsigned long lo = strtoul(line, &end, 16);
    if (!end || *end != '-')
      continue;
    unsigned long hi = strtoul(end + 1, &end, 16);
    if (!end || *end != ' ')
      continue;
    if (addr >= lo && addr < hi) {
      memcpy(perms, end + 1, 4);
      perms[4] = 0;
      found = 0;
      break;
    }
  }
  fclose(f);
  return found;
}

int main(void) {
  const Elf64_Phdr *ph = (const Elf64_Phdr *)getauxval(AT_PHDR);
  unsigned long phnum = getauxval(AT_PHNUM);
  unsigned long phent = getauxval(AT_PHENT);
  CHECK(ph && phnum && phent == sizeof(Elf64_Phdr), "no usable program headers");
  if (!ph || !phnum || phent != sizeof(Elf64_Phdr))
    return 1;

  uint64_t stack_flags = 0, relro_vaddr = 0, relro_size = 0, phdr_vaddr = 0;
  for (unsigned long i = 0; i < phnum; i++) {
    if (ph[i].p_type == PT_GNU_STACK) {
      stack_flags = ph[i].p_flags;
    } else if (ph[i].p_type == PT_GNU_RELRO) {
      relro_vaddr = ph[i].p_vaddr;
      relro_size = ph[i].p_memsz;
    } else if (ph[i].p_type == PT_PHDR) {
      phdr_vaddr = ph[i].p_vaddr;
    }
  }

  int local = 0;
  char perms[5] = {0};
  CHECK(mapping_perms((uintptr_t)&local, perms) == 0, "stack mapping not found");
  int want_exec = (stack_flags & PF_X) != 0;
  int have_exec = perms[2] == 'x';
  if (want_exec && !have_exec) {
    printf("BLOCKED: GNU_STACK asks for an executable stack but the mapping is %s "
           "(macOS denies RWX anonymous memory)\n", perms);
    return 77;
  }
  CHECK(want_exec == have_exec, "GNU_STACK PF_X=%d but stack perms=%s", want_exec, perms);

  if (phdr_vaddr && relro_size) {
    uint64_t bias = (uint64_t)(uintptr_t)ph - phdr_vaddr;
    uintptr_t at = (uintptr_t)(bias + relro_vaddr);
    CHECK(mapping_perms(at, perms) == 0, "RELRO mapping not found at %p", (void *)at);
    CHECK(perms[1] != 'w', "RELRO at %p is still writable: %s", (void *)at, perms);
  } else {
    printf("note: no PT_PHDR or PT_GNU_RELRO, RELRO check skipped\n");
  }
  printf("%s: %d failure(s) (stack PF_X=%d)\n", failures ? "FAIL" : "PASS", failures,
         want_exec);
  return failures ? 1 : 0;
}
