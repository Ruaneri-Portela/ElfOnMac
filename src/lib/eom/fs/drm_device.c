/*
 * Virtual DRM device for the guest: /dev/dri/{card0,renderD128} plus the
 * DRM PRIME descriptor transport shared with the VA-API driver.
 *
 * The nodes are ordinary files carrying an eom_drm_descriptor header. No
 * Apple GPU object is exposed to the guest: objects[] are opaque tokens that
 * the host graphics bridges resolve in-process.
 */
#include "eom/guest_drm.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* Linux ioctl encoding (asm-generic/ioctl.h), used for the DRM request
 * numbers. The guest headers are not part of the host build. */
#define EOM_IOC_NRBITS 8
#define EOM_IOC_TYPEBITS 8
#define EOM_IOC_SIZEBITS 14
#define EOM_IOC_NRSHIFT 0
#define EOM_IOC_TYPESHIFT (EOM_IOC_NRSHIFT + EOM_IOC_NRBITS)
#define EOM_IOC_SIZESHIFT (EOM_IOC_TYPESHIFT + EOM_IOC_TYPEBITS)
#define EOM_IOC_DIRSHIFT (EOM_IOC_SIZESHIFT + EOM_IOC_SIZEBITS)
#define EOM_IOC_NONE 0u
#define EOM_IOC_WRITE 1u
#define EOM_IOC_READ 2u
#define EOM_IOC(dir, type, nr, size)                                                          \
  (((dir) << EOM_IOC_DIRSHIFT) | ((type) << EOM_IOC_TYPESHIFT) |                              \
   ((nr) << EOM_IOC_NRSHIFT) | ((size) << EOM_IOC_SIZESHIFT))
#define EOM_IO(type, nr) EOM_IOC(EOM_IOC_NONE, type, nr, 0)
#define EOM_IOR(type, nr, size) EOM_IOC(EOM_IOC_READ, type, nr, size)
#define EOM_IOW(type, nr, size) EOM_IOC(EOM_IOC_WRITE, type, nr, size)
#define EOM_IOWR(type, nr, size) EOM_IOC(EOM_IOC_READ | EOM_IOC_WRITE, type, nr, size)
#define EOM_DRM_IOCTL(nr, size) EOM_IOWR('d', nr, size)

/* Linux 64-bit DRM ABI structures (subset actually used here). */
struct eom_drm_version {
  int version_major, version_minor, version_patchlevel;
  size_t name_len;
  char *name;
  size_t date_len;
  char *date;
  size_t desc_len;
  char *desc;
};
struct eom_drm_unique {
  size_t unique_len;
  char *unique;
};
struct eom_drm_auth {
  uint32_t magic;
};
struct eom_drm_get_cap {
  uint64_t capability;
  uint64_t value;
};
struct eom_drm_set_client_cap {
  uint64_t capability;
  uint64_t value;
};
struct eom_drm_gem_close {
  uint32_t handle;
  uint32_t pad;
};
struct eom_drm_prime_handle {
  int handle;
  int flags;
  int fd;
};
struct eom_drm_mode_modeinfo {
  uint32_t clock;
  uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
  uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
  uint32_t vrefresh;
  uint32_t flags;
  uint32_t type;
  char name[32];
};
struct eom_drm_mode_card_res {
  uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
  uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
  uint32_t min_width, max_width, min_height, max_height;
};
struct eom_drm_mode_get_encoder {
  uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
};
struct eom_drm_mode_get_connector {
  uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
  uint32_t count_modes, count_props, count_encoders;
  uint32_t encoder_id, connector_id, connector_type, connector_type_id;
  uint32_t connection, mm_width, mm_height, subpixel, pad;
};
struct eom_drm_mode_crtc {
  uint64_t set_connectors_ptr;
  uint32_t count_connectors;
  uint32_t crtc_id, fb_id, x, y, gamma_size, mode_valid;
  struct eom_drm_mode_modeinfo mode;
};

