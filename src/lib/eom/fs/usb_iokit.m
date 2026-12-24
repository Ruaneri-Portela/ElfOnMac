#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/IOKitKeys.h>
#import <IOUSBHost/IOUSBHost.h>

#include "eom/usb.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

typedef struct {
  io_service_t service;
  IOUSBHostDevice *device;
  IOUSBHostInterface *interfaces[256];
  IOUSBHostPipe *pipes[256];
  uint8_t pipe_owner[256];
  pthread_mutex_t lock;
} eom_iokit_usb_device;

static uint32_t property_u32(io_service_t service, CFStringRef key,
                             uint32_t fallback) {
  CFTypeRef value = IORegistryEntryCreateCFProperty(service, key,
                                                     kCFAllocatorDefault, 0);
  uint32_t result = fallback;
  if (value && CFGetTypeID(value) == CFNumberGetTypeID())
    CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &result);
  if (value)
    CFRelease(value);
  return result;
}

static int host_speed_to_linux(uint32_t speed) {
  switch (speed) {
  case 2: return 1; /* low */
  case 1: return 2; /* full */
  case 3: return 3; /* high */
  case 4: return 4; /* super */
  case 5:
  case 6: return 5; /* super speed plus */
  default: return 0;
  }
}

static int usb_iokit_enumerate(eom_usb_device_info *devices, size_t capacity,
                               size_t *count) {
  io_iterator_t iterator = IO_OBJECT_NULL;
  CFMutableDictionaryRef matching = IOServiceMatching("IOUSBHostDevice");
  if (!matching) {
    errno = ENOMEM;
    return -ENOMEM;
  }
  kern_return_t kr =
      IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iterator);
  if (kr != KERN_SUCCESS) {
    errno = EIO;
    return -EIO;
  }
  size_t used = 0;
  io_service_t service;
  while ((service = IOIteratorNext(iterator)) != IO_OBJECT_NULL) {
    uint32_t vendor = property_u32(service, CFSTR("idVendor"), 0);
    uint32_t product = property_u32(service, CFSTR("idProduct"), 0);
    uint32_t location = property_u32(service, CFSTR("locationID"), 0);
    uint32_t bus = (location >> 24) & 0xff;
    uint32_t address = property_u32(service, CFSTR("USB Address"), 0);
    if (!address)
      address = property_u32(service, CFSTR("Address"), 0);
    if (!bus)
      bus = 1;
    if (!address || address > 127) {
      IOObjectRelease(service);
      continue;
    }
    if (used == capacity) {
      IOObjectRelease(service);
      IOObjectRelease(iterator);
      errno = EOVERFLOW;
      return -EOVERFLOW;
    }
    uint64_t registry_id = 0;
    IORegistryEntryGetRegistryEntryID(service, &registry_id);
    devices[used++] = (eom_usb_device_info){
        .bus = bus,
        .address = address,
        .vendor = vendor,
        .product = product,
        .device_class = property_u32(service, CFSTR("bDeviceClass"), 0),
        .device_subclass = property_u32(service, CFSTR("bDeviceSubClass"), 0),
        .device_protocol = property_u32(service, CFSTR("bDeviceProtocol"), 0),
        .configuration = property_u32(service, CFSTR("bConfigurationValue"), 0),
        .location = location,
        .speed = host_speed_to_linux(
            property_u32(service, CFSTR("USBSpeed"), 0)),
        .port = location & 0xffff,
        .backend_key = registry_id,
    };
    IOObjectRelease(service);
  }
  IOObjectRelease(iterator);
  *count = used;
  return 0;
}

static int usb_iokit_open(uint64_t key, void **out) {
  CFMutableDictionaryRef matching = IORegistryEntryIDMatching(key);
  if (!matching) {
    errno = ENOMEM;
    return -ENOMEM;
  }
  io_service_t service =
      IOServiceGetMatchingService(kIOMainPortDefault, matching);
  if (service == IO_OBJECT_NULL) {
    errno = ENODEV;
    return -ENODEV;
  }
  NSError *error = nil;
  IOUSBHostObjectInitOptions options = geteuid() == 0
      ? IOUSBHostObjectInitOptionsDeviceCapture
      : IOUSBHostObjectInitOptionsDeviceSeize;
  IOUSBHostDevice *host_device = [[IOUSBHostDevice alloc]
      initWithIOService:service
                 options:options
                   queue:nil
                   error:&error
         interestHandler:nil];
  if (!host_device) {
    IOObjectRelease(service);
    errno = EBUSY;
    return -EBUSY;
  }
  eom_iokit_usb_device *device = calloc(1, sizeof(*device));
  if (!device) {
    [host_device destroy];
    [host_device release];
    IOObjectRelease(service);
    errno = ENOMEM;
    return -ENOMEM;
  }
  device->service = service;
  device->device = host_device;
  if (pthread_mutex_init(&device->lock, NULL) != 0) {
    [host_device destroy];
    [host_device release];
    IOObjectRelease(service);
    free(device);
    errno = EAGAIN;
    return -EAGAIN;
  }
  *out = device;
  return 0;
}

