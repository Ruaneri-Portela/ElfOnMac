#define _GNU_SOURCE
#include "eom/usb.h"
#include "eom/linuxfs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define EOM_USB_FD_MAX 4096
#define EOM_USB_URB_LIMIT (16u * 1024u * 1024u)
#define USB_DEV_MAJOR 189
#define USB_IOCTL(type, nr, size) \
  ((((uint32_t)(type) & 0xffu) << 8) | ((uint32_t)(nr) & 0xffu) | \
   (((uint32_t)(size) & 0x3fffu) << 16))
#define USB_IO(type, nr) USB_IOCTL(type, nr, 0)
#define USB_IOR(type, nr, size) (USB_IOCTL(type, nr, size) | 0x80000000u)
#define USB_IOW(type, nr, size) (USB_IOCTL(type, nr, size) | 0x40000000u)
#define USB_IOWR(type, nr, size) (USB_IOCTL(type, nr, size) | 0xc0000000u)

#define USBDEVFS_CONTROL USB_IOWR('U', 0, 24)
#define USBDEVFS_BULK USB_IOWR('U', 2, 24)
#define USBDEVFS_RESETEP USB_IOR('U', 3, 4)
#define USBDEVFS_SETINTERFACE USB_IOR('U', 4, 8)
#define USBDEVFS_SETCONFIGURATION USB_IOR('U', 5, 4)
#define USBDEVFS_GETDRIVER USB_IOW('U', 8, 259)
#define USBDEVFS_SUBMITURB USB_IOR('U', 10, 56)
#define USBDEVFS_DISCARDURB USB_IO('U', 11)
#define USBDEVFS_REAPURB USB_IOW('U', 12, 8)
#define USBDEVFS_REAPURBNDELAY USB_IOW('U', 13, 8)
#define USBDEVFS_CLAIMINTERFACE USB_IOR('U', 15, 4)
#define USBDEVFS_RELEASEINTERFACE USB_IOR('U', 16, 4)
#define USBDEVFS_CONNECTINFO USB_IOW('U', 17, 8)
#define USBDEVFS_RESET USB_IO('U', 20)
#define USBDEVFS_CLEAR_HALT USB_IOR('U', 21, 4)
#define USBDEVFS_GET_CAPABILITIES USB_IOR('U', 26, 4)
#define USBDEVFS_GET_SPEED USB_IO('U', 31)
#define USBDEVFS_CONNINFO_EX_SIZE 16

#define USBDEVFS_URB_TYPE_ISO 0
#define USBDEVFS_URB_TYPE_INTERRUPT 1
#define USBDEVFS_URB_TYPE_CONTROL 2
#define USBDEVFS_URB_TYPE_BULK 3

struct usbdevfs_ctrltransfer {
  uint8_t request_type, request;
  uint16_t value, index, length;
  uint32_t timeout;
  void *data;
};

struct usbdevfs_bulktransfer {
  unsigned endpoint, length, timeout;
  void *data;
};

struct usbdevfs_setinterface {
  unsigned interface_number, alternate;
};

struct usbdevfs_getdriver {
  unsigned interface_number;
  char driver[256];
};

struct usbdevfs_connectinfo {
  unsigned device_number;
  unsigned char slow;
};

struct usbdevfs_urb {
  unsigned char type, endpoint;
  int status;
  unsigned flags;
  void *buffer;
  int buffer_length, actual_length, start_frame;
  union {
    int number_of_packets;
    unsigned stream_id;
  } packets;
  int error_count;
  unsigned signal_number;
  void *user_context;
  struct {
    unsigned length, actual_length;
    int status;
  } iso[];
};

_Static_assert(sizeof(struct usbdevfs_ctrltransfer) == 24,
               "usbdevfs control transfer ABI");
_Static_assert(sizeof(struct usbdevfs_bulktransfer) == 24,
               "usbdevfs bulk transfer ABI");
_Static_assert(offsetof(struct usbdevfs_urb, iso) == 56,
               "usbdevfs URB ABI");

typedef struct usb_urb_job usb_urb_job;
typedef struct usb_open_file {
  pthread_mutex_t lock;
  pthread_cond_t changed;
  unsigned references;
  unsigned active_operations;
  unsigned active_workers;
  int event_write;
  int guest_flags;
  int closing;
  void *device;
  eom_usb_device_info info;
  usb_urb_job *jobs;
  usb_urb_job *done_head;
  usb_urb_job *done_tail;
} usb_open_file;

struct usb_urb_job {
  struct usbdevfs_urb *guest_urb;
  usb_open_file *file;
  void *guest_buffer;
  unsigned char *buffer;
  size_t buffer_length;
  unsigned transfer_type;
  unsigned endpoint;
  unsigned timeout;
  int cancelled;
  int status;
  int actual_length;
  int completed;
  usb_urb_job *next;
  usb_urb_job *done_next;
};

