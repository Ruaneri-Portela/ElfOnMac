#define _GNU_SOURCE
#include "eom/gamepad.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define EOM_GAMEPAD_FD_MAX 8192
#define EOM_GAMEPAD_STREAM_MAX 128
#define LINUX_O_NONBLOCK 0x800
#define LINUX_O_CLOEXEC 0x80000
#define JS_EVENT_BUTTON 0x01
#define JS_EVENT_AXIS 0x02
#define JS_EVENT_INIT 0x80
#define JS_AXIS_COUNT 8
#define JS_BUTTON_COUNT 15

enum {
  EV_SYN = 0,
  EV_KEY = 1,
  EV_ABS = 3,
  SYN_REPORT = 0,
  BTN_SOUTH = 0x130,
  BTN_THUMBR = 0x13e,
  KEY_UP = 103,
  KEY_RIGHT = 106,
  KEY_DOWN = 108,
  KEY_LEFT = 105,
  ABS_X = 0,
  ABS_RZ = 5,
  ABS_HAT0X = 16,
  ABS_HAT0Y = 17
};

typedef struct {
  int32_t value;
  int32_t minimum;
  int32_t maximum;
  int32_t fuzz;
  int32_t flat;
  int32_t resolution;
} linux_input_absinfo;

typedef struct {
  int64_t seconds;
  int64_t microseconds;
  uint16_t type;
  uint16_t code;
  int32_t value;
} linux_input_event;

typedef struct {
  uint32_t time;
  int16_t value;
  uint8_t type;
  uint8_t number;
} linux_js_event;

typedef struct {
  uint64_t key;
  char name[EOM_GAMEPAD_NAME_MAX];
  uint16_t vendor;
  uint16_t product;
  uint32_t supported_types;
  unsigned char supported_keys[64];
  unsigned char pressed_keys[64];
  unsigned char supported_abs[8];
  linux_input_absinfo abs[64];
  int active;
  int used;
} gamepad_device;

typedef struct {
  int writer;
  unsigned device_index;
  unsigned refs;
  int joystick;
  int active;
} gamepad_stream;

static pthread_mutex_t g_gamepad_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_gamepad_ready = PTHREAD_COND_INITIALIZER;
static gamepad_device g_devices[EOM_GAMEPAD_MAX];
static gamepad_stream g_streams[EOM_GAMEPAD_STREAM_MAX];
static unsigned short g_fd_stream[EOM_GAMEPAD_FD_MAX];
static int g_init_state;
static int g_init_error;

static int gamepad_parse_index(const char *path, const char *prefix,
                               unsigned *index) {
  size_t prefix_len = strlen(prefix);
  if (!path || strncmp(path, prefix, prefix_len))
    return 0;
  const char *digits = path + prefix_len;
  if (!*digits)
    return 0;
  unsigned value = 0;
  for (const unsigned char *p = (const unsigned char *)digits; *p; ++p) {
    if (*p < '0' || *p > '9' || value > 100000)
      return 0;
    value = value * 10 + (unsigned)(*p - '0');
  }
  if (index)
    *index = value;
  return 1;
}

static int gamepad_parse_path(const char *path, unsigned *index) {
  return gamepad_parse_index(path, "/dev/input/event", index);
}

static int joystick_parse_path(const char *path, unsigned *index) {
  return gamepad_parse_index(path, "/dev/input/js", index);
}

static const unsigned joystick_axis_codes[JS_AXIS_COUNT] = {
    ABS_X, 1, 2, 5, 3, 4, ABS_HAT0X, ABS_HAT0Y};

static int joystick_axis_number(unsigned code) {
  for (int i = 0; i < JS_AXIS_COUNT; ++i)
    if (joystick_axis_codes[i] == code)
      return i;
  return -1;
}

static int16_t joystick_axis_value(const gamepad_device *device, unsigned axis, int value) {
  unsigned code = joystick_axis_codes[axis];
  int minimum = device->abs[code].minimum;
  int maximum = device->abs[code].maximum;
  if (maximum <= minimum)
    return 0;
  if (value < minimum)
    value = minimum;
  else if (value > maximum)
    value = maximum;
  int64_t normalized = ((int64_t)value - minimum) * 65534 / ((int64_t)maximum - minimum) - 32767;
  return (int16_t)normalized;
}

