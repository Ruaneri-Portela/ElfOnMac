#ifndef EOM_ROSETTA_ROUTE_H
#define EOM_ROSETTA_ROUTE_H

#include <stddef.h>

enum {
  EOM_ROSETTA_SKIP = 0,
  EOM_ROSETTA_EXEC = 1,
  EOM_ROSETTA_MISSING_SLICE = -1
};

void eom_rosetta_route_configure(int argc, const char *const *argv,
                                 int no_rosetta, int native_backend);
int eom_rosetta_should_route(int host_arm64, int guest_machine,
                             int no_rosetta, int native_backend);
int eom_rosetta_route_decision(int host_arm64, int guest_machine,
                               int no_rosetta, int native_backend,
                               int launcher_has_x86_64);
int eom_rosetta_resolve_launcher(const char *path, char *resolved,
                                 size_t resolved_size);
int eom_rosetta_has_x86_64_slice(const char *path);
int eom_rosetta_route_guest(int guest_machine, int exec_mode);

#endif