static pthread_mutex_t g_usb_lock = PTHREAD_MUTEX_INITIALIZER;
static eom_usb_backend g_usb_backend;
static int g_usb_backend_ready;
static usb_open_file *g_usb_fds[EOM_USB_FD_MAX];

static const eom_usb_backend *usb_backend(void) {
  return g_usb_backend_ready ? &g_usb_backend : NULL;
}

int eom_usb_install_backend(const eom_usb_backend *backend) {
  if (!backend || !backend->enumerate || !backend->open || !backend->close ||
      !backend->control || !backend->transfer || !backend->clear_halt ||
      !backend->reset || !backend->claim || !backend->release ||
      !backend->set_interface || !backend->set_configuration) {
    errno = EINVAL;
    return -1;
  }
  pthread_mutex_lock(&g_usb_lock);
  g_usb_backend = *backend;
  g_usb_backend_ready = 1;
  pthread_mutex_unlock(&g_usb_lock);
  return 0;
}

static int enumerate_devices(eom_usb_device_info *devices, size_t *count) {
  const eom_usb_backend *backend = usb_backend();
  if (!backend) {
    errno = ENODEV;
    return -1;
  }
  int rc = backend->enumerate(devices, EOM_USB_DEVICE_MAX, count);
  if (rc < 0) {
    errno = -rc;
    return -1;
  }
  if (*count > EOM_USB_DEVICE_MAX) {
    errno = EOVERFLOW;
    return -1;
  }
  return 0;
}

static int parse_usb_path(const char *path, unsigned *bus, unsigned *address) {
  unsigned b = 0, a = 0;
  char tail = 0;
  if (!path || sscanf(path, "/dev/bus/usb/%u/%u%c", &b, &a, &tail) != 2 ||
      !b || b > 999 || !a || a > 999)
    return 0;
  if (bus)
    *bus = b;
  if (address)
    *address = a;
  return 1;
}

int eom_usb_path(const char *path) {
  return path && ((!strncmp(path, "/dev/bus/usb", 12) &&
                   (path[12] == 0 || path[12] == '/')) ||
                  (!strncmp(path, "/sys/bus/usb", 12) &&
                   (path[12] == 0 || path[12] == '/')));
}

int eom_usb_device_path(const char *path) {
  return parse_usb_path(path, NULL, NULL);
}

static int find_device(unsigned bus, unsigned address,
                       eom_usb_device_info *result) {
  eom_usb_device_info devices[EOM_USB_DEVICE_MAX];
  size_t count = 0;
  if (enumerate_devices(devices, &count) < 0)
    return -1;
  for (size_t i = 0; i < count; ++i) {
    if (devices[i].bus == bus && devices[i].address == address) {
      *result = devices[i];
      return 0;
    }
  }
  errno = ENODEV;
  return -1;
}

static usb_open_file *usb_file_for_fd(int fd) {
  usb_open_file *file = NULL;
  if (fd < 0 || fd >= EOM_USB_FD_MAX)
    return NULL;
  pthread_mutex_lock(&g_usb_lock);
  file = g_usb_fds[fd];
  if (file) {
    pthread_mutex_lock(&file->lock);
    file->active_operations++;
    pthread_mutex_unlock(&file->lock);
  }
  pthread_mutex_unlock(&g_usb_lock);
  return file;
}

static void usb_file_release(usb_open_file *file) {
  if (!file)
    return;
  pthread_mutex_lock(&file->lock);
  if (file->active_operations)
    file->active_operations--;
  pthread_cond_broadcast(&file->changed);
  pthread_mutex_unlock(&file->lock);
}