#define EOM_DRM_IOCTL_VERSION EOM_DRM_IOCTL(0x00, sizeof(struct eom_drm_version))
#define EOM_DRM_IOCTL_GET_UNIQUE EOM_DRM_IOCTL(0x01, sizeof(struct eom_drm_unique))
#define EOM_DRM_IOCTL_GET_MAGIC EOM_IOR('d', 0x02, sizeof(struct eom_drm_auth))
#define EOM_DRM_IOCTL_GEM_CLOSE EOM_IOW('d', 0x09, sizeof(struct eom_drm_gem_close))
#define EOM_DRM_IOCTL_GET_CAP EOM_DRM_IOCTL(0x0c, sizeof(struct eom_drm_get_cap))
#define EOM_DRM_IOCTL_SET_CLIENT_CAP EOM_IOW('d', 0x0d, sizeof(struct eom_drm_set_client_cap))
#define EOM_DRM_IOCTL_PRIME_HANDLE_TO_FD EOM_DRM_IOCTL(0x2d, sizeof(struct eom_drm_prime_handle))
#define EOM_DRM_IOCTL_PRIME_FD_TO_HANDLE EOM_DRM_IOCTL(0x2e, sizeof(struct eom_drm_prime_handle))
#define EOM_DRM_IOCTL_MODE_GETRESOURCES EOM_DRM_IOCTL(0xa0, sizeof(struct eom_drm_mode_card_res))
#define EOM_DRM_IOCTL_MODE_GETCRTC EOM_DRM_IOCTL(0xa1, sizeof(struct eom_drm_mode_crtc))
#define EOM_DRM_IOCTL_MODE_SETCRTC EOM_DRM_IOCTL(0xa2, sizeof(struct eom_drm_mode_crtc))
#define EOM_DRM_IOCTL_MODE_GETENCODER EOM_DRM_IOCTL(0xa6, sizeof(struct eom_drm_mode_get_encoder))
#define EOM_DRM_IOCTL_MODE_GETCONNECTOR                                                         \
  EOM_DRM_IOCTL(0xa7, sizeof(struct eom_drm_mode_get_connector))

/* Object ids of the one virtual display. */
enum { EOM_DRM_CRTC_ID = 0x10, EOM_DRM_CONNECTOR_ID = 0x20, EOM_DRM_ENCODER_ID = 0x30 };

struct prime_handle {
  uint32_t handle;
  int fd;
  int used;
};
static struct prime_handle g_handles[64];
static pthread_mutex_t g_handles_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_next_handle = 1;

int eom_drm_descriptor_read(int fd, struct eom_drm_descriptor *out) {
  if (fd < 0 || !out)
    return -1;
  struct stat st;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode))
    return -1;
  ssize_t n = pread(fd, out, sizeof(*out), 0);
  if (n != (ssize_t)sizeof(*out) || !eom_drm_descriptor_valid(out))
    return -1;
  return 0;
}

int eom_drm_owns_fd(int fd) {
  struct eom_drm_descriptor d;
  return eom_drm_descriptor_read(fd, &d) == 0;
}

static int write_device_node(const char *path) {
  int fd = open(path, O_RDWR | O_CREAT, 0666);
  if (fd < 0)
    return -1;
  struct eom_drm_descriptor d = {
      .magic = EOM_DRM_MAGIC,
      .abi = EOM_DRM_ABI,
      .kind = EOM_DRM_KIND_DEVICE,
      .fourcc = EOM_DRM_FORMAT_BGRA,
      .width = 1920,
      .height = 1080,
  };
  if (pwrite(fd, &d, sizeof(d), 0) != (ssize_t)sizeof(d)) {
    close(fd);
    return -1;
  }
  /* Guests may run as an ordinary user (--no-root): O_RDWR must work. */
  (void)fchmod(fd, 0666);
  close(fd);
  return 0;
}

int eom_drm_init(const char *dev_root) {
  if (!dev_root || !*dev_root)
    return -1;
  char dir[4096], path[4096];
  if (snprintf(dir, sizeof(dir), "%s/dri", dev_root) >= (int)sizeof(dir))
    return -1;
  if (mkdir(dir, 0755) && errno != EEXIST)
    return -1;
  static const char *const names[] = {"card0", "renderD128"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (snprintf(path, sizeof(path), "%s/%s", dir, names[i]) >= (int)sizeof(path))
      return -1;
    if (write_device_node(path))
      return -1;
  }
  if (snprintf(path, sizeof(path), "%s/by-path", dir) < (int)sizeof(path) &&
      (mkdir(path, 0755) == 0 || errno == EEXIST)) {
    char link[4096];
    if (snprintf(link, sizeof(link), "%s/platform-elfonmac-card0", path) < (int)sizeof(link))
      (void)symlink("../card0", link);
    if (snprintf(link, sizeof(link), "%s/platform-elfonmac-render", path) < (int)sizeof(link))
      (void)symlink("../renderD128", link);
    chmod(path, 0555);
  }
  chmod(dir, 0555);
  return 0;
}

