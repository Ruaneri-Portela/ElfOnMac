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

int eom_gamepad_host_start(void) { return 0; }

int main(void) {
  assert(setenv("EOM_GAMEPAD_ENABLED", "1", 1) == 0);
  assert(eom_gamepad_initialize() == 0);
  int index = eom_gamepad_backend_add(42, "Regression Controller", 0x1234,
                                      0xabcd);
  assert(index == 0);
  assert(eom_gamepad_path("/dev/input/event0"));
  assert(!eom_gamepad_path("/dev/input/event0/extra"));

  char *data = NULL;
  size_t length = 0;
  int is_dir = 0;
  assert(eom_gamepad_virtual_generate("/dev/input", &data, &length,
                                      &is_dir) == 0);
  assert(is_dir && length == 7 && !memcmp(data, "event0\n", 7));
  free(data);

  linux_stat_t st;
  assert(eom_gamepad_virtual_stat("/dev/input/event0", &st) == 1);
  assert((st.mode & 0170000) == 0020000);
  assert(st.rdev == (((uint64_t)13 << 8) | 64));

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

  eom_gamepad_backend_event(42, 1, 0x130, 1, 0, 1);
  test_input_event event;
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 1 && event.code == 0x130 && event.value == 1);
  assert(read(fd, &event, sizeof(event)) == sizeof(event));
  assert(event.type == 0 && event.code == 0);

  int duplicate = dup(fd);
  assert(duplicate >= 0);
  eom_gamepad_dup_fd(fd, duplicate);
  assert(eom_gamepad_is_fd(duplicate));
  eom_gamepad_close_fd(fd);
  close(fd);
  assert(eom_gamepad_is_fd(duplicate));
  eom_gamepad_backend_remove(42);
  assert(eom_gamepad_virtual_stat("/dev/input/event0", &st) == -1 &&
         errno == ENOENT);
  eom_gamepad_close_fd(duplicate);
  close(duplicate);
  puts("gamepad input regression: ok");
  return 0;
}
