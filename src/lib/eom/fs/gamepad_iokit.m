#import <CoreFoundation/CoreFoundation.h>
#import <IOKit/hid/IOHIDDevice.h>
#import <IOKit/hid/IOHIDDeviceKeys.h>
#import <IOKit/hid/IOHIDElement.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hid/IOHIDValue.h>

#include "eom/gamepad.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

enum {
  HID_PAGE_GENERIC_DESKTOP = 0x01,
  HID_PAGE_BUTTON = 0x09,
  HID_USAGE_JOYSTICK = 0x04,
  HID_USAGE_GAMEPAD = 0x05,
  HID_USAGE_MULTI_AXIS = 0x08,
  EV_KEY = 1,
  EV_ABS = 3,
  KEY_UP = 103,
  KEY_RIGHT = 106,
  KEY_DOWN = 108,
  KEY_LEFT = 105,
  BTN_SOUTH = 0x130,
  BTN_EAST = 0x131,
  BTN_NORTH = 0x133,
  BTN_WEST = 0x134,
  BTN_TL = 0x136,
  BTN_TR = 0x137,
  BTN_TL2 = 0x138,
  BTN_TR2 = 0x139,
  BTN_SELECT = 0x13a,
  BTN_START = 0x13b,
  BTN_MODE = 0x13c,
  BTN_THUMBL = 0x13d,
  BTN_THUMBR = 0x13e,
  ABS_X = 0,
  ABS_HAT0X = 16,
  ABS_HAT0Y = 17
};

static pthread_mutex_t g_hid_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_hid_ready = PTHREAD_COND_INITIALIZER;
static pthread_t g_hid_thread;
static int g_hid_started;
static int g_hid_ready_state;
static int g_hid_error;

static uint64_t device_key(IOHIDDeviceRef device) {
  return (uint64_t)(uintptr_t)device;
}

static int number_property(IOHIDDeviceRef device, CFStringRef key) {
  CFTypeRef value = IOHIDDeviceGetProperty(device, key);
  int result = 0;
  if (value && CFGetTypeID(value) == CFNumberGetTypeID())
    CFNumberGetValue((CFNumberRef)value, kCFNumberIntType, &result);
  return result;
}

static void register_device(IOHIDDeviceRef device) {
  char name[EOM_GAMEPAD_NAME_MAX];
  CFTypeRef product = IOHIDDeviceGetProperty(device, CFSTR(kIOHIDProductKey));
  if (!product || CFGetTypeID(product) != CFStringGetTypeID() ||
      !CFStringGetCString((CFStringRef)product, name, sizeof(name),
                          kCFStringEncodingUTF8))
    strlcpy(name, "HID game controller", sizeof(name));
  (void)eom_gamepad_backend_add(
      device_key(device), name,
      (uint16_t)number_property(device, CFSTR(kIOHIDVendorIDKey)),
      (uint16_t)number_property(device, CFSTR(kIOHIDProductIDKey)));
}

static void matching_callback(void *context, IOReturn result, void *sender,
                              IOHIDDeviceRef device) {
  (void)context;
  (void)sender;
  if (result == kIOReturnSuccess)
    register_device(device);
}

static void removal_callback(void *context, IOReturn result, void *sender,
                             IOHIDDeviceRef device) {
  (void)context;
  (void)sender;
  if (result == kIOReturnSuccess)
    eom_gamepad_backend_remove(device_key(device));
}

static unsigned button_code(unsigned usage) {
  switch (usage) {
  case 1: return BTN_SOUTH;
  case 2: return BTN_EAST;
  case 3: return BTN_WEST;
  case 4: return BTN_NORTH;
  case 5: return BTN_TL;
  case 6: return BTN_TR;
  case 7: return BTN_TL2;
  case 8: return BTN_TR2;
  case 9: return BTN_SELECT;
  case 10: return BTN_START;
  case 11: return BTN_MODE;
  case 12: return BTN_THUMBL;
  case 13: return BTN_THUMBR;
  default: return 0;
  }
}

static void send_hat(uint64_t key, int value) {
  int x = 0, y = 0;
  if (value >= 0 && value <= 7) {
    static const int8_t x_values[] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int8_t y_values[] = {-1, -1, 0, 1, 1, 1, 0, -1};
    x = x_values[value];
    y = y_values[value];
  }
  eom_gamepad_backend_event(key, EV_ABS, ABS_HAT0X, x, -1, 1);
  eom_gamepad_backend_event(key, EV_ABS, ABS_HAT0Y, y, -1, 1);
}

