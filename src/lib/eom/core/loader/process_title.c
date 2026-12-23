/* Process title and launcher re-exec, extracted from loader.c. */
#include "eom/core/loader/process_title.h"

#include "eom/elfonmac.h"
#include "eom/guest_paths.h"

#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The kernel reports a process's command line from the original argument
 * strings on the stack. Keep heap copies for the loader and the guest, and
 * overwrite that stack area with the Linux executable's name so `ps` and
 * similar listings show the guest program instead of ElfOnMac. */
static char *g_title_span;
static size_t g_title_span_len;
static char g_launcher_path[EOM_PATH_CAP];
void eom_title_prepare(int argc, const char **argv) {
  if (argc <= 0 || !argv[0] || !argv[argc - 1]) return;
  char *start = (char *)argv[0];
  char *end = (char *)argv[argc - 1] + strlen(argv[argc - 1]) + 1;
  if (end <= start) return;
  for (int i = 0; i < argc; i++) {
    if (!argv[i] || (char *)argv[i] < start || (char *)argv[i] >= end) return;
  }
  g_title_span = start;
  g_title_span_len = (size_t)(end - start);
  for (int i = 0; i < argc; i++) {
    const char *copy = strdup(argv[i]);
    if (!copy) { g_title_span = NULL; return; }
    argv[i] = copy;
  }
}
void eom_title_apply(const char *title) {
  if (!g_title_span || !title || !*title) return;
  memset(g_title_span, 0, g_title_span_len);
  size_t n = strlen(title);
  if (n >= g_title_span_len) n = g_title_span_len - 1;
  memcpy(g_title_span, title, n);
  setprogname(title);
  pthread_setname_np(title);
}

void eom_set_process_title(int argc, const char **argv, const char *guest_path) {
  if (!guest_path || !*guest_path) return;
  eom_title_prepare(argc, argv);
  const char *name = strrchr(guest_path, '/');
  eom_title_apply(name ? name + 1 : guest_path);
}

/* O p_comm do macOS (ps -o ucomm, Activity Monitor) vem do nome do arquivo
 * executado e nao pode ser trocado em processo. Reexecuta o launcher por um
 * hardlink com o nome do convidado, no mesmo diretorio para preservar
 * @loader_path. Best-effort: qualquer falha mantem o comportamento atual. */
void eom_title_reexec(const char *guest_path, int argc, const char **argv) {
  if (!guest_path || !*guest_path || argc <= 0 || !argv) return;
  if (getenv("EOM_NO_TITLE_REEXEC")) return;
  const char *marker = getenv("EOM_TITLE_REEXEC");
  if (marker) {
    unlink(marker);
    unsetenv("EOM_TITLE_REEXEC");
    const char *original = getenv("EOM_LAUNCHER_PATH");
    if (original) {
      snprintf(g_launcher_path, sizeof(g_launcher_path), "%s", original);
      unsetenv("EOM_LAUNCHER_PATH");
    }
    return;
  }
  char exe[EOM_PATH_CAP], real[EOM_PATH_CAP];
  uint32_t size = sizeof(exe);
  if (_NSGetExecutablePath(exe, &size) || !realpath(exe, real)) return;
  const char *base = strrchr(guest_path, '/');
  base = base ? base + 1 : guest_path;
  if (!*base || !strcmp(base, ".") || !strcmp(base, "..") ||
      strchr(base, ':')) return;
  struct stat self;
  if (stat(real, &self)) return;
  char dir[EOM_PATH_CAP];
  if (snprintf(dir, sizeof(dir), "%s", real) >= (int)sizeof(dir)) return;
  char *slash = strrchr(dir, '/');
  if (!slash) return;
  *slash = 0;
  char linkpath[EOM_PATH_CAP];
  if (snprintf(linkpath, sizeof(linkpath), "%s/%s", dir, base) >=
      (int)sizeof(linkpath))
    return;
  if (!strcmp(linkpath, real)) return;
  struct stat existing;
  if (!lstat(linkpath, &existing)) {
    if (existing.st_dev != self.st_dev || existing.st_ino != self.st_ino) return;
  } else if (link(real, linkpath)) {
    return;
  }
  if (setenv("EOM_TITLE_REEXEC", linkpath, 1)) return;
  setenv("EOM_LAUNCHER_PATH", real, 1);
  execv(linkpath, (char *const *)argv);
  unsetenv("EOM_TITLE_REEXEC");
  unsetenv("EOM_LAUNCHER_PATH");
}

const char *eom_launcher_path(void) {
  if (g_launcher_path[0])
    return g_launcher_path;
  static char path[EOM_PATH_CAP], real[EOM_PATH_CAP];
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size))
    return NULL;
  if (!realpath(path, real))
    return path;
  snprintf(path, sizeof(path), "%s", real);
  return path;
}

