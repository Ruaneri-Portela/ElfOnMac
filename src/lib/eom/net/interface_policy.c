#include "eom/linuxfs.h"

#include <errno.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>

extern const char *g_chroot_dir;

#define LFS_MAX_NET 32

static char g_net_allow[LFS_MAX_NET][IFNAMSIZ];
static int g_net_allow_count;
static int g_net_mode; /* 0 default, 1 all, 2 allow-list */

static int valid_interface_name(const char *name, size_t length) {
  if (!length || length >= IFNAMSIZ)
    return 0;
  for (size_t i = 0; i < length; ++i) {
    unsigned char ch = (unsigned char)name[i];
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
          ch == '_' || ch == '-' || ch == '.'))
      return 0;
  }
  return 1;
}

int lfs_net_config(const char *spec) {
  if (!spec || !*spec) {
    errno = EINVAL;
    return -1;
  }
  if (!strcmp(spec, "all")) {
    g_net_mode = 1;
    g_net_allow_count = 0;
    return 0;
  }
  if (!strcmp(spec, "none")) {
    g_net_mode = 2;
    g_net_allow_count = 0;
    return 0;
  }

  char parsed[LFS_MAX_NET][IFNAMSIZ];
  int parsed_count = 0;
  const char *p = spec;
  while (*p) {
    const char *start = p;
    while (*p && *p != ',')
      ++p;
    size_t length = (size_t)(p - start);
    if (!valid_interface_name(start, length)) {
      errno = EINVAL;
      return -1;
    }
    char name[IFNAMSIZ];
    memcpy(name, start, length);
    name[length] = '\0';
    if (!strcmp(name, "lo"))
      snprintf(name, sizeof(name), "lo0");

    int duplicate = 0;
    if (g_net_mode == 2)
      for (int i = 0; i < g_net_allow_count; ++i)
        if (!strcmp(g_net_allow[i], name))
          duplicate = 1;
    for (int i = 0; i < parsed_count; ++i)
      if (!strcmp(parsed[i], name))
        duplicate = 1;
    if (!duplicate) {
      if (g_net_allow_count + parsed_count >= LFS_MAX_NET) {
        errno = ENOSPC;
        return -1;
      }
      snprintf(parsed[parsed_count++], IFNAMSIZ, "%s", name);
    }
    if (*p == ',') {
      ++p;
      if (!*p) {
        errno = EINVAL;
        return -1;
      }
    }
  }

  if (g_net_mode != 2)
    g_net_allow_count = 0;
  for (int i = 0; i < parsed_count; ++i)
    snprintf(g_net_allow[g_net_allow_count++], IFNAMSIZ, "%s", parsed[i]);
  g_net_mode = 2;
  return 0;
}

int lfs_iface_allowed(const char *name) {
  if (!name)
    name = "";
  if (g_net_mode == 1)
    return 1;
  if (g_net_mode == 2) {
    for (int i = 0; i < g_net_allow_count; ++i)
      if (!strcmp(g_net_allow[i], name))
        return 1;
    return 0;
  }
  return !(g_chroot_dir && *g_chroot_dir);
}

const char *lfs_net_spec(void) {
  static char spec[LFS_MAX_NET * (IFNAMSIZ + 1)];
  if (g_net_mode == 1)
    return "all";
  if (g_net_mode != 2)
    return NULL;
  if (!g_net_allow_count)
    return "none";
  spec[0] = '\0';
  for (int i = 0; i < g_net_allow_count; ++i) {
    size_t used = strlen(spec);
    snprintf(spec + used, sizeof(spec) - used, "%s%s", i ? "," : "", g_net_allow[i]);
  }
  return spec;
}

int lfs_net_all(void) {
  return g_net_mode == 1 || (g_net_mode == 0 && !(g_chroot_dir && *g_chroot_dir));
}

int lfs_net_count(void) { return g_net_mode == 2 ? g_net_allow_count : 0; }

const char *lfs_net_iface(int i) { return i >= 0 && i < g_net_allow_count ? g_net_allow[i] : NULL; }
