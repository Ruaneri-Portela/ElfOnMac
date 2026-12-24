#ifndef EOM_LOADER_GUEST_ENV_H
#define EOM_LOADER_GUEST_ENV_H

/* Guest environment construction for exec/execve: macOS -> Linux filtering,
 * chroot visibility and reentry snapshots. Split out of loader.c. */

/* Environment handed to the next guest image (read by the libc stub, the
 * virtual filesystem and both native backends). */
extern const char **g_guest_envp;
extern int g_guest_envc;

/* Owned copy of an environment vector; the previous copy is released. */
const char **eom_env_snapshot(const char *const *src, int count);
/* Fresh guest environment under --root; host identity is reconstructed. */
const char **eom_chroot_env_snapshot(int *count, int x11, int pulse,
                                     int wayland, int vaapi, int gpu,
                                     const char *invocation);
/* Reentry after exec inside the chroot: environ already is the guest's. */
const char **eom_guest_env_reentry(int *count);
/* Select the environment for the next image and register the invocation. */
void eom_guest_env_build(int enable_x11, int enable_pulseaudio,
                         int enable_wayland, int enable_vaapi, int enable_gpu,
                         const char *invocation);

#endif