static void write_joystick_event_locked(unsigned index, unsigned type,
                                        unsigned number, int value,
                                        int initial) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now))
    return;
  if (type == JS_EVENT_AXIS && number < JS_AXIS_COUNT)
    value = joystick_axis_value(&g_devices[index], number, value);
  linux_js_event event = {
      .time = (uint32_t)((uint64_t)now.tv_sec * 1000 +
                         (uint64_t)now.tv_nsec / 1000000),
      .value = (int16_t)(value < INT16_MIN ? INT16_MIN
                          : value > INT16_MAX ? INT16_MAX : value),
      .type = (uint8_t)(type | (initial ? JS_EVENT_INIT : 0)),
      .number = (uint8_t)number,
  };
  for (size_t i = 0; i < EOM_GAMEPAD_STREAM_MAX; ++i) {
    gamepad_stream *stream = &g_streams[i];
    if (stream->active && stream->joystick &&
        stream->device_index == index && stream->writer >= 0)
      (void)write(stream->writer, &event, sizeof(event));
  }
}

static void joystick_initial_events_locked(unsigned index) {
  const gamepad_device *device = &g_devices[index];
  for (unsigned axis = 0; axis < JS_AXIS_COUNT; ++axis)
    write_joystick_event_locked(index, JS_EVENT_AXIS, axis,
                                device->abs[joystick_axis_codes[axis]].value, 1);
  for (unsigned button = 0; button < JS_BUTTON_COUNT; ++button) {
    unsigned code = BTN_SOUTH + button;
    int pressed = (device->pressed_keys[code / 8] >> (code % 8)) & 1;
    write_joystick_event_locked(index, JS_EVENT_BUTTON, button, pressed, 1);
  }
}

int eom_gamepad_path(const char *path) {
  return getenv("EOM_GAMEPAD_ENABLED") &&
         (gamepad_parse_path(path, NULL) || joystick_parse_path(path, NULL));
}

int eom_gamepad_initialize(void) {
  if (!getenv("EOM_GAMEPAD_ENABLED"))
    return 0;
  pthread_mutex_lock(&g_gamepad_lock);
  while (g_init_state == 1)
    pthread_cond_wait(&g_gamepad_ready, &g_gamepad_lock);
  if (g_init_state == 2) {
    pthread_mutex_unlock(&g_gamepad_lock);
    return 0;
  }
  if (g_init_state == -1) {
    int error = g_init_error;
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = error;
    return -1;
  }
  g_init_state = 1;
  pthread_mutex_unlock(&g_gamepad_lock);

  int rc = eom_gamepad_host_start();
  pthread_mutex_lock(&g_gamepad_lock);
  g_init_state = rc == 0 ? 2 : -1;
  g_init_error = rc < 0 ? -rc : EIO;
  pthread_cond_broadcast(&g_gamepad_ready);
  pthread_mutex_unlock(&g_gamepad_lock);
  if (rc < 0) {
    errno = -rc;
    return -1;
  }
  return 0;
}

static int active_device(unsigned index) {
  return index < EOM_GAMEPAD_MAX && g_devices[index].used &&
         g_devices[index].active;
}

static void set_bit(unsigned char *bits, size_t length, unsigned bit) {
  if (bit < length * 8)
    bits[bit / 8] |= (unsigned char)(1u << (bit % 8));
}

static void device_stat(unsigned index, int joystick, linux_stat_t *st) {
  memset(st, 0, sizeof(*st));
  st->ino = index + 1;
  st->mode = 0020000 | 0660;
  st->nlink = 1;
  st->rdev = ((uint64_t)13 << 8) | (joystick ? index : 64 + index);
  st->blksize = 4096;
}

static int virtual_stat_locked(const char *path, linux_stat_t *st) {
  if (!strcmp(path, "/dev/input")) {
    memset(st, 0, sizeof(*st));
    st->ino = 1;
    st->mode = 0040000 | 0555;
    st->nlink = 2;
    st->blksize = 4096;
    return 1;
  }
  unsigned index;
  int joystick = joystick_parse_path(path, &index);
  if (!joystick && !gamepad_parse_path(path, &index))
    return 0;
  if (!active_device(index)) {
    errno = ENOENT;
    return -1;
  }
  device_stat(index, joystick, st);
  return 1;
}

