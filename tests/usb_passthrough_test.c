#include "eom/linuxfs.h"
#include "eom/usb.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define USB_IOCTL(type, nr, size) \
  ((((uint32_t)(type) & 0xffu) << 8) | ((uint32_t)(nr) & 0xffu) | \
   (((uint32_t)(size) & 0x3fffu) << 16))
#define USB_IO(type, nr) USB_IOCTL(type, nr, 0)
#define USB_IOR(type, nr, size) (USB_IOCTL(type, nr, size) | 0x80000000u)
#define USB_IOW(type, nr, size) (USB_IOCTL(type, nr, size) | 0x40000000u)
#define USB_IOWR(type, nr, size) (USB_IOCTL(type, nr, size) | 0xc0000000u)

#define USBDEVFS_CONTROL USB_IOWR('U', 0, 24)
#define USBDEVFS_BULK USB_IOWR('U', 2, 24)
#define USBDEVFS_SUBMITURB USB_IOR('U', 10, 56)
#define USBDEVFS_REAPURB USB_IOW('U', 12, 8)
#define USBDEVFS_CLAIMINTERFACE USB_IOR('U', 15, 4)
#define USBDEVFS_RELEASEINTERFACE USB_IOR('U', 16, 4)
#define USBDEVFS_CONNECTINFO USB_IOW('U', 17, 8)
#define USBDEVFS_GET_CAPABILITIES USB_IOR('U', 26, 4)
#define USBDEVFS_GET_SPEED USB_IO('U', 31)

struct ctrltransfer {
  uint8_t request_type, request;
  uint16_t value, index, length;
  uint32_t timeout;
  void *data;
};

struct bulktransfer {
  unsigned endpoint, length, timeout;
  void *data;
};

struct connectinfo {
  unsigned device_number;
  unsigned char slow;
};

