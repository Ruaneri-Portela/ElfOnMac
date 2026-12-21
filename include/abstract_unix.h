/* Linux abstract AF_UNIX names on Darwin.
 *
 * Linux abstract sockets have no file behind them: sun_path[0] is NUL and the
 * name is every byte after it, embedded NULs included. Darwin resolves
 * AF_UNIX addresses through the filesystem, so a leading-NUL address fails
 * with ENOENT. Translate the abstract name into a socket file inside a
 * per-session directory, which keeps one guest session's namespace apart
 * from another's, and map it back for getsockname/getpeername/recvmsg.
 */
#ifndef EOM_ABSTRACT_UNIX_H
#define EOM_ABSTRACT_UNIX_H

#include <stddef.h>
#include <stdint.h>

/* The Darwin socket path for an abstract name (the bytes after the leading
 * NUL). Long names do not fit in sun_path as hex, so they are stored under a
 * hash with the raw name in a sidecar file. Returns 0 or -1. */
int eom_abstract_path(const uint8_t *name, size_t len, char *out, size_t cap);

/* Reverse an eom_abstract_path path. Returns the name length, or -1 when the
 * path is not part of the abstract namespace. */
int eom_abstract_name(const char *path, uint8_t *out, size_t cap);

int eom_abstract_is_path(const char *path);

/* Ownership of a bound abstract socket: close() must remove the socket file,
 * while dup() aliases keep it alive. */
void eom_abstract_owner_add(int fd, const char *path);
void eom_abstract_owner_dup(int oldfd, int newfd);
void eom_abstract_owner_close(int fd);

/* Tests only: use this directory instead of the session temp root. */
void eom_abstract_set_root(const char *dir);

#endif