/* Creates the descriptor file returned by the VA-API export. The file is
 * unlinked immediately: the returned fd is the only reference. */
int eom_drm_descriptor_create(const struct eom_drm_descriptor *desc) {
  char name[256];
  int fd = -1;
  for (unsigned attempt = 0; attempt < 32; attempt++) {
    snprintf(name, sizeof(name), "/tmp/.eom-drm-%d-%u", (int)getpid(), attempt);
    fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
      unlink(name);
      break;
    }
    if (errno != EEXIST)
      return -1;
  }
  if (fd < 0)
    return -1;
  if (pwrite(fd, desc, sizeof(*desc), 0) != (ssize_t)sizeof(*desc)) {
    close(fd);
    return -1;
  }
  return fd;
}

static uint32_t handle_alloc(int fd) {
  pthread_mutex_lock(&g_handles_lock);
  uint32_t handle = 0;
  for (size_t i = 0; i < sizeof(g_handles) / sizeof(g_handles[0]); i++) {
    if (g_handles[i].used)
      continue;
    if (!g_next_handle)
      g_next_handle = 1;
    g_handles[i] = (struct prime_handle){.handle = g_next_handle++, .fd = fd, .used = 1};
    handle = g_handles[i].handle;
    break;
  }
  pthread_mutex_unlock(&g_handles_lock);
  return handle;
}

static int handle_fd(uint32_t handle) {
  int fd = -1;
  pthread_mutex_lock(&g_handles_lock);
  for (size_t i = 0; i < sizeof(g_handles) / sizeof(g_handles[0]); i++)
    if (g_handles[i].used && g_handles[i].handle == handle) {
      fd = g_handles[i].fd;
      break;
    }
  pthread_mutex_unlock(&g_handles_lock);
  return fd;
}

static int handle_drop(uint32_t handle) {
  int fd = -1;
  pthread_mutex_lock(&g_handles_lock);
  for (size_t i = 0; i < sizeof(g_handles) / sizeof(g_handles[0]); i++)
    if (g_handles[i].used && g_handles[i].handle == handle) {
      fd = g_handles[i].fd;
      g_handles[i] = (struct prime_handle){0};
      break;
    }
  pthread_mutex_unlock(&g_handles_lock);
  if (fd >= 0)
    close(fd);
  return fd >= 0 ? 0 : -EINVAL;
}

static void version_string(size_t *len, char *dst, const char *value) {
  size_t n = strlen(value);
  if (dst && *len) {
    size_t copy = *len < n ? *len : n;
    memcpy(dst, value, copy);
  }
  *len = n;
}

static long ioctl_version(unsigned long arg) {
  struct eom_drm_version *v = (struct eom_drm_version *)(uintptr_t)arg;
  if (!v)
    return -EFAULT;
  v->version_major = 1;
  v->version_minor = 0;
  v->version_patchlevel = 0;
  version_string(&v->name_len, v->name, "elfonmac");
  version_string(&v->date_len, v->date, "20261221");
  version_string(&v->desc_len, v->desc, "ElfOnMac virtual DRM");
  return 0;
}

static long ioctl_get_cap(unsigned long arg) {
  struct eom_drm_get_cap *cap = (struct eom_drm_get_cap *)(uintptr_t)arg;
  if (!cap)
    return -EFAULT;
  switch (cap->capability) {
  case 0x1: /* DRM_CAP_DUMB_BUFFER */
  case 0x7: /* DRM_CAP_ASYNC_PAGE_FLIP */
  case 0x10: /* DRM_CAP_ADDFB2_MODIFIERS */
  case 0x11: /* DRM_CAP_PAGE_FLIP_TARGET */
  case 0x12: /* DRM_CAP_CRTC_IN_VBLANK_EVENT */
  case 0x13: /* DRM_CAP_SYNCOBJ */
  case 0x14: /* DRM_CAP_SYNCOBJ_TIMELINE */
    cap->value = 0;
    break;
  case 0x2: /* DRM_CAP_VBLANK_HIGH_CRTC */
  case 0x4: /* DRM_CAP_DUMB_PREFER_SHADOW */
    cap->value = 0;
    break;
  case 0x3: /* DRM_CAP_DUMB_PREFERRED_DEPTH */
    cap->value = 24;
    break;
  case 0x5: /* DRM_CAP_PRIME: import | export */
    cap->value = 0x3;
    break;
  case 0x6: /* DRM_CAP_TIMESTAMP_MONOTONIC */
    cap->value = 1;
    break;
  case 0x8: /* DRM_CAP_CURSOR_WIDTH */
  case 0x9: /* DRM_CAP_CURSOR_HEIGHT */
    cap->value = 64;
    break;
  default:
    return -EINVAL;
  }
  return 0;
}

