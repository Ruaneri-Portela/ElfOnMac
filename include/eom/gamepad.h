#ifndef ELFONMAC_GAMEPAD_H
#define ELFONMAC_GAMEPAD_H

#include "eom/linuxfs.h"

#include <stddef.h>
#include <stdint.h>

#define EOM_GAMEPAD_MAX 32
#define EOM_GAMEPAD_NAME_MAX 128

int eom_gamepad_initialize(void);
int eom_gamepad_path(const char *path);
int eom_gamepad_open(const char *path, int flags);
int eom_gamepad_is_fd(int fd);
void eom_gamepad_dup_fd(int oldfd, int newfd);
void eom_gamepad_close_fd(int fd);
long eom_gamepad_ioctl(int fd, unsigned long request, unsigned long argument);
int eom_gamepad_virtual_generate(const char *path, char **data, size_t *length,
                                 int *is_dir);
int eom_gamepad_virtual_stat(const char *path, linux_stat_t *st);
int eom_gamepad_fstat(int fd, linux_stat_t *st);

int eom_gamepad_backend_add(uint64_t key, const char *name, uint16_t vendor,
                            uint16_t product);
void eom_gamepad_backend_remove(uint64_t key);
void eom_gamepad_backend_event(uint64_t key, unsigned type, unsigned code,
                               int value, int minimum, int maximum);
int eom_gamepad_host_start(void);

#endif
