#ifndef EOM_LOADER_SERVICE_SETUP_H
#define EOM_LOADER_SERVICE_SETUP_H

/* Host service bring-up orchestration: tmp root, peer server, X11, audio,
 * Wayland, GPU shims and VA-API. Split out of loader.c. */

/* Returns 0 on success, 1 on error (diagnostic already printed). */
int eom_setup_host_services(int *enable_x11, int x11_mode,
                            int *enable_pulseaudio, int *enable_wayland,
                            int *enable_gpu, int *enable_vaapi, int rooted,
                            int exec_mode, const char *tmp_dir);

#endif
