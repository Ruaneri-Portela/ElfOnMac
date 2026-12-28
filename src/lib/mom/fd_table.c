#include "mom/fd_table.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct mom_fd_entry {
    int host_fd;
    int used;
    mom_fd_flags_t flags;
} mom_fd_entry_t;

struct mom_fd_table {
    mom_fd_entry_t entries[MOM_GUEST_FD_LIMIT];
    size_t count;
};

static int valid_guest_fd(int fd) {
    return fd >= 0 && fd < MOM_GUEST_FD_LIMIT;
}

static int install_at(mom_fd_table_t *table, int guest_fd, int host_fd,
                      const mom_fd_flags_t *flags) {
    if (!valid_guest_fd(guest_fd)) {
        errno = EBADF;
        return -1;
    }
    if (table->entries[guest_fd].used) {
        errno = EEXIST;
        return -1;
    }
    table->entries[guest_fd].host_fd = host_fd;
    table->entries[guest_fd].used = 1;
    table->entries[guest_fd].flags = flags ? *flags : (mom_fd_flags_t){0};
    table->count++;
    return guest_fd;
}

mrc_status_t mom_fd_table_create(int install_stdio, mom_fd_table_t **out) {
    if (!out) return MRC_ERR_INVALID;
    *out = NULL;
    mom_fd_table_t *table = calloc(1, sizeof(*table));
    if (!table) return MRC_ERR_NOMEM;
    for (int i = 0; i < MOM_GUEST_FD_LIMIT; i++) table->entries[i].host_fd = -1;
    if (install_stdio) {
        for (int fd = 0; fd <= 2; fd++) {
            int copy = dup(fd);
            if (copy < 0 || install_at(table, fd, copy, NULL) < 0) {
                int saved = errno;
                if (copy >= 0) close(copy);
                mom_fd_table_destroy(table);
                errno = saved;
                return mrc_status_from_errno(saved);
            }
        }
    }
    *out = table;
    return MRC_OK;
}

void mom_fd_table_destroy(mom_fd_table_t *table) {
    if (!table) return;
    for (int i = 0; i < MOM_GUEST_FD_LIMIT; i++) {
        if (table->entries[i].used && table->entries[i].host_fd >= 0)
            close(table->entries[i].host_fd);
    }
    free(table);
}

int mom_fd_table_install(mom_fd_table_t *table, int host_fd,
                         const mom_fd_flags_t *flags) {
    if (!table || host_fd < 0) {
        errno = EBADF;
        return -1;
    }
    for (int i = 0; i < MOM_GUEST_FD_LIMIT; i++) {
        if (!table->entries[i].used) return install_at(table, i, host_fd, flags);
    }
    errno = EMFILE;
    return -1;
}

int mom_fd_table_get(mom_fd_table_t *table, int guest_fd) {
    if (!table || !valid_guest_fd(guest_fd) || !table->entries[guest_fd].used) {
        errno = EBADF;
        return -1;
    }
    return table->entries[guest_fd].host_fd;
}

int mom_fd_table_close(mom_fd_table_t *table, int guest_fd) {
    if (!table || !valid_guest_fd(guest_fd) || !table->entries[guest_fd].used) {
        errno = EBADF;
        return -1;
    }
    int host_fd = table->entries[guest_fd].host_fd;
    table->entries[guest_fd].used = 0;
    table->entries[guest_fd].host_fd = -1;
    table->entries[guest_fd].flags = (mom_fd_flags_t){0};
    table->count--;
    return close(host_fd);
}

int mom_fd_table_dup(mom_fd_table_t *table, int guest_fd, int min_guest_fd) {
    int host_fd = mom_fd_table_get(table, guest_fd);
    if (host_fd < 0) return -1;
    if (min_guest_fd < 0) min_guest_fd = 0;
    if (min_guest_fd >= MOM_GUEST_FD_LIMIT) {
        errno = EMFILE;
        return -1;
    }
    int start = -1;
    for (int i = min_guest_fd; i < MOM_GUEST_FD_LIMIT; i++) {
        if (!table->entries[i].used) {
            start = i;
            break;
        }
    }
    if (start < 0) {
        errno = EMFILE;
        return -1;
    }
    int copy = fcntl(host_fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) return -1;
    mom_fd_flags_t flags = table->entries[guest_fd].flags;
    flags.cloexec = 1;
    if (install_at(table, start, copy, &flags) < 0) {
        int saved = errno;
        close(copy);
        errno = saved;
        return -1;
    }
    return start;
}

int mom_fd_table_dup2(mom_fd_table_t *table, int guest_fd, int new_guest_fd) {
    int host_fd = mom_fd_table_get(table, guest_fd);
    if (host_fd < 0) return -1;
    if (!valid_guest_fd(new_guest_fd)) {
        errno = EBADF;
        return -1;
    }
    if (guest_fd == new_guest_fd) return new_guest_fd;
    int copy = fcntl(host_fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) return -1;
    /* Do not discard the destination until duplication has succeeded. */
    if (table->entries[new_guest_fd].used)
        (void)mom_fd_table_close(table, new_guest_fd);
    mom_fd_flags_t flags = table->entries[guest_fd].flags;
    flags.cloexec = 1;
    if (install_at(table, new_guest_fd, copy, &flags) < 0) {
        int saved = errno;
        close(copy);
        errno = saved;
        return -1;
    }
    return new_guest_fd;
}

int mom_fd_table_flags(mom_fd_table_t *table, int guest_fd,
                       mom_fd_flags_t *out) {
    if (!table || !out || !valid_guest_fd(guest_fd) ||
        !table->entries[guest_fd].used) {
        errno = EBADF;
        return -1;
    }
    int status = fcntl(table->entries[guest_fd].host_fd, F_GETFL);
    if (status < 0) return -1;
    *out = table->entries[guest_fd].flags;
    /* O_NONBLOCK belongs to the shared open file description. */
    out->nonblock = !!(status & O_NONBLOCK);
    return 0;
}

int mom_fd_table_set_flags(mom_fd_table_t *table, int guest_fd,
                           const mom_fd_flags_t *flags) {
    if (!table || !flags || !valid_guest_fd(guest_fd) ||
        !table->entries[guest_fd].used) {
        errno = EBADF;
        return -1;
    }
    mom_fd_entry_t *entry = &table->entries[guest_fd];
    int fd_flags = fcntl(entry->host_fd, F_GETFD);
    if (fd_flags < 0) return -1;
    int status_flags = fcntl(entry->host_fd, F_GETFL);
    if (status_flags < 0) return -1;
    fd_flags = flags->cloexec ? (fd_flags | FD_CLOEXEC) : (fd_flags & ~FD_CLOEXEC);
    status_flags = flags->nonblock ? (status_flags | O_NONBLOCK)
                                  : (status_flags & ~O_NONBLOCK);
    if (fcntl(entry->host_fd, F_SETFD, fd_flags) < 0) return -1;
    if (fcntl(entry->host_fd, F_SETFL, status_flags) < 0) return -1;
    entry->flags = *flags;
    return 0;
}

size_t mom_fd_table_count(mom_fd_table_t *table) {
    return table ? table->count : 0;
}
