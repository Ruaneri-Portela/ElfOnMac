#ifndef ELFONMAC_USB_H
#define ELFONMAC_USB_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define EOM_USB_DEVICE_MAX 128
#define EOM_USB_TRANSFER_ISO 0
#define EOM_USB_TRANSFER_INTERRUPT 1
#define EOM_USB_TRANSFER_CONTROL 2
#define EOM_USB_TRANSFER_BULK 3

typedef struct {
  unsigned bus;
  unsigned address;
  unsigned vendor;
  unsigned product;
  unsigned device_class;
  unsigned device_subclass;
  unsigned device_protocol;
  unsigned configuration;
  unsigned location;
  unsigned speed;
  unsigned port;
  uint64_t backend_key;
} eom_usb_device_info;

typedef struct eom_usb_backend {
  int (*enumerate)(eom_usb_device_info *devices, size_t capacity, size_t *count);
  int (*open)(uint64_t key, void **device);
  void (*close)(void *device);
  int (*claim)(void *device, unsigned interface_number);
  int (*release)(void *device, unsigned interface_number);
  int (*set_interface)(void *device, unsigned interface_number, unsigned alternate);
  int (*set_configuration)(void *device, unsigned configuration);
  int (*control)(void *device, uint8_t request_type, uint8_t request,
                 uint16_t value, uint16_t index, void *data, uint16_t *length,
                 unsigned timeout_ms);
  int (*transfer)(void *device, unsigned endpoint, void *data, uint32_t *length,
                  unsigned timeout_ms, unsigned transfer_type);
  int (*isochronous)(void *device, unsigned endpoint, void *data,
                     uint32_t buffer_length, uint32_t *packet_lengths,
                     uint32_t *actual_lengths, int *packet_status,
                     unsigned packet_count);
  int (*clear_halt)(void *device, unsigned endpoint);
  int (*reset)(void *device);
  void (*cancel)(void *device);
} eom_usb_backend;

int eom_usb_path(const char *path);
int eom_usb_device_path(const char *path);
int eom_usb_open(const char *path, int flags);
int eom_usb_is_fd(int fd);
void eom_usb_dup_fd(int oldfd, int newfd);
void eom_usb_forget_fd(int fd);
int eom_usb_close_fd(int fd);
long eom_usb_ioctl(int fd, unsigned long request, unsigned long argument);
long eom_usb_read(int fd, void *buffer, size_t length);
long eom_usb_write(int fd, const void *buffer, size_t length);
long eom_usb_fcntl(int fd, int command, long argument);
int eom_usb_fstat(int fd, void *linux_stat);
int eom_usb_virtual_generate(const char *path, char **data, size_t *length,
                             int *is_dir);
int eom_usb_virtual_stat(const char *path, void *linux_stat);
int eom_usb_name_to_handle(const char *path, void *handle, int *mount_id);
int eom_usb_install_backend(const eom_usb_backend *backend);

#endif
