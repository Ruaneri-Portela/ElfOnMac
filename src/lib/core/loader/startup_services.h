#ifndef EOM_LOADER_STARTUP_SERVICES_H
#define EOM_LOADER_STARTUP_SERVICES_H

/* Early runtime bring-up of the launcher: x18 capture, title, terminal,
 * crash handler, demand paging and the optional diagnostic threads. Split
 * out of loader.c. */

/* Returns 0 on success, 1 when the requested x18 strategy is unavailable. */
int eom_startup_services(int argc, const char **argv);

#endif