int eom_usb_open(const char *path, int flags) {
  unsigned bus, address;
  eom_usb_device_info info;
  const eom_usb_backend *backend = usb_backend();
  if (!parse_usb_path(path, &bus, &address))
    return -1;
  if (!getenv("EOM_USB_ENABLED")) {
    errno = ENOENT;
    return -1;
  }
  if (!backend) {
    errno = ENODEV;
    return -1;
  }
  if (find_device(bus, address, &info) < 0)
    return -1;
  usb_open_file *file = calloc(1, sizeof(*file));
  if (!file)
    return -1;
  int event_pipe[2];
  if (pipe(event_pipe) < 0) {
    free(file);
    return -1;
  }
  if (fcntl(event_pipe[1], F_SETFD, FD_CLOEXEC) < 0) {
    int saved = errno;
    close(event_pipe[0]);
    close(event_pipe[1]);
    free(file);
    errno = saved;
    return -1;
  }
  if (fcntl(event_pipe[0], F_SETFL, O_NONBLOCK) < 0 ||
      fcntl(event_pipe[1], F_SETFL, O_NONBLOCK) < 0) {
    int saved = errno;
    close(event_pipe[0]);
    close(event_pipe[1]);
    free(file);
    errno = saved;
    return -1;
  }
  if (event_pipe[0] >= EOM_USB_FD_MAX ||
      (flags & 0x80000 && fcntl(event_pipe[0], F_SETFD, FD_CLOEXEC) < 0) ||
      (flags & 0x800 && fcntl(event_pipe[0], F_SETFL, O_NONBLOCK) < 0)) {
    int saved = event_pipe[0] >= EOM_USB_FD_MAX ? EMFILE : errno;
    close(event_pipe[0]);
    close(event_pipe[1]);
    free(file);
    errno = saved;
    return -1;
  }
  if (backend->open(info.backend_key, &file->device) < 0) {
    int saved = errno ? errno : EIO;
    close(event_pipe[0]);
    close(event_pipe[1]);
    free(file);
    errno = saved;
    return -1;
  }
  pthread_mutex_init(&file->lock, NULL);
  pthread_cond_init(&file->changed, NULL);
  file->references = 1;
  file->event_write = event_pipe[1];
  file->guest_flags = flags & ~0x80000;
  file->info = info;
  pthread_mutex_lock(&g_usb_lock);
  g_usb_fds[event_pipe[0]] = file;
  pthread_mutex_unlock(&g_usb_lock);
  return event_pipe[0];
}

int eom_usb_is_fd(int fd) { usb_open_file *file = usb_file_for_fd(fd);
if (!file)
  return 0;
usb_file_release(file);
return 1; }

void eom_usb_forget_fd(int fd) {
  (void)eom_usb_close_fd(fd);
}

void eom_usb_dup_fd(int oldfd, int newfd) {
  if (oldfd < 0 || oldfd >= EOM_USB_FD_MAX || newfd < 0 ||
      newfd >= EOM_USB_FD_MAX)
    return;
  eom_usb_close_fd(newfd);
  pthread_mutex_lock(&g_usb_lock);
  usb_open_file *file = g_usb_fds[oldfd];
  if (file) {
    pthread_mutex_lock(&file->lock);
    if (!file->closing) {
      file->references++;
      g_usb_fds[newfd] = file;
    } else {
      g_usb_fds[newfd] = NULL;
    }
    pthread_mutex_unlock(&file->lock);
  } else {
    g_usb_fds[newfd] = NULL;
  }
  pthread_mutex_unlock(&g_usb_lock);
}

int eom_usb_close_fd(int fd) {
  if (fd < 0 || fd >= EOM_USB_FD_MAX)
    return 0;
  pthread_mutex_lock(&g_usb_lock);
  usb_open_file *file = g_usb_fds[fd];
  g_usb_fds[fd] = NULL;
  if (file && file->references)
    file->references--;
  int last = file && !file->references;
  pthread_mutex_unlock(&g_usb_lock);
  if (!file)
    return 0;
  if (last) {
    const eom_usb_backend *backend = usb_backend();
    pthread_mutex_lock(&file->lock);
    file->closing = 1;
    for (usb_urb_job *job = file->jobs; job; job = job->next)
      job->cancelled = 1;
    pthread_mutex_unlock(&file->lock);
    if (backend && backend->cancel)
      backend->cancel(file->device);
    pthread_mutex_lock(&file->lock);
    while (file->active_workers || file->active_operations)
      pthread_cond_wait(&file->changed, &file->lock);
    pthread_mutex_unlock(&file->lock);
    if (backend)
      backend->close(file->device);
    close(file->event_write);
    usb_urb_job *job = file->jobs;
    while (job) {
      usb_urb_job *next = job->next;
      free(job->buffer);
      free(job);
      job = next;
    }
    pthread_cond_destroy(&file->changed);
    pthread_mutex_destroy(&file->lock);
    free(file);
  }
  return 1;
}

long eom_usb_read(int fd, void *buffer, size_t length) {
  (void)buffer;
  (void)length;
  usb_open_file *file = usb_file_for_fd(fd);
  if (!file)
    return -EBADF;
  usb_file_release(file);
  return -EINVAL;
}

long eom_usb_write(int fd, const void *buffer, size_t length) {
  (void)buffer;
  (void)length;
  usb_open_file *file = usb_file_for_fd(fd);
  if (!file)
    return -EBADF;
  usb_file_release(file);
  return -EINVAL;
}

