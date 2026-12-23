#ifndef EOM_LOADER_RUNTIME_DIAG_H
#define EOM_LOADER_RUNTIME_DIAG_H

/* Optional runtime diagnostics started from the launcher: progress samples,
 * per-thread spinning dumps and the wall-clock watchdog. Split out of
 * loader.c. All are pthread start routines. */

void *eom_progress_thread(void *arg);
void *eom_spin_dump_thread(void *arg);
void *eom_watchdog_thread(void *arg);

#endif