struct urb {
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

static unsigned close_count;
static unsigned claim_count;
static unsigned release_count;
static unsigned clear_count;
static unsigned reset_count;
static unsigned control_count;
static unsigned transfer_count;
static unsigned iso_count;
static int overreport_transfer;

static int fake_enumerate(eom_usb_device_info *devices, size_t capacity,
                          size_t *count) {
  assert(capacity >= 1);
  devices[0] = (eom_usb_device_info){
      .bus = 2,
      .address = 5,
      .vendor = 0x1234,
      .product = 0xabcd,
      .device_class = 3,
      .device_subclass = 1,
      .device_protocol = 2,
      .configuration = 1,
      .speed = 3,
      .port = 4,
      .backend_key = 42,
  };
  *count = 1;
  return 0;
}

static int fake_open(uint64_t key, void **device) {
  assert(key == 42);
  *device = (void *)(uintptr_t)key;
  return 0;
}

static void fake_close(void *device) {
  assert((uintptr_t)device == 42);
  close_count++;
}

static int fake_claim(void *device, unsigned interface_number) {
  assert((uintptr_t)device == 42 && interface_number == 3);
  claim_count++;
  return 0;
}

static int fake_release(void *device, unsigned interface_number) {
  assert((uintptr_t)device == 42 && interface_number == 3);
  release_count++;
  return 0;
}

static int fake_set_interface(void *device, unsigned interface_number,
                              unsigned alternate) {
  assert((uintptr_t)device == 42 && interface_number == 3 && alternate == 1);
  return 0;
}

static int fake_set_configuration(void *device, unsigned configuration) {
  assert((uintptr_t)device == 42 && configuration == 1);
  return 0;
}

static int fake_control(void *device, uint8_t request_type, uint8_t request,
                        uint16_t value, uint16_t index, void *data,
                        uint16_t *length, unsigned timeout_ms) {
  (void)value;
  (void)index;
  assert((uintptr_t)device == 42 && request == 7 && timeout_ms == 250);
  if (request_type & 0x80)
    memset(data, 0x5a, *length);
  control_count++;
  return 0;
}

static int fake_transfer(void *device, unsigned endpoint, void *data,
                         uint32_t *length, unsigned timeout_ms,
                         unsigned transfer_type) {
  assert((uintptr_t)device == 42 && (timeout_ms == 100 || timeout_ms == 0) &&
         transfer_type == EOM_USB_TRANSFER_BULK);
  if (endpoint & 0x80)
    memset(data, 0xa5, *length);
  if (overreport_transfer)
    (*length)++;
  transfer_count++;
  return 0;
}

static int fake_isochronous(void *device, unsigned endpoint, void *data,
                            uint32_t buffer_length, uint32_t *packet_lengths,
                            uint32_t *actual_lengths, int *packet_status,
                            unsigned packet_count) {
  (void)endpoint;
  (void)data;
  (void)buffer_length;
  assert((uintptr_t)device == 42 && packet_count == 2);
  for (unsigned i = 0; i < packet_count; ++i) {
    actual_lengths[i] = packet_lengths[i];
    packet_status[i] = 0;
  }
  iso_count++;
  return 0;
}

static int fake_clear(void *device, unsigned endpoint) {
  assert((uintptr_t)device == 42 && endpoint == 0x81);
  clear_count++;
  return 0;
}

static int fake_reset(void *device) {
  assert((uintptr_t)device == 42);
  reset_count++;
  return 0;
}

static void fake_cancel(void *device) { assert((uintptr_t)device == 42); }

static void test_virtual_views(void) {
  char *data = NULL;
  size_t length = 0;
  int is_dir = 0;
  assert(eom_usb_virtual_generate("/dev/bus/usb", &data, &length, &is_dir) == 0);
  assert(is_dir && length == 4 && !memcmp(data, "002\n", 4));
  free(data);

  assert(eom_usb_virtual_generate("/dev/bus/usb/002", &data, &length,
                                 &is_dir) == 0);
  assert(is_dir && length == 4 && !memcmp(data, "005\n", 4));
  free(data);

  assert(eom_usb_virtual_generate("/sys/bus/usb/devices", &data, &length,
                                 &is_dir) == 0);
  assert(is_dir && length == 4 && !memcmp(data, "2-4\n", 4));
  assert(!strstr(data, "usb0"));
  free(data);

  assert(eom_usb_virtual_generate("/sys/bus/usb/devices/2-4/idVendor",
                                 &data, &length, &is_dir) == 0);
  assert(!is_dir && length == 5 && !memcmp(data, "1234\n", 5));
  free(data);

  linux_stat_t st;
  assert(eom_usb_virtual_stat("/dev/bus/usb/002/005", &st) == 1);
  assert((st.mode & 0170000) == 0020000);
  assert(st.rdev == (((uint64_t)189 << 8) | 5));

  struct {
    unsigned int handle_bytes;
    int handle_type;
    unsigned char f_handle[64];
  } handle = {.handle_bytes = sizeof(handle.f_handle)};
  int mount_id = 0;
  assert(eom_usb_name_to_handle("/dev/bus/usb/002/005", &handle,
                                &mount_id) == 1);
  assert(handle.handle_type == 0x454f4d48 && mount_id == 1);
  assert(!strcmp((const char *)handle.f_handle, "/dev/bus/usb/002/005"));

  handle.handle_bytes = 1;
  errno = 0;
  assert(eom_usb_name_to_handle("/dev/bus/usb/002/005", &handle,
                                &mount_id) == -1);
  assert(errno == EOVERFLOW &&
         handle.handle_bytes == sizeof("/dev/bus/usb/002/005"));
}

static void test_usbdevfs(void) {
  int fd = eom_usb_open("/dev/bus/usb/002/005", O_RDWR);
  assert(fd >= 0 && eom_usb_is_fd(fd));

  linux_stat_t st;
  assert(eom_usb_fstat(fd, &st) == 1);
  assert((st.mode & 0170000) == 0020000 && st.ino == (((uint64_t)2 << 32) | 5));

  unsigned interface_number = 3;
  assert(eom_usb_ioctl(fd, USBDEVFS_CLAIMINTERFACE,
                       (unsigned long)(uintptr_t)&interface_number) == 0);
  assert(eom_usb_ioctl(fd, USBDEVFS_RELEASEINTERFACE,
                       (unsigned long)(uintptr_t)&interface_number) == 0);

  struct ctrltransfer control = {
      .request_type = 0x80, .request = 7, .length = 4, .timeout = 250};
  unsigned char control_data[4] = {0};
  control.data = control_data;
  assert(eom_usb_ioctl(fd, USBDEVFS_CONTROL,
                       (unsigned long)(uintptr_t)&control) == 4);
  assert(control_data[0] == 0x5a && control_count == 1);

  unsigned char bulk_data[8] = {0};
  struct bulktransfer bulk = {
      .endpoint = 0x81, .length = sizeof(bulk_data), .timeout = 100,
      .data = bulk_data};
  assert(eom_usb_ioctl(fd, USBDEVFS_BULK,
                       (unsigned long)(uintptr_t)&bulk) == 8);
  assert(bulk_data[7] == 0xa5 && transfer_count == 1);
  overreport_transfer = 1;
  assert(eom_usb_ioctl(fd, USBDEVFS_BULK,
                       (unsigned long)(uintptr_t)&bulk) == -EOVERFLOW);
  overreport_transfer = 0;

  struct connectinfo connection = {0};
  assert(eom_usb_ioctl(fd, USBDEVFS_CONNECTINFO,
                       (unsigned long)(uintptr_t)&connection) == 0);
  assert(connection.device_number == 5 && !connection.slow);
  assert(eom_usb_ioctl(fd, USBDEVFS_GET_SPEED, 0) == 3);

  uint32_t capabilities = ~0u;
  assert(eom_usb_ioctl(fd, USBDEVFS_GET_CAPABILITIES,
                       (unsigned long)(uintptr_t)&capabilities) == 0);
  assert(capabilities == 0);

  unsigned endpoint = 0x81;
  assert(eom_usb_ioctl(fd, 0x80045515u,
                       (unsigned long)(uintptr_t)&endpoint) == 0);
  assert(clear_count == 1);
  assert(eom_usb_ioctl(fd, 0x00005514u, 0) == 0);
  assert(reset_count == 1);

  int duplicate = dup(fd);
  assert(duplicate >= 0);
  eom_usb_dup_fd(fd, duplicate);
  assert(eom_usb_close_fd(fd) == 1);
  assert(close(fd) == 0);
  assert(eom_usb_is_fd(duplicate));

  unsigned char urb_buffer[8] = {0};
  struct urb urb = {
      .type = 3,
      .endpoint = 0x81,
      .buffer = urb_buffer,
      .buffer_length = sizeof(urb_buffer),
      .user_context = (void *)(uintptr_t)0xdeadbeef};
  assert(eom_usb_ioctl(duplicate, USBDEVFS_SUBMITURB,
                       (unsigned long)(uintptr_t)&urb) == 0);
  void *completed = NULL;
  assert(eom_usb_ioctl(duplicate, USBDEVFS_REAPURB,
                       (unsigned long)(uintptr_t)&completed) == 0);
  assert(completed == &urb && urb.status == 0 && urb.actual_length == 8);
  assert(urb_buffer[0] == 0xa5 && urb.user_context == (void *)(uintptr_t)0xdeadbeef);
  assert(transfer_count == 3);

  unsigned char iso_buffer[8] = {0};
  struct urb *iso_urb =
      calloc(1, sizeof(*iso_urb) + 2 * sizeof(iso_urb->iso[0]));
  assert(iso_urb);
  iso_urb->type = 0;
  iso_urb->endpoint = 0x81;
  iso_urb->buffer = iso_buffer;
  iso_urb->buffer_length = sizeof(iso_buffer);
  iso_urb->packets.number_of_packets = 2;
  iso_urb->iso[0].length = 4;
  iso_urb->iso[1].length = 4;
  assert(eom_usb_ioctl(duplicate, USBDEVFS_SUBMITURB,
                       (unsigned long)(uintptr_t)iso_urb) == 0);
  completed = NULL;
  assert(eom_usb_ioctl(duplicate, USBDEVFS_REAPURB,
                       (unsigned long)(uintptr_t)&completed) == 0);
  assert(completed == iso_urb && iso_urb->status == 0 &&
         iso_urb->actual_length == 8 && iso_count == 1);
  assert(iso_urb->iso[0].actual_length == 4 &&
         iso_urb->iso[1].actual_length == 4);
  free(iso_urb);

  assert(eom_usb_close_fd(duplicate) == 1);
  assert(close(duplicate) == 0);
  assert(close_count == 1);
  assert(eom_usb_ioctl(fd, USBDEVFS_GET_SPEED, 0) == -EBADF);
  assert(claim_count == 1 && release_count == 1);
}

int main(void) {
  const eom_usb_backend backend = {
      .enumerate = fake_enumerate,
      .open = fake_open,
      .close = fake_close,
      .claim = fake_claim,
      .release = fake_release,
      .set_interface = fake_set_interface,
      .set_configuration = fake_set_configuration,
      .control = fake_control,
      .transfer = fake_transfer,
      .isochronous = fake_isochronous,
      .clear_halt = fake_clear,
      .reset = fake_reset,
      .cancel = fake_cancel,
  };
  assert(setenv("EOM_USB_ENABLED", "1", 1) == 0);
  assert(eom_usb_install_backend(&backend) == 0);
  test_virtual_views();
  test_usbdevfs();
  puts("usbdevfs emulation regression passed");
  return 0;
}
