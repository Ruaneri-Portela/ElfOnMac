/* Native Vulkan bridge: loader discovery, instance/device lifecycle and queries.
 * This is intentionally not an ICD or a complete Vulkan implementation. */
#include "eom/bind/graphics/vulkan_native_bridge.h"
#ifndef EOM_HAVE_VULKAN_HEADERS
long eom_vk_dispatch(long op, long a, long b, long c, long d, long e) {
  (void)op; (void)a; (void)b; (void)c; (void)d; (void)e;
  return -9; /* VK_ERROR_INCOMPATIBLE_DRIVER */
}
#else
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

extern uint64_t guest_to_host(uint64_t);
enum { MAX_HANDLES = 4096, MAX_ITEMS = 256, MAX_QUEUES = 64 };
enum kind { INSTANCE = 1, PHYSICAL, DEVICE, QUEUE };
struct entry { uint64_t id, parent; enum kind kind; void *native; };
static struct entry handles[MAX_HANDLES];
static uint64_t next_id = 1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static PFN_vkGetInstanceProcAddr gipa;

static void init_loader(void) {
  const char *override = getenv("EOM_VULKAN_LIBRARY");
  const char *paths[] = {
    "@loader_path/lib/libvulkan.1.dylib",
    "/opt/homebrew/lib/libvulkan.1.dylib",
    "/usr/local/lib/libvulkan.1.dylib",
    "/opt/local/lib/libvulkan.1.dylib",
    "libvulkan.1.dylib"
  };
  /* Explicit configuration fails closed rather than silently selecting a different driver. */
  size_t n = override ? 1 : sizeof(paths) / sizeof(paths[0]);
  for (size_t i = 0; i < n; ++i) {
    const char *p = override ? override : paths[i];
    if (override && p[0] != '/') return;
    void *lib = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!lib) continue;
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (gipa && gipa(VK_NULL_HANDLE, "vkCreateInstance") &&
        gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties")) return;
    gipa = NULL;
    dlclose(lib);
  }
}

static int read_guest(uint64_t address, void *dst, size_t n) {
  if (!n) return 1;
  if (!address || address > UINT64_MAX - n) return 0;
  uint64_t p = guest_to_host(address);
  if (!p || p > UINT64_MAX - n) return 0;
#ifdef __APPLE__
  mach_vm_size_t got = 0;
  return mach_vm_read_overwrite(mach_task_self(), p, n,
      (mach_vm_address_t)(uintptr_t)dst, &got) == KERN_SUCCESS && got == n;
#else
  memcpy(dst, (const void *)(uintptr_t)p, n);
  return 1;
#endif
}
static int write_guest(uint64_t address, const void *src, size_t n) {
  if (!n) return 1;
  if (!address || address > UINT64_MAX - n) return 0;
  uint64_t p = guest_to_host(address);
  if (!p || p > UINT64_MAX - n) return 0;
#ifdef __APPLE__
  return mach_vm_write(mach_task_self(), p, (vm_offset_t)(uintptr_t)src,
                       (mach_msg_type_number_t)n) == KERN_SUCCESS;
#else
  memcpy((void *)(uintptr_t)p, src, n);
  return 1;
#endif
}

