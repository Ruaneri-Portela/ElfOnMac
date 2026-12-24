/* Guest process bootstrap (auxv and stack strings), extracted from loader.c. */
#include "eom/core/loader/process_bootstrap.h"

#include "eom/elfonmac.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* auxv storage; file scope so the stack reservation can be filled after the
 * guest stack is mapped. */
static uint64_t g_auxv[80];
static unsigned char g_aux_random[16];
const uint64_t *g_guest_auxv;

/* HWCAP aarch64: FP, ASIMD, AES, PMULL, SHA1, SHA2, CRC32, ATOMICS, FPHP,
 * ASIMDHP, CPUID, ASIMDRDM, JSCVT, FCMA, LRCPC, DCPOP, SHA3, SM3, SM4,
 * ASIMDDP, SHA512, ASIMDFHM, I8MM, BF16 (Apple Silicon). */
static uint64_t bootstrap_hwcap(void) {
  const char *hw = getenv("EOM_HWCAP");
  if (hw)
    return strtoull(hw, NULL, 0);
  return (1u << 0) | (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) |
         (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) |
         (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15) |
         (1u << 16) | (1u << 17) | (1u << 18) | (1u << 19) | (1u << 20) |
         (1u << 21) | (1u << 23) | (1u << 25) | (1u << 26);
}

void eom_bootstrap_auxv(const eom_bootstrap_auxv_params *p) {
  uint64_t *auxv = g_auxv;
  int nax = 0;
#define AX(t, v)                                                              \
  do {                                                                        \
    auxv[nax++] = (uint64_t)(t);                                               \
    auxv[nax++] = (uint64_t)(v);                                               \
  } while (0)
  arc4random_buf(g_aux_random, sizeof(g_aux_random));
  AX(6, p->page_size);            /* AT_PAGESZ: Linux ABI, not host VM */
  AX(16, p->hwcap ? p->hwcap : bootstrap_hwcap()); /* AT_HWCAP */
  AX(17, 100);                    /* AT_CLKTCK */
  AX(11, p->uid);                 /* AT_UID */
  AX(12, p->euid);                /* AT_EUID */
  AX(13, p->gid);                 /* AT_GID */
  AX(14, p->egid);                /* AT_EGID */
  AX(23, 0);                      /* AT_SECURE */
  AX(25, (uint64_t)(uintptr_t)g_aux_random); /* AT_RANDOM */
  const char *platform = p->platform;
  if (!platform) {
#if defined(__aarch64__) || defined(__arm64__)
    platform = "aarch64";
#else
    platform = "x86_64";
#endif
  }
  AX(15, (uint64_t)(uintptr_t)platform); /* AT_PLATFORM */
  AX(31, (uint64_t)(uintptr_t)p->execfn); /* AT_EXECFN */
  AX(3, p->phdr);                 /* AT_PHDR */
  AX(4, p->phent);                /* AT_PHENT */
  AX(5, p->phnum);                /* AT_PHNUM */
  AX(7, p->base);                 /* AT_BASE */
  AX(9, p->entry);                /* AT_ENTRY */
  AX(0, 0);                       /* AT_NULL */
#undef AX
  if (getenv("ELFONMAC_DEBUG")) {
    fprintf(stderr, "[AUXV] phdr=%#llx entry=%#llx base=%#llx\n",
            (unsigned long long)p->phdr, (unsigned long long)p->entry,
            (unsigned long long)p->base);
  }
  g_guest_auxv = auxv;
}

void eom_bootstrap_stack_fixup(void *stack_top, const char *execfn,
                               const char *platform) {
#if defined(__aarch64__)
  /* AT_RANDOM/AT_PLATFORM/AT_EXECFN must be guest addresses. _run_linux_entry
   * reserves EOM_ENTRY_TOP_RESERVE (512) bytes at the top of the stack for
   * them, so copy the data there and repoint the auxv entries the trampoline
   * copies. */
  if (!stack_top)
    return;
  enum { EOM_ENTRY_TOP_RESERVE = 512 };
  uint8_t *area = (uint8_t *)stack_top - EOM_ENTRY_TOP_RESERVE;
  memcpy(area, g_aux_random, 16);
  snprintf((char *)area + 16, 8, "%s", platform ? platform : "aarch64");
  snprintf((char *)area + 24, EOM_ENTRY_TOP_RESERVE - 24, "%s",
           execfn ? execfn : "");
  uint64_t *auxv = g_auxv;
  for (size_t k = 0; auxv[k]; k += 2) {
    if (auxv[k] == 25) auxv[k + 1] = (uint64_t)(uintptr_t)area;
    if (auxv[k] == 15) auxv[k + 1] = (uint64_t)(uintptr_t)(area + 16);
    if (auxv[k] == 31) auxv[k + 1] = (uint64_t)(uintptr_t)(area + 24);
  }
#else
  (void)stack_top;
  (void)execfn;
  (void)platform;
#endif
}
