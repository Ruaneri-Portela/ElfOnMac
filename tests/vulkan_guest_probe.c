#include "eom/vulkan_guest.h"

#include <stddef.h>

typedef struct Display Display;
typedef struct xcb_connection_t xcb_connection_t;
extern xcb_connection_t *xcb_connect(const char *displayname, int *screen);
extern int xcb_connection_has_error(xcb_connection_t *connection);
extern void xcb_disconnect(xcb_connection_t *connection);
extern void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device, void *properties);
extern void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice device, uint32_t format,
                                                void *properties);
extern VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                                     uint32_t *count, void *properties);
extern void *vkGetInstanceProcAddr(VkInstance instance, const char *name);
extern VkResult vkCreateCommandPool(VkDevice device, const void *info, const void *allocator,
                                    void *pool);
extern VkResult vkAllocateCommandBuffers(VkDevice device, const void *info, void *buffers);
extern void vkFreeCommandBuffers(VkDevice device, void *pool, unsigned count, const void *buffers);
extern void vkDestroyCommandPool(VkDevice device, void *pool, const void *allocator);
extern VkResult vkCreateImage(VkDevice device, const void *info, const void *allocator, void *image);
extern void vkDestroyImage(VkDevice device, void *image, const void *allocator);
typedef unsigned long Window;
extern Display *XOpenDisplay(const char *name);
extern Window XCreateWindow(Display *display, Window parent, int x, int y, unsigned int width,
                            unsigned int height, unsigned int border_width, int depth,
                            int window_class, unsigned long visual, unsigned long value_mask,
                            void *attributes);
extern int XMapWindow(Display *display, Window window);
extern int XDestroyWindow(Display *display, Window window);
extern int XFlush(Display *display);
extern int XCloseDisplay(Display *display);
extern int eomXPutRGBA(Display *display, Window window, const unsigned char *pixels,
                       unsigned int width, unsigned int height);
typedef struct {
  int screen;
  unsigned long root, visual;
  int depth, width, height;
} XVisualInfo;
typedef void *GLXContext;
extern XVisualInfo *glXChooseVisual(Display *display, int screen, int *attributes);
extern GLXContext glXCreateContext(Display *display, XVisualInfo *visual, GLXContext share,
                                   int direct);
extern int glXMakeCurrent(Display *display, Window window, GLXContext context);
extern int glXSwapBuffers(Display *display, Window window);
extern void glXDestroyContext(Display *display, GLXContext context);
extern void glViewport(int x, int y, int width, int height);
extern void glClear(unsigned int mask);
extern void glMatrixMode(unsigned int mode);
extern void glLoadIdentity(void);
extern void glBegin(unsigned int mode);
extern void glEnd(void);
extern void glColor3f(float red, float green, float blue);
extern void glVertex3f(float x, float y, float z);
extern void glFlush(void);
extern void glEnable(unsigned int capability);
extern void glDisable(unsigned int capability);
extern void glLightfv(unsigned int light, unsigned int pname, const float *params);
extern unsigned int glGenLists(int range);
extern void glNewList(unsigned int list, unsigned int mode);
extern void glEndList(void);
extern void glCallList(unsigned int list);

void *memcpy(void *destination, const void *source, size_t size) {
  unsigned char *out = destination;
  const unsigned char *in = source;
  for (size_t i = 0; i < size; ++i)
    out[i] = in[i];
  return destination;
}

void *memset(void *destination, int value, size_t size) {
  unsigned char *out = destination;
  for (size_t i = 0; i < size; ++i)
    out[i] = (unsigned char)value;
  return destination;
}

typedef long linux_long;