long eom_usb_fcntl(int fd, int command, long argument) {
  usb_open_file *file = usb_file_for_fd(fd);
  if (!file)
    return -2;
  long result = -2;
  pthread_mutex_lock(&file->lock);
  if (command == 3) {
    result = file->guest_flags;
  } else if (command == 4) {
    file->guest_flags = (file->guest_flags & ~0x800) | (int)(argument & 0x800);
    result = 0;
  }
  pthread_mutex_unlock(&file->lock);
  usb_file_release(file);
  return result;
}

int eom_usb_fstat(int fd, void *linux_stat) {
  usb_open_file *file = usb_file_for_fd(fd);
  if (!file)
    return 0;
  if (!linux_stat) {
    usb_file_release(file);
    errno = EFAULT;
    return -1;
  }
  linux_stat_t *st = linux_stat;
  memset(st, 0, sizeof(*st));
  st->ino = ((uint64_t)file->info.bus << 32) | file->info.address;
  st->mode = 0020000 | 0660;
  st->nlink = 1;
  st->rdev = ((uint64_t)USB_DEV_MAJOR << 8) | file->info.address;
  st->blksize = 4096;
  usb_file_release(file);
  return 1;
}

static int append_text(char **data, size_t *length, size_t *capacity,
                       const char *text) {
  size_t n = strlen(text);
  if (n > SIZE_MAX - *length - 1)
    return -1;
  if (*length + n + 1 > *capacity) {
    size_t cap = *capacity ? *capacity : 128;
    while (cap < *length + n + 1) {
      if (cap > SIZE_MAX / 2)
        return -1;
      cap *= 2;
    }
    char *next = realloc(*data, cap);
    if (!next)
      return -1;
    *data = next;
    *capacity = cap;
  }
  memcpy(*data + *length, text, n + 1);
  *length += n;
  return 0;
}

static void usb_device_name(const eom_usb_device_info *device, char *out,
                            size_t capacity) {
  snprintf(out, capacity, "%u-%u", device->bus,
           device->port ? device->port : device->address);
}

int eom_usb_virtual_generate(const char *path, char **data, size_t *length,
                             int *is_dir) {
  if (!path || !data || !length || !is_dir || !eom_usb_path(path))
    return -1;
  if (!getenv("EOM_USB_ENABLED")) {
    errno = ENOENT;
    return -1;
  }
  *data = NULL;
  *length = 0;
  *is_dir = 0;
  eom_usb_device_info devices[EOM_USB_DEVICE_MAX];
  size_t count = 0;
  if (enumerate_devices(devices, &count) < 0)
    return -1;
  size_t capacity = 0;
  char line[128];
  if (eom_usb_device_path(path)) {
    unsigned bus, address;
    eom_usb_device_info info;
    if (!parse_usb_path(path, &bus, &address) ||
        find_device(bus, address, &info) < 0) {
      errno = ENOENT;
      return -1;
    }
    return 0;
  }
  if (!strcmp(path, "/dev/bus/usb") || !strcmp(path, "/sys/bus/usb") ||
      !strcmp(path, "/sys/bus/usb/devices")) {
    *is_dir = 1;
    if (!strcmp(path, "/sys/bus/usb")) {
      if (append_text(data, length, &capacity, "devices\n") < 0)
        goto fail;
    } else if (!strcmp(path, "/dev/bus/usb")) {
      unsigned last_bus = 0;
      for (size_t i = 0; i < count; ++i) {
        if (devices[i].bus == last_bus)
          continue;
        last_bus = devices[i].bus;
        snprintf(line, sizeof(line), "%03u\n", last_bus);
        if (append_text(data, length, &capacity, line) < 0)
          goto fail;
      }
    } else {
      for (size_t i = 0; i < count; ++i) {
        char name[64];
        usb_device_name(&devices[i], name, sizeof(name));
        snprintf(line, sizeof(line), "%s\n", name);
        if (append_text(data, length, &capacity, line) < 0)
          goto fail;
      }
    }
    if (!*data)
      *data = calloc(1, 1);
    return *data ? 0 : -1;
  }
  if (!strncmp(path, "/dev/bus/usb/", 13)) {
    unsigned bus = 0;
    char tail = 0;
    if (sscanf(path + 13, "%u%c", &bus, &tail) == 1) {
      *is_dir = 1;
      for (size_t i = 0; i < count; ++i) {
        if (devices[i].bus != bus)
          continue;
        snprintf(line, sizeof(line), "%03u\n", devices[i].address);
        if (append_text(data, length, &capacity, line) < 0)
          goto fail;
      }
      if (!*data)
        *data = calloc(1, 1);
      return *data ? 0 : -1;
    }
  }
  if (!strncmp(path, "/sys/bus/usb/devices/", 21)) {
    const char *relative = path + 21;
    const char *slash = strchr(relative, '/');
    size_t name_length = slash ? (size_t)(slash - relative) : strlen(relative);
    for (size_t i = 0; i < count; ++i) {
      char device_name[64];
      usb_device_name(&devices[i], device_name, sizeof(device_name));
      if (strlen(device_name) != name_length ||
          memcmp(relative, device_name, name_length))
        continue;
      if (!slash) {
        *is_dir = 1;
        snprintf(line, sizeof(line),
                 "busnum\ndevnum\ndevpath\nidVendor\nidProduct\n"
                 "bDeviceClass\nbDeviceSubClass\nbDeviceProtocol\n"
                 "bConfigurationValue\nspeed\n");
        if (append_text(data, length, &capacity, line) < 0)
          goto fail;
        *data = *data ? *data : calloc(1, 1);
        return *data ? 0 : -1;
      }
      const eom_usb_device_info *d = &devices[i];
      const char *attr = slash + 1;
      unsigned value = 0;
      if (!strcmp(attr, "busnum")) value = d->bus;
      else if (!strcmp(attr, "devnum")) value = d->address;
      else if (!strcmp(attr, "devpath")) value = d->port ? d->port : d->address;
      else if (!strcmp(attr, "idVendor")) value = d->vendor;
      else if (!strcmp(attr, "idProduct")) value = d->product;
      else if (!strcmp(attr, "bDeviceClass")) value = d->device_class;
      else if (!strcmp(attr, "bDeviceSubClass")) value = d->device_subclass;
      else if (!strcmp(attr, "bDeviceProtocol")) value = d->device_protocol;
      else if (!strcmp(attr, "bConfigurationValue")) value = d->configuration;
      else if (!strcmp(attr, "speed")) {
        static const char *const speeds[] = {"unknown", "1.5", "12", "480",
                                              "5000", "10000"};
        const unsigned index = d->speed < 6 ? d->speed : 0;
        if (append_text(data, length, &capacity, speeds[index]) < 0 ||
            append_text(data, length, &capacity, "\n") < 0)
          goto fail;
        return 0;
      } else {
        errno = ENOENT;
        return -1;
      }
      snprintf(line, sizeof(line), !strcmp(attr, "idVendor") ||
                                   !strcmp(attr, "idProduct")
                                   ? "%04x\n" : "%u\n", value);
      if (append_text(data, length, &capacity, line) < 0)
        goto fail;
      return 0;
    }
  }
  errno = ENOENT;
  return -1;
fail:
  free(*data);
  *data = NULL;
  *length = 0;
  errno = ENOMEM;
  return -1;
}

