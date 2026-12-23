/* Early runtime bring-up, extracted from loader.c. */
#include "eom/core/loader/startup_services.h"

#include "eom/core/loader/crash_handler.h"
#include "eom/elfonmac.h"
#include "eom/gpu_interop.h"
#include "eom/mach_demand.h"
#include "eom/core/loader/process_title.h"
#include "eom/core/loader/runtime_diag.h"
#include "eom/x18_abi.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int eom_startup_services(int argc, const char **argv) {
  if (getenv("EOM_GPU_PROBE")) {
    void *probe_surface = eom_gpu_nv12_plane_surface(0, 64, 64);
    fprintf(stderr, "[LOADER-PROBE-START] thread=%d\n",
            eom_gpu_probe_thread(probe_surface, 64, 64));
  }
  eom_x18_capture_host();  if (getenv("ELFONMAC_DEBUG")) {
    Dl_info info;
    if (dladdr((void *)eom_startup_services, &info) && info.dli_fbase)
      fprintf(stderr, "[BASE] ElfOnMac %p\n", info.dli_fbase);
  }
  eom_title_prepare(argc, argv);
  eom_tty_save();
  /* Resolve the x18 strategy once (the CLI may already have done it). */
  if (eom_x18_configure(NULL) != 0) {
    fprintf(stderr, "[-] x18 strategy requested by EOM_X18_MODE is not available\n");
    return 1;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  /* EOM_NO_CRASH_HANDLER leaves SEGV/BUS/ILL to an outer debugger. */
  if (!getenv("EOM_NO_CRASH_HANDLER"))
    eom_install_crash_handler();
  /* Servidor de excecoes Mach ativo por padrao no arm64: demanda de
   * paginas e emulacao de instrucoes ilegais (MRS de ID regs).
   * EOM_NO_DEMAND desliga (diagnostico). */
  if (!getenv("EOM_NO_DEMAND"))
    eom_demand_start();
  {
    const char *pr = getenv("EOM_PROGRESS_REPORT");
    if (pr && *pr) {
      long secs = strtol(pr, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_progress_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *sd = getenv("EOM_SPIN_DUMP");
    if (sd && *sd) {
      long secs = strtol(sd, NULL, 10);
      if (secs > 0) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_spin_dump_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
    const char *wl = getenv("EOM_WALLCLOCK_LIMIT");
    if (wl && *wl) {
      char *end = NULL;
      errno = 0;
      long secs = strtol(wl, &end, 10);
      if (!errno && end && !*end && secs > 0 && secs <= 86400) {
        pthread_t th;
        if (pthread_create(&th, NULL, eom_watchdog_thread,
                           (void *)(intptr_t)secs) == 0)
          pthread_detach(th);
      }
    }
  }
  return 0;
}
