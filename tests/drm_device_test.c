/*
 * drm_device_test.c - host regression for the virtual DRM nodes and the
 * DRM PRIME descriptor transport used by vaExportSurfaceHandle.
 *
 * No guest ELF and no GPU: the descriptor is a regular file and the ioctls
 * are served by src/lib/eom/fs/drm_device.c.
 */
#include "eom/guest_drm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define IOC_NRBITS 8
#define IOC_TYPEBITS 8
#define IOC_SIZEBITS 14
#define IOC_NRSHIFT 0
#define IOC_TYPESHIFT (IOC_NRSHIFT + IOC_NRBITS)
#define IOC_SIZESHIFT (IOC_TYPESHIFT + IOC_TYPEBITS)
#define IOC_DIRSHIFT (IOC_SIZESHIFT + IOC_SIZEBITS)
#define IOC(dir, type, nr, size)                                                              \
  (((dir) << IOC_DIRSHIFT) | ((type) << IOC_TYPESHIFT) | ((nr) << IOC_NRSHIFT) |                \
   ((size) << IOC_SIZESHIFT))
#define IOWR(type, nr, size) IOC(3u, type, nr, size)
#define IOW(type, nr, size) IOC(1u, type, nr, size)
#define IOR(type, nr, size) IOC(2u, type, nr, size)
#define DRM_IOCTL(nr, size) IOWR('d', nr, size)

struct drm_version {
  int major, minor, patchlevel;
  size_t name_len;
  char *name;
  size_t date_len;
  char *date;
  size_t desc_len;
  char *desc;
};
struct drm_get_cap {
  uint64_t capability, value;
};
struct drm_prime_handle {
  int handle, flags, fd;
};
struct drm_gem_close {
  uint32_t handle, pad;
};
struct drm_mode_card_res {
  uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
  uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
  uint32_t min_width, max_width, min_height, max_height;
};

#define DRM_IOCTL_VERSION DRM_IOCTL(0x00, sizeof(struct drm_version))
#define DRM_IOCTL_GEM_CLOSE IOW('d', 0x09, sizeof(struct drm_gem_close))
#define DRM_IOCTL_GET_CAP DRM_IOCTL(0x0c, sizeof(struct drm_get_cap))
#define DRM_IOCTL_PRIME_HANDLE_TO_FD DRM_IOCTL(0x2d, sizeof(struct drm_prime_handle))
#define DRM_IOCTL_PRIME_FD_TO_HANDLE DRM_IOCTL(0x2e, sizeof(struct drm_prime_handle))
#define DRM_IOCTL_MODE_GETRESOURCES DRM_IOCTL(0xa0, sizeof(struct drm_mode_card_res))

static int failures;

static void check(const char *what, int ok) {
  printf("[DRM] %-42s %s\n", what, ok ? "PASS" : "FAIL");
  if (!ok)
    failures++;
}

static int write_surface_descriptor(char *path, size_t cap, uint64_t token) {
  snprintf(path, cap, "/tmp/eom-drm-test-XXXXXX");
  int fd = mkstemp(path);
  if (fd < 0)
    return -1;
  struct eom_drm_descriptor d = {
      .magic = EOM_DRM_MAGIC,
      .abi = EOM_DRM_ABI,
      .kind = EOM_DRM_KIND_SURFACE,
      .pid = (uint32_t)getpid(),
      .surface = 7,
      .fourcc = EOM_DRM_FORMAT_NV12,
      .width = 320,
      .height = 240,
      .num_objects = 1,
      .num_planes = 2,
      .objects = {token},
      .planes = {{.object = 0, .offset = 0, .pitch = 320, .size = 320u * 240},
                 {.object = 0, .offset = 320u * 240, .pitch = 320, .size = 320u * 120}},
  };
  ssize_t written = pwrite(fd, &d, sizeof(d), 0);
  if (written != (ssize_t)sizeof(d)) {
    close(fd);
    return -1;
  }
  return fd;
}