int eom_usb_virtual_stat(const char *path, void *linux_stat) {
  if (!eom_usb_path(path))
    return 0;
  if (!getenv("EOM_USB_ENABLED")) {
    errno = ENOENT;
    return -1;
  }
  if (!linux_stat) {
    errno = EFAULT;
    return -1;
  }
  if (eom_usb_device_path(path)) {
    unsigned bus, address;
    eom_usb_device_info info;
    if (!parse_usb_path(path, &bus, &address) ||
        find_device(bus, address, &info) < 0) {
      errno = ENOENT;
      return -1;
    }
    linux_stat_t *st = linux_stat;
    memset(st, 0, sizeof(*st));
    st->ino = ((uint64_t)bus << 32) | address;
    st->mode = 0020000 | 0660;
    st->nlink = 1;
    st->rdev = ((uint64_t)USB_DEV_MAJOR << 8) | address;
    st->blksize = 4096;
    return 1;
  }
  char *data = NULL;
  size_t length = 0;
  int is_dir = 0;
  if (eom_usb_virtual_generate(path, &data, &length, &is_dir) < 0)
    return -1;
  free(data);
  linux_stat_t *st = linux_stat;
  memset(st, 0, sizeof(*st));
  st->ino = 1;
  st->mode = is_dir ? (0040000 | 0555) : (0100000 | 0444);
  st->nlink = is_dir ? 2 : 1;
  st->size = (int64_t)length;
  st->blksize = 4096;
  st->blocks = (int64_t)((length + 511) / 512);
  return 1;
}

int eom_usb_name_to_handle(const char *path, void *handle, int *mount_id) {
  if (!eom_usb_path(path))
    return 0;
  if (!getenv("EOM_USB_ENABLED"))
    return 0;
  linux_stat_t path_stat;
  if (eom_usb_virtual_stat(path, &path_stat) != 1)
    return -1;
  struct linux_file_handle {
    unsigned int handle_bytes;
    int handle_type;
    unsigned char f_handle[];
  } *fh = handle;
  if (!fh) {
    errno = EFAULT;
    return -1;
  }
  size_t needed = strlen(path) + 1;
  if (fh->handle_bytes < needed) {
    fh->handle_bytes = (unsigned int)needed;
    errno = EOVERFLOW;
    return -1;
  }
  memcpy(fh->f_handle, path, needed);
  fh->handle_bytes = (unsigned int)needed;
  fh->handle_type = 0x454f4d48;
  if (mount_id)
    *mount_id = 1;
  return 1;
}

