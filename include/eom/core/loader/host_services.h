#ifndef EOM_LOADER_HOST_SERVICES_H
#define EOM_LOADER_HOST_SERVICES_H

#include <stddef.h>

/* Host service bring-up for the launcher: terminal job control, X server,
 * PulseAudio, Wayland, GPU shims and VA-API. Split out of loader.c. */

/* Put the process in the terminal's foreground group (job control). */
void eom_setup_tty(void);

int eom_find_eomxserver(char *out, size_t capacity);
int eom_enable_guest_x11(int rooted, int embedded);
int eom_enable_guest_pulseaudio(int rooted);
int eom_enable_guest_wayland(void);
int eom_enable_guest_gpu(int rooted);
int eom_enable_guest_vaapi(int rooted);

#endif