int eom_gamepad_virtual_stat(const char *path, linux_stat_t *st) {
  if (!path || !getenv("EOM_GAMEPAD_ENABLED") ||
      (strcmp(path, "/dev/input") && !gamepad_parse_path(path, NULL) &&
       !joystick_parse_path(path, NULL)))
    return 0;
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  if (eom_gamepad_initialize() < 0)
    return -1;
  pthread_mutex_lock(&g_gamepad_lock);
  int result = virtual_stat_locked(path, st);
  pthread_mutex_unlock(&g_gamepad_lock);
  return result;
}

int eom_gamepad_virtual_generate(const char *path, char **data, size_t *length,
                                 int *is_dir) {
  if (!path || strcmp(path, "/dev/input") || !data || !length || !is_dir ||
      !getenv("EOM_GAMEPAD_ENABLED"))
    return -1;
  if (eom_gamepad_initialize() < 0)
    return -1;
  char list[EOM_GAMEPAD_MAX * 40 + 1];
  size_t used = 0;
  pthread_mutex_lock(&g_gamepad_lock);
  for (unsigned i = 0; i < EOM_GAMEPAD_MAX; ++i) {
    if (active_device(i)) {
      used += (size_t)snprintf(list + used, sizeof(list) - used, "event%u\n", i);
      used += (size_t)snprintf(list + used, sizeof(list) - used, "js%u\n", i);
    }
  }
  pthread_mutex_unlock(&g_gamepad_lock);
  *data = strndup(list, used);
  if (!*data)
    return -1;
  *length = used;
  *is_dir = 1;
  return 0;
}

static unsigned short stream_for_fd(int fd) {
  return fd >= 0 && fd < EOM_GAMEPAD_FD_MAX ? g_fd_stream[fd] : 0;
}

int eom_gamepad_is_fd(int fd) {
  if (fd < 0 || fd >= EOM_GAMEPAD_FD_MAX)
    return 0;
  pthread_mutex_lock(&g_gamepad_lock);
  int result = stream_for_fd(fd) != 0;
  pthread_mutex_unlock(&g_gamepad_lock);
  return result;
}

int eom_gamepad_open(const char *path, int flags) {
  unsigned index;
  int joystick = joystick_parse_path(path, &index);
  if (!eom_gamepad_path(path) ||
      (!joystick && !gamepad_parse_path(path, &index)))
    return -1;
  if ((flags & 3) != 0) {
    errno = EACCES;
    return -1;
  }
  if (eom_gamepad_initialize() < 0)
    return -1;

  pthread_mutex_lock(&g_gamepad_lock);
  if (!active_device(index)) {
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = ENOENT;
    return -1;
  }
  int slot = -1;
  for (int i = 0; i < EOM_GAMEPAD_STREAM_MAX; ++i)
    if (!g_streams[i].active) {
      slot = i;
      break;
    }
  if (slot < 0) {
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = EMFILE;
    return -1;
  }
  int fds[2];
  if (pipe(fds) < 0) {
    pthread_mutex_unlock(&g_gamepad_lock);
    return -1;
  }
  int fd_flags = fcntl(fds[0], F_GETFD);
  int write_flags = fcntl(fds[1], F_GETFD);
  if (fd_flags < 0 || write_flags < 0 ||
      ((flags & LINUX_O_CLOEXEC) &&
       fcntl(fds[0], F_SETFD, fd_flags | FD_CLOEXEC) < 0) ||
      fcntl(fds[1], F_SETFD, write_flags | FD_CLOEXEC) < 0 ||
      fcntl(fds[1], F_SETFL, O_NONBLOCK) < 0 ||
      ((flags & LINUX_O_NONBLOCK) &&
       fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0)) {
    int error = errno;
    close(fds[0]);
    close(fds[1]);
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = error;
    return -1;
  }
  if (fds[0] >= EOM_GAMEPAD_FD_MAX) {
    close(fds[0]);
    close(fds[1]);
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = EMFILE;
    return -1;
  }
  g_streams[slot] = (gamepad_stream){
      .writer = fds[1], .device_index = index, .refs = 1,
      .joystick = joystick, .active = 1};
  g_fd_stream[fds[0]] = (unsigned short)(slot + 1);
  if (joystick)
    joystick_initial_events_locked(index);
  pthread_mutex_unlock(&g_gamepad_lock);
  return fds[0];
}

