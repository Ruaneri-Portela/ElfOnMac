/* Minimal freestanding Vulkan probe against the guest shim ABI. */
#include "eom/vulkan_guest.h"

static long raw_write(int fd, const char *s, unsigned long n) {
  register long rax __asm__("rax") = 1;
  register long rdi __asm__("rdi") = fd;
  register long rsi __asm__("rsi") = (long)s;
  register long rdx __asm__("rdx") = n;
  __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi), "S"(rsi), "d"(rdx)
                   : "rcx", "r11", "memory");
  return rax;
}
static void out(const char *s) {
  unsigned long n = 0;
  while (s[n]) n++;
  raw_write(1, s, n);
}
static void kv(const char *k, const char *v) {
  out(k); out(": "); out(v ? v : "(null)"); out("\n");
}

extern VkResult vkEnumerateInstanceVersion(uint32_t *);
extern VkResult vkCreateInstance(const VkInstanceCreateInfo *,
                                const void *, VkInstance *);
extern void vkDestroyInstance(VkInstance, const void *);
extern VkResult vkEnumeratePhysicalDevices(VkInstance, uint32_t *,
                                          VkPhysicalDevice *);
extern void vkGetPhysicalDeviceProperties(VkPhysicalDevice,
                                          VkPhysicalDeviceProperties *);

void main(void) {
  uint32_t v = 0;
  VkResult r = vkEnumerateInstanceVersion(&v);
  out(r ? "vkEnumerateInstanceVersion FAIL\n" : "vkEnumerateInstanceVersion OK\n");
  if (!r) {
    char b[64]; int n = 0;
    b[n++] = '0' + (char)((v >> 22) & 0x7f) % 10; b[n++] = '.';
    b[n++] = '0' + (char)((v >> 12) & 0x3ff) % 10; b[n++] = '.';
    b[n++] = '0' + (char)(v & 0xfff) % 10; b[n] = 0;
    kv("  apiVersion", b);
  }
  VkApplicationInfo app = {0};
  app.sType = 0; /* VK_STRUCTURE_TYPE_APPLICATION_INFO */
  app.apiVersion = v;
  VkInstanceCreateInfo ci = {0};
  ci.sType = 1; /* VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO */
  ci.pApplicationInfo = &app;
  VkInstance inst = 0;
  r = vkCreateInstance(&ci, 0, &inst);
  out(r ? "vkCreateInstance FAIL\n" : "vkCreateInstance OK\n");
  if (!r && inst) {
    uint32_t count = 0;
    r = vkEnumeratePhysicalDevices(inst, &count, 0);
    out(r ? "vkEnumeratePhysicalDevices FAIL\n" : "vkEnumeratePhysicalDevices OK\n");
    if (!r && count) {
      VkPhysicalDevice dev = 0;
      vkEnumeratePhysicalDevices(inst, &count, &dev);
      VkPhysicalDeviceProperties props;
      vkGetPhysicalDeviceProperties(dev, &props);
      kv("  deviceName", props.deviceName);
    }
    vkDestroyInstance(inst, 0);
  }
  {
    register long rax __asm__("rax") = 231; /* exit_group */
    register long rdi __asm__("rdi") = 0;
    __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi) : "rcx", "r11", "memory");
  }
  for (;;) {}
}