static long ioctl_prime_fd_to_handle(unsigned long arg) {
  struct eom_drm_prime_handle *p = (struct eom_drm_prime_handle *)(uintptr_t)arg;
  if (!p)
    return -EFAULT;
  if (!eom_drm_owns_fd(p->fd))
    return -EINVAL;
  int fd = dup(p->fd);
  if (fd < 0)
    return -errno;
  uint32_t handle = handle_alloc(fd);
  if (!handle) {
    close(fd);
    return -ENOMEM;
  }
  p->handle = (int)handle;
  return 0;
}

static long ioctl_prime_handle_to_fd(unsigned long arg) {
  struct eom_drm_prime_handle *p = (struct eom_drm_prime_handle *)(uintptr_t)arg;
  if (!p)
    return -EFAULT;
  int fd = handle_fd((uint32_t)p->handle);
  if (fd < 0)
    return -EINVAL;
  int out = dup(fd);
  if (out < 0)
    return -errno;
  if (!(p->flags & O_CLOEXEC))
    (void)fcntl(out, F_SETFD, 0);
  p->fd = out;
  return 0;
}

static long ioctl_mode_getresources(unsigned long arg) {
  struct eom_drm_mode_card_res *res = (struct eom_drm_mode_card_res *)(uintptr_t)arg;
  if (!res)
    return -EFAULT;
  if (res->crtc_id_ptr) {
    uint32_t id = EOM_DRM_CRTC_ID;
    memcpy((void *)(uintptr_t)res->crtc_id_ptr, &id, sizeof(id));
  }
  if (res->connector_id_ptr) {
    uint32_t id = EOM_DRM_CONNECTOR_ID;
    memcpy((void *)(uintptr_t)res->connector_id_ptr, &id, sizeof(id));
  }
  if (res->encoder_id_ptr) {
    uint32_t id = EOM_DRM_ENCODER_ID;
    memcpy((void *)(uintptr_t)res->encoder_id_ptr, &id, sizeof(id));
  }
  res->count_fbs = 0;
  res->count_crtcs = 1;
  res->count_connectors = 1;
  res->count_encoders = 1;
  res->min_width = 1;
  res->max_width = 16384;
  res->min_height = 1;
  res->max_height = 16384;
  return 0;
}

static long ioctl_mode_getencoder(unsigned long arg) {
  struct eom_drm_mode_get_encoder *enc = (struct eom_drm_mode_get_encoder *)(uintptr_t)arg;
  if (!enc)
    return -EFAULT;
  if (enc->encoder_id && enc->encoder_id != EOM_DRM_ENCODER_ID)
    return -EINVAL;
  enc->encoder_id = EOM_DRM_ENCODER_ID;
  enc->encoder_type = 5; /* DRM_MODE_ENCODER_VIRTUAL */
  enc->crtc_id = EOM_DRM_CRTC_ID;
  enc->possible_crtcs = 1;
  enc->possible_clones = 0;
  return 0;
}

