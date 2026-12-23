#include "eom/vulkan_bridge.h"
#include "eom/vulkan_guest.h"
#include "eom/guest_drm.h"
#include "eom/host_compat.h"
#include <stddef.h>
#include <unistd.h>
#ifdef EOM_VK_TEST_TRANSPORT
#include <string.h>
#endif

static int name_eq(const char *a, const char *b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

#ifndef EOM_VK_TEST_TRANSPORT
/* Host builds of the shim (the regression test) link the real libc. */
void *memset(void *destination, int value, size_t size) {
  unsigned char *bytes = destination;
  for (size_t i = 0; i < size; ++i)
    bytes[i] = (unsigned char)value;
  return destination;
}
#endif

static void copy_bytes(void *destination, const void *source, size_t size) {
  unsigned char *d = destination;
  const unsigned char *s = source;
  for (size_t i = 0; i < size; ++i)
    d[i] = s[i];
}

/* Raw guest write(2) also works in the freestanding probe. */
static void log_call(const char *prefix, const char *name) {
  char buf[160];
  unsigned n = 0;
  for (unsigned i = 0; prefix[i] && n < sizeof(buf); i++)
    buf[n++] = prefix[i];
  for (unsigned i = 0; name[i] && n < sizeof(buf); i++)
    buf[n++] = name[i];
  buf[n++] = '\n';
#ifdef EOM_VK_TEST_TRANSPORT
  if (write(2, buf, n) < 0)
    return;
#elif defined(__x86_64__)
  register long rax __asm__("rax") = 1; /* write */
  register long rdi __asm__("rdi") = 2;
  register long rsi __asm__("rsi") = (long)buf;
  register long rdx __asm__("rdx") = n;
  __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi), "S"(rsi), "d"(rdx)
                   : "rcx", "r11", "memory");
#elif defined(__aarch64__)
  register long x0 __asm__("x0") = 2;
  register long x1 __asm__("x1") = (long)buf;
  register long x2 __asm__("x2") = n;
  register long x8 __asm__("x8") = 64;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
#else
#error Unsupported guest architecture
#endif
}

extern char *getenv(const char *) __attribute__((weak));

static void trace_call(const char *name) {
  if (getenv && getenv("EOM_VULKAN_TRACE"))
    log_call("[VK-CALL] ", name);
}

static VkResult vulkan_call(eom_vulkan_request *request) {
#ifdef EOM_VK_TEST_TRANSPORT
  extern VkResult eom_vk_test_transport(eom_vulkan_request * request);
  return eom_vk_test_transport(request);
#elif defined(__x86_64__)
  int64_t result = EOM_VULKAN_SYSCALL;
  register int64_t r10 __asm__("r10") = 0;
  register int64_t r8 __asm__("r8") = 0;
  register int64_t r9 __asm__("r9") = 0;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(result)
                   : "D"((int64_t)(uintptr_t)request), "S"(0L), "d"(0L), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return (VkResult)result;
#elif defined(__aarch64__)
  register int64_t x0 __asm__("x0") = (int64_t)(uintptr_t)request;
  register int64_t x8 __asm__("x8") = EOM_VULKAN_SYSCALL;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
  return (VkResult)x0;
#else
#error Unsupported guest architecture
#endif
}

/* Reads and validates the DRM PRIME descriptor carried by an imported fd.
 * Only descriptors exported by this process are accepted: the objects[] are
 * in-process tokens that mean nothing elsewhere. */
static int read_drm_descriptor(int fd, struct eom_drm_descriptor *out) {
  if (fd < 0 || !out)
    return -1;
  struct eom_drm_descriptor d;
  long n = pread(fd, &d, sizeof(d), 0);
  if (n != (long)sizeof(d) || !eom_drm_descriptor_valid(&d))
    return -1;
  if (d.kind != EOM_DRM_KIND_SURFACE || d.pid != (uint32_t)getpid())
    return -1;
  if (!d.num_objects || !d.num_planes || d.width == 0 || d.height == 0 ||
      d.width > 16384 || d.height > 16384)
    return -1;
  for (unsigned p = 0; p < d.num_planes; p++)
    if (d.planes[p].object >= d.num_objects || !d.planes[p].pitch)
      return -1;
  *out = d;
  return 0;
}

/* Walks a pNext chain looking for one structure type. Bounded; the chain is
 * guest memory in the calling process. */
static const void *find_chain_struct(const void *head, uint32_t type, int depth) {
  for (const void *node = head; node && depth-- > 0;) {
    struct {
      uint32_t type;
      uint32_t pad;
      const void *next;
    } header;
    copy_bytes(&header, node, sizeof(header));
    if (header.type == type)
      return node;
    node = header.next;
  }
  return NULL;
}

/* The guest fd contract is an eom_drm_descriptor, not a generic dma-buf.
 * Both OPAQUE_FD (the VA-API/PRIME import used by FFmpeg) and DMA_BUF (the
 * handle type libplacebo/mpv asks for) are accepted for such a descriptor;
 * any other fd is rejected before it reaches the bridge. */
static int importable_handle_type(uint32_t handle_type) {
  return handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT ||
         handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
}

VkResult vkGetMemoryFdPropertiesKHR(VkDevice device, uint32_t handle_type, int fd,
                                   VkMemoryFdPropertiesKHR *properties) {
  struct eom_drm_descriptor descriptor;
  if (!properties)
    return VK_ERROR_INITIALIZATION_FAILED;
  properties->memoryTypeBits = 0;
  if (!importable_handle_type(handle_type) || read_drm_descriptor(fd, &descriptor))
    return VK_ERROR_INVALID_EXTERNAL_HANDLE;
  eom_vulkan_request request = {.operation = EOM_VK_GET_MEMORY_FD_PROPERTIES,
                                .argument = {(uintptr_t)device, (uintptr_t)fd,
                                             (uintptr_t)properties, 0, 0, 0}};
  return vulkan_call(&request);
}

/* Export counterpart: re-exports the descriptor transport of an imported
 * memory. The bridge mints a token owned by the VkDeviceMemory and returns a
 * fresh unlinked descriptor file; the caller owns that fd (dup/close are the
 * host's ordinary file descriptor semantics). */
VkResult vkGetMemoryFdKHR(VkDevice device, const VkMemoryGetFdInfoKHR *info, int *fd) {
  if (fd)
    *fd = -1;
  if (!info || !fd)
    return VK_ERROR_INITIALIZATION_FAILED;
  struct {
    uint32_t s_type;
    uint32_t pad;
    const void *next;
    uint64_t memory;
    uint32_t handle_type;
    uint32_t pad2;
  } get;
  copy_bytes(&get, info, sizeof(get));
  if (get.s_type != VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR || !get.memory ||
      !importable_handle_type(get.handle_type))
    return VK_ERROR_INVALID_EXTERNAL_HANDLE;
  eom_vulkan_request request = {.operation = EOM_VK_GET_MEMORY_FD,
                                .argument = {(uintptr_t)device, (uintptr_t)info, (uintptr_t)fd, 0,
                                             0, 0}};
  return vulkan_call(&request);
}

static VkResult validate_memory_import(const void *alloc_info) {
  if (!alloc_info)
    return VK_SUCCESS;
  const VkImportMemoryFdInfoKHR *import =
      find_chain_struct(alloc_info, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, 16);
  if (!import)
    return VK_SUCCESS;
  struct eom_drm_descriptor descriptor;
  if (!importable_handle_type(import->handleType) ||
      read_drm_descriptor(import->fd, &descriptor))
    return VK_ERROR_INVALID_EXTERNAL_HANDLE;
  return VK_SUCCESS;
}

/* VK_EXT_image_drm_format_modifier entry point. The bridge owns the image
 * table and answers only for images it created with DRM tiling. */
