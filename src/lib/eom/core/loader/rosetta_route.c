#include "eom/core/loader/rosetta_route.h"

#include "eom/elf.h"
#include "eom/fex_backend.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach/machine.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "eom/core/loader/process_title.h"
#endif

static int s_argc;
static const char *const *s_argv;
static int s_no_rosetta;
static int s_native_backend;

void eom_rosetta_route_configure(int argc, const char *const *argv,
                                 int no_rosetta, int native_backend) {
  s_argc = argc;
  s_argv = argv;
  s_no_rosetta = no_rosetta;
  s_native_backend = native_backend;
}

int eom_rosetta_should_route(int host_arm64, int guest_machine,
                             int no_rosetta, int native_backend) {
  return host_arm64 && guest_machine == EM_X86_64 &&
         !no_rosetta && native_backend;
}

int eom_rosetta_route_decision(int host_arm64, int guest_machine,
                               int no_rosetta, int native_backend,
                               int launcher_has_x86_64) {
  if (!host_arm64 || guest_machine != EM_X86_64 ||
      no_rosetta || !native_backend)
    return EOM_ROSETTA_SKIP;
  return launcher_has_x86_64 ? EOM_ROSETTA_EXEC
                             : EOM_ROSETTA_MISSING_SLICE;
}

#if defined(__APPLE__)
int eom_rosetta_resolve_launcher(const char *path, char *resolved,
                                 size_t resolved_size) {
  if (!path || !*path || !resolved || !resolved_size) return -1;
  char *canonical = realpath(path, NULL);
  if (!canonical) return -1;
  struct stat st;
  size_t len = strlen(canonical);
  int valid = len < resolved_size && stat(canonical, &st) == 0 &&
              S_ISREG(st.st_mode) && access(canonical, X_OK) == 0;
  if (valid) memcpy(resolved, canonical, len + 1);
  free(canonical);
  return valid ? 0 : -1;
}

static uint32_t read_be32(const unsigned char *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int eom_rosetta_has_x86_64_slice(const char *path) {
  if (!path) return 0;
  int fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  unsigned char header[8];
  struct stat st;
  int found = 0;
  if (fstat(fd, &st) == 0 &&
      pread(fd, header, sizeof(header), 0) == (ssize_t)sizeof(header)) {
    uint32_t magic = read_be32(header);
    if (magic == FAT_MAGIC || magic == FAT_MAGIC_64) {
      uint32_t count = read_be32(header + 4);
      size_t stride = magic == FAT_MAGIC_64 ? sizeof(struct fat_arch_64)
                                            : sizeof(struct fat_arch);
      if (st.st_size >= 8 &&
          count <= (uint32_t)((st.st_size - 8) / (off_t)stride)) {
        unsigned char cpu[4];
        for (uint32_t i = 0; i < count; i++) {
          off_t offset = 8 + (off_t)i * (off_t)stride;
          if (pread(fd, cpu, sizeof(cpu), offset) != (ssize_t)sizeof(cpu))
            break;
          if (read_be32(cpu) == (uint32_t)CPU_TYPE_X86_64) {
            found = 1;
            break;
          }
        }
      }
    } else {
      uint32_t native_magic;
      uint32_t cpu;
      memcpy(&native_magic, header, sizeof(native_magic));
      memcpy(&cpu, header + 4, sizeof(cpu));
      if ((native_magic == MH_MAGIC || native_magic == MH_MAGIC_64) &&
          cpu == (uint32_t)CPU_TYPE_X86_64)
        found = 1;
    }
  }
  close(fd);
  return found;
}

static int rosetta_can_start(const char *executable) {
  pid_t pid = fork();
  if (pid < 0) return 0;
  if (pid == 0) {
    int nullfd = open("/dev/null", O_WRONLY);
    if (nullfd >= 0) {
      (void)dup2(nullfd, STDOUT_FILENO);
      (void)dup2(nullfd, STDERR_FILENO);
      close(nullfd);
    }
    execl("/usr/bin/arch", "arch", "-x86_64", executable,
          "--eom-probe-rosetta", (char *)NULL);
    _exit(127);
  }
  int status;
  pid_t result;
  do {
    result = waitpid(pid, &status, 0);
  } while (result < 0 && errno == EINTR);
  return result == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#else
int eom_rosetta_has_x86_64_slice(const char *path) {
  (void)path;
  return 0;
}
int eom_rosetta_resolve_launcher(const char *path, char *resolved,
                                 size_t resolved_size) {
  (void)path;
  (void)resolved;
  (void)resolved_size;
  return -1;
}
#endif

int eom_rosetta_route_guest(int guest_machine, int exec_mode) {
#if (defined(__aarch64__) || defined(__arm64__)) && defined(__APPLE__)
  const char *selection = getenv("EOM_GUEST_ENGINE");
  int force_rosetta = selection && strcmp(selection, "rosetta") == 0;
  if (exec_mode || (eom_fex_enabled() && !force_rosetta) ||
      !eom_rosetta_should_route(1, guest_machine, s_no_rosetta,
                                s_native_backend))
    return 0;

  char real_executable[PATH_MAX];
  if (eom_rosetta_resolve_launcher(eom_launcher_path(), real_executable,
                                   sizeof(real_executable)) != 0) {
    fprintf(stderr, "[-] cannot resolve the current launcher for Rosetta routing\n");
    return -1;
  }
  int decision = eom_rosetta_route_decision(
      1, guest_machine, s_no_rosetta, s_native_backend,
      eom_rosetta_has_x86_64_slice(real_executable));
  if (decision == EOM_ROSETTA_MISSING_SLICE) {
    fprintf(stderr,
            "[-] this launcher has no x86_64 slice; build it with "
            "scripts/universal-bundle.sh\n");
    return -1;
  }
  if (decision != EOM_ROSETTA_EXEC) return 0;
  if (!rosetta_can_start(real_executable)) {
    fprintf(stderr,
            "[-] Rosetta could not start this launcher's x86_64 slice; "
            "install or enable Rosetta and retry\n");
    return -1;
  }
  char **arch_argv = calloc((size_t)s_argc + 3, sizeof(*arch_argv));
  if (!arch_argv) {
    fprintf(stderr, "[-] cannot allocate Rosetta launcher arguments\n");
    return -1;
  }
  arch_argv[0] = "/usr/bin/arch";
  arch_argv[1] = "-x86_64";
  arch_argv[2] = real_executable;
  for (int i = 1; i < s_argc; i++)
    arch_argv[i + 2] = (char *)s_argv[i];
  execv(arch_argv[0], arch_argv);
  perror("[-] starting x86_64 launcher with /usr/bin/arch");
  fprintf(stderr, "[-] Rosetta could not start the x86_64 launcher\n");
  free(arch_argv);
  return -1;
#else
  (void)guest_machine;
  (void)exec_mode;
  return 0;
#endif
}
