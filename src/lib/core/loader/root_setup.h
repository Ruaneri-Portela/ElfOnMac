#ifndef EOM_LOADER_ROOT_SETUP_H
#define EOM_LOADER_ROOT_SETUP_H

/* Chroot/root preparation for the guest: hard-chroot modes, /dev tree and
 * guest cwd. Split out of loader.c. */

/* Returns 0 on success, 1 on error (diagnostic already printed). */
int eom_prepare_root(int exec_mode, int argc, const char **argv, int rooted);

#endif
