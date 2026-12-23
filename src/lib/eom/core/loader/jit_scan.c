/* Main-image JIT scan, extracted from loader.c. */
#include "eom/core/loader/jit_scan.h"

#include "eom/elfonmac.h"
#include "eom/core/loader/objdump_scan.h"

#include <stdio.h>
#include <stdlib.h>

/* Fatal loader error in host context (same contract as loader.c's die). */
static void die(const char *msg) {
  perror(msg);
  exit(1);
}

void eom_scan_main_image(const char *scan_path, uint64_t vmin, uint64_t vmax,
                         int et_exec) {
  (void)scan_path; (void)vmin; (void)vmax; (void)et_exec;
  /* JIT por ultimo: os bytes dos patches nao podem ser alterados depois */
#if defined(__x86_64__)
  /* Scan the main image right before patching it: the interpreter pass
   * above replaces the ISA address lists, which are global per process. */
  arch_reset_isa_lists();
  {
    const char *list_path = getenv("ELFONMAC_IMM_ADDRS");
    /* objdump runs on the host: a guest path like /mnt/abs only opens after
     * translation. Without this the ISA address lists stayed empty. */
    eom_auto_instruction_lists(scan_path, vmin, vmax,
                               !list_path && et_exec);
    if (list_path) {
      FILE *f = fopen(list_path, "r");
      if (!f)
        die("open ELFONMAC_IMM_ADDRS");
      char line[128];
      size_t added = 0;
      while (fgets(line, sizeof(line), f)) {
        uint64_t a = strtoull(line, NULL, 16);
        if (a) {
          arch_add_imm_addr(a);
          added++;
        }
      }
      fclose(f);
      if (elfonmac_verbose)
        fprintf(stderr, "[+] %zu enderecos de imediato carregados\n", added);
    }
  }
#endif
}
