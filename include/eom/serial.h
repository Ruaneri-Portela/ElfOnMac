#ifndef ELFONMAC_SERIAL_H
#define ELFONMAC_SERIAL_H

#include "eom/linuxfs.h"

#include <stddef.h>

#define EOM_SERIAL_PATH_CAP 1024
#define EOM_SERIAL_DEVICE_MAX 128

typedef int (*eom_serial_enumerator)(
    char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP], size_t capacity,
    size_t *count);

int eom_serial_path(const char *path);
int eom_serial_open(const char *path, int flags);
int eom_serial_stat(const char *path, linux_stat_t *st);
int eom_serial_fstat(int fd, linux_stat_t *st);
void eom_serial_close_fd(int fd);
void eom_serial_dup_fd(int oldfd, int newfd);
int eom_serial_is_fd(int fd);
long eom_serial_fcntl(int fd, int command, long argument);
int eom_serial_warm(void);
int eom_serial_guest_index(const char *path, unsigned *major, unsigned *minor);
int eom_serial_device_name(size_t index, char *out, size_t cap);
int eom_serial_install_enumerator(eom_serial_enumerator enumerator);

#endif
