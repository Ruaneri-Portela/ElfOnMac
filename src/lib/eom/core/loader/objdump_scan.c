/* objdump-based instruction scan, extracted from loader.c. */
#include "eom/core/loader/objdump_scan.h"

#include "eom/elfonmac.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* One disassembly pass for both x86-64 fixup lists. No shell interpolation
 * or shared /tmp cache: neither guest names nor other users can inject
 * patch addresses through those paths. */
size_t eom_objdump_scan(const char *path, uint64_t vmin, uint64_t vmax,
                          int collect_imm, int use_range) {
  struct timespec began;
  clock_gettime(CLOCK_MONOTONIC, &began);
  int fds[2];
  if (pipe(fds) != 0)
    return 0;
  /* Make descriptors distinct from the standard streams even if the caller
   * closed stdin/stdout/stderr. */
  for (int i = 0; i < 2; i++) {
    if (fds[i] <= STDERR_FILENO) {
      int fd = fcntl(fds[i], F_DUPFD, STDERR_FILENO + 1);
      if (fd < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
      }
      close(fds[i]);
      fds[i] = fd;
    }
  }
  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err) {
    close(fds[0]);
    close(fds[1]);
    return 0;
  }
  err = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  if (!err) err = posix_spawn_file_actions_addclose(&actions, fds[0]);
  if (!err) err = posix_spawn_file_actions_addclose(&actions, fds[1]);
  if (!err)
    err = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO,
                                          "/dev/null", O_WRONLY, 0);
  pid_t pid = 0;
  /* Disassemble only the requested virtual range: the parser discards
   * everything outside it, and a whole-module pass over a large library is
   * orders of magnitude more work. */
  char start_opt[48], stop_opt[48];
  snprintf(start_opt, sizeof(start_opt), "--start-address=%#llx",
           (unsigned long long)vmin);
  snprintf(stop_opt, sizeof(stop_opt), "--stop-address=%#llx",
           (unsigned long long)vmax);
  /* Prefer the Linux binutils objdump; fall back to the LLVM one that
   * ships with the Xcode toolchain (same AT&T syntax the parser expects). */
  char *const r0[] = {"x86_64-linux-objdump", "-d", start_opt, stop_opt, "--",
                      (char *)path, NULL};
  char *const r1[] = {"llvm-objdump", "-d", start_opt, stop_opt, (char *)path, NULL};
  char *const r2[] = {"objdump", "-d", start_opt, stop_opt, (char *)path, NULL};
  char *const r3[] = {"xcrun", "llvm-objdump", "-d", start_opt, stop_opt, (char *)path,
                      NULL};
  char *const n0[] = {"x86_64-linux-objdump", "-d", "--", (char *)path, NULL};
  char *const n1[] = {"llvm-objdump", "-d", (char *)path, NULL};
  char *const n2[] = {"objdump", "-d", (char *)path, NULL};
  char *const n3[] = {"xcrun", "llvm-objdump", "-d", (char *)path, NULL};
  char *const *with_range[] = {r0, r1, r2, r3};
  char *const *without_range[] = {n0, n1, n2, n3};
  char *const *const *variants = use_range ? with_range : without_range;
  extern char **environ;
  for (size_t vi = 0; !err && vi < sizeof(variants) / sizeof(variants[0]); vi++) {
    int spawn_err = posix_spawnp(&pid, variants[vi][0], &actions, NULL,
                                 variants[vi], environ);
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[OBJDUMP-SPAWN] %s err=%d pid=%d\n", variants[vi][0],
              spawn_err, (int)pid);
    if (spawn_err)
      pid = 0;
  }
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  if (!pid) {
    close(fds[0]);
    return 0;
  }
  size_t lines = 0;
  FILE *f = fdopen(fds[0], "r");
  if (f) {
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
      char *p = line;
      while (*p == ' ' || *p == '\t') p++;
      if (!isxdigit((unsigned char)*p)) continue;
      char *end = NULL;
      uint64_t addr = strtoull(p, &end, 16);
      if (!end || *end != ':' || addr < vmin || addr >= vmax) continue;
      lines++;
      if (strstr(end, "%fs:"))
        arch_add_fs_addr(addr);
      if (strstr(end, "%gs:")) {
        arch_add_gs_addr(addr);
        if (getenv("ELFONMAC_DEBUG"))
          fprintf(stderr, "[OBJDUMP-GS] %#llx %s", (unsigned long long)addr, end);
      }
      if (!collect_imm) continue;
      char *d = strchr(end, '$');
      if (!d || d[1] != '0' || (d[2] != 'x' && d[2] != 'X')) continue;
      char *vend = NULL;
      uint64_t v = strtoull(d + 3, &vend, 16);
      if (vend != d + 3 && *vend == ',' && v >= vmin && v < vmax)
        arch_add_imm_addr(addr);
    }
    fclose(f);
  } else {
    close(fds[0]);
  }
  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
  if (getenv("ELFONMAC_DEBUG")) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long ms = (long)(now.tv_sec - began.tv_sec) * 1000 +
              (long)(now.tv_nsec - began.tv_nsec) / 1000000;
    fprintf(stderr, "[OBJDUMP] %s [%#llx,%#llx) range=%d lines=%zu %ld ms\n", path,
            (unsigned long long)vmin, (unsigned long long)vmax, use_range, lines, ms);
  }
  return lines;
}

void eom_auto_instruction_lists(const char *path, uint64_t vmin,
                                uint64_t vmax, int collect_imm) {
  /* Apple's objdump prints nothing when the requested range overlaps no
   * section of the file, which silently left the ISA address lists empty.
   * The parser filters by address anyway, so retry over the whole file. */
  if (eom_objdump_scan(path, vmin, vmax, collect_imm, 1))
    return;
  (void)eom_objdump_scan(path, vmin, vmax, collect_imm, 0);
}

