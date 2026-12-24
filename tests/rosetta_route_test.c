#include "eom/core/loader/rosetta_route.h"

#include <assert.h>
#include "eom/elf.h"
#include "eom/fex_backend.h"
#include <fcntl.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach/machine.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *s_launcher_path;

const char *eom_launcher_path(void) { return s_launcher_path; }

int main(void) {
  assert(unsetenv("EOM_GUEST_ENGINE") == 0);
  assert(unsetenv("EOM_FEXCORE_PATH") == 0);
  assert(!eom_fex_enabled());
  assert(setenv("EOM_FEXCORE_PATH", "/tmp/libeomfex.dylib", 1) == 0);
  assert(eom_fex_enabled());
  assert(setenv("EOM_GUEST_ENGINE", "native", 1) == 0);
  assert(!eom_fex_enabled());
  assert(setenv("EOM_GUEST_ENGINE", "fex", 1) == 0);
  assert(eom_fex_enabled());
  assert(setenv("EOM_GUEST_ENGINE", "rosetta", 1) == 0);
  assert(!eom_fex_enabled());

  assert(eom_rosetta_should_route(1, EM_X86_64, 0, 1));
  assert(!eom_rosetta_should_route(1, EM_X86_64, 1, 1));
  assert(!eom_rosetta_should_route(1, EM_X86_64, 0, 0));
  assert(!eom_rosetta_should_route(0, EM_X86_64, 0, 1));
  assert(!eom_rosetta_should_route(1, EM_AARCH64, 0, 1));
  assert(eom_rosetta_route_decision(1, EM_X86_64, 0, 1, 1) ==
         EOM_ROSETTA_EXEC);
  assert(eom_rosetta_route_decision(1, EM_X86_64, 1, 1, 0) ==
         EOM_ROSETTA_SKIP);
  assert(eom_rosetta_route_decision(1, EM_X86_64, 0, 1, 0) ==
         EOM_ROSETTA_MISSING_SLICE);

  const char *fixture = "rosetta_route_original_launcher_fixture";
  const char *title_link = "rosetta_route_deleted_title_link";
  assert(unlink(fixture) == 0 || access(fixture, F_OK) != 0);
  assert(unlink(title_link) == 0 || access(title_link, F_OK) != 0);
  struct mach_header_64 header = {
      .magic = MH_MAGIC_64,
      .cputype = CPU_TYPE_ARM64,
      .cpusubtype = CPU_SUBTYPE_ARM64_ALL,
      .filetype = MH_EXECUTE,
      .ncmds = 0,
      .sizeofcmds = 0,
      .flags = 0,
      .reserved = 0,
  };
  int fd = open(fixture, O_WRONLY | O_CREAT | O_TRUNC, 0700);
  assert(fd >= 0);
  assert(write(fd, &header, sizeof(header)) == (ssize_t)sizeof(header));
  assert(close(fd) == 0);
  assert(link(fixture, title_link) == 0);
  assert(unlink(title_link) == 0);
  char resolved[PATH_MAX];
  assert(eom_rosetta_resolve_launcher(fixture, resolved, sizeof(resolved)) == 0);
  assert(!eom_rosetta_has_x86_64_slice(resolved));
  assert(eom_rosetta_route_decision(1, EM_X86_64, 0, 1,
                                    eom_rosetta_has_x86_64_slice(resolved)) ==
         EOM_ROSETTA_MISSING_SLICE);
#if defined(__aarch64__) || defined(__arm64__)
  s_launcher_path = fixture;
  const char *launcher_argv[] = {"eom", "./guest.elf", NULL};
  eom_rosetta_route_configure(2, launcher_argv, 0, 1);
  const char *diagnostic = "rosetta_route_diagnostic";
  int saved_stderr = dup(STDERR_FILENO);
  int diagnostic_fd = open(diagnostic, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert(saved_stderr >= 0 && diagnostic_fd >= 0);
  assert(dup2(diagnostic_fd, STDERR_FILENO) >= 0);
  assert(eom_rosetta_route_guest(EM_X86_64, 0) < 0);
  fflush(stderr);
  assert(dup2(saved_stderr, STDERR_FILENO) >= 0);
  close(saved_stderr);
  close(diagnostic_fd);
  FILE *diagnostic_file = fopen(diagnostic, "r");
  assert(diagnostic_file);
  char message[256] = {0};
  assert(fread(message, 1, sizeof(message) - 1, diagnostic_file) > 0);
  fclose(diagnostic_file);
  assert(strstr(message, "this launcher has no x86_64 slice"));
  assert(unlink(diagnostic) == 0);
#endif
  assert(unlink(fixture) == 0);
  return 0;
}