int main(void) {
  char root[] = "/tmp/eom-drm-root-XXXXXX";
  if (!mkdtemp(root)) {
    printf("[DRM] cannot create temporary directory\n");
    return 77;
  }
  check("eom_drm_init", eom_drm_init(root) == 0);

  char render[512];
  snprintf(render, sizeof(render), "%s/dri/renderD128", root);
  int device = open(render, O_RDWR);
  check("open /dev/dri/renderD128", device >= 0);
  check("descriptor identifies the node", device >= 0 && eom_drm_owns_fd(device));

  struct drm_version version = {0};
  char name[32] = {0}, date[32] = {0}, desc[32] = {0};
  version.name = name;
  version.name_len = sizeof(name);
  version.date = date;
  version.date_len = sizeof(date);
  version.desc = desc;
  version.desc_len = sizeof(desc);
  check("DRM_IOCTL_VERSION",
        device >= 0 && eom_drm_ioctl(device, DRM_IOCTL_VERSION, (unsigned long)&version) == 0 &&
            version.major == 1 && !strcmp(name, "elfonmac"));

  struct drm_get_cap cap = {.capability = 0x5 /* DRM_CAP_PRIME */};
  check("DRM_IOCTL_GET_CAP PRIME=import|export",
        device >= 0 && eom_drm_ioctl(device, DRM_IOCTL_GET_CAP, (unsigned long)&cap) == 0 &&
            cap.value == 3);

  struct drm_mode_card_res res = {0};
  uint32_t crtc = 0, connector = 0, encoder = 0;
  res.crtc_id_ptr = (uint64_t)(uintptr_t)&crtc;
  res.connector_id_ptr = (uint64_t)(uintptr_t)&connector;
  res.encoder_id_ptr = (uint64_t)(uintptr_t)&encoder;
  check("DRM_IOCTL_MODE_GETRESOURCES",
        device >= 0 && eom_drm_ioctl(device, DRM_IOCTL_MODE_GETRESOURCES, (unsigned long)&res) == 0 &&
            res.count_crtcs == 1 && res.count_connectors == 1 && crtc && connector && encoder);

  char path[256];
  int surface = write_surface_descriptor(path, sizeof(path), 0x1122334455667788ull);
  check("surface descriptor created", surface >= 0);
  check("surface descriptor identified", surface >= 0 && eom_drm_owns_fd(surface));

  struct drm_prime_handle prime = {.handle = 0, .flags = 0, .fd = surface};
  check("PRIME_FD_TO_HANDLE",
        surface >= 0 &&
            eom_drm_ioctl(surface, DRM_IOCTL_PRIME_FD_TO_HANDLE, (unsigned long)&prime) == 0 &&
            prime.handle != 0);

  struct drm_prime_handle back = {.handle = prime.handle, .flags = 0, .fd = -1};
  check("PRIME_HANDLE_TO_FD",
        eom_drm_ioctl(surface, DRM_IOCTL_PRIME_HANDLE_TO_FD, (unsigned long)&back) == 0 &&
            back.fd >= 0);
  if (back.fd >= 0) {
    struct eom_drm_descriptor d;
    check("round-trip keeps the token",
          eom_drm_descriptor_read(back.fd, &d) == 0 && d.objects[0] == 0x1122334455667788ull);
    int dupfd = dup(back.fd);
    struct eom_drm_descriptor e;
    check("dup keeps descriptor semantics",
          dupfd >= 0 && eom_drm_descriptor_read(dupfd, &e) == 0 &&
              e.objects[0] == 0x1122334455667788ull);
    if (dupfd >= 0)
      close(dupfd);
    close(back.fd);
  }

  struct drm_gem_close gem = {.handle = (uint32_t)prime.handle};
  check("GEM_CLOSE", eom_drm_ioctl(surface, DRM_IOCTL_GEM_CLOSE, (unsigned long)&gem) == 0);
  struct drm_prime_handle gone = {.handle = prime.handle, .flags = 0, .fd = -1};
  check("closed handle is rejected",
        eom_drm_ioctl(surface, DRM_IOCTL_PRIME_HANDLE_TO_FD, (unsigned long)&gone) == -EINVAL);

  int plain = open("/dev/null", O_RDWR);
  check("ordinary fd is not a DRM node",
        plain >= 0 && !eom_drm_owns_fd(plain) && eom_drm_ioctl(plain, DRM_IOCTL_VERSION, 0) == -ENOTTY);
  if (plain >= 0)
    close(plain);
  if (surface >= 0)
    close(surface);
  if (device >= 0)
    close(device);
  char cmd[600];
  snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
  (void)system(cmd);
  printf("[DRM] %s\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}