static void urb_complete(usb_open_file *file, usb_urb_job *job, int status,
                         int actual_length) {
  pthread_mutex_lock(&file->lock);
  job->status = status;
  job->actual_length = actual_length;
  job->completed = 1;
  job->guest_urb->status = status;
  job->guest_urb->actual_length = actual_length;
  if (job->cancelled && status == 0) {
    job->guest_urb->status = -ECONNRESET;
    job->status = -ECONNRESET;
  }
  job->done_next = NULL;
  if (file->done_tail)
    file->done_tail->done_next = job;
  else
    file->done_head = job;
  file->done_tail = job;
  if (file->active_workers)
    file->active_workers--;
  pthread_cond_broadcast(&file->changed);
  pthread_mutex_unlock(&file->lock);
  char ready = 1;
  (void)write(file->event_write, &ready, 1);
}

static void *usb_urb_worker(void *arg) {
  usb_urb_job *job = arg;
  usb_open_file *file = job->file;
  const eom_usb_backend *backend = usb_backend();
  int status = -ENODEV;
  uint32_t actual = (uint32_t)job->buffer_length;
  struct usbdevfs_urb *urb = job->guest_urb;
  pthread_mutex_lock(&file->lock);
  int closing = file->closing;
  pthread_mutex_unlock(&file->lock);
  if (backend && !closing) {
    if (job->transfer_type == EOM_USB_TRANSFER_CONTROL) {
      if (job->buffer_length < 8) {
        status = -EINVAL;
      } else {
        uint8_t *setup = job->buffer;
        uint16_t length = (uint16_t)(setup[6] | ((uint16_t)setup[7] << 8));
        if ((size_t)length > job->buffer_length - 8) {
          status = -EINVAL;
        } else {
          uint16_t transferred = length;
          status = backend->control(
              file->device, setup[0], setup[1],
              (uint16_t)(setup[2] | ((uint16_t)setup[3] << 8)),
              (uint16_t)(setup[4] | ((uint16_t)setup[5] << 8)),
              job->buffer + 8, &transferred, job->timeout);
          if (status == 0 && transferred > length)
            status = -EOVERFLOW;
          else
            actual = transferred;
        }
      }
    } else if (job->transfer_type == EOM_USB_TRANSFER_ISO) {
      unsigned n = (unsigned)urb->packets.number_of_packets;
      uint32_t *lengths = calloc(n ? n : 1, sizeof(*lengths));
      uint32_t *actuals = calloc(n ? n : 1, sizeof(*actuals));
      int *statuses = calloc(n ? n : 1, sizeof(*statuses));
      if (!n) {
        status = -EINVAL;
      } else if (!lengths || !actuals || !statuses) {
        status = -ENOMEM;
      } else if (!backend->isochronous) {
        status = -EOPNOTSUPP;
      } else {
        size_t used = 0;
        for (unsigned i = 0; i < n; ++i) {
          lengths[i] = urb->iso[i].length;
          if (lengths[i] > job->buffer_length - used) {
            status = -EINVAL;
            break;
          }
          used += lengths[i];
        }
        if (status != -EINVAL) {
          status = backend->isochronous(file->device, job->endpoint,
                                        job->buffer, (uint32_t)job->buffer_length,
                                        lengths, actuals, statuses, n);
          int frame_total = 0;
          for (unsigned i = 0; status == 0 && i < n; ++i) {
            if (actuals[i] > lengths[i] ||
                actuals[i] > (uint32_t)INT_MAX - (uint32_t)frame_total) {
              status = -EOVERFLOW;
              break;
            }
            frame_total += (int)actuals[i];
          }
          if (status == 0) {
            for (unsigned i = 0; i < n; ++i) {
              urb->iso[i].actual_length = actuals[i];
              urb->iso[i].status = statuses[i];
            }
            actual = (uint32_t)frame_total;
          }
        }
      }
      free(lengths);
      free(actuals);
      free(statuses);
    } else {
      status = backend->transfer(file->device, job->endpoint, job->buffer,
                                 &actual, job->timeout, job->transfer_type);
      if (status == 0 && actual > job->buffer_length)
        status = -EOVERFLOW;
    }
  }
  if (status == 0 && (job->endpoint & 0x80) &&
      job->transfer_type != EOM_USB_TRANSFER_CONTROL &&
      job->buffer_length)
    if (actual <= job->buffer_length)
      memcpy(job->guest_buffer, job->buffer, actual);
  if (actual > job->buffer_length || actual > INT_MAX) {
    status = -EOVERFLOW;
    actual = 0;
  }
  if (status != 0)
    actual = 0;
  if (job->transfer_type == EOM_USB_TRANSFER_CONTROL &&
      status == 0 && actual > 0) {
    if (job->guest_urb->buffer_length >= 8 + (int)actual)
      if (job->buffer[0] & 0x80)
        memcpy((unsigned char *)job->guest_buffer + 8, job->buffer + 8, actual);
  }
  urb_complete(file, job, status, (int)actual);
  return NULL;
}