static long ioctl_mode_getconnector(unsigned long arg) {
  struct eom_drm_mode_get_connector *con = (struct eom_drm_mode_get_connector *)(uintptr_t)arg;
  if (!con)
    return -EFAULT;
  if (con->connector_id && con->connector_id != EOM_DRM_CONNECTOR_ID)
    return -EINVAL;
  if (con->encoders_ptr) {
    uint32_t id = EOM_DRM_ENCODER_ID;
    memcpy((void *)(uintptr_t)con->encoders_ptr, &id, sizeof(id));
  }
  if (con->modes_ptr && con->count_modes) {
    struct eom_drm_mode_modeinfo mode = {
        .clock = 148500,
        .hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
        .vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
        .vrefresh = 60, .type = 1 /* DRM_MODE_TYPE_PREFERRED */,
    };
    memcpy(&mode.name, "1920x1080", sizeof("1920x1080"));
    memcpy((void *)(uintptr_t)con->modes_ptr, &mode, sizeof(mode));
    con->count_modes = 1;
  } else {
    con->count_modes = 1;
  }
  con->count_props = 0;
  con->count_encoders = 1;
  con->encoder_id = EOM_DRM_ENCODER_ID;
  con->connector_id = EOM_DRM_CONNECTOR_ID;
  con->connector_type = 15; /* DRM_MODE_CONNECTOR_VIRTUAL */
  con->connector_type_id = 1;
  con->connection = 1; /* DRM_MODE_CONNECTED */
  con->mm_width = 0;
  con->mm_height = 0;
  con->subpixel = 0;
  con->pad = 0;
  return 0;
}

static long ioctl_mode_getcrtc(unsigned long arg) {
  struct eom_drm_mode_crtc *crtc = (struct eom_drm_mode_crtc *)(uintptr_t)arg;
  if (!crtc)
    return -EFAULT;
  if (crtc->crtc_id && crtc->crtc_id != EOM_DRM_CRTC_ID)
    return -EINVAL;
  crtc->crtc_id = EOM_DRM_CRTC_ID;
  crtc->fb_id = 0;
  crtc->x = crtc->y = 0;
  crtc->gamma_size = 0;
  crtc->mode_valid = 0;
  return 0;
}

static long ioctl_mode_setcrtc(unsigned long arg) {
  struct eom_drm_mode_crtc *crtc = (struct eom_drm_mode_crtc *)(uintptr_t)arg;
  if (!crtc)
    return -EFAULT;
  if (crtc->crtc_id != EOM_DRM_CRTC_ID)
    return -EINVAL;
  /* The virtual display accepts the mode; the X11 presenter owns the
   * actual window contents. */
  return 0;
}

long eom_drm_ioctl(int fd, unsigned long request, unsigned long arg) {
  struct eom_drm_descriptor desc;
  if (eom_drm_descriptor_read(fd, &desc))
    return -ENOTTY;
  switch (request) {
  case EOM_DRM_IOCTL_VERSION:
    return ioctl_version(arg);
  case EOM_DRM_IOCTL_GET_UNIQUE: {
    struct eom_drm_unique *u = (struct eom_drm_unique *)(uintptr_t)arg;
    if (!u)
      return -EFAULT;
    char unique[64];
    snprintf(unique, sizeof(unique), "elfonmac-%d", (int)getpid());
    version_string(&u->unique_len, u->unique, unique);
    return 0;
  }
  case EOM_DRM_IOCTL_GET_MAGIC: {
    struct eom_drm_auth *a = (struct eom_drm_auth *)(uintptr_t)arg;
    if (!a)
      return -EFAULT;
    a->magic = 1;
    return 0;
  }
  case EOM_DRM_IOCTL_GET_CAP:
    return ioctl_get_cap(arg);
  case EOM_DRM_IOCTL_SET_CLIENT_CAP:
    return arg ? 0 : -EFAULT;
  case EOM_DRM_IOCTL_GEM_CLOSE: {
    struct eom_drm_gem_close *g = (struct eom_drm_gem_close *)(uintptr_t)arg;
    return g ? handle_drop(g->handle) : -EFAULT;
  }
  case EOM_DRM_IOCTL_PRIME_FD_TO_HANDLE:
    return ioctl_prime_fd_to_handle(arg);
  case EOM_DRM_IOCTL_PRIME_HANDLE_TO_FD:
    return ioctl_prime_handle_to_fd(arg);
  case EOM_DRM_IOCTL_MODE_GETRESOURCES:
    return ioctl_mode_getresources(arg);
  case EOM_DRM_IOCTL_MODE_GETENCODER:
    return ioctl_mode_getencoder(arg);
  case EOM_DRM_IOCTL_MODE_GETCONNECTOR:
    return ioctl_mode_getconnector(arg);
  case EOM_DRM_IOCTL_MODE_GETCRTC:
    return ioctl_mode_getcrtc(arg);
  case EOM_DRM_IOCTL_MODE_SETCRTC:
    return ioctl_mode_setcrtc(arg);
  default:
    return -ENOTTY;
  }
}