VkResult vkGetImageDrmFormatModifierPropertiesEXT(VkDevice device, uint64_t image,
                                                 void *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES,
      .argument = {(uintptr_t)device, (uintptr_t)image, (uintptr_t)properties, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateInstance(const VkInstanceCreateInfo *create_info,
                          const VkAllocationCallbacks *allocator, VkInstance *instance) {
  /* XCB and Xlib use the same XQuartz window IDs and offscreen swapchain.
   * Wayland is kept in the list: the host translates it to a headless (or
   * Metal) surface and never passes it to the ICD. */
  VkInstanceCreateInfo translated;
  const char *extensions[32];
  if (create_info && create_info->enabledExtensionCount <= 32 &&
      create_info->ppEnabledExtensionNames) {
    translated = *create_info;
    translated.ppEnabledExtensionNames = extensions;
    for (uint32_t i = 0; i < translated.enabledExtensionCount; ++i) {
      const char *name = create_info->ppEnabledExtensionNames[i];
      extensions[i] = name && name_eq(name, VK_KHR_XCB_SURFACE_EXTENSION_NAME)
                          ? VK_KHR_XLIB_SURFACE_EXTENSION_NAME
                          : name;
    }
    create_info = &translated;
  }
  eom_vulkan_request request = {
      .operation = EOM_VK_CREATE_INSTANCE,
      .argument = {(uintptr_t)create_info, (uintptr_t)instance, (uintptr_t)allocator, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_INSTANCE,
      .argument = {(uintptr_t)instance, 0, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
                                    VkPhysicalDevice *devices) {
  eom_vulkan_request request = {
      .operation = EOM_VK_ENUMERATE_PHYSICAL_DEVICES,
      .argument = {(uintptr_t)instance, (uintptr_t)count, (uintptr_t)devices, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetPhysicalDeviceProperties(VkPhysicalDevice device,
                                   VkPhysicalDeviceProperties *properties) {
  eom_vulkan_request request = {.operation = EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES,
                                .argument = {(uintptr_t)device, (uintptr_t)properties, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

/* Debug/validation callbacks cannot run guest code on the host framework's
 * thread. Report success with an opaque handle so tools (vulkaninfo, vkcube)
 * continue instead of treating the extension as missing. */
/* The guest header only models the subset the bridge uses, so the debug
 * callback types are passed as opaque pointers (same ABI as the real ones). */
VkResult vkCreateDebugReportCallbackEXT(VkInstance instance, const void *create_info,
                                       const VkAllocationCallbacks *allocator,
                                       void **callback) {
  (void)instance;
  (void)create_info;
  (void)allocator;
  if (!callback)
    return VK_ERROR_INITIALIZATION_FAILED;
  static uint64_t next;
  *callback = (void *)(uintptr_t)(0xe04d000000002000ULL | (++next << 8));
  return VK_SUCCESS;
}

void vkDestroyDebugReportCallbackEXT(VkInstance instance, void *callback,
                                    const VkAllocationCallbacks *allocator) {
  (void)instance;
  (void)callback;
  (void)allocator;
}

VkResult vkCreateDebugUtilsMessengerEXT(VkInstance instance, const void *create_info,
                                       const VkAllocationCallbacks *allocator,
                                       void **messenger) {
  (void)instance;
  (void)create_info;
  (void)allocator;
  if (!messenger)
    return VK_ERROR_INITIALIZATION_FAILED;
  static uint64_t next;
  *messenger = (void *)(uintptr_t)(0xe04d000000003000ULL | (++next << 8));
  return VK_SUCCESS;
}

void vkDestroyDebugUtilsMessengerEXT(VkInstance instance, void *messenger,
                                    const VkAllocationCallbacks *allocator) {
  (void)instance;
  (void)messenger;
  (void)allocator;
}

/* Optional entry points vkcube probes through the dispatch table. The
 * bridge does not need their work; returning success/zero keeps the tool
 * from branching into a NULL slot. */
VkResult vkCreatePipelineCache(VkDevice device, const void *create_info,
                               const VkAllocationCallbacks *allocator, uint64_t *pipeline_cache) {
  (void)device;
  (void)create_info;
  (void)allocator;
  if (pipeline_cache)
    *pipeline_cache = 0;
  return VK_SUCCESS;
}

void vkDestroyPipelineCache(VkDevice device, uint64_t pipeline_cache,
                            const VkAllocationCallbacks *allocator) {
  (void)device;
  (void)pipeline_cache;
  (void)allocator;
}

void vkCmdBeginDebugUtilsLabelEXT(void *command_buffer, const void *label_info) {
  (void)command_buffer;
  (void)label_info;
}

void vkCmdEndDebugUtilsLabelEXT(void *command_buffer) { (void)command_buffer; }

VkResult vkSetDebugUtilsObjectNameEXT(VkDevice device, const void *name_info) {
  (void)device;
  (void)name_info;
  return VK_SUCCESS;
}

VkResult vkGetPastPresentationTimingGOOGLE(VkDevice device, VkSwapchainKHR swapchain,
                                          uint32_t *count, void *timings) {
  (void)device;
  (void)swapchain;
  (void)timings;
  if (count)
    *count = 0;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

VkResult vkGetRefreshCycleDurationGOOGLE(VkDevice device, VkSwapchainKHR swapchain,
                                        void *properties) {
  (void)device;
  (void)swapchain;
  (void)properties;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

VkResult vkGetDisplayPlaneCapabilitiesKHR(VkPhysicalDevice device, uint32_t mode,
                                         uint32_t plane, void *capabilities) {
  (void)device;
  (void)mode;
  (void)plane;
  (void)capabilities;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

VkResult vkCreateHeadlessSurfaceEXT(VkInstance instance,
                                    const VkHeadlessSurfaceCreateInfoEXT *create_info,
                                    const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_HEADLESS_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateMetalSurfaceEXT(VkInstance instance,
                                 const VkMetalSurfaceCreateInfoEXT *create_info,
                                 const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_MACOS_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

/* ---- Wayland presentation for Vulkan -------------------------------
 * The guest owns the Wayland connection and wl_surface. The host renders
 * through MoltenVK into an offscreen image and reads it back into the
 * wl_shm buffer we pass on present; we attach and commit it here. All
 * Wayland entry points are resolved with dlopen so the shim keeps building
 * without wayland-client headers or link-time dependencies. */
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern void *malloc(unsigned long);
extern void free(void *);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern int munmap(void *, unsigned long);
extern int close(int);
extern int memfd_create(const char *, unsigned);

#if defined(__APPLE__)
/* The host has no memfd_create; the host test binaries link the compat
 * implementation from src/lib/sys/host_compat.c. */
int memfd_create(const char *name, unsigned flags)
{
  return eom_host_memfd(name, flags);
}
#endif

typedef struct {
  uint64_t surface;
  void *display;
  void *wl_surface;
  void *shm;
  void *queue;
} eom_vkwl_surface;
#define EOM_VK_WL_SURFACES 8
static eom_vkwl_surface vkwl_surfaces[EOM_VK_WL_SURFACES];
typedef struct {
  uint64_t swapchain;
  eom_vkwl_surface *surface;
  uint32_t width, height;
} eom_vkwl_swapchain;
#define EOM_VK_WL_SWAPCHAINS 8
static eom_vkwl_swapchain vkwl_swapchains[EOM_VK_WL_SWAPCHAINS];

typedef void *(*vkwl_marshal_t)(void *, unsigned, const void *, unsigned, unsigned, ...);
typedef int (*vkwl_add_listener_t)(void *, const void *, void *);
typedef unsigned (*vkwl_get_version_t)(void *);
typedef void (*vkwl_destroy_t)(void *);
typedef void *(*vkwl_create_queue_t)(void *);
typedef void (*vkwl_set_queue_t)(void *, void *);
typedef int (*vkwl_roundtrip_queue_t)(void *, void *);
typedef int (*vkwl_dispatch_queue_pending_t)(void *, void *);
typedef int (*vkwl_flush_t)(void *);
static vkwl_marshal_t vkwl_marshal;
static vkwl_add_listener_t vkwl_add_listener;
static vkwl_get_version_t vkwl_get_version;
static vkwl_destroy_t vkwl_proxy_destroy;
static vkwl_create_queue_t vkwl_create_queue;
static vkwl_set_queue_t vkwl_set_queue;
static vkwl_roundtrip_queue_t vkwl_roundtrip_queue;
static vkwl_dispatch_queue_pending_t vkwl_dispatch_queue_pending;
static vkwl_flush_t vkwl_flush;
static void *vkwl_lib, *vkwl_shm_interface, *vkwl_registry_interface;
static void *vkwl_shm_pool_interface, *vkwl_buffer_interface;

static int vkwl_load(void) {
  if (!vkwl_lib)
    vkwl_lib = dlopen("libwayland-client.so.0", 2);
  if (!vkwl_lib)
    return 0;
  if (!vkwl_marshal) {
    vkwl_marshal = (vkwl_marshal_t)dlsym(vkwl_lib, "wl_proxy_marshal_flags");
    vkwl_add_listener = (vkwl_add_listener_t)dlsym(vkwl_lib, "wl_proxy_add_listener");
    vkwl_get_version = (vkwl_get_version_t)dlsym(vkwl_lib, "wl_proxy_get_version");
    vkwl_proxy_destroy = (vkwl_destroy_t)dlsym(vkwl_lib, "wl_proxy_destroy");
    vkwl_create_queue = (vkwl_create_queue_t)dlsym(vkwl_lib, "wl_display_create_queue");
    vkwl_set_queue = (vkwl_set_queue_t)dlsym(vkwl_lib, "wl_proxy_set_queue");
    vkwl_roundtrip_queue =
        (vkwl_roundtrip_queue_t)dlsym(vkwl_lib, "wl_display_roundtrip_queue");
    vkwl_dispatch_queue_pending =
        (vkwl_dispatch_queue_pending_t)dlsym(vkwl_lib, "wl_display_dispatch_queue_pending");
    vkwl_flush = (vkwl_flush_t)dlsym(vkwl_lib, "wl_display_flush");
    vkwl_shm_interface = dlsym(vkwl_lib, "wl_shm_interface");
    vkwl_registry_interface = dlsym(vkwl_lib, "wl_registry_interface");
    vkwl_shm_pool_interface = dlsym(vkwl_lib, "wl_shm_pool_interface");
    vkwl_buffer_interface = dlsym(vkwl_lib, "wl_buffer_interface");
  }
  return vkwl_marshal && vkwl_add_listener && vkwl_get_version && vkwl_proxy_destroy &&
         vkwl_create_queue && vkwl_set_queue && vkwl_roundtrip_queue &&
         vkwl_dispatch_queue_pending && vkwl_flush && vkwl_shm_interface &&
         vkwl_registry_interface && vkwl_shm_pool_interface && vkwl_buffer_interface;
}

struct eom_vkwl_registry_listener {
  void (*global)(void *, void *, unsigned, const char *, unsigned);
  void (*global_remove)(void *, void *, unsigned);
};
static void vkwl_global(void *data, void *registry, unsigned name, const char *interface,
                        unsigned version) {
  eom_vkwl_surface *s = data;
  (void)version;
  if (!s->shm && name_eq(interface, "wl_shm"))
    s->shm = vkwl_marshal(registry, 0 /* bind */, vkwl_shm_interface,
                         vkwl_get_version(registry), 0, name,
                         *(const char *const *)vkwl_shm_interface, 1, 0);
}
static void vkwl_global_remove(void *data, void *registry, unsigned name) {
  (void)data;
  (void)registry;
  (void)name;
}
static const struct eom_vkwl_registry_listener vkwl_registry_listener = {
    vkwl_global, vkwl_global_remove};

static int vkwl_ensure_shm(eom_vkwl_surface *s) {
  if (s->shm)
    return 1;
  if (!vkwl_load() || !s->display)
    return 0;
  if (!s->queue)
    s->queue = vkwl_create_queue(s->display);
  if (!s->queue)
    return 0;
  void *registry = vkwl_marshal(s->display, 1 /* get_registry */, vkwl_registry_interface,
                                vkwl_get_version(s->display), 0, 0);
  if (!registry)
    return 0;
  vkwl_set_queue(registry, s->queue);
  vkwl_add_listener(registry, &vkwl_registry_listener, s);
  int rt = vkwl_roundtrip_queue(s->display, s->queue);
  vkwl_proxy_destroy(registry);
  return s->shm != 0 && rt >= 0;
}

#define EOM_VK_WL_SLOTS 3
typedef struct {
  void *buffer;
  unsigned char *map;
  unsigned long size;
  int busy, width, height;
} eom_vkwl_slot;
static eom_vkwl_slot vkwl_slots[EOM_VK_WL_SLOTS];
static unsigned vkwl_slot_next;
struct eom_vkwl_buffer_listener {
  void (*release)(void *, void *);
};
static void vkwl_buffer_release(void *data, void *buffer) {
  (void)buffer;
  ((eom_vkwl_slot *)data)->busy = 0;
}
static const struct eom_vkwl_buffer_listener vkwl_buffer_listener = {
    vkwl_buffer_release};

static eom_vkwl_slot *vkwl_slot_get(eom_vkwl_surface *surface, int w, int h) {
  unsigned long size = (unsigned long)w * (unsigned long)h * 4;
  for (int attempt = 0; attempt < 2; attempt++) {
    for (unsigned k = 0; k < EOM_VK_WL_SLOTS; k++) {
      eom_vkwl_slot *s = &vkwl_slots[(vkwl_slot_next + k) % EOM_VK_WL_SLOTS];
      if (s->busy)
        continue;
      if (s->buffer && (s->width != w || s->height != h)) {
        vkwl_marshal(s->buffer, 0 /* destroy */, 0, vkwl_get_version(s->buffer), 1);
        munmap(s->map, s->size);
        s->buffer = 0;
        s->map = 0;
      }
      if (!s->buffer) {
        void *map, *pool, *buffer;
        int fd = memfd_create("eom-vk-wayland", 1);
        if (fd < 0)
          return 0;
        if (ftruncate(fd, (long)size)) {
          close(fd);
          return 0;
        }
        map = mmap(0, size, 3, 1, fd, 0);
        pool = vkwl_marshal(surface->shm, 0 /* create_pool */, vkwl_shm_pool_interface,
                            vkwl_get_version(surface->shm), 0, 0, fd, (int)size);
        buffer = pool ? vkwl_marshal(pool, 0 /* create_buffer */, vkwl_buffer_interface,
                                    vkwl_get_version(pool), 0, 0, 0, w, h, w * 4, 0)
                      : 0;
        if (pool)
          vkwl_marshal(pool, 1 /* destroy */, 0, vkwl_get_version(pool), 1);
        close(fd);
        if (map == (void *)-1 || !buffer) {
          if (map != (void *)-1)
            munmap(map, size);
          return 0;
        }
        s->buffer = buffer;
        s->map = map;
        s->size = size;
        s->width = w;
        s->height = h;
        vkwl_set_queue(buffer, surface->queue);
        vkwl_add_listener(buffer, &vkwl_buffer_listener, s);
      }
      s->busy = 1;
      vkwl_slot_next = (unsigned)(s - vkwl_slots) + 1;
      return s;
    }
    vkwl_dispatch_queue_pending(surface->display, surface->queue);
    vkwl_roundtrip_queue(surface->display, surface->queue);
  }
  return 0;
}

static void vkwl_commit(eom_vkwl_surface *surface, eom_vkwl_slot *slot) {
  vkwl_marshal(surface->wl_surface, 1 /* attach */, 0,
               vkwl_get_version(surface->wl_surface), 0, slot->buffer, 0, 0);
  vkwl_marshal(surface->wl_surface, 2 /* damage */, 0,
               vkwl_get_version(surface->wl_surface), 0, 0, 0, slot->width,
               slot->height);
  vkwl_marshal(surface->wl_surface, 6 /* commit */, 0,
               vkwl_get_version(surface->wl_surface), 0);
  vkwl_flush(surface->display);
}

static eom_vkwl_surface *vkwl_surface_find(uint64_t token) {
  for (int i = 0; i < EOM_VK_WL_SURFACES; i++)
    if (vkwl_surfaces[i].surface == token)
      return &vkwl_surfaces[i];
  return 0;
}
static eom_vkwl_swapchain *vkwl_swapchain_find(uint64_t token) {
  for (int i = 0; i < EOM_VK_WL_SWAPCHAINS; i++)
    if (vkwl_swapchains[i].swapchain == token)
      return &vkwl_swapchains[i];
  return 0;
}

VkResult vkCreateXlibSurfaceKHR(VkInstance instance, const VkXlibSurfaceCreateInfoKHR *create_info,
                                const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_XLIB_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateXcbSurfaceKHR(VkInstance instance, const VkXcbSurfaceCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  if (!create_info || create_info->sType != VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR)
    return VK_ERROR_INITIALIZATION_FAILED;
  VkXlibSurfaceCreateInfoKHR translated = {
      .sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR,
      .pNext = create_info->pNext,
      .flags = create_info->flags,
      .dpy = create_info->connection,
      .window = create_info->window,
  };
  return vkCreateXlibSurfaceKHR(instance, &translated, allocator, surface);
}

VkBool32 vkGetPhysicalDeviceXcbPresentationSupportKHR(VkPhysicalDevice device,
                                                       uint32_t queue_family, void *connection,
                                                       uint32_t visual) {
  VkBool32 supported = 0;
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_XCB_PRESENTATION_SUPPORT,
      .argument = {(uintptr_t)device, queue_family, (uintptr_t)connection, visual,
                   (uintptr_t)&supported, 0},
  };
  return vulkan_call(&request) == VK_SUCCESS && supported;
}

void vkDestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                         const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SURFACE,
      .argument = {(uintptr_t)instance, surface, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
  eom_vkwl_surface *gone = vkwl_surface_find((uint64_t)surface);
  if (gone) {
    for (int i = 0; i < EOM_VK_WL_SWAPCHAINS; i++)
      if (vkwl_swapchains[i].surface == gone)
        vkwl_swapchains[i] = (eom_vkwl_swapchain){0};
    *gone = (eom_vkwl_surface){0};
  }
}

void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice device, uint32_t *count,
                                              VkQueueFamilyProperties *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_QUEUE_FAMILY_PROPERTIES,
      .argument = {(uintptr_t)device, (uintptr_t)count, (uintptr_t)properties, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice device, uint32_t queue_family,
                                              VkSurfaceKHR surface, VkBool32 *supported) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_SUPPORT,
      .argument = {(uintptr_t)device, queue_family, surface, (uintptr_t)supported, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   VkSurfaceCapabilitiesKHR *capabilities) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_CAPABILITIES,
      .argument = {(uintptr_t)device, surface, (uintptr_t)capabilities, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                              uint32_t *count, VkSurfaceFormatKHR *formats) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_FORMATS,
      .argument = {(uintptr_t)device, surface, (uintptr_t)count, (uintptr_t)formats, 0, 0}};
  return vulkan_call(&request);
}

/* The *2 KHR variants wrap the 1.0 queries: VkPhysicalDeviceSurfaceInfo2KHR
 * carries the surface after sType/pNext, and the output structures carry the
 * 1.0 payload after their own sType/pNext. */
VkResult vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice device,
                                                   const void *surface_info,
                                                   void *capabilities) {
  if (!surface_info || !capabilities)
    return VK_ERROR_INITIALIZATION_FAILED;
  uint64_t surface = 0;
  copy_bytes(&surface, (const char *)surface_info + 16, sizeof(surface));
  return vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      device, (VkSurfaceKHR)surface,
      (VkSurfaceCapabilitiesKHR *)((char *)capabilities + 16));
}

VkResult vkGetPhysicalDeviceSurfaceFormats2KHR(VkPhysicalDevice device,
                                               const void *surface_info, uint32_t *count,
                                               void *formats) {
  if (!surface_info || !count)
    return VK_ERROR_INITIALIZATION_FAILED;
  uint64_t surface = 0;
  copy_bytes(&surface, (const char *)surface_info + 16, sizeof(surface));
  if (!formats)
    return vkGetPhysicalDeviceSurfaceFormatsKHR(device, (VkSurfaceKHR)surface, count, NULL);
  uint32_t capacity = *count > 32 ? 32 : *count;
  VkSurfaceFormatKHR local[32];
  uint32_t n = capacity;
  VkResult result =
      vkGetPhysicalDeviceSurfaceFormatsKHR(device, (VkSurfaceKHR)surface, &n, local);
  if (result != VK_SUCCESS && result != VK_INCOMPLETE)
    return result;
  for (uint32_t i = 0; i < n; ++i)
    copy_bytes((char *)formats + (size_t)i * 24 + 16, &local[i], sizeof(local[i]));
  *count = n;
  return result;
}

VkResult vkGetPhysicalDeviceSurfaceCapabilities2EXT(VkPhysicalDevice device,
                                                   VkSurfaceKHR surface, void *capabilities) {
  if (!capabilities)
    return VK_ERROR_INITIALIZATION_FAILED;
  memset((char *)capabilities + 16, 0, sizeof(VkSurfaceCapabilitiesKHR) + sizeof(uint32_t));
  return vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      device, surface, (VkSurfaceCapabilitiesKHR *)((char *)capabilities + 16));
}

VkResult vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice device, VkSurfaceKHR surface,
                                                   uint32_t *count, uint32_t *modes) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SURFACE_PRESENT_MODES,
      .argument = {(uintptr_t)device, surface, (uintptr_t)count, (uintptr_t)modes, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *create_info,
                        const VkAllocationCallbacks *allocator, VkDevice *device) {
  trace_call("vkCreateDevice");
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_DEVICE,
                                .argument = {(uintptr_t)physical_device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)device, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_DEVICE,
                                .argument = {(uintptr_t)device, (uintptr_t)allocator, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkDeviceWaitIdle(VkDevice device) {
  eom_vulkan_request request = {.operation = EOM_VK_DEVICE_WAIT_IDLE,
                                .argument = {(uintptr_t)device, 0, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetDeviceQueue(VkDevice device, uint32_t queue_family, uint32_t queue_index,
                      VkQueue *queue) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_DEVICE_QUEUE,
      .argument = {(uintptr_t)device, queue_family, queue_index, (uintptr_t)queue, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *create_info,
                              const VkAllocationCallbacks *allocator, VkSwapchainKHR *swapchain) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SWAPCHAIN,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)swapchain, 0, 0}};
  VkResult result = vulkan_call(&request);
  if (result == VK_SUCCESS && create_info && swapchain && *swapchain) {
    eom_vkwl_surface *surface = vkwl_surface_find((uint64_t)create_info->surface);
    if (surface) {
      for (int i = 0; i < EOM_VK_WL_SWAPCHAINS; i++)
        if (!vkwl_swapchains[i].swapchain) {
          vkwl_swapchains[i].swapchain = *swapchain;
          vkwl_swapchains[i].surface = surface;
          vkwl_swapchains[i].width = create_info->imageExtent.width;
          vkwl_swapchains[i].height = create_info->imageExtent.height;
          break;
        }
    }
  }
  return result;
}

VkResult vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t *count,
                                 uint64_t *images) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_SWAPCHAIN_IMAGES,
      .argument = {(uintptr_t)device, swapchain, (uintptr_t)count, (uintptr_t)images, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                           const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SWAPCHAIN,
      .argument = {(uintptr_t)device, swapchain, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
  for (int i = 0; i < EOM_VK_WL_SWAPCHAINS; i++)
    if (vkwl_swapchains[i].swapchain == (uint64_t)swapchain)
      vkwl_swapchains[i] = (eom_vkwl_swapchain){0};
}

VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *present_info) {
  eom_vkwl_swapchain *wayland = 0;
  if (present_info && present_info->swapchainCount == 1 && present_info->pSwapchains)
    wayland = vkwl_swapchain_find((uint64_t)present_info->pSwapchains[0]);
  if (wayland && wayland->surface && wayland->width && wayland->height &&
      vkwl_ensure_shm(wayland->surface)) {
    eom_vkwl_slot *slot = vkwl_slot_get(wayland->surface, (int)wayland->width,
                                       (int)wayland->height);
    if (slot) {
      eom_vulkan_request request = {
          .operation = EOM_VK_QUEUE_PRESENT,
          .argument = {(uintptr_t)queue, (uintptr_t)present_info, (uintptr_t)slot->map,
                       slot->size, 0, 0}};
      VkResult result = vulkan_call(&request);
      if (result == VK_SUCCESS)
        vkwl_commit(wayland->surface, slot);
      else
        slot->busy = 0;
      return result;
    }
  }
  eom_vulkan_request request = {
      .operation = EOM_VK_QUEUE_PRESENT,
      .argument = {(uintptr_t)queue, (uintptr_t)present_info, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *create_info,
                           const VkAllocationCallbacks *allocator, uint64_t *semaphore) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SEMAPHORE,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)semaphore, 0, 0}};
  return vulkan_call(&request);
}

void vkDestroySemaphore(VkDevice device, uint64_t semaphore,
                        const VkAllocationCallbacks *allocator) {
  eom_vulkan_request request = {
      .operation = EOM_VK_DESTROY_SEMAPHORE,
      .argument = {(uintptr_t)device, semaphore, (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                               uint64_t semaphore, uint64_t fence, uint32_t *image_index) {
  eom_vulkan_request request = {.operation = EOM_VK_ACQUIRE_NEXT_IMAGE,
                                .argument = {(uintptr_t)device, swapchain, timeout, semaphore,
                                             fence, (uintptr_t)image_index}};
  return vulkan_call(&request);
}

VkResult eomVulkanTestClearReadbackXlib(VkDevice device, VkQueue queue, VkSwapchainKHR swapchain,
                                        uint32_t image_index, uint64_t acquire_semaphore,
                                        uint64_t present_semaphore) {
  eom_vulkan_request request = {.operation = EOM_VK_TEST_CLEAR_READBACK_XLIB,
                                .argument = {(uintptr_t)device, (uintptr_t)queue, swapchain,
                                             image_index, acquire_semaphore, present_semaphore}};
  return vulkan_call(&request);
}

/* The guest's Vulkan loader fetches every entry point through these. Only
 * the bridged subset exists here; anything else stays NULL so callers can
 * fall back or report the missing extension. */
typedef void (*eom_vk_proc_fn)(void);
eom_vk_proc_fn vkGetInstanceProcAddr(VkInstance instance, const char *name);
eom_vk_proc_fn vkGetDeviceProcAddr(VkDevice device, const char *name);
VkResult vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count, void *properties);
VkResult vkEnumerateInstanceLayerProperties(uint32_t *count, void *properties);
VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                              uint32_t *count, void *properties);
VkResult vkCreateWaylandSurfaceKHR(VkInstance instance,
                                   const VkWaylandSurfaceCreateInfoKHR *create_info,
                                   const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface);
VkBool32 vkGetPhysicalDeviceWaylandPresentationSupportKHR(VkPhysicalDevice device,
                                                          uint32_t queue_family,
                                                          void *display);
VkResult vkCreateDisplayPlaneSurfaceKHR(VkInstance instance, const void *create_info,
                                        const void *allocator, VkSurfaceKHR *surface);
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice device, uint32_t *count,
                                               void *properties);
VkResult vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                 void *properties);
VkResult vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                      void *properties);
VkResult vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice device, uint32_t plane_index,
                                               uint32_t *count, void *displays);
VkResult vkGetDisplayModePropertiesKHR(VkPhysicalDevice device, uint64_t display, uint32_t *count,
                                       void *properties);
VkResult vkEnumerateInstanceVersion(uint32_t *api_version);
void vkGetPhysicalDeviceFeatures(VkPhysicalDevice device, void *features);
void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, void *features);
void vkGetPhysicalDeviceExternalFenceProperties(VkPhysicalDevice device, const void *info,
                                                 void *properties);
void vkGetPhysicalDeviceExternalSemaphoreProperties(VkPhysicalDevice device, const void *info,
                                                     void *properties);
void vkGetPhysicalDeviceExternalBufferProperties(VkPhysicalDevice device, const void *info,
                                                 void *properties);
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice device, uint32_t format, void *properties);
void vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice device, uint32_t format, void *properties);
VkResult vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice device, const void *info,
                                                   void *properties);
VkResult vkGetImageMemoryRequirements2(VkDevice device, const void *info, void *requirements);
VkResult vkGetImageMemoryRequirements2KHR(VkDevice device, const void *info, void *requirements);
VkResult vkGetBufferMemoryRequirements2(VkDevice device, const void *info, void *requirements);
VkResult vkEnumerateDeviceLayerProperties(VkPhysicalDevice device, uint32_t *count, void *properties);
void vkGetDeviceQueue2(VkDevice device, const void *info, VkQueue *queue);
/* KHR aliases of the core 1.1 queries (chain structs carry the payload after
 * sType/pNext). */
void vkGetPhysicalDeviceFeatures2KHR(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice device, void *properties);
void vkGetPhysicalDeviceFormatProperties2KHR(VkPhysicalDevice device, uint32_t format,
                                            void *properties);
VkResult vkGetPhysicalDeviceImageFormatProperties2KHR(VkPhysicalDevice device,
                                                    const void *info, void *properties);
VkResult vkAllocateCommandBuffers(VkDevice device, const void *alloc_info, void *buffers);
VkResult vkCreateDescriptorSetLayout(VkDevice device, const void *create_info,
                                    const void *allocator, void *layout);
void vkGetDescriptorSetLayoutSupport(VkDevice device, const void *create_info, void *support);
VkResult vkCreateDescriptorPool(VkDevice device, const void *create_info,
                               const void *allocator, void *pool);
VkResult vkAllocateDescriptorSets(VkDevice device, const void *alloc_info, void *sets);
VkResult vkAllocateMemory(VkDevice device, const void *alloc_info, const void *allocator,
                         void *memory);
VkResult vkBeginCommandBuffer(void *buffer, const void *begin_info);
VkResult vkEndCommandBuffer(void *buffer);
VkResult vkCreateBuffer(VkDevice device, const void *create_info, const void *allocator,
                       void *buffer);
VkResult vkBindBufferMemory(VkDevice device, void *buffer, void *memory, uint64_t offset);
VkResult vkBindImageMemory(VkDevice device, void *image, void *memory, uint64_t offset);
void vkCmdBeginRenderPass(void *buffer, const void *begin_info, unsigned contents);
void vkCmdEndRenderPass(void *buffer);
void vkCmdBeginRenderPass2(void *buffer, const void *begin_info, const void *subpass_info);
void vkCmdEndRenderPass2(void *buffer, const void *subpass_info);
void vkCmdBeginRendering(void *buffer, const void *rendering_info);
void vkCmdEndRendering(void *buffer);
void vkCmdBindDescriptorSets(void *buffer, unsigned bind_point, void *layout, unsigned first,
                            unsigned count, const void *sets, unsigned dynamic_count,
                            const void *dynamic_offsets);
void vkCmdBindPipeline(void *buffer, unsigned bind_point, void *pipeline);
void vkCmdBindVertexBuffers(void *buffer, unsigned first, unsigned count, const void *buffers,
                            const void *offsets);
void vkCmdBindVertexBuffers2(void *buffer, unsigned first, unsigned count, const void *buffers,
                            const void *offsets, const void *sizes, const void *strides);
static void destroy_object(VkDevice device, void *object, const void *allocator, unsigned kind) {
  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_OBJECT,
                                .argument = {(uintptr_t)device, (uintptr_t)object,
                                             (uintptr_t)allocator, (uintptr_t)kind, 0, 0}};
  (void)vulkan_call(&request);
}
void vkDestroyDescriptorPool(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 0); }
void vkDestroySampler(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 1); }
void vkDestroyImageView(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 2); }
void vkDestroyShaderModule(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 3); }
void vkDestroyRenderPass(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 4); }
void vkDestroyPipeline(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 5); }
void vkDestroyDescriptorSetLayout(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 6); }
void vkDestroyFence(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 7); }
void vkDestroyFramebuffer(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 8); }
void vkDestroyImage(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 9); }
void vkDestroyBufferView(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 12); }
VkResult vkCreateBufferView(VkDevice device, const void *create_info, const void *allocator,
                            uint64_t *view) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_BUFFER_VIEW,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)view, 0, 0}};
  return vulkan_call(&request);
}
void vkDestroyPipelineLayout(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 10); }
void vkFreeMemory(VkDevice d, void *o, const void *a) { destroy_object(d, o, a, 11); }