static void value_callback(void *context, IOReturn result, void *sender,
                           IOHIDValueRef value) {
  (void)context;
  (void)sender;
  if (result != kIOReturnSuccess)
    return;
  IOHIDElementRef element = IOHIDValueGetElement(value);
  uint32_t page = IOHIDElementGetUsagePage(element);
  uint32_t usage = IOHIDElementGetUsage(element);
  int value_int = (int)IOHIDValueGetIntegerValue(value);
  uint64_t key = device_key(IOHIDElementGetDevice(element));
  if (page == HID_PAGE_BUTTON) {
    unsigned code = button_code(usage);
    if (code)
      eom_gamepad_backend_event(key, EV_KEY, code, value_int != 0, 0, 1);
    return;
  }
  if (page != HID_PAGE_GENERIC_DESKTOP)
    return;
  if (usage >= 0x30 && usage <= 0x35) {
    eom_gamepad_backend_event(
        key, EV_ABS, ABS_X + usage - 0x30, value_int,
        (int)IOHIDElementGetLogicalMin(element),
        (int)IOHIDElementGetLogicalMax(element));
  } else if (usage == 0x39) {
    send_hat(key, value_int);
  } else if (usage >= 0x90 && usage <= 0x93) {
    static const unsigned dpad_codes[] = {KEY_UP, KEY_DOWN, KEY_RIGHT, KEY_LEFT};
    eom_gamepad_backend_event(key, EV_KEY, dpad_codes[usage - 0x90],
                              value_int != 0, 0, 1);
  }
}

static CFDictionaryRef matching_dictionary(unsigned usage) {
  uint32_t page_value = HID_PAGE_GENERIC_DESKTOP;
  uint32_t usage_value = usage;
  CFNumberRef page = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type,
                                    &page_value);
  CFNumberRef usage_number =
      CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &usage_value);
  if (!page || !usage_number) {
    if (page)
      CFRelease(page);
    if (usage_number)
      CFRelease(usage_number);
    return NULL;
  }
  const void *keys[] = {CFSTR(kIOHIDDeviceUsagePageKey),
                        CFSTR(kIOHIDDeviceUsageKey)};
  const void *values[] = {page, usage_number};
  CFDictionaryRef dictionary = CFDictionaryCreate(
      kCFAllocatorDefault, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  CFRelease(page);
  CFRelease(usage_number);
  return dictionary;
}

static void signal_start(int error) {
  pthread_mutex_lock(&g_hid_lock);
  g_hid_error = error;
  g_hid_ready_state = 1;
  pthread_cond_broadcast(&g_hid_ready);
  pthread_mutex_unlock(&g_hid_lock);
}

static void *hid_thread_main(void *unused) {
  (void)unused;
  @autoreleasepool {
    IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault,
                                                  kIOHIDOptionsTypeNone);
    if (!manager) {
      signal_start(ENOMEM);
      return NULL;
    }
    CFDictionaryRef matches[] = {
        matching_dictionary(HID_USAGE_JOYSTICK),
        matching_dictionary(HID_USAGE_GAMEPAD),
        matching_dictionary(HID_USAGE_MULTI_AXIS)};
    CFMutableArrayRef array = CFArrayCreateMutable(
        kCFAllocatorDefault, 3, &kCFTypeArrayCallBacks);
    if (!array) {
      for (size_t i = 0; i < sizeof(matches) / sizeof(matches[0]); ++i)
        if (matches[i])
          CFRelease(matches[i]);
      CFRelease(manager);
      signal_start(ENOMEM);
      return NULL;
    }
    for (size_t i = 0; i < sizeof(matches) / sizeof(matches[0]); ++i)
      if (matches[i])
        CFArrayAppendValue(array, matches[i]);
    IOHIDManagerSetDeviceMatchingMultiple(manager, array);
    for (size_t i = 0; i < sizeof(matches) / sizeof(matches[0]); ++i)
      if (matches[i])
        CFRelease(matches[i]);
    CFRelease(array);
    IOHIDManagerRegisterDeviceMatchingCallback(manager, matching_callback,
                                                NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(manager, removal_callback, NULL);
    IOHIDManagerRegisterInputValueCallback(manager, value_callback, NULL);
    IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetCurrent(),
                                     kCFRunLoopDefaultMode);
    IOReturn result = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    if (result != kIOReturnSuccess) {
      CFRelease(manager);
      signal_start(EACCES);
      return NULL;
    }
    CFSetRef devices = IOHIDManagerCopyDevices(manager);
    if (devices) {
      CFIndex count = CFSetGetCount(devices);
      const void **items = calloc((size_t)count, sizeof(*items));
      if (items) {
        CFSetGetValues(devices, items);
        for (CFIndex i = 0; i < count; ++i)
          register_device((IOHIDDeviceRef)items[i]);
        free(items);
      }
      CFRelease(devices);
    }
    signal_start(0);
    CFRunLoopRun();
    CFRelease(manager);
  }
  return NULL;
}

int eom_gamepad_host_start(void) {
  pthread_mutex_lock(&g_hid_lock);
  if (!g_hid_started) {
    g_hid_started = 1;
    int rc = pthread_create(&g_hid_thread, NULL, hid_thread_main, NULL);
    if (rc) {
      g_hid_started = 0;
      pthread_mutex_unlock(&g_hid_lock);
      return -rc;
    }
    pthread_detach(g_hid_thread);
  }
  while (!g_hid_ready_state)
    pthread_cond_wait(&g_hid_ready, &g_hid_lock);
  int error = g_hid_error;
  pthread_mutex_unlock(&g_hid_lock);
  return error ? -error : 0;
}