static void release_stream_fd(int fd) {
  unsigned short stream_id = stream_for_fd(fd);
  if (!stream_id)
    return;
  g_fd_stream[fd] = 0;
  gamepad_stream *stream = &g_streams[stream_id - 1];
  if (stream->refs)
    stream->refs--;
  if (!stream->refs) {
    if (stream->writer >= 0)
      close(stream->writer);
    memset(stream, 0, sizeof(*stream));
    stream->writer = -1;
  }
}

void eom_gamepad_dup_fd(int oldfd, int newfd) {
  if (newfd < 0 || newfd >= EOM_GAMEPAD_FD_MAX || newfd == oldfd)
    return;
  pthread_mutex_lock(&g_gamepad_lock);
  release_stream_fd(newfd);
  unsigned short source = stream_for_fd(oldfd);
  if (source) {
    g_fd_stream[newfd] = source;
    g_streams[source - 1].refs++;
  }
  pthread_mutex_unlock(&g_gamepad_lock);
}

void eom_gamepad_close_fd(int fd) {
  if (fd < 0 || fd >= EOM_GAMEPAD_FD_MAX)
    return;
  pthread_mutex_lock(&g_gamepad_lock);
  release_stream_fd(fd);
  pthread_mutex_unlock(&g_gamepad_lock);
}

int eom_gamepad_fstat(int fd, linux_stat_t *st) {
  if (!st) {
    errno = EFAULT;
    return -1;
  }
  if (fd < 0 || fd >= EOM_GAMEPAD_FD_MAX)
    return 0;
  pthread_mutex_lock(&g_gamepad_lock);
  unsigned short stream_id = stream_for_fd(fd);
  if (!stream_id) {
    pthread_mutex_unlock(&g_gamepad_lock);
    return 0;
  }
  gamepad_stream *stream = &g_streams[stream_id - 1];
  device_stat(stream->device_index, stream->joystick, st);
  pthread_mutex_unlock(&g_gamepad_lock);
  return 1;
}

static void write_event_locked(unsigned index, unsigned type, unsigned code,
                               int value) {
  linux_input_event event;
  struct timeval now;
  gettimeofday(&now, NULL);
  event.seconds = now.tv_sec;
  event.microseconds = now.tv_usec;
  event.type = (uint16_t)type;
  event.code = (uint16_t)code;
  event.value = value;
  for (size_t i = 0; i < EOM_GAMEPAD_STREAM_MAX; ++i) {
    gamepad_stream *stream = &g_streams[i];
    if (stream->active && !stream->joystick &&
        stream->device_index == index && stream->writer >= 0)
      (void)write(stream->writer, &event, sizeof(event));
  }
}

static int device_by_key(uint64_t key) {
  for (int i = 0; i < EOM_GAMEPAD_MAX; ++i)
    if (g_devices[i].used && g_devices[i].key == key)
      return i;
  return -1;
}

int eom_gamepad_backend_add(uint64_t key, const char *name, uint16_t vendor,
                            uint16_t product) {
  if (!name) {
    errno = EINVAL;
    return -1;
  }
  pthread_mutex_lock(&g_gamepad_lock);
  int index = device_by_key(key);
  if (index < 0) {
    for (int i = 0; i < EOM_GAMEPAD_MAX; ++i)
      if (!g_devices[i].used) {
        index = i;
        break;
      }
  }
  if (index < 0) {
    pthread_mutex_unlock(&g_gamepad_lock);
    errno = ENOSPC;
    return -1;
  }
  gamepad_device *device = &g_devices[index];
  memset(device, 0, sizeof(*device));
  device->key = key;
  device->vendor = vendor;
  device->product = product;
  device->active = 1;
  device->used = 1;
  snprintf(device->name, sizeof(device->name), "%s", name);
  device->supported_types = (1u << EV_SYN) | (1u << EV_KEY) | (1u << EV_ABS);
  for (unsigned key_code = BTN_SOUTH; key_code <= BTN_THUMBR; ++key_code)
    set_bit(device->supported_keys, sizeof(device->supported_keys), key_code);
  set_bit(device->supported_keys, sizeof(device->supported_keys), KEY_UP);
  set_bit(device->supported_keys, sizeof(device->supported_keys), KEY_DOWN);
  set_bit(device->supported_keys, sizeof(device->supported_keys), KEY_LEFT);
  set_bit(device->supported_keys, sizeof(device->supported_keys), KEY_RIGHT);
  for (unsigned axis = ABS_X; axis <= ABS_RZ; ++axis)
    set_bit(device->supported_abs, sizeof(device->supported_abs), axis);
  set_bit(device->supported_abs, sizeof(device->supported_abs), ABS_HAT0X);
  set_bit(device->supported_abs, sizeof(device->supported_abs), ABS_HAT0Y);
  for (unsigned axis = 0; axis < 64; ++axis) {
    device->abs[axis].minimum = -32768;
    device->abs[axis].maximum = 32767;
  }
  device->abs[ABS_HAT0X].minimum = -1;
  device->abs[ABS_HAT0X].maximum = 1;
  device->abs[ABS_HAT0Y].minimum = -1;
  device->abs[ABS_HAT0Y].maximum = 1;
  pthread_mutex_unlock(&g_gamepad_lock);
  return index;
}

