/* Libc stub bring-up, extracted from loader.c. */
#include "eom/core/loader/libc_stub_setup.h"

#include "eom/elfonmac.h"
#include "eom/bind/libc/libc_stub.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int eom_prepare_libc_stub(int fd, const Elf64_Ehdr *eh, void *base, uint64_t lo,
                         uint64_t hi, void *arm_arena) {
    void *storage = MAP_FAILED;
    if (arm_arena != MAP_FAILED &&
        mprotect(arm_arena, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE) == 0)
      storage = arm_arena;
    if (storage == MAP_FAILED)
      storage = mmap(NULL, EOM_LIBC_CODE_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (storage == MAP_FAILED) {
      fprintf(stderr, "[-] libc stub: cannot allocate trampoline storage: %s\n",
              strerror(errno));
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_prepare(storage, EOM_LIBC_CODE_SIZE)) {
      fprintf(stderr, "[-] libc stub: trampoline initialization failed\n");
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (eom_libc_relocate(fd, eh, base, lo, hi)) {
      fprintf(stderr, "[-] libc stub fallback failed\n");
      return 1;
    }
    if (elfonmac_verbose)
      fprintf(stderr, "[+] using built-in Linux ABI -> Darwin libc stub\n");

  return 0;
}