static long submit_urb(usb_open_file *file, struct usbdevfs_urb *urb) {
  if (!urb || !urb->buffer || urb->buffer_length < 0 ||
      (unsigned)urb->buffer_length > EOM_USB_URB_LIMIT)
    return -EINVAL;
  unsigned type;
  switch (urb->type) {
  case USBDEVFS_URB_TYPE_ISO: type = EOM_USB_TRANSFER_ISO; break;
  case USBDEVFS_URB_TYPE_INTERRUPT: type = EOM_USB_TRANSFER_INTERRUPT; break;
  case USBDEVFS_URB_TYPE_CONTROL: type = EOM_USB_TRANSFER_CONTROL; break;
  case USBDEVFS_URB_TYPE_BULK: type = EOM_USB_TRANSFER_BULK; break;
  default: return -EINVAL;
  }
  if (type == EOM_USB_TRANSFER_ISO &&
      (urb->packets.number_of_packets <= 0 ||
       urb->packets.number_of_packets > 1024))
    return -EINVAL;
  usb_urb_job *job = calloc(1, sizeof(*job));
  if (!job)
    return -ENOMEM;
  job->buffer = malloc(urb->buffer_length ? (size_t)urb->buffer_length : 1);
  if (!job->buffer) {
    free(job);
    return -ENOMEM;
  }
  if (urb->buffer_length)
    memcpy(job->buffer, urb->buffer, (size_t)urb->buffer_length);
  job->guest_urb = urb;
  job->file = file;
  job->guest_buffer = urb->buffer;
  job->buffer_length = (size_t)urb->buffer_length;
  job->transfer_type = type;
  job->endpoint = urb->endpoint;
  job->timeout = 0;
  urb->status = -EINPROGRESS;
  urb->actual_length = 0;
  pthread_mutex_lock(&file->lock);
  if (file->closing) {
    pthread_mutex_unlock(&file->lock);
    free(job->buffer);
    free(job);
    return -ENODEV;
  }
  job->next = file->jobs;
  file->jobs = job;
  file->active_workers++;
  pthread_mutex_unlock(&file->lock);
  pthread_t thread;
  int rc = pthread_create(&thread, NULL, usb_urb_worker, job);
  if (rc) {
    pthread_mutex_lock(&file->lock);
    file->active_workers--;
    usb_urb_job **cursor = &file->jobs;
    while (*cursor && *cursor != job)
      cursor = &(*cursor)->next;
    if (*cursor)
      *cursor = job->next;
    pthread_mutex_unlock(&file->lock);
    free(job->buffer);
    free(job);
    return -rc;
  }
  pthread_detach(thread);
  return 0;
}

static long reap_urb(usb_open_file *file, int fd, void **out, int nonblock) {
  pthread_mutex_lock(&file->lock);
  while (!file->done_head && !file->closing) {
    if (nonblock) {
      pthread_mutex_unlock(&file->lock);
      return -EAGAIN;
    }
    pthread_cond_wait(&file->changed, &file->lock);
  }
  usb_urb_job *job = file->done_head;
  if (!job) {
    pthread_mutex_unlock(&file->lock);
    return -ENODEV;
  }
  file->done_head = job->done_next;
  if (!file->done_head)
    file->done_tail = NULL;
  *out = job->guest_urb;
  usb_urb_job **cursor = &file->jobs;
  while (*cursor && *cursor != job)
    cursor = &(*cursor)->next;
  if (*cursor)
    *cursor = job->next;
  pthread_mutex_unlock(&file->lock);
  char ready;
  (void)read(fd, &ready, 1);
  free(job->buffer);
  free(job);
  return 0;
}