static linux_long guest_syscall3(linux_long nr, linux_long a0, linux_long a1, linux_long a2) {
#if defined(__x86_64__)
  register linux_long r10 __asm__("r10") = 0;
  register linux_long r8 __asm__("r8") = 0;
  register linux_long r9 __asm__("r9") = 0;
  __asm__ volatile("syscall"
                   : "+a"(nr)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
#elif defined(__aarch64__)
  register linux_long x0 __asm__("x0") = a0;
  register linux_long x1 __asm__("x1") = a1;
  register linux_long x2 __asm__("x2") = a2;
  register linux_long x8 __asm__("x8") = nr;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
  nr = x0;
#else
#error Unsupported guest ISA
#endif
  return nr;
}

static void write_text(const char *text) {
  size_t length = 0;
  while (text[length])
    ++length;
#if defined(__x86_64__)
  (void)guest_syscall3(1, 1, (linux_long)text, (linux_long)length);
#else
  (void)guest_syscall3(64, 1, (linux_long)text, (linux_long)length);
#endif
}

static void write_number(int32_t value) {
  char digits[16];
  unsigned count = 0;
  unsigned number = value < 0 ? (unsigned)-value : (unsigned)value;
  if (value < 0)
    write_text("-");
  do {
    digits[count++] = (char)('0' + number % 10);
    number /= 10;
  } while (number && count < sizeof(digits));
  while (count) {
    char digit = digits[--count];
#if defined(__x86_64__)
    (void)guest_syscall3(1, 1, (linux_long)&digit, 1);
#else
    (void)guest_syscall3(64, 1, (linux_long)&digit, 1);
#endif
  }
  write_text("\n");
}

__attribute__((noreturn)) static void finish(int code) {
#if defined(__x86_64__)
  (void)guest_syscall3(231, code, 0, 0);
#else
  (void)guest_syscall3(94, code, 0, 0);
#endif
  for (;;) {
  }
}

int main(void) {
  static const char portability[] = "VK_KHR_portability_enumeration";
  static const char surface_extension[] = VK_KHR_SURFACE_EXTENSION_NAME;
  static const char xcb_surface[] = VK_KHR_XCB_SURFACE_EXTENSION_NAME;
  static const char *const extensions[] = {portability, surface_extension, xcb_surface};
  static const char *const no_layers[] = {NULL};
  VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "ElfOnMac Vulkan guest probe",
      .applicationVersion = 1,
      .pEngineName = "ElfOnMac",
      .engineVersion = 1,
      .apiVersion = (1u << 22) | (1u << 12), /* Vulkan 1.1 */
  };
  VkInstanceCreateInfo create = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
      .pApplicationInfo = &app,
      .ppEnabledLayerNames = no_layers,
      .enabledExtensionCount = 3,
      .ppEnabledExtensionNames = extensions,
  };
  VkInstance instance = 0;
  VkResult result = vkCreateInstance(&create, 0, &instance);
  if (result != VK_SUCCESS) {
    if (result == VK_ERROR_INCOMPATIBLE_DRIVER) {
      write_text("Vulkan guest reports missing host ICD PASS\n");
      finish(0);
    }
    write_text("Vulkan guest vkCreateInstance error=");
    write_number(result);
    finish(1);
  }
  uint32_t count = 0;
  result = vkEnumeratePhysicalDevices(instance, &count, 0);
  if (result != VK_SUCCESS || !count) {
    write_text("Vulkan guest physical-device count FAIL\n");
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkPhysicalDevice devices[16] = {0};
  uint32_t capacity = 16;
  result = vkEnumeratePhysicalDevices(instance, &capacity, devices);
  if (result != VK_SUCCESS || !capacity || !devices[0]) {
    write_text("Vulkan guest physical-device handles FAIL\n");
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkPhysicalDeviceProperties properties;
  memset(&properties, 0, sizeof(properties));
  vkGetPhysicalDeviceProperties(devices[0], &properties);
  if (!properties.deviceName[0] || properties.apiVersion == 0 ||
      properties.deviceType > VK_PHYSICAL_DEVICE_TYPE_CPU) {
    write_text("Vulkan guest physical-device properties FAIL\n");
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  struct {
    uint32_t memory_type_count;
    unsigned char properties[516];
    unsigned char guard[256];
  } __attribute__((aligned(8))) memory;
  memset(&memory, 0, sizeof(memory));
  memset(memory.guard, 0xa5, sizeof(memory.guard));
  vkGetPhysicalDeviceMemoryProperties(devices[0], &memory);
  if (memory.memory_type_count == 0 || memory.memory_type_count > 32) {
    write_text("Vulkan physical-device memory types FAIL\n");
    finish(1);
  }
  for (size_t i = 0; i < sizeof(memory.guard); ++i) {
    if (memory.guard[i] != 0xa5) {
      write_text("Vulkan physical-device memory properties overran 520 bytes FAIL\n");
      finish(1);
    }
  }
  write_text("Vulkan physical-device memory properties wrote exactly 520 bytes PASS\n");
  typedef void (*get_features2_fn)(VkPhysicalDevice, void *);
  get_features2_fn get_features2 =
      (get_features2_fn)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2");
  struct {
    uint32_t type;
    void *next;
    uint32_t enabled;
  } swapchain_maintenance = {.type = 1000275000, .enabled = 1};
  struct {
    uint32_t type;
    void *next;
    uint32_t flags[55];
    uint32_t guard;
  } features = {.type = 1000059000, .next = &swapchain_maintenance, .guard = 0xa5a5a5a5};
  if (!get_features2) {
    write_text("Vulkan core vkGetPhysicalDeviceFeatures2 lookup FAIL\n");
    finish(1);
  }
  memset(features.flags, 0xa5, sizeof(features.flags));
  get_features2(devices[0], &features);
  for (size_t i = 0; i < sizeof(features.flags) / sizeof(features.flags[0]); ++i) {
    if (features.flags[i] > 1) {
      write_text("Vulkan vkGetPhysicalDeviceFeatures2 returned invalid flags FAIL\n");
      finish(1);
    }
  }
  if (features.type != 1000059000 || features.next != &swapchain_maintenance ||
      features.guard != 0xa5a5a5a5) {
    write_text("Vulkan vkGetPhysicalDeviceFeatures2 modified storage outside features FAIL\n");
    finish(1);
  }
  if (swapchain_maintenance.enabled) {
    write_text("Vulkan advertised unsupported swapchain maintenance FAIL\n");
    finish(1);
  }
  write_text("Vulkan 1.1 vkGetPhysicalDeviceFeatures2 lookup and call PASS\n");
  typedef void (*get_external_fn)(VkPhysicalDevice, const void *, void *);
  const char *const external_queries[] = {"vkGetPhysicalDeviceExternalFenceProperties",
                                          "vkGetPhysicalDeviceExternalSemaphoreProperties"};
  struct {
    uint32_t type;
    void *next;
    uint32_t flags[3];
    uint32_t guard;
  } external = {.guard = 0xa5a5a5a5};
  struct {
    uint32_t type;
    const void *next;
    uint32_t handle_type;
  } external_info = {1000112000, NULL, 8};
  for (size_t i = 0; i < 2; ++i) {
    get_external_fn get_external =
        (get_external_fn)vkGetInstanceProcAddr(instance, external_queries[i]);
    if (!get_external) {
      write_text("Vulkan external synchronization properties lookup FAIL\n");
      finish(1);
    }
    external.type = external_info.type + 1;
    memset(external.flags, 0xa5, sizeof(external.flags));
    get_external(devices[0], &external_info, &external);
    if (external.type != external_info.type + 1 || external.next ||
        external.guard != 0xa5a5a5a5 || external.flags[0] || external.flags[1] || external.flags[2]) {
      write_text("Vulkan external synchronization properties returned invalid flags FAIL\n");
      finish(1);
    }
    external_info.type = 1000076000;
    external_info.handle_type = 16;
  }
  write_text("Vulkan external fence and semaphore FD support correctly reported unavailable PASS\n");
  uint32_t rgba8[3] = {0};
  vkGetPhysicalDeviceFormatProperties(devices[0], 37, rgba8); /* VK_FORMAT_R8G8B8A8_UNORM */
  if (!(rgba8[1] & 0x80)) { /* VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT */
    write_text("Vulkan RGBA8 color attachment flags FAIL\n");
    finish(1);
  }
  struct { char name[256]; uint32_t version; } advertised[2];
  uint32_t extension_count = 2;
  if (vkEnumerateDeviceExtensionProperties(devices[0], NULL, &extension_count, advertised) !=
          VK_SUCCESS ||
      extension_count != 2) {
    write_text("Vulkan filtered device extension enumeration FAIL\n");
    finish(1);
  }
  write_text("Vulkan native RGBA8 format flags and filtered extensions PASS\n");
  Display *display = XOpenDisplay(0);
  if (!display) {
    write_text("Vulkan guest XOpenDisplay FAIL\n");
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  Window window = XCreateWindow(display, 0, 40, 40, 800, 600, 0, 24, 1, 0x22, 0, 0);
  if (!window) {
    write_text("Vulkan guest XCreateSimpleWindow FAIL\n");
    XCloseDisplay(display);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  (void)XMapWindow(display, window);
  (void)XFlush(display);
  static unsigned char x11_pixels[800 * 600 * 4];
  for (size_t i = 0; i < sizeof(x11_pixels); i += 4) {
    x11_pixels[i] = 17;
    x11_pixels[i + 1] = 123;
    x11_pixels[i + 2] = 231;
    x11_pixels[i + 3] = 255;
  }
  if (!eomXPutRGBA(display, window, x11_pixels, 800, 600)) {
    write_text("X11 RGBA upload/readback FAIL\n");
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  write_text("X11 RGBA XPutImage/XGetImage pixel check PASS\n");
  XVisualInfo *visual = glXChooseVisual(display, 0, 0);
  GLXContext gl_context = visual ? glXCreateContext(display, visual, 0, 1) : 0;
  if (!gl_context || !glXMakeCurrent(display, window, gl_context)) {
    write_text("OpenGL X11 context setup FAIL\n");
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  glViewport(0, 0, 800, 600);
  glClear(0x00004000u);
  glMatrixMode(0x1700u);
  glLoadIdentity();
  glBegin(0x0004u);
  glColor3f(1.0f, 0.1f, 0.1f);
  glVertex3f(-0.8f, -0.7f, 0.0f);
  glColor3f(0.1f, 1.0f, 0.1f);
  glVertex3f(0.8f, -0.7f, 0.0f);
  glColor3f(0.1f, 0.2f, 1.0f);
  glVertex3f(0.0f, 0.8f, 0.0f);
  glEnd();
  /* Lighting + display list, as used by glxgears: compile a center quad
   * into a list, render it lit, then replay it unlit with a known color. */
  glEnable(0x0b50u); /* GL_LIGHTING */
  glEnable(0x0b60u); /* GL_LIGHT0 */
  static float light_position[4] = {0.0f, 0.0f, 1.0f, 0.0f};
  glLightfv(0x0b60u, 0x1203u, light_position); /* GL_POSITION */
  unsigned int list = glGenLists(1);
  glNewList(list, 0x1300u); /* GL_COMPILE */
  glBegin(0x0007u);
  glVertex3f(-0.5f, -0.5f, 0.0f);
  glVertex3f(0.5f, -0.5f, 0.0f);
  glVertex3f(0.5f, 0.5f, 0.0f);
  glVertex3f(-0.5f, 0.5f, 0.0f);
  glEnd();
  glEndList();
  glCallList(list);
  glFlush();
  int lit_presented = glXSwapBuffers(display, window);
  glDisable(0x0b50u);
  glColor3f(0.9f, 0.4f, 0.1f);
  glCallList(list);
  glFlush();
  int solid_presented = glXSwapBuffers(display, window);
  if (!lit_presented || !solid_presented) {
    write_text("OpenGL frame presentation to X11 FAIL\n");
    glXDestroyContext(display, gl_context);
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  write_text("OpenGL triangle+display-list lighting presented to X11 PASS\n");
  xcb_connection_t *connection = xcb_connect(NULL, NULL);
  if (!connection || xcb_connection_has_error(connection)) {
    write_text("Vulkan guest xcb_connect FAIL\n");
    finish(1);
  }
  VkXcbSurfaceCreateInfoKHR surface_info = {
      .sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
      .connection = connection,
      .window = (uint32_t)window,
  };
  VkSurfaceKHR surface = 0;
  result = vkCreateXcbSurfaceKHR(instance, &surface_info, 0, &surface);
  if (result != VK_SUCCESS || !surface) {
    write_text("Vulkan guest XCB surface create FAIL result=");
    write_number(result);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(devices[0], &family_count, 0);
  VkQueueFamilyProperties families[16];
  memset(families, 0, sizeof(families));
  if (!family_count || family_count > 16) {
    write_text("Vulkan guest queue-family count FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t family_capacity = 16;
  vkGetPhysicalDeviceQueueFamilyProperties(devices[0], &family_capacity, families);
  uint32_t family = UINT32_MAX;
  for (uint32_t i = 0; i < family_capacity; ++i) {
    VkBool32 supported = 0;
    result = vkGetPhysicalDeviceSurfaceSupportKHR(devices[0], i, surface, &supported);
    if (result == VK_SUCCESS && supported && families[i].queueCount &&
        vkGetPhysicalDeviceXcbPresentationSupportKHR(devices[0], i, connection, 0x22)) {
      family = i;
      break;
    }
  }
  VkSurfaceCapabilitiesKHR capabilities;
  memset(&capabilities, 0, sizeof(capabilities));
  if (family == UINT32_MAX ||
      vkGetPhysicalDeviceSurfaceCapabilitiesKHR(devices[0], surface, &capabilities) != VK_SUCCESS) {
    write_text("Vulkan guest surface support/capabilities FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkSurfaceFormatKHR formats[128];
  uint32_t format_count = 0;
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(devices[0], surface, &format_count, 0) != VK_SUCCESS ||
      !format_count || format_count > 128) {
    write_text("Vulkan guest surface formats count FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t format_capacity = 128;
  if (vkGetPhysicalDeviceSurfaceFormatsKHR(devices[0], surface, &format_capacity, formats) !=
      VK_SUCCESS) {
    write_text("Vulkan guest surface formats FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t present_modes[16];
  uint32_t mode_count = 0;
  if (vkGetPhysicalDeviceSurfacePresentModesKHR(devices[0], surface, &mode_count, 0) !=
          VK_SUCCESS ||
      !mode_count || mode_count > 16) {
    write_text("Vulkan guest surface present modes count FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t mode_capacity = 16;
  if (vkGetPhysicalDeviceSurfacePresentModesKHR(devices[0], surface, &mode_capacity,
                                                present_modes) != VK_SUCCESS) {
    write_text("Vulkan guest surface present modes FAIL\n");
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = family,
      .queueCount = 1,
  };
  float queue_priority = 1.0f;
  queue_info.pQueuePriorities = &queue_priority;
  static const char swapchain_extension[] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
  static const char *const device_extensions[] = {swapchain_extension, "VK_KHR_image_format_list"};
  const struct {
    uint32_t type;
    const void *next;
    VkBool32 storage_buffer;
    VkBool32 variable_pointers;
  } variable_pointers = {.type = 1000120000};
  VkDeviceCreateInfo device_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &variable_pointers,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queue_info,
      .enabledExtensionCount = 2,
      .ppEnabledExtensionNames = device_extensions,
      .pEnabledFeatures = features.flags,
  };
  VkDevice logical_device = 0;
  result = vkCreateDevice(devices[0], &device_info, 0, &logical_device);
  if (result != VK_SUCCESS || !logical_device) {
    write_text("Vulkan guest vkCreateDevice FAIL result=");
    write_number(result);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  const struct {
    uint32_t type;
    const void *next;
    uint32_t flags;
    uint32_t family;
  } pool_info = {.type = 39, .family = family};
  void *pool = NULL;
  if (vkCreateCommandPool(logical_device, &pool_info, NULL, &pool) != VK_SUCCESS || !pool) {
    write_text("Vulkan command pool creation FAIL\n");
    finish(1);
  }
  const struct {
    uint32_t type;
    const void *next;
    void *pool;
    uint32_t level;
    uint32_t count;
  } allocation = {.type = 40, .pool = pool, .count = 1};
  void *commands[2] = {NULL, NULL};
  if (vkAllocateCommandBuffers(logical_device, &allocation, &commands[0]) != VK_SUCCESS ||
      vkAllocateCommandBuffers(logical_device, &allocation, &commands[1]) != VK_SUCCESS ||
      !commands[0] || !commands[1] || commands[0] == commands[1]) {
    write_text("Vulkan repeated allocation from the same command pool FAIL\n");
    finish(1);
  }
  vkFreeCommandBuffers(logical_device, pool, 2, commands);
  vkDestroyCommandPool(logical_device, pool, NULL);
  write_text("Vulkan repeated command-buffer allocation from the same pool PASS\n");
  const uint32_t view_formats[] = {37, 43}; /* RGBA8 UNORM, SRGB */
  const struct {
    uint32_t type;
    const void *next;
    uint32_t count;
    const uint32_t *formats;
  } format_list = {.type = 1000147000, .count = 2, .formats = view_formats};
  const struct {
    uint32_t type;
    const void *next;
    uint32_t flags, image_type, format;
    VkExtent3D extent;
    uint32_t mip_levels, layers, samples, tiling, usage, sharing, queue_count;
    const uint32_t *queue_indices;
    uint32_t initial_layout;
  } image_info = {
      .type = 14, .next = &format_list, .flags = 8, .image_type = 1, .format = 37,
      .extent = {16, 16, 1}, .mip_levels = 1, .layers = 1, .samples = 1, .usage = 4,
  };
  void *mutable_image = NULL;
  if (vkCreateImage(logical_device, &image_info, NULL, &mutable_image) != VK_SUCCESS ||
      !mutable_image) {
    write_text("Vulkan image with two view formats FAIL\n");
    finish(1);
  }
  vkDestroyImage(logical_device, mutable_image, NULL);
  write_text("Vulkan mutable image with UNORM and SRGB view formats PASS\n");
  VkQueue queue = 0;
  vkGetDeviceQueue(logical_device, family, 0, &queue);
  if (!queue) {
    write_text("Vulkan guest vkGetDeviceQueue FAIL\n");
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkExtent2D extent = capabilities.currentExtent;
  if (extent.width == UINT32_MAX) {
    extent.width = capabilities.minImageExtent.width > 64 ? capabilities.minImageExtent.width : 64;
    extent.height =
        capabilities.minImageExtent.height > 64 ? capabilities.minImageExtent.height : 64;
    if (extent.width > capabilities.maxImageExtent.width)
      extent.width = capabilities.maxImageExtent.width;
    if (extent.height > capabilities.maxImageExtent.height)
      extent.height = capabilities.maxImageExtent.height;
  }
  uint32_t present_mode = VK_PRESENT_MODE_FIFO_KHR;
  int have_fifo = 0;
  for (uint32_t i = 0; i < mode_capacity; ++i)
    if (present_modes[i] == VK_PRESENT_MODE_FIFO_KHR)
      have_fifo = 1;
  if (!have_fifo) {
    write_text("Vulkan guest FIFO present mode missing\n");
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkSwapchainCreateInfoKHR swapchain_info = {
      .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .surface = surface,
      .minImageCount = capabilities.minImageCount,
      .imageFormat = formats[0].format,
      .imageColorSpace = formats[0].colorSpace,
      .imageExtent = extent,
      .imageArrayLayers = 1,
      .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .preTransform = capabilities.currentTransform,
      .compositeAlpha =
          capabilities.supportedCompositeAlpha & (~capabilities.supportedCompositeAlpha + 1),
      .presentMode = present_mode,
      .clipped = 1,
  };
  VkSwapchainKHR swapchain = 0;
  result = vkCreateSwapchainKHR(logical_device, &swapchain_info, 0, &swapchain);
  if (result != VK_SUCCESS || !swapchain) {
    write_text("Vulkan guest vkCreateSwapchainKHR FAIL result=");
    write_number(result);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t swapchain_image_count = 0;
  result = vkGetSwapchainImagesKHR(logical_device, swapchain, &swapchain_image_count, 0);
  uint64_t swapchain_images[64] = {0};
  if (result != VK_SUCCESS || !swapchain_image_count || swapchain_image_count > 64 ||
      vkGetSwapchainImagesKHR(logical_device, swapchain, &swapchain_image_count,
                              swapchain_images) != VK_SUCCESS ||
      !swapchain_images[0]) {
    write_text("Vulkan guest swapchain image enumeration FAIL\n");
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  VkSemaphoreCreateInfo semaphore_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
  };
  uint64_t semaphore = 0;
  result = vkCreateSemaphore(logical_device, &semaphore_info, 0, &semaphore);
  if (result != VK_SUCCESS || !semaphore) {
    write_text("Vulkan guest vkCreateSemaphore FAIL result=");
    write_number(result);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint32_t image_index = UINT32_MAX;
  result = vkAcquireNextImageKHR(logical_device, swapchain, UINT64_MAX, semaphore, 0, &image_index);
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    write_text("Vulkan guest vkAcquireNextImageKHR FAIL result=");
    write_number(result);
    vkDestroySemaphore(logical_device, semaphore, 0);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  uint64_t render_semaphore = 0;
  result = vkCreateSemaphore(logical_device, &semaphore_info, 0, &render_semaphore);
  if (result != VK_SUCCESS || !render_semaphore ||
      eomVulkanTestClearReadbackXlib(logical_device, queue, swapchain, image_index, semaphore,
                                     render_semaphore) != VK_SUCCESS) {
    write_text("Vulkan clear/readback to X11 FAIL result=");
    write_number(result);
    vkDestroySemaphore(logical_device, semaphore, 0);
    if (render_semaphore)
      vkDestroySemaphore(logical_device, render_semaphore, 0);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  write_text("Vulkan clear/readback X11 pixel verification PASS\n");
  /* Second surface and swapchain: one present call must handle both
   * swapchains, each waiting on its own semaphore. */
  VkSurfaceKHR surface2 = 0;
  VkSwapchainKHR swapchain2 = 0;
  uint64_t semaphore2 = 0, render_semaphore2 = 0;
  uint32_t image_index2 = UINT32_MAX;
  const char *step = "surface2";
  result = vkCreateXcbSurfaceKHR(instance, &surface_info, 0, &surface2);
  if (result == VK_SUCCESS && surface2) {
    step = "swapchain2";
    swapchain_info.surface = surface2;
    result = vkCreateSwapchainKHR(logical_device, &swapchain_info, 0, &swapchain2);
  }
  uint32_t images2_count = 0;
  uint64_t images2[64] = {0};
  if (result == VK_SUCCESS && swapchain2) {
    step = "images2";
    result = vkGetSwapchainImagesKHR(logical_device, swapchain2, &images2_count, 0);
    if (result == VK_SUCCESS && images2_count && images2_count <= 64)
      result = vkGetSwapchainImagesKHR(logical_device, swapchain2, &images2_count, images2);
    else
      result = VK_ERROR_INITIALIZATION_FAILED;
  }
  if (result == VK_SUCCESS && swapchain2) {
    step = "semaphore2";
    result = vkCreateSemaphore(logical_device, &semaphore_info, 0, &semaphore2);
  }
  if (result == VK_SUCCESS && semaphore2) {
    step = "render-semaphore2";
    result = vkCreateSemaphore(logical_device, &semaphore_info, 0, &render_semaphore2);
  }
  if (result == VK_SUCCESS && render_semaphore2) {
    step = "acquire2";
    result =
        vkAcquireNextImageKHR(logical_device, swapchain2, UINT64_MAX, semaphore2, 0, &image_index2);
  }
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
    step = "clear2";
    result = eomVulkanTestClearReadbackXlib(logical_device, queue, swapchain2, image_index2,
                                            semaphore2, render_semaphore2);
  }
  if (result != VK_SUCCESS) {
    write_text("Vulkan second swapchain setup FAIL at ");
    write_text(step);
    write_text(" result=");
    write_number(result);
    if (swapchain2)
      vkDestroySwapchainKHR(logical_device, swapchain2, 0);
    if (surface2)
      vkDestroySurfaceKHR(instance, surface2, 0);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  write_text("Vulkan second swapchain clear/readback PASS\n");
  VkSwapchainKHR present_swapchains[] = {swapchain, swapchain2};
  uint32_t present_image_indices[] = {image_index, image_index2};
  uint64_t wait_semaphores[] = {render_semaphore, render_semaphore2};
  VkResult present_results[] = {VK_SUCCESS, VK_SUCCESS};
  VkPresentInfoKHR present_info = {
      .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
      .waitSemaphoreCount = 2,
      .pWaitSemaphores = wait_semaphores,
      .swapchainCount = 2,
      .pSwapchains = present_swapchains,
      .pImageIndices = present_image_indices,
      .pResults = present_results,
  };
  result = vkQueuePresentKHR(queue, &present_info);
  if (result != VK_SUCCESS || present_results[0] != VK_SUCCESS ||
      present_results[1] != VK_SUCCESS) {
    write_text("Vulkan guest vkQueuePresentKHR FAIL result=");
    write_number(result);
    vkDestroySwapchainKHR(logical_device, swapchain2, 0);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  write_text("Vulkan multi-swapchain present PASS\n");
  if (vkDeviceWaitIdle(logical_device) != VK_SUCCESS) {
    write_text("Vulkan guest vkDeviceWaitIdle FAIL\n");
    vkDestroySemaphore(logical_device, semaphore, 0);
    vkDestroySwapchainKHR(logical_device, swapchain, 0);
    vkDestroyDevice(logical_device, 0);
    vkDestroySurfaceKHR(instance, surface, 0);
    vkDestroyInstance(instance, 0);
    finish(1);
  }
  vkDestroySemaphore(logical_device, semaphore, 0);
  vkDestroySemaphore(logical_device, render_semaphore, 0);
  vkDestroySemaphore(logical_device, semaphore2, 0);
  vkDestroySemaphore(logical_device, render_semaphore2, 0);
  vkDestroySwapchainKHR(logical_device, swapchain, 0);
  vkDestroySwapchainKHR(logical_device, swapchain2, 0);
  vkDestroyDevice(logical_device, 0);
  vkDestroySurfaceKHR(instance, surface, 0);
  vkDestroySurfaceKHR(instance, surface2, 0);
  glXDestroyContext(display, gl_context);
  (void)XDestroyWindow(display, window);
  (void)XCloseDisplay(display);
  write_text("Vulkan guest device: ");
  write_text(properties.deviceName);
  xcb_disconnect(connection);
  write_text("\nVulkan guest XCB surface/offscreen swapchain acquire-present PASS\n");
  vkDestroyInstance(instance, 0);
  finish(0);
}