static void usb_iokit_close(void *opaque) {
  eom_iokit_usb_device *device = opaque;
  if (!device)
    return;
  pthread_mutex_lock(&device->lock);
  for (size_t i = 0; i < 256; ++i) {
    if (device->pipes[i]) {
      NSError *error = nil;
      [device->pipes[i] abortWithOption:IOUSBHostAbortOptionSynchronous
                                  error:&error];
      [device->pipes[i] release];
      device->pipes[i] = nil;
    }
  }
  pthread_mutex_unlock(&device->lock);
  for (size_t i = 0; i < 256; ++i) {
    if (device->interfaces[i]) {
      [device->interfaces[i] destroy];
      [device->interfaces[i] release];
    }
  }
  [device->device destroy];
  [device->device release];
  IOObjectRelease(device->service);
  pthread_mutex_destroy(&device->lock);
  free(device);
}

static int find_interface_service(eom_iokit_usb_device *device,
                                  unsigned number, io_service_t *result) {
  io_iterator_t children = IO_OBJECT_NULL;
  kern_return_t kr = IORegistryEntryGetChildIterator(
      device->service, kIOServicePlane, &children);
  if (kr != KERN_SUCCESS)
    return -ENODEV;
  io_service_t child;
  int found = 0;
  while ((child = IOIteratorNext(children)) != IO_OBJECT_NULL) {
    if (IOObjectConformsTo(child, "IOUSBHostInterface") &&
        property_u32(child, CFSTR("bInterfaceNumber"), UINT32_MAX) == number) {
      *result = child;
      found = 1;
      break;
    }
    IOObjectRelease(child);
  }
  IOObjectRelease(children);
  return found ? 0 : -ENODEV;
}

static int usb_iokit_claim(void *opaque, unsigned number) {
  eom_iokit_usb_device *device = opaque;
  if (number >= 256)
    return -EINVAL;
  if (device->interfaces[number])
    return -EBUSY;
  io_service_t service = IO_OBJECT_NULL;
  int result = find_interface_service(device, number, &service);
  if (result < 0)
    return result;
  NSError *error = nil;
  IOUSBHostInterface *interface = [[IOUSBHostInterface alloc]
      initWithIOService:service
                 options:IOUSBHostObjectInitOptionsNone
                   queue:nil
                   error:&error
         interestHandler:nil];
  IOObjectRelease(service);
  if (!interface)
    return -EBUSY;
  device->interfaces[number] = interface;
  return 0;
}

static int usb_iokit_release(void *opaque, unsigned number) {
  eom_iokit_usb_device *device = opaque;
  if (number >= 256 || !device->interfaces[number])
    return -EINVAL;
  pthread_mutex_lock(&device->lock);
  IOUSBHostInterface *interface = device->interfaces[number];
  for (size_t i = 0; i < 256; ++i) {
    IOUSBHostPipe *pipe = device->pipes[i];
    if (pipe && device->pipe_owner[i] == number) {
      NSError *error = nil;
      [pipe abortWithOption:IOUSBHostAbortOptionSynchronous error:&error];
      [pipe release];
      device->pipes[i] = nil;
    }
  }
  device->interfaces[number] = nil;
  pthread_mutex_unlock(&device->lock);
  [interface destroy];
  [interface release];
  return 0;
}

static int usb_iokit_set_interface(void *opaque, unsigned number,
                                  unsigned alternate) {
  eom_iokit_usb_device *device = opaque;
  if (number >= 256 || !device->interfaces[number])
    return -EINVAL;
  pthread_mutex_lock(&device->lock);
  for (size_t i = 0; i < 256; ++i) {
    IOUSBHostPipe *pipe = device->pipes[i];
    if (pipe && device->pipe_owner[i] == number) {
      NSError *abort_error = nil;
      [pipe abortWithOption:IOUSBHostAbortOptionSynchronous
                      error:&abort_error];
      [pipe release];
      device->pipes[i] = nil;
    }
  }
  pthread_mutex_unlock(&device->lock);
  NSError *error = nil;
  return [device->interfaces[number] selectAlternateSetting:alternate
                                                       error:&error]
             ? 0 : -EIO;
}