VkResult vkWaitForFences(VkDevice device, unsigned count, const void *fences, unsigned wait_all,
                        uint64_t timeout) {
  eom_vulkan_request request = {.operation = EOM_VK_WAIT_FOR_FENCES,
                                .argument = {(uintptr_t)device, (uintptr_t)count,
                                             (uintptr_t)fences, (uintptr_t)wait_all,
                                             (uintptr_t)timeout, 0}};
  return vulkan_call(&request);
}

void vkUpdateDescriptorSets(VkDevice device, unsigned write_count, const void *writes,
                            unsigned copy_count, const void *copies) {
  eom_vulkan_request request = {.operation = EOM_VK_UPDATE_DESCRIPTOR_SETS,
                                .argument = {(uintptr_t)device, (uintptr_t)write_count,
                                             (uintptr_t)writes, (uintptr_t)copy_count,
                                             (uintptr_t)copies, 0}};
  (void)vulkan_call(&request);
}

/* Descriptor update templates are emulated here: Zink always creates them,
 * and vkUpdateDescriptorSets already translates every descriptor type they
 * carry. Only DESCRIPTOR_SET templates are modeled; push descriptors are not
 * advertised by this shim. */
#define EOM_VK_TEMPLATE_TAG UINT64_C(0xd000000000000000)
#define EOM_VK_TEMPLATE_INDEX_MASK UINT64_C(0xff)
#define EOM_VK_MAX_TEMPLATES 64
#define EOM_VK_MAX_TEMPLATE_ENTRIES 16
#define EOM_VK_MAX_TEMPLATE_DESCRIPTORS 64

