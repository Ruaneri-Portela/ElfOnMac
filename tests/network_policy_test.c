#include "eom/linuxfs.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

const char *g_chroot_dir;

int main(void) {
  g_chroot_dir = NULL;
  assert(lfs_net_all());
  assert(lfs_iface_allowed("en0"));
  assert(lfs_net_spec() == NULL);

  g_chroot_dir = "/guest/root";
  assert(!lfs_net_all());
  assert(!lfs_iface_allowed("en0"));
  assert(lfs_net_count() == 0);

  assert(lfs_net_config("en0,lo") == 0);
  assert(lfs_net_count() == 2);
  assert(!strcmp(lfs_net_iface(0), "en0"));
  assert(!strcmp(lfs_net_iface(1), "lo0"));
  assert(lfs_iface_allowed("en0"));
  assert(lfs_iface_allowed("lo0"));
  assert(!lfs_iface_allowed("en1"));
  assert(!strcmp(lfs_net_spec(), "en0,lo0"));

  assert(lfs_net_config("utun7") == 0);
  assert(lfs_net_count() == 3);
  assert(lfs_iface_allowed("utun7"));
  assert(!lfs_iface_allowed("bridge0"));

  assert(lfs_net_config("en2,../bad") == -1 && errno == EINVAL);
  assert(!lfs_iface_allowed("en2"));
  assert(lfs_net_count() == 3);
  assert(lfs_net_config("en0,,en2") == -1 && errno == EINVAL);
  assert(lfs_net_config("en0/../../tmp") == -1 && errno == EINVAL);
  assert(lfs_net_config("") == -1 && errno == EINVAL);

  assert(lfs_net_config("none") == 0);
  assert(!lfs_net_all());
  assert(lfs_net_count() == 0);
  assert(!strcmp(lfs_net_spec(), "none"));
  assert(!lfs_iface_allowed("en0"));

  assert(lfs_net_config("all") == 0);
  assert(lfs_net_all());
  assert(lfs_net_count() == 0);
  assert(lfs_iface_allowed("en0"));
  assert(!strcmp(lfs_net_spec(), "all"));
  puts("network interface allow-list policy PASS");
  return 0;
}