static int usb_iokit_set_configuration(void *opaque, unsigned configuration) {
  eom_iokit_usb_device *device = opaque;
  for (unsigned i = 0; i < 256; ++i)
    if (device->interfaces[i])
      (void)usb_iokit_release(device, i);
  NSError *error = nil;
  return [device->device configureWithValue:configuration
                            matchInterfaces:YES
                                      error:&error]
             ? 0 : -EIO;
}

static int usb_iokit_control(void *opaque, uint8_t request_type,
                             uint8_t request, uint16_t value, uint16_t index,
                             void *buffer, uint16_t *length,
                             unsigned timeout_ms) {
  eom_iokit_usb_device *device = opaque;
  if (!length || (*length && !buffer))
    return -EFAULT;
  @autoreleasepool {
    NSMutableData *data = [NSMutableData dataWithLength:*length];
    if (!data)
      return -ENOMEM;
    if (!(request_type & 0x80) && *length)
      memcpy(data.mutableBytes, buffer, *length);
    IOUSBDeviceRequest request_packet = {
        .bmRequestType = request_type,
        .bRequest = request,
        .wValue = value,
        .wIndex = index,
        .wLength = *length,
    };
    NSUInteger transferred = 0;
    NSError *error = nil;
    NSTimeInterval timeout = timeout_ms ? (NSTimeInterval)timeout_ms / 1000.0 : 0;
    BOOL ok = [device->device sendDeviceRequest:request_packet
                                           data:data
                               bytesTransferred:&transferred
                              completionTimeout:timeout
                                          error:&error];
    if (!ok)
      return -EIO;
    if (transferred > *length)
      return -EOVERFLOW;
    if ((request_type & 0x80) && transferred)
      memcpy(buffer, data.bytes, transferred);
    *length = (uint16_t)transferred;
  }
  return 0;
}

static IOUSBHostPipe *pipe_for_endpoint(eom_iokit_usb_device *device,
                                        unsigned endpoint) {
  if (endpoint > 255)
    return nil;
  pthread_mutex_lock(&device->lock);
  if (device->pipes[endpoint]) {
    IOUSBHostPipe *cached = [device->pipes[endpoint] retain];
    pthread_mutex_unlock(&device->lock);
    return cached;
  }
  for (size_t i = 0; i < 256; ++i) {
    IOUSBHostInterface *interface = device->interfaces[i];
    if (!interface)
      continue;
    NSError *error = nil;
    IOUSBHostPipe *pipe =
        [interface copyPipeWithAddress:endpoint error:&error];
    if (pipe) {
      device->pipes[endpoint] = pipe;
      device->pipe_owner[endpoint] = (uint8_t)i;
      [pipe retain];
      pthread_mutex_unlock(&device->lock);
      return pipe;
    }
  }
  pthread_mutex_unlock(&device->lock);
  return nil;
}

static int usb_iokit_transfer(void *opaque, unsigned endpoint, void *buffer,
                              uint32_t *length, unsigned timeout_ms,
                              unsigned transfer_type) {
  eom_iokit_usb_device *device = opaque;
  if (!length || (*length && !buffer))
    return -EFAULT;
  @autoreleasepool {
    IOUSBHostPipe *pipe = pipe_for_endpoint(device, endpoint);
    if (!pipe)
      return -ENODEV;
    NSMutableData *data = [NSMutableData dataWithLength:*length];
    if (!data) {
      [pipe release];
      return -ENOMEM;
    }
    if (!(endpoint & 0x80) && *length)
      memcpy(data.mutableBytes, buffer, *length);
    NSUInteger transferred = 0;
    NSError *error = nil;
    NSTimeInterval timeout =
        transfer_type == EOM_USB_TRANSFER_INTERRUPT || timeout_ms == 0
            ? 0 : (NSTimeInterval)timeout_ms / 1000.0;
    BOOL ok = [pipe sendIORequestWithData:data
                         bytesTransferred:&transferred
                        completionTimeout:timeout
                                    error:&error];
    [pipe release];
    if (ok && transferred > *length)
      return -EOVERFLOW;
    if (ok && (endpoint & 0x80) && transferred)
      memcpy(buffer, data.bytes, transferred);
    if (!ok)
      return -EIO;
    *length = (uint32_t)transferred;
  }
  return 0;
}

