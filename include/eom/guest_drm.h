#ifndef EOM_GUEST_DRM_H
#define EOM_GUEST_DRM_H

/*
 * Virtual DRM objects for the guest.
 *
 * macOS has no Linux DRM device. ElfOnMac exposes /dev/dri/{card0,renderD128}
 * backed by regular files whose first bytes are an eom_drm_descriptor. The
 * descriptor is also the payload of the DRM PRIME file descriptors returned by
 * vaExportSurfaceHandle(): objects[] carry opaque host surface tokens, never
 * native pointers or Mach ports. Guest fd semantics (dup/close/fcntl) are the
 * host's own file descriptor semantics.
 *
 * This header is shared by the host runtime and by guest ELF shims, so it must
 * stay freestanding: fixed-width integers only.
 */

#include <stdint.h>

#define EOM_DRM_MAGIC 0x454f4d44u /* "EOMD" */
#define EOM_DRM_ABI 1u

#define EOM_DRM_MAX_OBJECTS 4
#define EOM_DRM_MAX_PLANES 4

enum eom_drm_kind {
  EOM_DRM_KIND_DEVICE = 1,
  EOM_DRM_KIND_SURFACE = 2,
};

/* Same values as the DRM fourccs, so logs read like the Linux ones. */
#define EOM_DRM_FOURCC(a, b, c, d)                                                          \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define EOM_DRM_FORMAT_NV12 EOM_DRM_FOURCC('N', 'V', '1', '2')
#define EOM_DRM_FORMAT_P010 EOM_DRM_FOURCC('P', '0', '1', '0')
#define EOM_DRM_FORMAT_R8 EOM_DRM_FOURCC('R', '8', ' ', ' ')
#define EOM_DRM_FORMAT_GR88 EOM_DRM_FOURCC('G', 'R', '8', '8')
#define EOM_DRM_FORMAT_R16 EOM_DRM_FOURCC('R', '1', '6', ' ')
#define EOM_DRM_FORMAT_GR32 EOM_DRM_FOURCC('G', 'R', '3', '2')
#define EOM_DRM_FORMAT_BGRA EOM_DRM_FOURCC('B', 'G', 'R', 'A')

/* flags */
#define EOM_DRM_FLAG_CPU_PIXELS 1u /* plane payload follows the descriptor header */

struct eom_drm_plane {
  uint32_t object; /* index into objects[] */
  uint32_t offset;
  uint32_t pitch;
  uint32_t reserved;
  uint64_t size;
};

struct eom_drm_descriptor {
  uint32_t magic;
  uint32_t abi;
  uint32_t kind; /* enum eom_drm_kind */
  uint32_t pid;  /* exporter process; 0 for the shared device node */
  uint32_t surface;
  uint32_t fourcc;
  uint32_t width;
  uint32_t height;
  uint32_t num_objects;
  uint32_t num_planes;
  uint32_t flags;
  uint32_t reserved0;
  uint64_t objects[EOM_DRM_MAX_OBJECTS];
  struct eom_drm_plane planes[EOM_DRM_MAX_PLANES];
  uint64_t reserved[4];
};

static inline int eom_drm_descriptor_valid(const struct eom_drm_descriptor *d) {
  return d && d->magic == EOM_DRM_MAGIC && d->abi == EOM_DRM_ABI &&
         d->num_objects <= EOM_DRM_MAX_OBJECTS && d->num_planes <= EOM_DRM_MAX_PLANES;
}

/* EGLImage produced by eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT) from one of the
 * descriptors above. Shared between the guest EGL shim and the host GL
 * bridge; pixels is only set for CPU-backed exports. */
#define EOM_EGL_IMAGE_MAGIC 0x454f4d49u /* "EOMI" */
struct eom_egl_image {
  uint32_t magic;
  uint32_t abi;
  uint32_t width;
  uint32_t height;
  uint32_t fourcc;
  uint32_t plane;
  uint32_t num_planes;
  uint32_t flags;
  uint64_t token;
  uint64_t pixels;
  struct {
    uint32_t offset;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
  } planes[EOM_DRM_MAX_PLANES];
  uint64_t reserved[2];
};

#ifdef __APPLE__
/* Host runtime side (src/lib/eom/fs/drm_device.c). Guest shims never link these:
 * they only read/write the descriptor through ordinary file descriptors. */
struct eom_drm_descriptor;
int eom_drm_init(const char *dev_root);
int eom_drm_owns_fd(int fd);
long eom_drm_ioctl(int fd, unsigned long request, unsigned long arg);
int eom_drm_descriptor_create(const struct eom_drm_descriptor *desc);
int eom_drm_descriptor_read(int fd, struct eom_drm_descriptor *out);
#endif

#endif
