/* dlopen/dlsym/dlclose through the guest's real ld.so. ElfOnMac must let the
 * guest loader map, relocate and resolve a shared library itself.
 *
 * Build/run (AArch64 Linux guest, dynamically linked):
 *   zig cc -target aarch64-linux-musl -o dlopen_guest \
 *       tests/dlopen_real_ldso_guest.c
 *   ./build/ElfOnMac --root ./assets/eom-alpine ./dlopen_guest
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>

int main(void) {
  void *h = dlopen("libz.so.1", RTLD_NOW);
  if (!h) {
    fprintf(stderr, "dlopen: %s\n", dlerror());
    return 1;
  }
  const char *(*ver)(void) = (const char *(*)(void))dlsym(h, "zlibVersion");
  if (!ver) {
    fprintf(stderr, "dlsym: %s\n", dlerror());
    dlclose(h);
    return 2;
  }
  printf("zlib %s\n", ver());
  int r = dlclose(h);
  printf("dlclose=%d\n", r);
  return 0;
}
