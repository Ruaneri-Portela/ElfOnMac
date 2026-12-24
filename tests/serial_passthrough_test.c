#include "eom/serial.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LINUX_O_NONBLOCK 0x800
#define LINUX_O_APPEND 0x400

static int fail_enumerate(
    char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP], size_t capacity,
    size_t *count) {
  (void)paths;
  (void)capacity;
  (void)count;
  return -EIO;
}

static int fake_enumerate(
    char paths[EOM_SERIAL_DEVICE_MAX][EOM_SERIAL_PATH_CAP], size_t capacity,
    size_t *count) {
  assert(capacity >= 2);
  snprintf(paths[0], EOM_SERIAL_PATH_CAP, "/dev/null");
  snprintf(paths[1], EOM_SERIAL_PATH_CAP, "/dev/cu.usbmodem-test");
  *count = 2;
  return 0;
}

int main(void) {
  unsetenv("EOM_SERIAL_ENABLED");
  assert(!eom_serial_path("/dev/ttyUSB0"));
  assert(eom_serial_install_enumerator(fail_enumerate) == 0);
  assert(setenv("EOM_SERIAL_ENABLED", "1", 1) == 0);
  errno = 0;
  assert(eom_serial_warm() == -1 && errno == EIO);
  assert(eom_serial_install_enumerator(fake_enumerate) == 0);

  unsigned major = 0, minor = 0;
  assert(eom_serial_guest_index("/dev/ttyUSB0", &major, &minor));
  assert(major == 188 && minor == 0);
  assert(eom_serial_guest_index("/dev/ttyACM0", &major, &minor));
  assert(major == 166 && minor == 0);
  assert(!eom_serial_guest_index("/dev/ttyUSB0junk", NULL, NULL));

  linux_stat_t st;
  assert(eom_serial_stat("/dev/ttyUSB0", &st) == 1);
  assert((st.mode & 0170000) == 0020000);
  assert(st.rdev == (((uint64_t)188 << 8) | 0));
  assert(eom_serial_stat("/dev/ttyACM0", &st) == 1);
  assert(st.rdev == (((uint64_t)166 << 8) | 0));
  char device_name[32];
  assert(eom_serial_device_name(0, device_name, sizeof(device_name)) == 1);
  assert(!strcmp(device_name, "ttyUSB0"));
  assert(eom_serial_device_name(1, device_name, sizeof(device_name)) == 1);
  assert(!strcmp(device_name, "ttyACM0"));
  assert(eom_serial_device_name(2, device_name, sizeof(device_name)) == 0);

  int fd = eom_serial_open("/dev/ttyUSB0", O_RDWR | LINUX_O_NONBLOCK | LINUX_O_APPEND);
  assert(fd >= 0);
  assert(eom_serial_is_fd(fd));
  int host_flags = fcntl(fd, F_GETFL);
  assert(host_flags & O_NONBLOCK);
  assert(host_flags & O_APPEND);
  assert(eom_serial_fstat(fd, &st) == 1);
  assert(st.rdev == (((uint64_t)188 << 8) | 0));
  assert(eom_serial_fcntl(fd, 3, 0) ==
         (O_RDWR | LINUX_O_NONBLOCK | LINUX_O_APPEND));
  assert(eom_serial_fcntl(fd, 4, O_RDWR) == 0);
  assert(eom_serial_fcntl(fd, 3, 0) == O_RDWR);
  assert(!(fcntl(fd, F_GETFL) & (O_NONBLOCK | O_APPEND)));
  int duplicate = dup(fd);
  assert(duplicate >= 0);
  eom_serial_dup_fd(fd, duplicate);
  assert(eom_serial_is_fd(duplicate));
  assert(eom_serial_fstat(duplicate, &st) == 1);
  assert(eom_serial_fcntl(duplicate, 3, 0) == O_RDWR);
  eom_serial_close_fd(fd);
  assert(!eom_serial_is_fd(fd));
  close(fd);
  eom_serial_close_fd(duplicate);
  assert(!eom_serial_is_fd(duplicate));
  close(duplicate);

  errno = 0;
  assert(eom_serial_open("/dev/ttyUSB1", O_RDONLY) == -1 && errno == ENOENT);
  puts("serial passthrough regression: ok");
  return 0;
}
