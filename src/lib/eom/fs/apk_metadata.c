#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "eom/apk_metadata.h"
#include "eom/guest_paths.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char *path;
  uid_t uid;
  gid_t gid;
  mode_t mode;
} apk_file_metadata;

static apk_file_metadata *g_files;
static size_t g_file_count;
static size_t g_file_capacity;
static char g_root[EOM_PATH_CAP];
static int g_loaded;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int compare_metadata(const void *a, const void *b) {
  const apk_file_metadata *left = a;
  const apk_file_metadata *right = b;
  return strcmp(left->path, right->path);
}

static int add_metadata(const char *path, const char *attributes) {
  unsigned long uid, gid, mode;
  char tail;
  if (sscanf(attributes, "a:%lu:%lu:%lo%c", &uid, &gid, &mode, &tail) != 3 || uid > UINT32_MAX ||
      gid > UINT32_MAX || mode > 07777)
    return 0;
  if (g_file_count == g_file_capacity) {
    size_t capacity = g_file_capacity ? g_file_capacity * 2 : 128;
    if (capacity > SIZE_MAX / sizeof(*g_files)) {
      errno = ENOMEM;
      return -1;
    }
    apk_file_metadata *files = realloc(g_files, capacity * sizeof(*files));
    if (!files)
      return -1;
    g_files = files;
    g_file_capacity = capacity;
  }
  char *copy = strdup(path);
  if (!copy)
    return -1;
  g_files[g_file_count++] =
      (apk_file_metadata){.path = copy, .uid = (uid_t)uid, .gid = (gid_t)gid, .mode = (mode_t)mode};
  return 0;
}

static int load_metadata(const char *root) {
  char database[EOM_PATH_CAP];
  int n = snprintf(database, sizeof(database), "%s/lib/apk/db/installed", root);
  if (n < 0 || (size_t)n >= sizeof(database)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  FILE *file = fopen(database, "r");
  if (!file)
    return errno == ENOENT ? 0 : -1;

  char *line = NULL;
  size_t capacity = 0;
  char directory[EOM_PATH_CAP] = "";
  char pending[EOM_PATH_CAP] = "";
  int rc = 0;
  while (getline(&line, &capacity, file) >= 0) {
    size_t len = strlen(line);
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
      line[--len] = 0;
    if (!strncmp(line, "P:", 2)) {
      directory[0] = 0;
      pending[0] = 0;
    } else if (!strncmp(line, "F:", 2)) {
      pending[0] = 0;
      if (snprintf(directory, sizeof(directory), "%s", line + 2) >= (int)sizeof(directory)) {
        rc = -1;
        errno = ENAMETOOLONG;
        break;
      }
    } else if (!strncmp(line, "R:", 2)) {
      const char *name = line + 2;
      int written = directory[0] ? snprintf(pending, sizeof(pending), "%s/%s", directory, name)
                                 : snprintf(pending, sizeof(pending), "%s", name);
      if (written < 0 || (size_t)written >= sizeof(pending)) {
        rc = -1;
        errno = ENAMETOOLONG;
        break;
      }
    } else if (pending[0] && !strncmp(line, "a:", 2)) {
      if (add_metadata(pending, line)) {
        rc = -1;
        break;
      }
      pending[0] = 0;
    }
  }
  int saved = errno;
  free(line);
  if (ferror(file) && !rc) {
    rc = -1;
    saved = errno ? errno : EIO;
  }
  fclose(file);
  errno = saved;
  if (rc)
    return -1;

  if (g_file_count > 1)
    qsort(g_files, g_file_count, sizeof(*g_files), compare_metadata);
  if (g_file_count > 1) {
    size_t out = 0;
    for (size_t i = 0; i < g_file_count; i++) {
      if (out && !strcmp(g_files[out - 1].path, g_files[i].path)) {
        free(g_files[out - 1].path);
        g_files[out - 1] = g_files[i];
        if (out - 1 != i)
          g_files[i].path = NULL;
      } else {
        if (out != i) {
          g_files[out] = g_files[i];
          g_files[i].path = NULL;
        }
        out++;
      }
    }
    g_file_count = out;
  }
  return 0;
}

static void clear_metadata(void) {
  for (size_t i = 0; i < g_file_count; i++)
    free(g_files[i].path);
  free(g_files);
  g_files = NULL;
  g_file_count = 0;
  g_file_capacity = 0;
}

int eom_apk_metadata_apply(const char *root, const char *path, struct stat *st) {
  if (!root || !*root || !path || !st)
    return 0;
  char resolved_root[EOM_PATH_CAP], resolved_path[EOM_PATH_CAP];
  if (!realpath(root, resolved_root) || !realpath(path, resolved_path))
    return 0;
  size_t root_len = strlen(resolved_root);
  if (strncmp(resolved_path, resolved_root, root_len) ||
      (resolved_path[root_len] && resolved_path[root_len] != '/'))
    return 0;
  const char *relative = resolved_path + root_len;
  while (*relative == '/')
    relative++;

  pthread_mutex_lock(&g_lock);
  if (!g_loaded || strcmp(g_root, resolved_root)) {
    clear_metadata();
    if (snprintf(g_root, sizeof(g_root), "%s", resolved_root) >= (int)sizeof(g_root)) {
      pthread_mutex_unlock(&g_lock);
      errno = ENAMETOOLONG;
      return -1;
    }
    g_loaded = 1;
    if (load_metadata(g_root)) {
      int saved = errno;
      clear_metadata();
      g_loaded = 0;
      pthread_mutex_unlock(&g_lock);
      errno = saved;
      return -1;
    }
  }
  apk_file_metadata key = {.path = (char *)relative};
  apk_file_metadata *found =
      g_file_count ? bsearch(&key, g_files, g_file_count, sizeof(*g_files), compare_metadata)
                   : NULL;
  if (found) {
    st->st_uid = found->uid;
    st->st_gid = found->gid;
    st->st_mode = (st->st_mode & S_IFMT) | (found->mode & 07777);
  }
  int matched = found != NULL;
  pthread_mutex_unlock(&g_lock);
  return matched;
}
