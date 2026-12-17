#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "filesystem.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int err(int e) { errno = e; return -1; }

int hvf_fs_open(int root, const char *path, uint64_t flags)
{
    /* Linux O_RDONLY plus DIRECTORY, NOFOLLOW, CLOEXEC, NONBLOCK,
     * LARGEFILE and NOCTTY. No mutating flags or access modes. */
    /* ARM64 Linux overrides the generic directory/nofollow/largefile bits. */
    const uint64_t allowed = 0x4000ULL | 0x8000ULL | 0x80000ULL |
                             0x800ULL | 0x20000ULL | 0x100ULL;
    if (root < 0) return err(EACCES);
    if (flags & ~allowed) return err(EACCES);
    if (!path || !*path) return err(ENOENT);
    size_t n = strnlen(path, HVF_PATH_MAX);
    if (n == HVF_PATH_MAX) return err(ENAMETOOLONG);
    char buf[HVF_PATH_MAX];
    memcpy(buf, path, n + 1);
    /* A new open description avoids changing root or another guest
     * descriptor's status flags when opening "/" or ".". */
    int current = openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                         (flags & 0x800 ? O_NONBLOCK : 0));
    if (current < 0) return -1;
    char *p = buf;
    int trailing = buf[n - 1] == '/';
    for (;;) {
        while (*p == '/') p++;
        if (!*p) {
            int status = fcntl(current, F_GETFL);
            if (status < 0 ||
                fcntl(current, F_SETFL, (status & ~O_NONBLOCK) |
                      (flags & 0x800 ? O_NONBLOCK : 0)) < 0) {
                int saved = errno; close(current); return err(saved);
            }
            return current; /* root or final directory */
        }
        char *component = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = 0;
        while (*p == '/') p++;
        if (!strcmp(component, ".")) continue;
        if (!strcmp(component, "..")) {
            close(current);
            return err(EACCES);
        }
        int last = !*p;
        /* Opening through directory descriptors avoids symlink traversal
         * and never resolves a guest path against the host working dir. */
        int of = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
        if (!last || trailing || (flags & 0x4000)) of |= O_DIRECTORY;
        int next = openat(current, component, of);
        int saved = errno;
        close(current);
        if (next < 0) return err(saved);
        struct stat st;
        if (fstat(next, &st)) {
            saved = errno; close(next); return err(saved);
        }
        if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) {
            close(next); return err(EACCES);
        }
        if (last && !(flags & 0x800)) {
            int status = fcntl(next, F_GETFL);
            if (status < 0 || fcntl(next, F_SETFL, status & ~O_NONBLOCK) < 0) {
                saved = errno; close(next); return err(saved);
            }
        }
        current = next;
        if (last) return current;
    }
}
