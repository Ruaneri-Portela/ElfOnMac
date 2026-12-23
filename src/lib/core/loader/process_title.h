#ifndef EOM_LOADER_PROCESS_TITLE_H
#define EOM_LOADER_PROCESS_TITLE_H

/* Process-title management: overwrite the argv span so ps shows the guest,
 * and re-exec the launcher through a guest-named hardlink. Split out of
 * loader.c. The same entry points are also declared in elfonmac.h for the
 * launcher and the HVF runtime. */

void eom_title_prepare(int argc, const char **argv);
void eom_title_apply(const char *title);
void eom_set_process_title(int argc, const char **argv, const char *guest_path);
void eom_title_reexec(const char *guest_path, int argc, const char **argv);
const char *eom_launcher_path(void);

#endif