static struct entry *find(uint64_t id, enum kind kind) {
  if (id) for (size_t i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].id == id && handles[i].kind == kind) return &handles[i];
  return NULL;
}
static uint64_t add(enum kind kind, uint64_t parent, void *native) {
  if (!native) return 0;
  for (size_t i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].id && handles[i].kind == kind &&
        handles[i].parent == parent && handles[i].native == native)
      return handles[i].id;
  for (size_t i = 0; i < MAX_HANDLES; ++i)
    if (!handles[i].id && next_id) {
      handles[i] = (struct entry){next_id++, parent, kind, native};
      return handles[i].id;
    }
  return 0;
}
static void remove_entry(struct entry *entry) {
  uint64_t id = entry->id;
  for (size_t i = 0; i < MAX_HANDLES; ++i)
    if (handles[i].id && handles[i].parent == id) remove_entry(&handles[i]);
  memset(entry, 0, sizeof(*entry));
}
static struct entry *instance_of(struct entry *p) {
  if (!p) return NULL;
  if (p->kind == INSTANCE) return p;
  if (p->kind == PHYSICAL) return find(p->parent, INSTANCE);
  if (p->kind == DEVICE) return instance_of(find(p->parent, PHYSICAL));
  return instance_of(find(p->parent, DEVICE));
}
static PFN_vkVoidFunction instance_proc(struct entry *p, const char *name) {
  struct entry *i = instance_of(p);
  return i ? gipa((VkInstance)i->native, name) : NULL;
}
static PFN_vkVoidFunction device_proc(struct entry *d, const char *name) {
  PFN_vkGetDeviceProcAddr gdpa =
      (PFN_vkGetDeviceProcAddr)instance_proc(d, "vkGetDeviceProcAddr");
  return gdpa ? gdpa((VkDevice)d->native, name) : NULL;
}
static int has_extension(const VkExtensionProperties *ext, uint32_t n,
                         const char *name) {
  for (uint32_t i = 0; i < n; ++i)
    if (strncmp(ext[i].extensionName, name, VK_MAX_EXTENSION_NAME_SIZE) == 0)
      return 1;
  return 0;
}
static VkResult create_instance(uint32_t version, uint64_t out) {
  if (!out) return VK_ERROR_INITIALIZATION_FAILED;
  if (version && ((version >> 22) != 1 || ((version >> 12) & 0x3ffu) != 0))
    return VK_ERROR_INCOMPATIBLE_DRIVER;
  PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
  PFN_vkEnumerateInstanceExtensionProperties enumerate =
      (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
  VkExtensionProperties ext[MAX_ITEMS];
  uint32_t n = MAX_ITEMS;
  VkResult r = enumerate(NULL, &n, ext);
  if (r != VK_SUCCESS) return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
  if (n > MAX_ITEMS) return VK_ERROR_INITIALIZATION_FAILED;
  const char *names[2];
  uint32_t count = 0;
  VkInstanceCreateFlags flags = 0;
  if (has_extension(ext, n, "VK_KHR_portability_enumeration")) {
    names[count++] = "VK_KHR_portability_enumeration";
    flags |= 1u; /* VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR */
  }
  if (has_extension(ext, n, "VK_KHR_get_physical_device_properties2"))
    names[count++] = "VK_KHR_get_physical_device_properties2";
  VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                            .apiVersion = VK_API_VERSION_1_0 };
  VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    .flags = flags, .pApplicationInfo = &app, .enabledExtensionCount = count,
    .ppEnabledExtensionNames = names };
  VkInstance native = NULL;
  r = create(&ci, NULL, &native);
  if (r != VK_SUCCESS) return r;
  PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(native, "vkDestroyInstance");
  uint64_t id = add(INSTANCE, 0, native);
  if (!id || !write_guest(out, &id, sizeof(id))) {
    if (id) remove_entry(find(id, INSTANCE));
    if (destroy) destroy(native, NULL);
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  return VK_SUCCESS;
}

