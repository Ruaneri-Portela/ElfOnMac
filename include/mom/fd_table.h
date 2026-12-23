#ifndef MOM_FD_TABLE_H
#define MOM_FD_TABLE_H

#include <stddef.h>

#include "mrc/status.h"

/* Guest file descriptor table.
 *
 * Guest fd numbers are decoupled from host fds: the table owns each host
 * descriptor and maps it to the lowest free guest number. The initial
 * version is single-threaded (the personality runs on the guest thread);
 * locking arrives together with multi-threaded guest support. */

#define MOM_GUEST_FD_LIMIT 1024

typedef struct mom_fd_flags {
    int cloexec;
    int nonblock;
} mom_fd_flags_t;

typedef struct mom_fd_table mom_fd_table_t;

/* install_stdio duplicates host fds 0, 1 and 2 into guest fds 0, 1 and 2. */
mrc_status_t mom_fd_table_create(int install_stdio, mom_fd_table_t **out);
void mom_fd_table_destroy(mom_fd_table_t *table);

/* Takes ownership of host_fd on success and returns the guest fd.
 * On failure returns -1 with errno set and the caller keeps host_fd. */
int mom_fd_table_install(mom_fd_table_t *table, int host_fd,
                         const mom_fd_flags_t *flags);
/* Host fd for a guest fd, or -1 with errno = EBADF. */
int mom_fd_table_get(mom_fd_table_t *table, int guest_fd);
int mom_fd_table_close(mom_fd_table_t *table, int guest_fd);
/* Duplicate into the lowest free guest fd >= min_guest_fd. */
int mom_fd_table_dup(mom_fd_table_t *table, int guest_fd, int min_guest_fd);
/* Duplicate onto an exact guest fd, closing the previous occupant. */
int mom_fd_table_dup2(mom_fd_table_t *table, int guest_fd, int new_guest_fd);
int mom_fd_table_flags(mom_fd_table_t *table, int guest_fd,
                       mom_fd_flags_t *out);
int mom_fd_table_set_flags(mom_fd_table_t *table, int guest_fd,
                           const mom_fd_flags_t *flags);
size_t mom_fd_table_count(mom_fd_table_t *table);

#endif
