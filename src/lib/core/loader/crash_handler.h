#ifndef EOM_LOADER_CRASH_HANDLER_H
#define EOM_LOADER_CRASH_HANDLER_H

/* Signal-based crash handling for the native runtime: SEGV/BUS/ILL/FPE/ABRT
 * (plus TRAP/SYS) delivery, bounded recovery heuristics, diagnostics and the
 * per-thread handler altstack. Split out of loader.c. */

void eom_install_crash_handler(void);

#endif