typedef struct {
  unsigned binding, array_element, count, type;
  unsigned long offset, stride;
} eom_vk_template_entry;

typedef struct {
  int used;
  unsigned entry_count;
  eom_vk_template_entry entries[EOM_VK_MAX_TEMPLATE_ENTRIES];
} eom_vk_template;

static eom_vk_template template_slots[EOM_VK_MAX_TEMPLATES];

static void format_hex(char *out, unsigned long long value);
static void put_line(const char *a, const char *b, const char *c);

static void tmpl_trace(const char *label, unsigned long long value) {
  if (!getenv || !getenv("EOM_VULKAN_TRACE"))
    return;
  char hex[24];
  format_hex(hex, value);
  put_line(label, hex, "");
}

VkResult vkCreateDescriptorUpdateTemplate(VkDevice device, const void *create_info,
                                         const void *allocator, uint64_t *out_template) {
  (void)device;
  (void)allocator;
  if (!create_info || !out_template)
    return VK_ERROR_INITIALIZATION_FAILED;
  const unsigned char *info = create_info;
  unsigned count = 0, template_type = 0;
  const void *entries = 0;
  copy_bytes(&count, info + 20, 4);
  copy_bytes(&entries, info + 24, 8);
  copy_bytes(&template_type, info + 32, 4);
  tmpl_trace("[VK-TMPL] count=", count);
  tmpl_trace("[VK-TMPL] type=", template_type);
  tmpl_trace("[VK-TMPL] entries=", (unsigned long long)(uintptr_t)entries);
  /* VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET = 0 */
  if (template_type != 0 || !count || count > EOM_VK_MAX_TEMPLATE_ENTRIES || !entries) {
    tmpl_trace("[VK-TMPL] reject template=", template_type);
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  int slot = -1;
  for (int i = 0; i < EOM_VK_MAX_TEMPLATES; ++i)
    if (!template_slots[i].used) {
      slot = i;
      break;
    }
  if (slot < 0)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  template_slots[slot].used = 1;
  template_slots[slot].entry_count = count;
  for (unsigned i = 0; i < count; ++i) {
    const unsigned char *e = (const unsigned char *)entries + (unsigned long)i * 32;
    eom_vk_template_entry *dst = &template_slots[slot].entries[i];
    copy_bytes(&dst->binding, e + 0, 4);
    copy_bytes(&dst->array_element, e + 4, 4);
    copy_bytes(&dst->count, e + 8, 4);
    copy_bytes(&dst->type, e + 12, 4);
    copy_bytes(&dst->offset, e + 16, 8);
    copy_bytes(&dst->stride, e + 24, 8);
    tmpl_trace("[VK-TMPL] binding=", dst->binding);
    tmpl_trace("[VK-TMPL] type=", dst->type);
    tmpl_trace("[VK-TMPL] count=", dst->count);
    tmpl_trace("[VK-TMPL] offset=", dst->offset);
    tmpl_trace("[VK-TMPL] stride=", dst->stride);
    if (!dst->count || dst->count > EOM_VK_MAX_TEMPLATE_DESCRIPTORS) {
      template_slots[slot].used = 0;
      return VK_ERROR_INITIALIZATION_FAILED;
    }
  }
  *out_template = EOM_VK_TEMPLATE_TAG | (uint64_t)(slot + 1);
  return VK_SUCCESS;
}

typedef struct {
  uint32_t s_type;
  uint32_t pad;
  const void *next;
  uint64_t set;
  uint32_t binding;
  uint32_t array_element;
  uint32_t descriptor_count;
  uint32_t descriptor_type;
  const void *image_info;
  const void *buffer_info;
  const void *texel_buffer_views;
} eom_vk_write_descriptor_set;

typedef union {
  struct {
    uint64_t sampler;
    uint64_t image_view;
    uint32_t image_layout;
    uint32_t pad;
  } image;
  struct {
    uint64_t buffer;
    uint64_t offset;
    uint64_t range;
  } buffer;
  uint64_t view;
} eom_vk_descriptor_payload;

static eom_vk_descriptor_payload template_payload[EOM_VK_MAX_TEMPLATE_ENTRIES]
                                                [EOM_VK_MAX_TEMPLATE_DESCRIPTORS];
static eom_vk_write_descriptor_set template_writes[EOM_VK_MAX_TEMPLATE_ENTRIES];

void vkUpdateDescriptorSetWithTemplate(VkDevice device, uint64_t set, uint64_t templ,
                                      const void *data) {
  unsigned index = (unsigned)(templ & EOM_VK_TEMPLATE_INDEX_MASK);
  if ((templ & ~EOM_VK_TEMPLATE_INDEX_MASK) != EOM_VK_TEMPLATE_TAG || !index ||
      index > EOM_VK_MAX_TEMPLATES || !data)
    return;
  eom_vk_template *slot = &template_slots[index - 1];
  if (!slot->used)
    return;
  tmpl_trace("[VK-TMPL] update index=", index);
  tmpl_trace("[VK-TMPL]   set=", set);
  for (unsigned i = 0; i < slot->entry_count; ++i) {
    const eom_vk_template_entry *entry = &slot->entries[i];
    eom_vk_write_descriptor_set *write = &template_writes[i];
    write->s_type = 35; /* VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET */
    write->pad = 0;
    write->next = 0;
    write->set = set;
    write->binding = entry->binding;
    write->array_element = entry->array_element;
    write->descriptor_count = entry->count;
    write->descriptor_type = entry->type;
    write->image_info = 0;
    write->buffer_info = 0;
    write->texel_buffer_views = 0;
    for (unsigned j = 0; j < entry->count; ++j) {
      const unsigned char *src =
          (const unsigned char *)data + entry->offset + (unsigned long)j * entry->stride;
      eom_vk_descriptor_payload *payload = &template_payload[i][j];
      if (entry->type <= 3 || entry->type == 10) {
        copy_bytes(&payload->image, src, 24);
        write->image_info = template_payload[i];
      } else if (entry->type >= 6 && entry->type <= 9) {
        copy_bytes(&payload->buffer, src, 24);
        write->buffer_info = template_payload[i];
      } else {
        copy_bytes(&payload->view, src, 8);
        write->texel_buffer_views = template_payload[i];
      }
    }
  }
  vkUpdateDescriptorSets(device, slot->entry_count, template_writes, 0, 0);
}

void vkDestroyDescriptorUpdateTemplate(VkDevice device, uint64_t templ,
                                       const void *allocator) {
  (void)device;
  (void)allocator;
  unsigned index = (unsigned)(templ & EOM_VK_TEMPLATE_INDEX_MASK);
  if ((templ & ~EOM_VK_TEMPLATE_INDEX_MASK) == EOM_VK_TEMPLATE_TAG && index &&
      index <= EOM_VK_MAX_TEMPLATES)
    template_slots[index - 1].used = 0;
}

/* Zink resolves the KHR aliases, so expose them with the same bodies. */
VkResult vkCreateDescriptorUpdateTemplateKHR(VkDevice device, const void *create_info,
                                             const void *allocator, uint64_t *out_template) {
  return vkCreateDescriptorUpdateTemplate(device, create_info, allocator, out_template);
}

void vkUpdateDescriptorSetWithTemplateKHR(VkDevice device, uint64_t set, uint64_t templ,
                                          const void *data) {
  vkUpdateDescriptorSetWithTemplate(device, set, templ, data);
}

void vkDestroyDescriptorUpdateTemplateKHR(VkDevice device, uint64_t templ,
                                          const void *allocator) {
  vkDestroyDescriptorUpdateTemplate(device, templ, allocator);
}

VkResult vkResetFences(VkDevice device, unsigned count, const void *fences) {
  eom_vulkan_request request = {.operation = EOM_VK_RESET_FENCES,
                                .argument = {(uintptr_t)device, (uintptr_t)count,
                                             (uintptr_t)fences, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkResetDescriptorPool(VkDevice device, void *pool, unsigned flags) {
  eom_vulkan_request request = {.operation = EOM_VK_RESET_DESCRIPTOR_POOL,
                                .argument = {(uintptr_t)device, (uintptr_t)pool, (uintptr_t)flags,
                                             0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkResetCommandPool(VkDevice device, void *pool, unsigned flags) {
  eom_vulkan_request request = {.operation = EOM_VK_RESET_COMMAND_POOL,
                                .argument = {(uintptr_t)device, (uintptr_t)pool, (uintptr_t)flags,
                                             0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkResetCommandBuffer(void *buffer, unsigned flags) {
  eom_vulkan_request request = {.operation = EOM_VK_RESET_COMMAND_BUFFER,
                                .argument = {(uintptr_t)buffer, (uintptr_t)flags, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkQueueSubmit(void *queue, unsigned count, const void *submits, void *fence) {
  eom_vulkan_request request = {.operation = EOM_VK_QUEUE_SUBMIT,
                                .argument = {(uintptr_t)queue, (uintptr_t)count,
                                             (uintptr_t)submits, (uintptr_t)fence, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkQueueWaitIdle(VkQueue queue) {
  eom_vulkan_request request = {
      .operation = EOM_VK_QUEUE_WAIT_IDLE,
      .argument = {(uintptr_t)queue},
  };
  return vulkan_call(&request);
}

VkResult vkMapMemory(VkDevice device, void *memory, uint64_t offset, uint64_t size,
                    unsigned flags, void **data) {
  eom_vulkan_request request = {
      .operation = EOM_VK_MAP_MEMORY,
      .argument = {(uintptr_t)device, (uintptr_t)memory, (uintptr_t)offset, (uintptr_t)size,
                   (uintptr_t)flags, (uintptr_t)data}};
  return vulkan_call(&request);
}
void vkUnmapMemory(VkDevice device, void *memory) {
  eom_vulkan_request request = {.operation = EOM_VK_UNMAP_MEMORY,
                                .argument = {(uintptr_t)device, (uintptr_t)memory, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkGetFenceStatus(VkDevice device, void *fence) {
  eom_vulkan_request request = {.operation = EOM_VK_GET_FENCE_STATUS,
                                .argument = {(uintptr_t)device, (uintptr_t)fence, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetImageMemoryRequirements(VkDevice device, void *image, void *requirements) {
  eom_vulkan_request request = {.operation = EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS,
                                .argument = {(uintptr_t)device, (uintptr_t)image,
                                             (uintptr_t)requirements, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkGetBufferMemoryRequirements(VkDevice device, void *buffer, void *requirements) {
  eom_vulkan_request request = {.operation = EOM_VK_GET_BUFFER_MEMORY_REQUIREMENTS,
                                .argument = {(uintptr_t)device, (uintptr_t)buffer,
                                             (uintptr_t)requirements, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkFreeCommandBuffers(VkDevice device, void *pool, unsigned count, const void *buffers) {
  eom_vulkan_request request = {.operation = EOM_VK_FREE_COMMAND_BUFFERS,
                                .argument = {(uintptr_t)device, (uintptr_t)pool, (uintptr_t)count,
                                             (uintptr_t)buffers, 0, 0}};
  (void)vulkan_call(&request);
}

void vkDestroyCommandPool(VkDevice device, void *pool, const void *allocator) {
  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_COMMAND_POOL,
                                .argument = {(uintptr_t)device, (uintptr_t)pool,
                                             (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkDestroyBuffer(VkDevice device, void *buffer, const void *allocator) {
  eom_vulkan_request request = {.operation = EOM_VK_DESTROY_BUFFER,
                                .argument = {(uintptr_t)device, (uintptr_t)buffer,
                                             (uintptr_t)allocator, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateSampler(VkDevice device, const void *create_info, const void *allocator,
                        void *sampler) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SAMPLER,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)sampler, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateImageView(VkDevice device, const void *create_info, const void *allocator,
                          void *view) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_IMAGE_VIEW,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)view, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateImage(VkDevice device, const void *create_info, const void *allocator,
                      void *image) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_IMAGE,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)image, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreatePipelineLayout(VkDevice device, const void *create_info, const void *allocator,
                              void *layout) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_PIPELINE_LAYOUT,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)layout, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateGraphicsPipelines(VkDevice device, void *pipeline_cache, unsigned count,
                                  const void *create_infos, const void *allocator,
                                  void *pipelines) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CREATE_GRAPHICS_PIPELINES,
      .argument = {(uintptr_t)device, (uintptr_t)pipeline_cache, (uintptr_t)count,
                   (uintptr_t)create_infos, (uintptr_t)allocator, (uintptr_t)pipelines}};
  return vulkan_call(&request);
}

VkResult vkCreateShaderModule(VkDevice device, const void *create_info, const void *allocator,
                             void *module) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_SHADER_MODULE,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)module, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateRenderPass(VkDevice device, const void *create_info, const void *allocator,
                           void *render_pass) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_RENDER_PASS,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)render_pass, 0, 0}};
  return vulkan_call(&request);
}

/* VkRenderPassCreateInfo2 and friends are not in the guest header subset; these
 * local layouts mirror the Vulkan LP64 ABI so RenderPass2 can be expressed with
 * the VkRenderPassCreateInfo entry point the bridge implements. */
typedef struct {
  unsigned attachment, layout;
} eom_vk_attachment_ref;

typedef struct {
  unsigned flags, format, samples, load_op, store_op, stencil_load_op, stencil_store_op,
      initial_layout, final_layout;
} eom_vk_attachment_desc;

typedef struct {
  unsigned s_type;
  const void *next;
  unsigned flags, format, samples, load_op, store_op, stencil_load_op, stencil_store_op,
      initial_layout, final_layout;
} eom_vk_attachment_desc2;

typedef struct {
  unsigned s_type;
  const void *next;
  unsigned attachment, layout, aspect_mask, pad;
} eom_vk_attachment_ref2;

typedef struct {
  unsigned s_type;
  const void *next;
  unsigned flags, pipeline_bind_point, view_mask, input_count;
  const eom_vk_attachment_ref2 *inputs;
  unsigned color_count, pad;
  const eom_vk_attachment_ref2 *colors;
  const eom_vk_attachment_ref2 *resolves;
  const eom_vk_attachment_ref2 *depth;
  unsigned preserve_count, pad2;
  const unsigned *preserves;
} eom_vk_subpass_desc2;

typedef struct {
  unsigned s_type;
  unsigned pad0;
  const void *next;
  unsigned flags, attachment_count;
  const void *attachments;
  unsigned subpass_count, pad1;
  const void *subpasses;
  unsigned dependency_count, pad2;
  const void *dependencies;
  unsigned correlated_count, pad3;
  const unsigned *correlated;
} eom_vk_render_pass_create_info2;

typedef struct {
  unsigned flags, pipeline_bind_point, input_count;
  const eom_vk_attachment_ref *inputs;
  unsigned color_count, pad;
  const eom_vk_attachment_ref *colors;
  const eom_vk_attachment_ref *resolves;
  const eom_vk_attachment_ref *depth;
  unsigned preserve_count, pad2;
  const unsigned *preserves;
} eom_vk_subpass_desc;

typedef struct {
  unsigned src_subpass, dst_subpass, src_stage, dst_stage, src_access, dst_access, flags;
} eom_vk_subpass_dep;

typedef struct {
  unsigned s_type;
  const void *next;
  unsigned flags, attachment_count;
  eom_vk_attachment_desc *attachments;
  unsigned subpass_count, pad;
  eom_vk_subpass_desc *subpasses;
  unsigned dependency_count, pad2;
  eom_vk_subpass_dep *dependencies;
} eom_vk_render_pass_create_info;

#define EOM_VK_RP2_MAX_ATTACHMENTS 16
#define EOM_VK_RP2_MAX_REFS 8
#define EOM_VK_RP2_MAX_SUBPASSES 8
#define EOM_VK_RP2_MAX_DEPENDENCIES 8

VkResult vkCreateRenderPass2(VkDevice device, const void *create_info, const void *allocator,
                            void *render_pass) {
  const eom_vk_render_pass_create_info2 *info = create_info;
  if (!info || !render_pass || info->attachment_count > EOM_VK_RP2_MAX_ATTACHMENTS ||
      info->subpass_count > EOM_VK_RP2_MAX_SUBPASSES ||
      info->dependency_count > EOM_VK_RP2_MAX_DEPENDENCIES)
    return -3; /* VK_ERROR_INITIALIZATION_FAILED */
  eom_vk_attachment_desc attachments[EOM_VK_RP2_MAX_ATTACHMENTS];
  eom_vk_subpass_desc subpasses[EOM_VK_RP2_MAX_SUBPASSES];
  eom_vk_subpass_dep dependencies[EOM_VK_RP2_MAX_DEPENDENCIES];
  eom_vk_attachment_ref refs[EOM_VK_RP2_MAX_SUBPASSES][4][EOM_VK_RP2_MAX_REFS];
  const eom_vk_attachment_desc2 *src_attachments = info->attachments;
  const eom_vk_subpass_desc2 *src_subpasses = info->subpasses;
  const void *src_dependencies = info->dependencies;
  for (unsigned i = 0; i < info->attachment_count; ++i) {
    attachments[i].flags = src_attachments[i].flags;
    attachments[i].format = src_attachments[i].format;
    attachments[i].samples = src_attachments[i].samples;
    attachments[i].load_op = src_attachments[i].load_op;
    attachments[i].store_op = src_attachments[i].store_op;
    attachments[i].stencil_load_op = src_attachments[i].stencil_load_op;
    attachments[i].stencil_store_op = src_attachments[i].stencil_store_op;
    attachments[i].initial_layout = src_attachments[i].initial_layout;
    attachments[i].final_layout = src_attachments[i].final_layout;
  }
  for (unsigned s = 0; s < info->subpass_count; ++s) {
    const eom_vk_subpass_desc2 *src = &src_subpasses[s];
    eom_vk_subpass_desc *dst = &subpasses[s];
    dst->flags = src->flags;
    dst->pipeline_bind_point = src->pipeline_bind_point;
    dst->inputs = NULL;
    dst->colors = NULL;
    dst->resolves = NULL;
    dst->depth = NULL;
    dst->preserves = src->preserves;
    dst->preserve_count = src->preserve_count;
    struct {
      unsigned count;
      const eom_vk_attachment_ref2 *from;
      eom_vk_attachment_ref *to;
    } maps[3] = {
        {src->input_count, src->inputs, refs[s][0]},
        {src->color_count, src->colors, refs[s][1]},
        {src->resolves ? src->color_count : 0, src->resolves, refs[s][2]},
    };
    for (unsigned m = 0; m < 3; ++m) {
      if (maps[m].count > EOM_VK_RP2_MAX_REFS)
        return -3;
      for (unsigned r = 0; r < maps[m].count; ++r) {
        maps[m].to[r].attachment = maps[m].from[r].attachment;
        maps[m].to[r].layout = maps[m].from[r].layout;
      }
      if (m == 0) {
        dst->input_count = maps[m].count;
        dst->inputs = maps[m].to;
      } else if (m == 1) {
        dst->color_count = maps[m].count;
        dst->colors = maps[m].to;
      } else if (maps[m].from) {
        dst->resolves = maps[m].to;
      }
    }
    if (src->depth) {
      refs[s][3][0].attachment = src->depth->attachment;
      refs[s][3][0].layout = src->depth->layout;
      dst->depth = refs[s][3];
    }
  }
  for (unsigned d = 0; d < info->dependency_count; ++d) {
    const unsigned *dep = (const unsigned *)src_dependencies + d * 12;
    /* VkSubpassDependency2: sType,pad,pNext,srcSubpass,dstSubpass,srcStage,
     * dstStage,srcAccess,dstAccess,flags,viewOffset (two uint64 for the
     * sType/pNext header slots). */
    dependencies[d].src_subpass = dep[4];
    dependencies[d].dst_subpass = dep[5];
    dependencies[d].src_stage = dep[6];
    dependencies[d].dst_stage = dep[7];
    dependencies[d].src_access = dep[8];
    dependencies[d].dst_access = dep[9];
    dependencies[d].flags = dep[10];
  }
  eom_vk_render_pass_create_info v1 = {
      .s_type = 38, /* VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO */
      .attachment_count = info->attachment_count,
      .attachments = attachments,
      .subpass_count = info->subpass_count,
      .subpasses = subpasses,
      .dependency_count = info->dependency_count,
      .dependencies = dependencies,
  };
  return vkCreateRenderPass(device, &v1, allocator, render_pass);
}

void vkCmdBeginRenderPass2(void *buffer, const void *begin_info, const void *subpass_info) {
  const unsigned *contents = subpass_info;
  vkCmdBeginRenderPass(buffer, begin_info, contents ? contents[2] : 0);
}

void vkCmdEndRenderPass2(void *buffer, const void *subpass_info) {
  (void)subpass_info;
  vkCmdEndRenderPass(buffer);
}

void vkCmdBeginRendering(void *buffer, const void *rendering_info) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_BEGIN_RENDERING,
                                .argument = {(uintptr_t)buffer, (uintptr_t)rendering_info, 0, 0,
                                             0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdEndRendering(void *buffer) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_END_RENDERING,
                                .argument = {(uintptr_t)buffer, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateFramebuffer(VkDevice device, const void *create_info, const void *allocator,
                            void *framebuffer) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_FRAMEBUFFER,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)framebuffer, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateFence(VkDevice device, const void *create_info, const void *allocator,
                      void *fence) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_FENCE,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)fence, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateCommandPool(VkDevice device, const void *create_info, const void *allocator,
                            void *pool) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_COMMAND_POOL,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)pool, 0, 0}};
  return vulkan_call(&request);
}

void vkCmdSetViewport(void *buffer, unsigned first, unsigned count, const void *viewports) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_SET_VIEWPORT,
                                .argument = {(uintptr_t)buffer, (uintptr_t)first, (uintptr_t)count,
                                             (uintptr_t)viewports, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdSetScissor(void *buffer, unsigned first, unsigned count, const void *scissors) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_SET_SCISSOR,
                                .argument = {(uintptr_t)buffer, (uintptr_t)first, (uintptr_t)count,
                                             (uintptr_t)scissors, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdPushConstants(void *buffer, void *layout, unsigned stage_flags, unsigned offset,
                        unsigned size, const void *values) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_PUSH_CONSTANTS,
                                .argument = {(uintptr_t)buffer, (uintptr_t)layout, (uintptr_t)stage_flags,
                                             (uintptr_t)offset, (uintptr_t)size, (uintptr_t)values}};
  (void)vulkan_call(&request);
}

void vkCmdPipelineBarrier(void *buffer, unsigned src_stage, unsigned dst_stage, unsigned flags,
                          unsigned memory_count, const void *memory_barriers,
                          unsigned buffer_count, const void *buffer_barriers,
                          unsigned image_count, const void *image_barriers) {
  uint64_t args[10] = {(uint64_t)buffer, src_stage, dst_stage, flags, memory_count,
                      (uint64_t)memory_barriers, buffer_count, (uint64_t)buffer_barriers,
                      image_count, (uint64_t)image_barriers};
  eom_vulkan_request request = {.operation = EOM_VK_CMD_PIPELINE_BARRIER,
                                .argument = {(uintptr_t)args, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkGetImageSubresourceLayout(VkDevice device, void *image,
                                    const VkImageSubresource *subresource,
                                    VkImageSubresourceLayout *layout) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_IMAGE_SUBRESOURCE_LAYOUT,
      .argument = {(uintptr_t)device, (uintptr_t)image, (uintptr_t)subresource,
                   (uintptr_t)layout, 0, 0}};
  return vulkan_call(&request);
}

void vkCmdUpdateBuffer(void *buffer, void *dst_buffer, uint64_t dst_offset, uint64_t data_size,
                       const void *data) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CMD_UPDATE_BUFFER,
      .argument = {(uintptr_t)buffer, (uintptr_t)dst_buffer, (uintptr_t)dst_offset,
                   (uintptr_t)data_size, (uintptr_t)data, 0}};
  (void)vulkan_call(&request);
}

void vkCmdDraw(void *buffer, unsigned vertex_count, unsigned instance_count, unsigned first_vertex,
               unsigned first_instance) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_DRAW,
                                .argument = {(uintptr_t)buffer, (uintptr_t)vertex_count,
                                             (uintptr_t)instance_count, (uintptr_t)first_vertex,
                                             (uintptr_t)first_instance, 0}};
  (void)vulkan_call(&request);
}

void vkCmdDrawIndexed(void *buffer, unsigned index_count, unsigned instance_count,
                     unsigned first_index, int vertex_offset, unsigned first_instance) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CMD_DRAW_INDEXED,
      .argument = {(uintptr_t)buffer, (uintptr_t)index_count, (uintptr_t)instance_count,
                   (uintptr_t)first_index, (uintptr_t)(intptr_t)vertex_offset,
                   (uintptr_t)first_instance}};
  (void)vulkan_call(&request);
}

void vkCmdBindIndexBuffer(void *buffer, void *index_buffer, uint64_t offset,
                          unsigned index_type) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_BIND_INDEX_BUFFER,
                                .argument = {(uintptr_t)buffer, (uintptr_t)index_buffer,
                                             (uintptr_t)offset, (uintptr_t)index_type, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdCopyBuffer(void *buffer, void *src, void *dst, unsigned region_count,
                    const void *regions) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_COPY_BUFFER,
                                .argument = {(uintptr_t)buffer, (uintptr_t)src, (uintptr_t)dst,
                                             (uintptr_t)region_count, (uintptr_t)regions, 0}};
  (void)vulkan_call(&request);
}

void vkCmdDispatch(void *buffer, unsigned gx, unsigned gy, unsigned gz) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_DISPATCH,
                                .argument = {(uintptr_t)buffer, (uintptr_t)gx, (uintptr_t)gy,
                                             (uintptr_t)gz, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkCreateComputePipelines(void *device, void *cache, unsigned count, const void *infos,
                                 const void *allocator, uint64_t *pipelines) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CREATE_COMPUTE_PIPELINES,
      .argument = {(uintptr_t)device, (uintptr_t)cache, (uintptr_t)count, (uintptr_t)infos,
                   (uintptr_t)allocator, (uintptr_t)pipelines}};
  return vulkan_call(&request);
}

void vkCmdCopyImage(void *buffer, void *src, unsigned src_layout, void *dst, unsigned dst_layout,
                   unsigned region_count, const void *regions) {
  uint64_t args[7] = {(uint64_t)(uintptr_t)buffer, (uint64_t)(uintptr_t)src, src_layout,
                     (uint64_t)(uintptr_t)dst,   dst_layout,               region_count,
                     (uint64_t)(uintptr_t)regions};
  eom_vulkan_request request = {
      .operation = EOM_VK_CMD_COPY_IMAGE, .argument = {(uintptr_t)args, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdBlitImage(void *buffer, void *src, unsigned src_layout, void *dst, unsigned dst_layout,
                   unsigned region_count, const void *regions, unsigned filter) {
  uint64_t args[8] = {(uint64_t)(uintptr_t)buffer, (uint64_t)(uintptr_t)src, src_layout,
                     (uint64_t)(uintptr_t)dst,    dst_layout,               region_count,
                     (uint64_t)(uintptr_t)regions, filter};
  eom_vulkan_request request = {
      .operation = EOM_VK_CMD_BLIT_IMAGE, .argument = {(uintptr_t)args, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkFlushMappedMemoryRanges(void *device, unsigned count, const void *ranges) {
  eom_vulkan_request request = {.operation = EOM_VK_FLUSH_MAPPED_MEMORY_RANGES,
                                .argument = {(uintptr_t)device, (uintptr_t)count,
                                             (uintptr_t)ranges, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkInvalidateMappedMemoryRanges(void *device, unsigned count, const void *ranges) {
  eom_vulkan_request request = {.operation = EOM_VK_INVALIDATE_MAPPED_MEMORY_RANGES,
                                .argument = {(uintptr_t)device, (uintptr_t)count,
                                             (uintptr_t)ranges, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkWaitSemaphores(void *device, const void *info, uint64_t timeout) {
  eom_vulkan_request request = {.operation = EOM_VK_WAIT_SEMAPHORES,
                                .argument = {(uintptr_t)device, (uintptr_t)info, (uintptr_t)timeout,
                                             0, 0, 0}};
  return vulkan_call(&request);
}

void vkCmdCopyImageToBuffer(void *buffer, void *src_image, unsigned layout, void *dst_buffer,
                           unsigned region_count, const void *regions) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_COPY_IMAGE_TO_BUFFER,
                                .argument = {(uintptr_t)buffer, (uintptr_t)src_image,
                                             (uintptr_t)layout, (uintptr_t)dst_buffer,
                                             (uintptr_t)region_count, (uintptr_t)regions}};
  (void)vulkan_call(&request);
}

void vkCmdCopyBufferToImage(void *buffer, void *src_buffer, void *dst_image, unsigned layout,
                           unsigned region_count, const void *regions) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_COPY_BUFFER_TO_IMAGE,
                                .argument = {(uintptr_t)buffer, (uintptr_t)src_buffer,
                                             (uintptr_t)dst_image, (uintptr_t)layout,
                                             (uintptr_t)region_count, (uintptr_t)regions}};
  (void)vulkan_call(&request);
}

void vkCmdClearColorImage(void *buffer, void *image, unsigned layout, const void *color,
                          unsigned range_count, const void *ranges) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_CLEAR_COLOR_IMAGE,
                                .argument = {(uintptr_t)buffer, (uintptr_t)image, (uintptr_t)layout,
                                             (uintptr_t)color, (uintptr_t)range_count,
                                             (uintptr_t)ranges}};
  (void)vulkan_call(&request);
}
/* Universal ABI-safe fallback: ignore every argument and report success
 * (x0/rax = 0). Used only for entry points the bridge does not implement. */
typedef struct {
  const char *fname;
  void *fbase;
  const char *sname;
  void *saddr;
} eom_dl_info;
extern int dladdr(const void *, eom_dl_info *);
extern long write(int, const void *, unsigned long);

static void format_hex(char *out, unsigned long long value) {
  static const char digits[] = "0123456789abcdef";
  char tmp[16];
  int n = 0;
  do {
    tmp[n++] = digits[value & 15];
    value >>= 4;
  } while (value);
  int i = 0;
  out[i++] = '0';
  out[i++] = 'x';
  while (n)
    out[i++] = tmp[--n];
  out[i] = 0;
}

static void put_line(const char *a, const char *b, const char *c) {
  char line[512];
  unsigned n = 0;
  const char *parts[3] = {a, b, c};
  for (unsigned p = 0; p < 3; ++p)
    for (unsigned i = 0; parts[p][i] && n < sizeof(line); ++i)
      line[n++] = parts[p][i];
  line[n++] = '\n';
  write(2, line, n);
}

int64_t eom_vk_noop_c(const uintptr_t *args);
#if defined(__aarch64__)
#if defined(__APPLE__)
#define EOM_VK_NOOP_C "_eom_vk_noop_c"
#else
#define EOM_VK_NOOP_C "eom_vk_noop_c"
#endif
__attribute__((naked)) static int64_t eom_vk_noop(void) {
  __asm__ volatile("sub sp, sp, #80\n\t"
                   "stp x1, x2, [sp, #0]\n\t"
                   "stp x3, x4, [sp, #16]\n\t"
                   "stp x5, x6, [sp, #32]\n\t"
                   "str x7, [sp, #48]\n\t"
                   "str x30, [sp, #56]\n\t"
                   "str x0, [sp, #64]\n\t"
                   "mov x0, sp\n\t"
                   "bl " EOM_VK_NOOP_C "\n\t"
                   "ldr x30, [sp, #56]\n\t"
                   "add sp, sp, #80\n\t"
                   "ret");
}
#else
static int64_t eom_vk_noop(void) {
  uintptr_t args[9] = {0};
  args[8] = (uintptr_t)__builtin_return_address(0);
  return eom_vk_noop_c(args);
}
#endif

__attribute__((used)) int64_t eom_vk_noop_c(const uintptr_t *args) {
  uintptr_t lr = args[7];
  if (getenv && getenv("EOM_VK_STUB_LR")) {
    eom_dl_info info = {0};
    char raw[24], off[24];
    format_hex(raw, (unsigned long long)lr);
    if (dladdr((const void *)lr, &info) && info.fbase) {
      format_hex(off, (unsigned long long)(lr - (uintptr_t)info.fbase));
      put_line("[VK-STUB-LR] ", info.fname ? info.fname : "?", " +");
      put_line("            off=", off, raw);
    } else {
      put_line("[VK-STUB-LR] raw=", raw, " (no module)");
    }
    {
      static const char names[] = "01234567";
      for (unsigned i = 0; i < 8; ++i) {
        char hex[24];
        format_hex(hex, (unsigned long long)(i < 7 ? args[i] : args[8]));
        put_line("            x", (char[]){names[i], 0}, "=");
        put_line("              ", hex, "");
      }
    }
  }
  return 0;
}
static void *eom_vk_proc(const char *name) {
  static const struct {
    const char *name;
    void *fn;
  } procs[] = {
#define EOM_VK_PROC(f) {#f, (void *)f}
      EOM_VK_PROC(vkCreateInstance), EOM_VK_PROC(vkDestroyInstance),
      EOM_VK_PROC(vkEnumeratePhysicalDevices), EOM_VK_PROC(vkGetPhysicalDeviceProperties),
      EOM_VK_PROC(vkCreateDebugReportCallbackEXT),
      EOM_VK_PROC(vkDestroyDebugReportCallbackEXT),
      EOM_VK_PROC(vkCreateDebugUtilsMessengerEXT),
      EOM_VK_PROC(vkDestroyDebugUtilsMessengerEXT),
      EOM_VK_PROC(vkCreatePipelineCache), EOM_VK_PROC(vkDestroyPipelineCache),
      EOM_VK_PROC(vkCmdBeginDebugUtilsLabelEXT), EOM_VK_PROC(vkCmdEndDebugUtilsLabelEXT),
      EOM_VK_PROC(vkSetDebugUtilsObjectNameEXT),
      EOM_VK_PROC(vkGetPastPresentationTimingGOOGLE),
      EOM_VK_PROC(vkGetRefreshCycleDurationGOOGLE),
      EOM_VK_PROC(vkGetDisplayPlaneCapabilitiesKHR),
      EOM_VK_PROC(vkCreateHeadlessSurfaceEXT), EOM_VK_PROC(vkCreateMetalSurfaceEXT),
      EOM_VK_PROC(vkCreateXlibSurfaceKHR), EOM_VK_PROC(vkCreateXcbSurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceXcbPresentationSupportKHR), EOM_VK_PROC(vkDestroySurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceSupportKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceCapabilities2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceFormats2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfaceCapabilities2EXT),
      EOM_VK_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR), EOM_VK_PROC(vkCreateDevice),
      EOM_VK_PROC(vkDestroyDevice), EOM_VK_PROC(vkDeviceWaitIdle), EOM_VK_PROC(vkGetDeviceQueue),
      EOM_VK_PROC(vkCreateSwapchainKHR), EOM_VK_PROC(vkGetSwapchainImagesKHR),
      EOM_VK_PROC(vkDestroySwapchainKHR), EOM_VK_PROC(vkQueuePresentKHR),
      EOM_VK_PROC(vkCreateSemaphore), EOM_VK_PROC(vkDestroySemaphore),
      EOM_VK_PROC(vkAcquireNextImageKHR), EOM_VK_PROC(vkGetInstanceProcAddr),
      EOM_VK_PROC(vkGetDeviceProcAddr),
      EOM_VK_PROC(vkEnumerateInstanceExtensionProperties),
      EOM_VK_PROC(vkEnumerateInstanceLayerProperties),
      EOM_VK_PROC(vkEnumerateDeviceExtensionProperties),
      EOM_VK_PROC(vkCreateWaylandSurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceWaylandPresentationSupportKHR),
      EOM_VK_PROC(vkCreateDisplayPlaneSurfaceKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceDisplayPropertiesKHR),
      EOM_VK_PROC(vkGetPhysicalDeviceDisplayPlanePropertiesKHR),
      EOM_VK_PROC(vkGetDisplayPlaneSupportedDisplaysKHR),
      EOM_VK_PROC(vkGetDisplayModePropertiesKHR), EOM_VK_PROC(vkEnumerateInstanceVersion),
      EOM_VK_PROC(vkGetPhysicalDeviceFeatures),
      EOM_VK_PROC(vkGetPhysicalDeviceFeatures2),
      EOM_VK_PROC(vkGetPhysicalDeviceExternalFenceProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceExternalSemaphoreProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceExternalBufferProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceMemoryProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceFormatProperties),
      EOM_VK_PROC(vkGetPhysicalDeviceFormatProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceFormatProperties2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceImageFormatProperties2),
      EOM_VK_PROC(vkGetPhysicalDeviceImageFormatProperties2KHR),
      EOM_VK_PROC(vkGetImageMemoryRequirements2),
      EOM_VK_PROC(vkGetImageMemoryRequirements2KHR),
      EOM_VK_PROC(vkGetBufferMemoryRequirements2),
      EOM_VK_PROC(vkGetMemoryFdPropertiesKHR), EOM_VK_PROC(vkGetMemoryFdKHR),
      EOM_VK_PROC(vkGetImageDrmFormatModifierPropertiesEXT),
      EOM_VK_PROC(vkEnumerateDeviceLayerProperties), EOM_VK_PROC(vkGetDeviceQueue2),
      EOM_VK_PROC(vkQueueWaitIdle), EOM_VK_PROC(vkGetPhysicalDeviceFeatures2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceProperties2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceMemoryProperties2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceFormatProperties2KHR),
      EOM_VK_PROC(vkGetPhysicalDeviceImageFormatProperties2KHR),
      EOM_VK_PROC(vkAllocateCommandBuffers), EOM_VK_PROC(vkCreateDescriptorSetLayout),
      EOM_VK_PROC(vkGetDescriptorSetLayoutSupport),
      EOM_VK_PROC(vkCreateDescriptorPool), EOM_VK_PROC(vkAllocateDescriptorSets),
      EOM_VK_PROC(vkAllocateMemory), EOM_VK_PROC(vkBeginCommandBuffer),
      EOM_VK_PROC(vkEndCommandBuffer), EOM_VK_PROC(vkCreateBuffer),
      EOM_VK_PROC(vkBindBufferMemory), EOM_VK_PROC(vkBindImageMemory),
      EOM_VK_PROC(vkCmdBeginRenderPass), EOM_VK_PROC(vkCmdEndRenderPass),
      EOM_VK_PROC(vkCmdBeginRenderPass2), EOM_VK_PROC(vkCmdEndRenderPass2),
      EOM_VK_PROC(vkCmdBeginRendering), EOM_VK_PROC(vkCmdEndRendering),
      EOM_VK_PROC(vkCmdBindDescriptorSets), EOM_VK_PROC(vkCmdBindPipeline),
      EOM_VK_PROC(vkCmdBindVertexBuffers), EOM_VK_PROC(vkCmdBindVertexBuffers2),
      EOM_VK_PROC(vkCmdClearColorImage),
      EOM_VK_PROC(vkCmdCopyBufferToImage), EOM_VK_PROC(vkCmdCopyImageToBuffer),
      EOM_VK_PROC(vkCmdDraw), EOM_VK_PROC(vkCmdPipelineBarrier),
      EOM_VK_PROC(vkCmdDrawIndexed), EOM_VK_PROC(vkCmdBindIndexBuffer),
      EOM_VK_PROC(vkCmdCopyBuffer), EOM_VK_PROC(vkCmdCopyImage), EOM_VK_PROC(vkCmdBlitImage),
      EOM_VK_PROC(vkCmdDispatch), EOM_VK_PROC(vkCreateComputePipelines),
      EOM_VK_PROC(vkFlushMappedMemoryRanges), EOM_VK_PROC(vkInvalidateMappedMemoryRanges),
      EOM_VK_PROC(vkWaitSemaphores),
      EOM_VK_PROC(vkCmdPushConstants), EOM_VK_PROC(vkCmdSetScissor),
      EOM_VK_PROC(vkCmdSetViewport), EOM_VK_PROC(vkCreateCommandPool),
      EOM_VK_PROC(vkCreateFence), EOM_VK_PROC(vkCreateFramebuffer),
      EOM_VK_PROC(vkCreateShaderModule), EOM_VK_PROC(vkCreateRenderPass),
      EOM_VK_PROC(vkCreateRenderPass2),
      EOM_VK_PROC(vkCreatePipelineLayout), EOM_VK_PROC(vkCreateGraphicsPipelines),
      EOM_VK_PROC(vkCreateImage), EOM_VK_PROC(vkCreateImageView),
      EOM_VK_PROC(vkCreateSampler), EOM_VK_PROC(vkDestroyBuffer),
      EOM_VK_PROC(vkDestroyCommandPool), EOM_VK_PROC(vkDestroyDescriptorPool),
      EOM_VK_PROC(vkCreateBufferView), EOM_VK_PROC(vkDestroyBufferView),
      EOM_VK_PROC(vkDestroySampler), EOM_VK_PROC(vkDestroyImageView),
      EOM_VK_PROC(vkDestroyShaderModule), EOM_VK_PROC(vkDestroyRenderPass),
      EOM_VK_PROC(vkDestroyPipeline), EOM_VK_PROC(vkDestroyDescriptorSetLayout),
      EOM_VK_PROC(vkDestroyFence), EOM_VK_PROC(vkDestroyFramebuffer),
      EOM_VK_PROC(vkDestroyImage), EOM_VK_PROC(vkDestroyPipelineLayout),
      EOM_VK_PROC(vkFreeCommandBuffers), EOM_VK_PROC(vkFreeMemory),
      EOM_VK_PROC(vkGetBufferMemoryRequirements), EOM_VK_PROC(vkGetImageMemoryRequirements),
      EOM_VK_PROC(vkGetImageSubresourceLayout), EOM_VK_PROC(vkCmdUpdateBuffer),
      EOM_VK_PROC(vkGetFenceStatus), EOM_VK_PROC(vkMapMemory), EOM_VK_PROC(vkUnmapMemory),
      EOM_VK_PROC(vkQueueSubmit), EOM_VK_PROC(vkResetCommandBuffer),
      EOM_VK_PROC(vkResetCommandPool), EOM_VK_PROC(vkResetDescriptorPool),
      EOM_VK_PROC(vkResetFences), EOM_VK_PROC(vkUpdateDescriptorSets),
      EOM_VK_PROC(vkCreateDescriptorUpdateTemplate),
      EOM_VK_PROC(vkUpdateDescriptorSetWithTemplate),
      EOM_VK_PROC(vkDestroyDescriptorUpdateTemplate),
      EOM_VK_PROC(vkCreateDescriptorUpdateTemplateKHR),
      EOM_VK_PROC(vkUpdateDescriptorSetWithTemplateKHR),
      EOM_VK_PROC(vkDestroyDescriptorUpdateTemplateKHR),
      EOM_VK_PROC(vkWaitForFences),
#undef EOM_VK_PROC
  };
  for (size_t i = 0; i < sizeof(procs) / sizeof(procs[0]); ++i) {
    const char *a = name, *b = procs[i].name;
    while (*a && *a == *b) {
      ++a;
      ++b;
    }
    if (*a == *b)
      return procs[i].fn;
  }
  /* Never advertised by the bridge (no shared presentation engine and no
   * present timing). Resolve them to NULL instead of the generic no-op, which
   * would return VK_SUCCESS and look like a completed present. */
  if (name_eq(name, "vkWaitForPresentKHR") || name_eq(name, "vkGetSwapchainStatusKHR"))
    return NULL;
  log_call("[VK-STUB] ", name);
  return (void *)eom_vk_noop;
}

/* Loader queries and core 1.1 entry points that guest binaries (mpv and
 * libplacebo) need at relocation time. The bridge has no layer/extension
 * support and no display enumeration. */
/* Only advertise WSI the shim actually implements for the guest. Headless and
 * Metal surfaces stay internal: tools such as vulkaninfo wire a surface
 * callback for every advertised extension and would call a NULL one. */
static const char *const instance_extensions[] = {
    "VK_KHR_surface", "VK_KHR_xlib_surface", VK_KHR_XCB_SURFACE_EXTENSION_NAME,
    VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME, NULL};

VkResult vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                void *properties) {
  (void)layer;
  if (!count)
    return VK_ERROR_INITIALIZATION_FAILED;
  uint32_t n = 0;
  while (instance_extensions[n])
    n++;
  if (!properties) {
    *count = n;
    return VK_SUCCESS;
  }
  uint32_t want = *count < n ? *count : n;
  unsigned char *out = properties;
  for (uint32_t k = 0; k < want; k++) {
    /* VkExtensionProperties: char name[256]; uint32_t specVersion. */
    unsigned char *e = out + (size_t)k * 260;
    for (int i = 0; i < 260; i++)
      e[i] = 0;
    const char *src = instance_extensions[k];
    for (int i = 0; src[i] && i < 255; i++)
      e[i] = (unsigned char)src[i];
    e[256] = 1; /* specVersion 1 */
  }
  *count = want;
  return want < n ? 5 /* VK_INCOMPLETE */ : VK_SUCCESS;
}

VkResult vkEnumerateInstanceLayerProperties(uint32_t *count, void *properties) {
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char *layer,
                                              uint32_t *count, void *properties) {
  trace_call("vkEnumerateDeviceExtensionProperties");
  eom_vulkan_request request = {
      .operation = EOM_VK_ENUMERATE_DEVICE_EXTENSIONS,
      .argument = {(uintptr_t)device, (uintptr_t)layer, (uintptr_t)count, (uintptr_t)properties},
  };
  return vulkan_call(&request);
}

VkResult vkCreateWaylandSurfaceKHR(VkInstance instance,
                                   const VkWaylandSurfaceCreateInfoKHR *create_info,
                                   const VkAllocationCallbacks *allocator, VkSurfaceKHR *surface) {
  if (!create_info || !surface ||
      create_info->sType != VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR ||
      create_info->pNext || create_info->flags || !create_info->display ||
      !create_info->surface)
    return VK_ERROR_INITIALIZATION_FAILED;
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_WAYLAND_SURFACE,
                                .argument = {(uintptr_t)instance, (uintptr_t)create_info,
                                             (uintptr_t)surface, (uintptr_t)allocator, 0, 0}};
  VkResult result = vulkan_call(&request);
  if (result == VK_SUCCESS && *surface) {
    eom_vkwl_surface *entry = 0;
    for (int i = 0; i < EOM_VK_WL_SURFACES; i++)
      if (!vkwl_surfaces[i].surface) {
        entry = &vkwl_surfaces[i];
        break;
      }
    if (!entry)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
    entry->surface = *surface;
    entry->display = create_info->display;
    entry->wl_surface = create_info->surface;
    entry->shm = 0;
    entry->queue = 0;
  }
  return result;
}

VkBool32 vkGetPhysicalDeviceWaylandPresentationSupportKHR(VkPhysicalDevice device,
                                                          uint32_t queue_family,
                                                          void *display) {
  (void)device;
  (void)queue_family;
  return display ? 1 : 0;
}

VkResult vkCreateDisplayPlaneSurfaceKHR(VkInstance instance, const void *create_info,
                                        const void *allocator, VkSurfaceKHR *surface) {
  (void)instance;
  (void)create_info;
  (void)allocator;
  if (surface)
    *surface = 0;
  return VK_ERROR_EXTENSION_NOT_PRESENT;
}

void vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, void *properties) {
  /* VkPhysicalDeviceProperties2 starts with sType/pNext (16 bytes on
   * LP64) before the VkPhysicalDeviceProperties member. */
  trace_call("vkGetPhysicalDeviceProperties2");
  eom_vulkan_request request = {.operation = EOM_VK_GET_PHYSICAL_DEVICE_PROPERTIES2,
                                .argument = {(uintptr_t)device, (uintptr_t)properties, 0, 0, 0, 0}};
  if (vulkan_call(&request) != VK_SUCCESS && properties)
    vkGetPhysicalDeviceProperties(device, (VkPhysicalDeviceProperties *)((char *)properties + 16));
}

void vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice device, uint32_t *count,
                                               void *properties) {
  if (!count)
    return;
  unsigned char first[8 * 24];
  uint32_t n = *count > 8 ? 8 : *count;
  if (!properties || !n) {
    vkGetPhysicalDeviceQueueFamilyProperties(device, count, NULL);
    return;
  }
  vkGetPhysicalDeviceQueueFamilyProperties(device, &n, (VkQueueFamilyProperties *)first);
  for (uint32_t i = 0; i < n; ++i)
    for (size_t b = 0; b < 24; ++b)
      ((unsigned char *)properties)[(size_t)i * 32 + 16 + b] = first[(size_t)i * 24 + b];
  *count = n;
}

VkResult vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                 void *properties) {
  (void)device;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice device, uint32_t *count,
                                                      void *properties) {
  (void)device;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice device, uint32_t plane_index,
                                               uint32_t *count, void *displays) {
  (void)device;
  (void)plane_index;
  (void)displays;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkGetDisplayModePropertiesKHR(VkPhysicalDevice device, uint64_t display, uint32_t *count,
                                       void *properties) {
  (void)device;
  (void)display;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

/* Instance/device capability queries answered locally: the bridge has a
 * single device and no advertised optional features. */
VkResult vkEnumerateInstanceVersion(uint32_t *api_version) {
  /* libplacebo (mpv --vo=gpu) requires at least 1.2; the host loader and
   * MoltenVK ICD provide 1.2+ on supported hosts. */
  if (api_version)
    *api_version = (1u << 22) | (2u << 12); /* 1.2.0 */
  return VK_SUCCESS;
}

void vkGetPhysicalDeviceFeatures(VkPhysicalDevice device, void *features) {
  trace_call("vkGetPhysicalDeviceFeatures");
  eom_vulkan_request request = {.operation = EOM_VK_GET_PHYSICAL_DEVICE_FEATURES,
                                .argument = {(uintptr_t)device, (uintptr_t)features, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device, void *properties) {
  trace_call("vkGetPhysicalDeviceMemoryProperties");
  eom_vulkan_request request = {.operation = EOM_VK_GET_MEMORY_PROPERTIES,
                                .argument = {(uintptr_t)device, (uintptr_t)properties, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice device, uint32_t format, void *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_FORMAT_PROPERTIES,
      .argument = {(uintptr_t)device, format, (uintptr_t)properties},
  };
  (void)vulkan_call(&request);
}

void vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice device, uint32_t format, void *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_FORMAT_PROPERTIES2,
      .argument = {(uintptr_t)device, format, (uintptr_t)properties},
  };
  (void)vulkan_call(&request);
}

VkResult vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice device, const void *info,
                                                   void *properties) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_IMAGE_FORMAT_PROPERTIES2,
      .argument = {(uintptr_t)device, (uintptr_t)info, (uintptr_t)properties},
  };
  return vulkan_call(&request);
}

VkResult vkGetImageMemoryRequirements2(VkDevice device, const void *info, void *requirements) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_IMAGE_MEMORY_REQUIREMENTS2,
      .argument = {(uintptr_t)device, (uintptr_t)info, (uintptr_t)requirements},
  };
  return vulkan_call(&request);
}

VkResult vkGetImageMemoryRequirements2KHR(VkDevice device, const void *info, void *requirements) {
  return vkGetImageMemoryRequirements2(device, info, requirements);
}

VkResult vkGetBufferMemoryRequirements2(VkDevice device, const void *info, void *requirements) {
  eom_vulkan_request request = {
      .operation = EOM_VK_GET_BUFFER_MEMORY_REQUIREMENTS2,
      .argument = {(uintptr_t)device, (uintptr_t)info, (uintptr_t)requirements, 0, 0, 0},
  };
  return vulkan_call(&request);
}

VkResult vkEnumerateDeviceLayerProperties(VkPhysicalDevice device, uint32_t *count, void *properties) {
  trace_call("vkEnumerateDeviceLayerProperties");
  (void)device;
  (void)properties;
  if (count)
    *count = 0;
  return VK_SUCCESS;
}

VkResult vkCreateDescriptorSetLayout(VkDevice device, const void *create_info,
                                    const void *allocator, void *layout) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CREATE_DESCRIPTOR_SET_LAYOUT,
      .argument = {(uintptr_t)device, (uintptr_t)create_info, (uintptr_t)allocator,
                   (uintptr_t)layout, 0, 0}};
  return vulkan_call(&request);
}

void vkGetDescriptorSetLayoutSupport(VkDevice device, const void *create_info, void *support) {
  /* Until the bridge forwards this query, report the layout as supported:
   * the layouts Zink requests are plain descriptor sets the host accepts. */
  (void)device;
  (void)create_info;
  if (support)
    *(VkBool32 *)((unsigned char *)support + 16) = 1;
}

VkResult vkCreateDescriptorPool(VkDevice device, const void *create_info,
                               const void *allocator, void *pool) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_DESCRIPTOR_POOL,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)pool, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkBeginCommandBuffer(void *buffer, const void *begin_info) {
  eom_vulkan_request request = {.operation = EOM_VK_BEGIN_COMMAND_BUFFER,
                                .argument = {(uintptr_t)buffer, (uintptr_t)begin_info, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkCreateBuffer(VkDevice device, const void *create_info, const void *allocator,
                       void *buffer) {
  eom_vulkan_request request = {.operation = EOM_VK_CREATE_BUFFER,
                                .argument = {(uintptr_t)device, (uintptr_t)create_info,
                                             (uintptr_t)allocator, (uintptr_t)buffer, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkBindBufferMemory(VkDevice device, void *buffer, void *memory, uint64_t offset) {
  eom_vulkan_request request = {.operation = EOM_VK_BIND_BUFFER_MEMORY,
                                .argument = {(uintptr_t)device, (uintptr_t)buffer,
                                             (uintptr_t)memory, (uintptr_t)offset, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkBindImageMemory(VkDevice device, void *image, void *memory, uint64_t offset) {
  eom_vulkan_request request = {.operation = EOM_VK_BIND_IMAGE_MEMORY,
                                .argument = {(uintptr_t)device, (uintptr_t)image,
                                             (uintptr_t)memory, (uintptr_t)offset, 0, 0}};
  return vulkan_call(&request);
}

void vkCmdBeginRenderPass(void *buffer, const void *begin_info, unsigned contents) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_BEGIN_RENDER_PASS,
                                .argument = {(uintptr_t)buffer, (uintptr_t)begin_info,
                                             (uintptr_t)contents, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdBindPipeline(void *buffer, unsigned bind_point, void *pipeline) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_BIND_PIPELINE,
                                .argument = {(uintptr_t)buffer, (uintptr_t)bind_point,
                                             (uintptr_t)pipeline, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdBindVertexBuffers(void *buffer, unsigned first, unsigned count, const void *buffers,
                            const void *offsets) {
  eom_vulkan_request request = {
      .operation = EOM_VK_CMD_BIND_VERTEX_BUFFERS,
      .argument = {(uintptr_t)buffer, (uintptr_t)first, (uintptr_t)count, (uintptr_t)buffers,
                   (uintptr_t)offsets, 0}};
  (void)vulkan_call(&request);
}

/* Core 1.3 / VK_EXT_extended_dynamic_state variant used by Zink. Strides and
 * sizes are only consumed when their dynamic-state extensions are exposed,
 * which the shim does not advertise; the buffer list is the same as above. */
void vkCmdBindVertexBuffers2(void *buffer, unsigned first, unsigned count, const void *buffers,
                            const void *offsets, const void *sizes, const void *strides) {
  (void)sizes;
  (void)strides;
  vkCmdBindVertexBuffers(buffer, first, count, buffers, offsets);
}

void vkCmdBindDescriptorSets(void *buffer, unsigned bind_point, void *layout, unsigned first,
                            unsigned count, const void *sets, unsigned dynamic_count,
                            const void *dynamic_offsets) {
  uint64_t args[8] = {(uint64_t)buffer, bind_point, (uint64_t)layout, first, count,
                     (uint64_t)sets, dynamic_count, (uint64_t)dynamic_offsets};
  eom_vulkan_request request = {.operation = EOM_VK_CMD_BIND_DESCRIPTOR_SETS,
                                .argument = {(uintptr_t)args, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkCmdEndRenderPass(void *buffer) {
  eom_vulkan_request request = {.operation = EOM_VK_CMD_END_RENDER_PASS,
                                .argument = {(uintptr_t)buffer, 0, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

VkResult vkEndCommandBuffer(void *buffer) {
  eom_vulkan_request request = {
      .operation = EOM_VK_END_COMMAND_BUFFER, .argument = {(uintptr_t)buffer, 0, 0, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkAllocateMemory(VkDevice device, const void *alloc_info, const void *allocator,
                         void *memory) {
  VkResult validation = validate_memory_import(alloc_info);
  if (validation != VK_SUCCESS)
    return validation;
  eom_vulkan_request request = {.operation = EOM_VK_ALLOCATE_MEMORY,
                                .argument = {(uintptr_t)device, (uintptr_t)alloc_info,
                                             (uintptr_t)allocator, (uintptr_t)memory, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkAllocateDescriptorSets(VkDevice device, const void *alloc_info, void *sets) {
  eom_vulkan_request request = {.operation = EOM_VK_ALLOCATE_DESCRIPTOR_SETS,
                                .argument = {(uintptr_t)device, (uintptr_t)alloc_info,
                                             (uintptr_t)sets, 0, 0, 0}};
  return vulkan_call(&request);
}

VkResult vkAllocateCommandBuffers(VkDevice device, const void *alloc_info, void *buffers) {
  eom_vulkan_request request = {
      .operation = EOM_VK_ALLOCATE_COMMAND_BUFFERS,
      .argument = {(uintptr_t)device, (uintptr_t)alloc_info, (uintptr_t)buffers, 0, 0, 0}};
  return vulkan_call(&request);
}

void vkGetDeviceQueue2(VkDevice device, const void *info, VkQueue *queue) {
  /* VkDeviceQueueInfo2: sType(4) pad, pNext(8), flags(4), family(4), index(4). */
  if (!info)
    return;
  const unsigned char *p = info;
  uint32_t family = 0, index = 0;
  for (int i = 0; i < 4; i++) {
    ((unsigned char *)&family)[i] = p[20 + i];
    ((unsigned char *)&index)[i] = p[24 + i];
  }
  vkGetDeviceQueue(device, family, index, queue);
}

void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, void *properties) {
  trace_call("vkGetPhysicalDeviceFeatures2");
  eom_vulkan_request request = {.operation = EOM_VK_GET_PHYSICAL_DEVICE_FEATURES2,
                                .argument = {(uintptr_t)device, (uintptr_t)properties, 0, 0, 0, 0}};
  (void)vulkan_call(&request);
}

void vkGetPhysicalDeviceFeatures2KHR(VkPhysicalDevice device, void *properties) {
  vkGetPhysicalDeviceFeatures2(device, properties);
}

/* Neither import nor export of external synchronization or buffer handles is
 * bridged (the DRM descriptor import is image-only). All three query types
 * have three VkFlags fields after the sType/pNext header
 * (VkExternalMemoryProperties for buffers). */
void vkGetPhysicalDeviceExternalFenceProperties(VkPhysicalDevice device, const void *info,
                                                 void *properties) {
  (void)device;
  (void)info;
  trace_call("vkGetPhysicalDeviceExternalFenceProperties");
  memset((char *)properties + 16, 0, 3 * sizeof(VkFlags));
}

void vkGetPhysicalDeviceExternalSemaphoreProperties(VkPhysicalDevice device, const void *info,
                                                     void *properties) {
  (void)device;
  (void)info;
  trace_call("vkGetPhysicalDeviceExternalSemaphoreProperties");
  memset((char *)properties + 16, 0, 3 * sizeof(VkFlags));
}

void vkGetPhysicalDeviceExternalBufferProperties(VkPhysicalDevice device, const void *info,
                                                 void *properties) {
  (void)device;
  (void)info;
  trace_call("vkGetPhysicalDeviceExternalBufferProperties");
  memset((char *)properties + 16, 0, 3 * sizeof(VkFlags));
}

void vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice device, void *properties) {
  if (properties)
    vkGetPhysicalDeviceProperties2(device, properties);
}

void vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice device, void *properties) {
  if (properties)
    vkGetPhysicalDeviceMemoryProperties(device, (char *)properties + 16);
}

void vkGetPhysicalDeviceFormatProperties2KHR(VkPhysicalDevice device, uint32_t format,
                                            void *properties) {
  vkGetPhysicalDeviceFormatProperties2(device, format, properties);
}

VkResult vkGetPhysicalDeviceImageFormatProperties2KHR(VkPhysicalDevice device,
                                                    const void *info, void *properties) {
  return vkGetPhysicalDeviceImageFormatProperties2(device, info, properties);
}

eom_vk_proc_fn vkGetInstanceProcAddr(VkInstance instance, const char *name) {
  (void)instance;
  return (eom_vk_proc_fn)eom_vk_proc(name);
}

eom_vk_proc_fn vkGetDeviceProcAddr(VkDevice device, const char *name) {
  (void)device;
  return (eom_vk_proc_fn)eom_vk_proc(name);
}
