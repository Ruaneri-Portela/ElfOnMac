#include "mom/fd_table.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    mom_fd_table_t *table = NULL;
    assert(mom_fd_table_create(0, &table) == MRC_OK);
    assert(table != NULL);
    assert(mom_fd_table_count(table) == 0);

    int pipefd[2];
    assert(pipe(pipefd) == 0);
    int guest_write = mom_fd_table_install(table, pipefd[1], NULL);
    assert(guest_write == 0);
    int guest_read = mom_fd_table_install(table, pipefd[0], NULL);
    assert(guest_read == 1);
    assert(mom_fd_table_count(table) == 2);

    int host_write = mom_fd_table_get(table, guest_write);
    assert(host_write >= 0);
    assert(write(host_write, "abc", 3) == 3);
    char buffer[4] = {0};
    assert(read(mom_fd_table_get(table, guest_read), buffer, 3) == 3);
    assert(buffer[0] == 'a' && buffer[1] == 'b' && buffer[2] == 'c');

    int duplicate = mom_fd_table_dup(table, guest_write, 0);
    assert(duplicate == 2);
    mom_fd_flags_t flags;
    assert(mom_fd_table_flags(table, duplicate, &flags) == 0);
    assert(flags.cloexec == 1);

    assert(mom_fd_table_dup2(table, guest_write, 5) == 5);
    assert(mom_fd_table_get(table, 5) >= 0);

    mom_fd_flags_t wanted = {.cloexec = 1, .nonblock = 1};
    assert(mom_fd_table_set_flags(table, guest_write, &wanted) == 0);
    assert(mom_fd_table_flags(table, guest_write, &flags) == 0);
    assert(flags.nonblock == 1);
    assert(mom_fd_table_flags(table, duplicate, &flags) == 0);
    assert(flags.nonblock == 1);
    assert(mom_fd_table_flags(table, 5, &flags) == 0);
    assert(flags.nonblock == 1);
    int status = fcntl(host_write, F_GETFL);
    assert(status >= 0 && (status & O_NONBLOCK));

    assert(mom_fd_table_close(table, guest_write) == 0);
    assert(mom_fd_table_get(table, guest_write) < 0);
    assert(errno == EBADF);
    assert(mom_fd_table_close(table, guest_write) < 0);
    assert(errno == EBADF);

    mom_fd_table_destroy(table);

    assert(mom_fd_table_create(1, &table) == MRC_OK);
    assert(mom_fd_table_count(table) == 3);
    assert(mom_fd_table_get(table, 0) >= 0);
    assert(mom_fd_table_get(table, 1) >= 0);
    assert(mom_fd_table_get(table, 2) >= 0);
    mom_fd_table_destroy(table);

    printf("mom_fd_table: ok\n");
    return 0;
}