void eom_gamepad_backend_remove(uint64_t key) {
  pthread_mutex_lock(&g_gamepad_lock);
  int index = device_by_key(key);
  if (index >= 0) {
    g_devices[index].active = 0;
    for (size_t i = 0; i < EOM_GAMEPAD_STREAM_MAX; ++i) {
      gamepad_stream *stream = &g_streams[i];
      if (stream->active && stream->device_index == (unsigned)index &&
          stream->writer >= 0) {
        close(stream->writer);
        stream->writer = -1;
      }
    }
  }
  pthread_mutex_unlock(&g_gamepad_lock);
}

void eom_gamepad_backend_event(uint64_t key, unsigned type, unsigned code,
                               int value, int minimum, int maximum) {
  pthread_mutex_lock(&g_gamepad_lock);
  int index = device_by_key(key);
  if (index < 0 || !g_devices[index].active) {
    pthread_mutex_unlock(&g_gamepad_lock);
    return;
  }
  gamepad_device *device = &g_devices[index];
  if (type == EV_KEY) {
    if (value)
      set_bit(device->pressed_keys, sizeof(device->pressed_keys), code);
    else if (code < sizeof(device->pressed_keys) * 8)
      device->pressed_keys[code / 8] &= (unsigned char)~(1u << (code % 8));
  } else if (type == EV_ABS && code < 64) {
    device->abs[code].value = value;
    device->abs[code].minimum = minimum;
    device->abs[code].maximum = maximum;
  }
  write_event_locked((unsigned)index, type, code, value);
  write_event_locked((unsigned)index, EV_SYN, SYN_REPORT, 0);
  if (type == EV_KEY && code >= BTN_SOUTH &&
      code < BTN_SOUTH + JS_BUTTON_COUNT)
    write_joystick_event_locked((unsigned)index, JS_EVENT_BUTTON,
                                code - BTN_SOUTH, value, 0);
  else if (type == EV_ABS) {
    int axis = joystick_axis_number(code);
    if (axis >= 0)
      write_joystick_event_locked((unsigned)index, JS_EVENT_AXIS,
                                  (unsigned)axis, value, 0);
  }
  pthread_mutex_unlock(&g_gamepad_lock);
}

static int ioctl_bitset(gamepad_device *device, unsigned type,
                        unsigned char *out, size_t size) {
  memset(out, 0, size);
  if (type == 0) {
    for (unsigned ev = 0; ev < 32; ++ev)
      if (device->supported_types & (1u << ev))
        set_bit(out, size, ev);
    return 0;
  }
  if (type == EV_KEY) {
    size_t n = size < sizeof(device->supported_keys)
                   ? size : sizeof(device->supported_keys);
    memcpy(out, device->supported_keys, n);
    return 0;
  }
  if (type == EV_ABS) {
    size_t n = size < sizeof(device->supported_abs)
                   ? size : sizeof(device->supported_abs);
    memcpy(out, device->supported_abs, n);
    return 0;
  }
  return 0;
}