static VkResult enumerate_physical(struct entry *i, uint64_t count_addr,
                                   uint64_t output) {
  PFN_vkEnumeratePhysicalDevices fn =
      (PFN_vkEnumeratePhysicalDevices)instance_proc(i, "vkEnumeratePhysicalDevices");
  if (!fn || !count_addr) return VK_ERROR_INITIALIZATION_FAILED;
  uint32_t n = 0;
  if (!output) {
    VkResult r = fn(i->native, &n, NULL);
    return r == VK_SUCCESS && !write_guest(count_addr, &n, sizeof(n))
        ? VK_ERROR_INITIALIZATION_FAILED : r;
  }
  if (!read_guest(count_addr, &n, sizeof(n))) return VK_ERROR_INITIALIZATION_FAILED;
  if (n > MAX_ITEMS) n = MAX_ITEMS;
  VkPhysicalDevice native[MAX_ITEMS];
  uint64_t ids[MAX_ITEMS];
  VkResult r = fn(i->native, &n, native);
  if (r != VK_SUCCESS && r != VK_INCOMPLETE) return r;
  if (n > MAX_ITEMS) return VK_ERROR_INITIALIZATION_FAILED;
  for (uint32_t j = 0; j < n; ++j) {
    ids[j] = add(PHYSICAL, i->id, native[j]);
    if (!ids[j]) return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  if (!write_guest(output, ids, n * sizeof(ids[0])) ||
      !write_guest(count_addr, &n, sizeof(n))) return VK_ERROR_INITIALIZATION_FAILED;
  return r;
}

static VkResult create_device(struct entry *p, uint64_t info, uint64_t out) {
  VkDeviceCreateInfo ci;
  if (!out || !read_guest(info, &ci, sizeof(ci)) ||
      ci.sType != VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO || ci.pNext ||
      ci.flags || !ci.queueCreateInfoCount || ci.queueCreateInfoCount > MAX_QUEUES)
    return VK_ERROR_INITIALIZATION_FAILED;
  if (ci.enabledLayerCount) return VK_ERROR_LAYER_NOT_PRESENT;
  if (ci.enabledExtensionCount) return VK_ERROR_EXTENSION_NOT_PRESENT;
  VkDeviceQueueCreateInfo queues[MAX_QUEUES];
  float priorities[MAX_QUEUES][MAX_QUEUES];
  VkPhysicalDeviceFeatures features;
  if (!read_guest((uintptr_t)ci.pQueueCreateInfos, queues,
                  ci.queueCreateInfoCount * sizeof(queues[0])))
    return VK_ERROR_INITIALIZATION_FAILED;
  for (uint32_t j = 0; j < ci.queueCreateInfoCount; ++j) {
    VkDeviceQueueCreateInfo *q = &queues[j];
    if (q->sType != VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO || q->pNext ||
        q->flags || !q->queueCount || q->queueCount > MAX_QUEUES ||
        !read_guest((uintptr_t)q->pQueuePriorities, priorities[j],
                    q->queueCount * sizeof(float))) return VK_ERROR_INITIALIZATION_FAILED;
    q->pQueuePriorities = priorities[j];
  }
  ci.pQueueCreateInfos = queues;
  if (ci.pEnabledFeatures) {
    if (!read_guest((uintptr_t)ci.pEnabledFeatures, &features, sizeof(features)))
      return VK_ERROR_INITIALIZATION_FAILED;
    ci.pEnabledFeatures = &features;
  }
  ci.ppEnabledLayerNames = NULL;
  ci.ppEnabledExtensionNames = NULL;
  PFN_vkEnumerateDeviceExtensionProperties enumerate =
      (PFN_vkEnumerateDeviceExtensionProperties)instance_proc(p, "vkEnumerateDeviceExtensionProperties");
  PFN_vkCreateDevice create = (PFN_vkCreateDevice)instance_proc(p, "vkCreateDevice");
  if (!enumerate || !create) return VK_ERROR_INITIALIZATION_FAILED;
  VkExtensionProperties ext[MAX_ITEMS];
  uint32_t n = MAX_ITEMS;
  VkResult r = enumerate(p->native, NULL, &n, ext);
  if (r != VK_SUCCESS || n > MAX_ITEMS)
    return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
  const char *portability = "VK_KHR_portability_subset";
  if (has_extension(ext, n, portability)) {
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = &portability;
  }
  VkDevice native = NULL;
  r = create(p->native, &ci, NULL, &native);
  if (r != VK_SUCCESS) return r;
  uint64_t id = add(DEVICE, p->id, native);
  if (!id || !write_guest(out, &id, sizeof(id))) {
    PFN_vkGetDeviceProcAddr gdpa =
        (PFN_vkGetDeviceProcAddr)instance_proc(p, "vkGetDeviceProcAddr");
    PFN_vkDestroyDevice destroy = gdpa ?
        (PFN_vkDestroyDevice)gdpa(native, "vkDestroyDevice") : NULL;
    if (destroy) destroy(native, NULL);
    if (id) remove_entry(find(id, DEVICE));
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  return VK_SUCCESS;
}

static long dispatch(long op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  struct entry *p;
  switch (op) {
  case EOM_VKB_PROBE: return VK_SUCCESS;
  case EOM_VKB_CREATE_INSTANCE: return create_instance((uint32_t)a, b);
  case EOM_VKB_DESTROY_INSTANCE: {
    p = find(a, INSTANCE);
    PFN_vkDestroyInstance fn = (PFN_vkDestroyInstance)instance_proc(p, "vkDestroyInstance");
    if (!fn) break;
    /* Applications must destroy their devices before destroying the instance. */
    for (size_t j = 0; j < MAX_HANDLES; ++j)
      if (handles[j].id && handles[j].kind == DEVICE &&
          instance_of(&handles[j]) == p) return VK_ERROR_INITIALIZATION_FAILED;
    fn(p->native, NULL); remove_entry(p); return VK_SUCCESS;
  }
  case EOM_VKB_ENUM_PHYSICAL:
    p = find(a, INSTANCE);
    return p ? enumerate_physical(p, b, c) : VK_ERROR_INITIALIZATION_FAILED;
  case EOM_VKB_PROPERTIES: {
    p = find(a, PHYSICAL);
    PFN_vkGetPhysicalDeviceProperties fn =
        (PFN_vkGetPhysicalDeviceProperties)instance_proc(p, "vkGetPhysicalDeviceProperties");
    if (!fn) break;
    VkPhysicalDeviceProperties value = {0};
    fn(p->native, &value);
    if (value.apiVersion > VK_API_VERSION_1_0) value.apiVersion = VK_API_VERSION_1_0;
    return write_guest(b, &value, sizeof(value)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_FEATURES: {
    p = find(a, PHYSICAL);
    PFN_vkGetPhysicalDeviceFeatures fn =
        (PFN_vkGetPhysicalDeviceFeatures)instance_proc(p, "vkGetPhysicalDeviceFeatures");
    if (!fn) break;
    VkPhysicalDeviceFeatures value = {0};
    fn(p->native, &value);
    return write_guest(b, &value, sizeof(value)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_MEMORY: {
    p = find(a, PHYSICAL);
    PFN_vkGetPhysicalDeviceMemoryProperties fn =
        (PFN_vkGetPhysicalDeviceMemoryProperties)instance_proc(p, "vkGetPhysicalDeviceMemoryProperties");
    if (!fn) break;
    VkPhysicalDeviceMemoryProperties value = {0};
    fn(p->native, &value);
    return write_guest(b, &value, sizeof(value)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_FORMAT: {
    p = find(a, PHYSICAL);
    PFN_vkGetPhysicalDeviceFormatProperties fn =
        (PFN_vkGetPhysicalDeviceFormatProperties)instance_proc(p, "vkGetPhysicalDeviceFormatProperties");
    if (!fn) break;
    VkFormatProperties value = {0};
    fn(p->native, (VkFormat)b, &value);
    return write_guest(c, &value, sizeof(value)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_QUEUE_FAMILIES: {
    p = find(a, PHYSICAL);
    PFN_vkGetPhysicalDeviceQueueFamilyProperties fn =
        (PFN_vkGetPhysicalDeviceQueueFamilyProperties)instance_proc(p, "vkGetPhysicalDeviceQueueFamilyProperties");
    if (!fn) break;
    uint32_t n = 0;
    VkQueueFamilyProperties values[MAX_ITEMS];
    if (c && !read_guest(b, &n, sizeof(n))) break;
    if (n > MAX_ITEMS) n = MAX_ITEMS;
    fn(p->native, &n, c ? values : NULL);
    if (c && (n > MAX_ITEMS || !write_guest(c, values, n * sizeof(values[0])))) break;
    return write_guest(b, &n, sizeof(n)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_CREATE_DEVICE:
    p = find(a, PHYSICAL);
    return p ? create_device(p, b, c) : VK_ERROR_INITIALIZATION_FAILED;
  case EOM_VKB_DESTROY_DEVICE: {
    p = find(a, DEVICE);
    if (!p) break;
    PFN_vkDestroyDevice fn = (PFN_vkDestroyDevice)device_proc(p, "vkDestroyDevice");
    if (!fn) break;
    fn(p->native, NULL); remove_entry(p); return VK_SUCCESS;
  }
  case EOM_VKB_GET_QUEUE: {
    p = find(a, DEVICE);
    if (!p) break;
    PFN_vkGetDeviceQueue fn = (PFN_vkGetDeviceQueue)device_proc(p, "vkGetDeviceQueue");
    if (!fn) break;
    VkQueue native = NULL;
    fn(p->native, (uint32_t)b, (uint32_t)c, &native);
    uint64_t id = add(QUEUE, p->id, native);
    return id && write_guest(d, &id, sizeof(id)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
  }
  case EOM_VKB_DEVICE_IDLE: {
    p = find(a, DEVICE);
    if (!p) break;
    PFN_vkDeviceWaitIdle fn = (PFN_vkDeviceWaitIdle)device_proc(p, "vkDeviceWaitIdle");
    if (fn) return fn(p->native);
    break;
  }
  case EOM_VKB_QUEUE_IDLE: {
    p = find(a, QUEUE);
    if (!p) break;
    struct entry *device = find(p->parent, DEVICE);
    if (!device) break;
    PFN_vkQueueWaitIdle fn = (PFN_vkQueueWaitIdle)device_proc(device, "vkQueueWaitIdle");
    if (fn) return fn(p->native);
    break;
  }
  default: break;
  }
  return VK_ERROR_INITIALIZATION_FAILED;
}
long eom_vk_dispatch(long op, long a, long b, long c, long d, long e) {
  (void)e;
  pthread_once(&once, init_loader);
  if (!gipa) return VK_ERROR_INCOMPATIBLE_DRIVER;
  pthread_mutex_lock(&lock);
  long r = dispatch(op, a, b, c, d);
  pthread_mutex_unlock(&lock);
  return r;
}
#endif
