#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "src/lib/engine/hvf/arm64/filesystem.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
int main(void)
{
    char path[] = "/tmp/eom-hvf-fs-XXXXXX";
    assert(mkdtemp(path));
    int root = open(path, O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    assert(mkdirat(root, "dir", 0700) == 0);
    int fd = openat(root, "dir/test", O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, "abc", 3) == 3);
    close(fd);
    assert(symlinkat("/etc/passwd", root, "link") == 0);
    assert(symlinkat("/etc", root, "escape") == 0);
    fd = hvf_fs_open(root, "/dir/./test", 0);
    char c;
    assert(fd >= 0 && read(fd, &c, 1) == 1 && c == 'a');
    assert(write(fd, "x", 1) < 0);
    close(fd);
    assert(hvf_fs_open(root, "/dir/../dir/test", 0) == -1);
    assert(hvf_fs_open(root, "/link", 0) == -1);
    assert(hvf_fs_open(root, "/escape/passwd", 0) == -1);
    assert(hvf_fs_open(root, "/dir/test", 1) == -1);
    assert(hvf_fs_open(-1, "/dir/test", 0) == -1);
    assert(hvf_fs_open(root, "/dir/test", 0x4000) == -1);
    fd = hvf_fs_open(root, "/", 0x800);
    assert(fd >= 0 && (fcntl(fd, F_GETFL) & O_NONBLOCK));
    assert(!(fcntl(root, F_GETFL) & O_NONBLOCK));
    close(fd);
    fd = hvf_fs_open(root, "/dir/.", 0);
    assert(fd >= 0 && !(fcntl(fd, F_GETFL) & O_NONBLOCK));
    close(fd);
    fd = hvf_fs_open(root, "/dir/", 0x4000);
    assert(fd >= 0); close(fd);
    assert(unlinkat(root, "link", 0) == 0);
    assert(unlinkat(root, "escape", 0) == 0);
    assert(unlinkat(root, "dir/test", 0) == 0);
    assert(unlinkat(root, "dir", AT_REMOVEDIR) == 0);
    close(root); assert(rmdir(path) == 0);
    return 0;
}
