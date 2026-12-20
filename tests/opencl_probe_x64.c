/* Minimal freestanding OpenCL probe: exercises the guest shim ABI. */
typedef unsigned int cl_uint;
typedef int cl_int;
typedef void *cl_platform_id;
typedef void *cl_device_id;
typedef unsigned long cl_device_type;
typedef unsigned int cl_platform_info;
typedef unsigned int cl_device_info;

extern cl_int clGetPlatformIDs(cl_uint, cl_platform_id *, cl_uint *);
extern cl_int clGetPlatformInfo(cl_platform_id, cl_platform_info, unsigned long,
                                void *, unsigned long *);
extern cl_int clGetDeviceIDs(cl_platform_id, cl_device_type, cl_uint,
                             cl_device_id *, cl_uint *);
extern cl_int clGetDeviceInfo(cl_device_id, cl_device_info, unsigned long,
                              void *, unsigned long *);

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

void main(void) {
  cl_uint np = 0;
  cl_int rc = clGetPlatformIDs(0, 0, &np);
  out(rc ? "clGetPlatformIDs FAIL\n" : "clGetPlatformIDs OK\n");
  cl_platform_id p = 0;
  if (!rc && np) {
    clGetPlatformIDs(1, &p, 0);
    char buf[256]; unsigned long got = 0;
    for (cl_platform_info k = 0x900; k <= 0x904; k++) {
      buf[0] = 0; got = 0;
      if (!clGetPlatformInfo(p, k, sizeof(buf) - 1, buf, &got)) {
        buf[got < sizeof(buf) ? got : sizeof(buf) - 1] = 0;
        kv(k == 0x902 ? "  platform.name" : k == 0x903 ? "  platform.vendor"
           : k == 0x901 ? "  platform.version" : k == 0x900 ? "  platform.profile"
           : "  platform.extensions", buf);
      }
    }
    cl_uint nd = 0;
    rc = clGetDeviceIDs(p, 0xffffffff /* CL_DEVICE_TYPE_ALL */, 0, 0, &nd);
    out(rc ? "clGetDeviceIDs FAIL\n" : "clGetDeviceIDs OK\n");
    if (!rc && nd) {
      cl_device_id d = 0;
      clGetDeviceIDs(p, 0xffffffff, 1, &d, 0);
      buf[0] = 0; got = 0;
      if (!clGetDeviceInfo(d, 0x102b /* NAME */, sizeof(buf) - 1, buf, &got)) {
        buf[got < sizeof(buf) ? got : sizeof(buf) - 1] = 0;
        kv("  device.name", buf);
      }
    }
  }
  {
    register long rax __asm__("rax") = 231; /* exit_group */
    register long rdi __asm__("rdi") = 0;
    __asm__ volatile("syscall" : "+a"(rax) : "D"(rdi) : "rcx", "r11", "memory");
  }
  for (;;) {}
}