static int usb_iokit_isochronous(void *opaque, unsigned endpoint, void *buffer,
                                 uint32_t buffer_length,
                                 uint32_t *packet_lengths,
                                 uint32_t *actual_lengths, int *statuses,
                                 unsigned packet_count) {
  eom_iokit_usb_device *device = opaque;
  if (!packet_count || !packet_lengths || !actual_lengths || !statuses)
    return -EINVAL;
  if (@available(macOS 12.0, *)) {
    @autoreleasepool {
      IOUSBHostPipe *pipe = pipe_for_endpoint(device, endpoint);
      if (!pipe)
        return -ENODEV;
      NSMutableData *data = [NSMutableData dataWithLength:buffer_length];
      NSMutableData *transactions = [NSMutableData
          dataWithLength:packet_count * sizeof(IOUSBHostIsochronousTransaction)];
      if (!data || !transactions) {
        [pipe release];
        return -ENOMEM;
      }
      if (!(endpoint & 0x80) && buffer_length)
        memcpy(data.mutableBytes, buffer, buffer_length);
      IOUSBHostIsochronousTransaction *list = transactions.mutableBytes;
      uint32_t offset = 0;
      for (unsigned i = 0; i < packet_count; ++i) {
        if (packet_lengths[i] > buffer_length - offset) {
          [pipe release];
          return -EINVAL;
        }
        list[i].requestCount = packet_lengths[i];
        list[i].offset = offset;
        offset += packet_lengths[i];
      }
      NSError *error = nil;
      BOOL ok = [pipe sendIORequestWithData:data
                            transactionList:list
                       transactionListCount:packet_count
                           firstFrameNumber:0
                                    options:IOUSBHostIsochronousTransferOptionsNone
                                      error:&error];
      [pipe release];
      if (ok) {
        for (unsigned i = 0; i < packet_count; ++i)
          if (list[i].completeCount > list[i].requestCount)
            return -EOVERFLOW;
        if ((endpoint & 0x80) && buffer_length)
          memcpy(buffer, data.bytes, buffer_length);
        for (unsigned i = 0; i < packet_count; ++i) {
          actual_lengths[i] = list[i].completeCount;
          statuses[i] = list[i].status == kIOReturnSuccess ? 0 : -EIO;
        }
      }
      return ok ? 0 : -EIO;
    }
  }
  return -EOPNOTSUPP;
}

static int usb_iokit_clear_halt(void *opaque, unsigned endpoint) {
  eom_iokit_usb_device *device = opaque;
  @autoreleasepool {
    IOUSBHostPipe *pipe = pipe_for_endpoint(device, endpoint);
    if (!pipe)
      return -ENODEV;
    NSError *error = nil;
    BOOL ok = [pipe clearStallWithError:&error];
    [pipe release];
    return ok ? 0 : -EIO;
  }
}

static int usb_iokit_reset(void *opaque) {
  eom_iokit_usb_device *device = opaque;
  NSError *error = nil;
  return [device->device resetWithError:&error] ? 0 : -EIO;
}

static void usb_iokit_cancel(void *opaque) {
  eom_iokit_usb_device *device = opaque;
  NSError *error = nil;
  [device->device abortDeviceRequestsWithOption:IOUSBHostAbortOptionAsynchronous
                                         error:&error];
  pthread_mutex_lock(&device->lock);
  for (size_t i = 0; i < 256; ++i) {
    if (device->pipes[i])
      [device->pipes[i] abortWithOption:IOUSBHostAbortOptionAsynchronous
                                  error:&error];
  }
  pthread_mutex_unlock(&device->lock);
}

__attribute__((constructor))
static void usb_iokit_install(void) {
  const eom_usb_backend backend = {
      .enumerate = usb_iokit_enumerate,
      .open = usb_iokit_open,
      .close = usb_iokit_close,
      .claim = usb_iokit_claim,
      .release = usb_iokit_release,
      .set_interface = usb_iokit_set_interface,
      .set_configuration = usb_iokit_set_configuration,
      .control = usb_iokit_control,
      .transfer = usb_iokit_transfer,
      .isochronous = usb_iokit_isochronous,
      .clear_halt = usb_iokit_clear_halt,
      .reset = usb_iokit_reset,
      .cancel = usb_iokit_cancel,
  };
  (void)eom_usb_install_backend(&backend);
}