long eom_gamepad_ioctl(int fd, unsigned long request, unsigned long argument) {
  if (fd < 0 || fd >= EOM_GAMEPAD_FD_MAX)
    return -2;
  pthread_mutex_lock(&g_gamepad_lock);
  unsigned short stream_id = stream_for_fd(fd);
  if (!stream_id) {
    pthread_mutex_unlock(&g_gamepad_lock);
    return -2;
  }
  gamepad_device *device =
      &g_devices[g_streams[stream_id - 1].device_index];
  uint32_t req = (uint32_t)request;
  unsigned ioctl_type = (req >> 8) & 0xff;
  unsigned nr = req & 0xff;
  size_t size = (req >> 16) & 0x3fff;
  void *out = (void *)(uintptr_t)argument;
  if (ioctl_type == 'j') {
    if (!g_streams[stream_id - 1].joystick) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -ENOTTY;
    }
    if (nr == 0x01 || nr == 0x11 || nr == 0x12) {
      if (!out || size < (nr == 0x01 ? sizeof(int) : sizeof(uint8_t))) {
        pthread_mutex_unlock(&g_gamepad_lock);
        return -EFAULT;
      }
      if (nr == 0x01)
        *(int *)out = 0x020100;
      else
        *(uint8_t *)out = nr == 0x11 ? JS_AXIS_COUNT : JS_BUTTON_COUNT;
    } else if (nr == 0x13) {
      if (!out || !size) {
        pthread_mutex_unlock(&g_gamepad_lock);
        return -EFAULT;
      }
      size_t n = strnlen(device->name, sizeof(device->name));
      if (n >= size)
        n = size - 1;
      memcpy(out, device->name, n);
      ((char *)out)[n] = '\0';
      if (n + 1 < size)
        memset((char *)out + n + 1, 0, size - n - 1);
    } else if (nr == 0x32 || nr == 0x34) {
      if (!out || !size) {
        pthread_mutex_unlock(&g_gamepad_lock);
        return -EFAULT;
      }
      memset(out, 0, size);
      if (nr == 0x32) {
        size_t n = size < JS_AXIS_COUNT ? size : JS_AXIS_COUNT;
        for (size_t i = 0; i < n; ++i)
          ((uint8_t *)out)[i] = (uint8_t)joystick_axis_codes[i];
      } else {
        size_t n = size / sizeof(uint16_t);
        if (n > JS_BUTTON_COUNT)
          n = JS_BUTTON_COUNT;
        for (size_t i = 0; i < n; ++i)
          ((uint16_t *)out)[i] = (uint16_t)(BTN_SOUTH + i);
      }
    } else {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -ENOTTY;
    }
    pthread_mutex_unlock(&g_gamepad_lock);
    return 0;
  }
  if (ioctl_type != 'E') {
    pthread_mutex_unlock(&g_gamepad_lock);
    return -ENOTTY;
  }
  if (nr == 0x01) {
    if (!out || size < sizeof(int)) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    *(int *)out = 0x010001;
  } else if (nr == 0x02) {
    struct input_id {
      uint16_t bustype, vendor, product, version;
    } id = {.bustype = 3, .vendor = device->vendor,
            .product = device->product, .version = 1};
    if (!out || size < sizeof(id)) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    memcpy(out, &id, sizeof(id));
  } else if (nr == 0x06) {
    if (!out || !size) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    size_t n = strnlen(device->name, sizeof(device->name));
    if (n >= size)
      n = size - 1;
    memcpy(out, device->name, n);
    ((char *)out)[n] = '\0';
    if (n + 1 < size)
      memset((char *)out + n + 1, 0, size - n - 1);
  } else if (nr == 0x18) {
    if (!out || !size) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    size_t n = size < sizeof(device->pressed_keys)
                   ? size : sizeof(device->pressed_keys);
    memset(out, 0, size);
    memcpy(out, device->pressed_keys, n);
  } else if (nr >= 0x20 && nr <= 0x3f) {
    if (!out || !size) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    ioctl_bitset(device, nr - 0x20, out, size);
  } else if (nr >= 0x40 && nr < 0x80) {
    unsigned axis = nr - 0x40;
    if (!out || size < sizeof(linux_input_absinfo) || axis >= 64) {
      pthread_mutex_unlock(&g_gamepad_lock);
      return -EFAULT;
    }
    memcpy(out, &device->abs[axis], sizeof(linux_input_absinfo));
  } else {
    pthread_mutex_unlock(&g_gamepad_lock);
    return -ENOTTY;
  }
  pthread_mutex_unlock(&g_gamepad_lock);
  return 0;
}
