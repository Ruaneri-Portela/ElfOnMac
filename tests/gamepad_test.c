#include "eom/gamepad.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LINUX_IOC_READ 0x80000000u
#define LINUX_IOR(type, nr, size) \
  (LINUX_IOC_READ | ((uint32_t)(size) << 16) | ((uint32_t)(type) << 8) | (nr))

typedef struct {
  int64_t seconds;
  int64_t microseconds;
  uint16_t type;
  uint16_t code;
  int32_t value;
} test_input_event;

typedef struct {
  uint16_t bustype, vendor, product, version;
} test_input_id;

typedef struct {
  uint32_t time;
  int16_t value;
  uint8_t type;
  uint8_t number;
} test_js_event;

int eom_gamepad_host_start(void) { return 0; }

int main(void) {
  assert(setenv("EOM_GAMEPAD_ENABLED", "1", 1) == 0);
  assert(eom_gamepad_initialize() == 0);
  int index = eom_gamepad_backend_add(42, "Regression Controller", 0x1234,
                                      0xabcd);
  assert(index == 0);
  assert(eom_gamepad_path("/dev/input/event0"));
  assert(eom_gamepad_path("/dev/input/js0"));
  assert(!eom_gamepad_path("/dev/input/event0/extra"));

  char *data = NULL;
  size_t length = 0;
  int is_dir = 0;
  assert(eom_gamepad_virtual_generate("/dev/input", &data, &length,
                                      &is_dir) == 0);
  assert(is_dir && length == 11 && !memcmp(data, "event0\njs0\n", 11));
  free(data);

  linux_stat_t st;
  assert(eom_gamepad_virtual_stat("/dev/input/event0", &st) == 1);
  assert((st.mode & 0170000) == 0020000);
  assert(st.rdev == (((uint64_t)13 << 8) | 64));
  assert(eom_gamepad_virtual_stat("/dev/input/js0", &st) == 1);
  assert(st.rdev == ((uint64_t)13 << 8));

  int fd = eom_gamepad_open("/dev/input/event0", O_RDONLY);
  assert(fd >= 0 && eom_gamepad_is_fd(fd));
  assert(eom_gamepad_fstat(fd, &st) == 1 && st.ino == 1);

  char name[32] = {0};
  assert(eom_gamepad_ioctl(fd, LINUX_IOR('E', 0x06, sizeof(name)),
                           (unsigned long)(uintptr_t)name) == 0);
  assert(!strcmp(name, "Regression Controller"));
  test_input_id id = {0};
  assert(eom_gamepad_ioctl(fd, LINUX_IOR('E', 0x02, sizeof(id)),
                           (unsigned long)(uintptr_t)&id) == 0);
  assert(id.bustype == 3 && id.vendor == 0x1234 && id.product == 0xabcd);

  int jsfd = eom_gamepad_open("/dev/input/js0", O_RDONLY);
  assert(jsfd >= 0 && eom_gamepad_is_fd(jsfd));
  assert(eom_gamepad_fstat(jsfd, &st) == 1);
  assert(st.rdev == ((uint64_t)13 << 8));

  int version = 0;
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x01, sizeof(version)),
                           (unsigned long)(uintptr_t)&version) == 0);
  assert(version == 0x020100);
  uint8_t axes = 0, buttons = 0;
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x11, sizeof(axes)),
                           (unsigned long)(uintptr_t)&axes) == 0);
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x12, sizeof(buttons)),
                           (unsigned long)(uintptr_t)&buttons) == 0);
  assert(axes == 8 && buttons == 15);
  char js_name[32] = {0};
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x13, sizeof(js_name)),
                           (unsigned long)(uintptr_t)js_name) == 0);
  assert(!strcmp(js_name, "Regression Controller"));
  uint8_t axis_map[8] = {0};
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x32, sizeof(axis_map)),
                           (unsigned long)(uintptr_t)axis_map) == 0);
  assert(axis_map[0] == 0 && axis_map[6] == 16 && axis_map[7] == 17);
  uint16_t button_map[15] = {0};
  assert(eom_gamepad_ioctl(jsfd, LINUX_IOR('j', 0x34, sizeof(button_map)),
                           (unsigned long)(uintptr_t)button_map) == 0);
  assert(button_map[0] == 0x130 && button_map[14] == 0x13e);

  test_js_event js_event;
  for (int i = 0; i < axes + buttons; ++i) {
    assert(read(jsfd, &js_event, sizeof(js_event)) == sizeof(js_event));
    if (i == 0)
      assert(js_event.type == (0x02 | 0x80) && js_event.number == 0);
  }

  eom_gamepad_backend_event(42, 1, 0x130, 1, 0, 1);
  test_input_event event;
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 1 && event.code == 0x130 && event.value == 1);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 0 && event.code == 0);
  assert(read(jsfd, &js_event, sizeof(js_event)) == sizeof(js_event));
  assert(js_event.type == 0x01 && js_event.number == 0 && js_event.value == 1);

  eom_gamepad_backend_event(42, 3, 0, 100, 0, 100);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 3 && event.code == 0 && event.value == 100);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 0 && event.code == 0);
  assert(read(jsfd, &js_event, sizeof(js_event)) == sizeof(js_event));
  assert(js_event.type == 0x02 && js_event.number == 0 && js_event.value == INT16_MAX);

  eom_gamepad_backend_event(42, 3, 0, -1, -1, 1);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 3 && event.code == 0 && event.value == -1);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 0 && event.code == 0);
  assert(read(jsfd, &js_event, sizeof(js_event)) == sizeof(js_event));
  assert(js_event.type == 0x02 && js_event.number == 0 && js_event.value == -INT16_MAX);

  int duplicate = dup(fd);
  assert(duplicate >= 0);
  eom_gamepad_dup_fd(fd, duplicate);
  assert(eom_gamepad_is_fd(duplicate));
  eom_gamepad_close_fd(jsfd);
  close(jsfd);
  eom_gamepad_close_fd(fd);
  close(fd);
  assert(eom_gamepad_is_fd(duplicate));
  eom_gamepad_backend_remove(42);
  assert(eom_gamepad_virtual_stat("/dev/input/event0", &st) == -1 &&
         errno == ENOENT);
  assert(eom_gamepad_virtual_stat("/dev/input/js0", &st) == -1 &&
         errno == ENOENT);
  eom_gamepad_close_fd(duplicate);
  close(duplicate);
  puts("gamepad input regression: ok");
  return 0;
}