static long discard_urb(usb_open_file *file, struct usbdevfs_urb *urb) {
  if (!urb)
    return -EFAULT;
  pthread_mutex_lock(&file->lock);
  for (usb_urb_job *job = file->jobs; job; job = job->next) {
    if (job->guest_urb == urb) {
      if (job->cancelled) {
        pthread_mutex_unlock(&file->lock);
        return -EINVAL;
      }
      job->cancelled = 1;
      if (job->completed) {
        job->cancelled = 0;
        pthread_mutex_unlock(&file->lock);
        return -EINVAL;
      }
      pthread_mutex_unlock(&file->lock);
      return 0;
    }
  }
  pthread_mutex_unlock(&file->lock);
  return -EINVAL;
}

static long usb_ioctl_file(int fd, usb_open_file *file, unsigned long request,
                           unsigned long argument) {
  if (!file)
    return -EBADF;
  const eom_usb_backend *backend = usb_backend();
  if (!backend)
    return -ENODEV;
  switch ((uint32_t)request) {
  case USBDEVFS_CONTROL: {
    struct usbdevfs_ctrltransfer *t = (void *)(uintptr_t)argument;
    if (!t || (t->length && !t->data))
      return -EFAULT;
    uint16_t length = t->length;
    int rc = backend->control(file->device, t->request_type, t->request,
                              t->value, t->index, t->data, &length, t->timeout);
    if (rc == 0 && length > t->length)
      return -EOVERFLOW;
    return rc < 0 ? rc : (long)length;
  }
  case USBDEVFS_BULK: {
    struct usbdevfs_bulktransfer *t = (void *)(uintptr_t)argument;
    if (!t || (t->length && !t->data))
      return -EFAULT;
    uint32_t length = t->length;
    int rc = backend->transfer(file->device, t->endpoint, t->data, &length,
                               t->timeout, EOM_USB_TRANSFER_BULK);
    if (rc == 0 && length > t->length)
      return -EOVERFLOW;
    return rc < 0 ? rc : (long)length;
  }
  case USBDEVFS_RESETEP:
  case USBDEVFS_CLEAR_HALT: {
    unsigned *endpoint = (void *)(uintptr_t)argument;
    if (!endpoint)
      return -EFAULT;
    int rc = backend->clear_halt(file->device, *endpoint);
    return rc < 0 ? rc : 0;
  }
  case USBDEVFS_SETINTERFACE: {
    struct usbdevfs_setinterface *s = (void *)(uintptr_t)argument;
    if (!s)
      return -EFAULT;
    int rc = backend->set_interface(file->device, s->interface_number,
                                    s->alternate);
    return rc < 0 ? rc : 0;
  }
  case USBDEVFS_SETCONFIGURATION: {
    unsigned *configuration = (void *)(uintptr_t)argument;
    if (!configuration)
      return -EFAULT;
    int rc = backend->set_configuration(file->device, *configuration);
    return rc < 0 ? rc : 0;
  }
  case USBDEVFS_CLAIMINTERFACE:
  case USBDEVFS_RELEASEINTERFACE: {
    unsigned *interface_number = (void *)(uintptr_t)argument;
    if (!interface_number)
      return -EFAULT;
    int rc = request == USBDEVFS_CLAIMINTERFACE
                 ? backend->claim(file->device, *interface_number)
                 : backend->release(file->device, *interface_number);
    return rc < 0 ? rc : 0;
  }
  case USBDEVFS_CONNECTINFO: {
    struct usbdevfs_connectinfo *info = (void *)(uintptr_t)argument;
    if (!info)
      return -EFAULT;
    info->device_number = file->info.address;
    info->slow = file->info.speed == 1;
    return 0;
  }
  case USBDEVFS_GET_SPEED:
    return file->info.speed;
  case USBDEVFS_GET_CAPABILITIES: {
    uint32_t *caps = (void *)(uintptr_t)argument;
    if (!caps)
      return -EFAULT;
    *caps = 0;
    return 0;
  }
  case USBDEVFS_GETDRIVER:
    return -ENODATA;
  case USBDEVFS_RESET: {
    int rc = backend->reset(file->device);
    return rc < 0 ? rc : 0;
  }
  case USBDEVFS_SUBMITURB:
    return submit_urb(file, (void *)(uintptr_t)argument);
  case USBDEVFS_DISCARDURB:
    return discard_urb(file, (void *)(uintptr_t)argument);
  case USBDEVFS_REAPURB:
  case USBDEVFS_REAPURBNDELAY:
    return reap_urb(file, fd, (void **)(uintptr_t)argument,
                    request == USBDEVFS_REAPURBNDELAY);
  default:
    return -ENOTTY;
  }
}

long eom_usb_ioctl(int fd, unsigned long request, unsigned long argument) {
  usb_open_file *file = usb_file_for_fd(fd);
  if (!file)
    return -EBADF;
  long result = usb_ioctl_file(fd, file, request, argument);
  usb_file_release(file);
  return result;
}
