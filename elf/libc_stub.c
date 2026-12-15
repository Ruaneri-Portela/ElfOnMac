/* Explicit Linux ABI -> Darwin libc bridge. Never resolve arbitrary dlsym
 * names or pass Linux FILE/pthread/stat/va_list structures to Darwin. */
#define _DARWIN_C_SOURCE
#include "libc_stub.h"
#include "stub_alloc.h"
#include "elfonmac.h"
#include "elf.h"
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <time.h>

enum {
#define X(name) EOM_LC_##name,
#include "libc_stub_symbols.def"
#undef X
  EOM_LC_COUNT
};
static const char *names[] = {
#define X(name) #name,
#include "libc_stub_symbols.def"
#undef X
};
static _Thread_local int guest_errno;
static uint8_t *stub_code;
static struct { uint64_t init, init_array, init_count, fini, fini_array, fini_count;
                char **env; } startup;
static uintptr_t stack_guard;
extern const unsigned char eom_stub_start_begin[], eom_stub_start_end[];

static long result(long r) {
  if (r < 0 && r >= -4095) { guest_errno = (int)-r; return -1; }
  return r;
}
static long alloc_result(void *p, size_t n) {
  if (!p && n) guest_errno = errno == EINVAL ? 22 : 12;
  return (long)(uintptr_t)p;
}
static long output(const char *s, size_t n) {
  size_t done = 0;
  while (done < n) {
    long r = hook_write_g(1, s + done, n - done);
    if (r <= 0) return result(r < 0 ? r : -5);
    done += (size_t)r;
  }
  return (long)done;
}
/* Limited integer/string printf; no host variadic ABI is exposed to guests. */
static long format(const char *fmt, const long *args, unsigned count) {
  long total = 0;
  unsigned index = 0;
  for (const char *p = fmt; *p;) {
    if (*p != '%') {
      const char *q = strchr(p, '%');
      size_t n = q ? (size_t)(q - p) : strlen(p);
      if (output(p, n) < 0) return -1;
      total += (long)n; p += n; continue;
    }
    p++;
    if (*p == '%') {
      if (output("%", 1) < 0) return -1;
      total++; p++; continue;
    }
    int wide = 0;
    if (*p == 'l') { wide = 1; p++; if (*p == 'l') p++; }
    else if (*p == 'z' || *p == 't' || *p == 'j') { wide = 1; p++; }
    if (!*p || index == count) { guest_errno = 38; return -1; }
    long a = args[index++];
    char buf[96];
    const char *s = buf;
    int n;
    switch (*p++) {
    case 's': s = a ? (const char *)a : "(null)"; n = (int)strlen(s); break;
    case 'c': buf[0] = (char)a; n = 1; break;
    case 'd': case 'i': n = snprintf(buf, sizeof(buf), "%lld", (long long)(wide ? a : (int)a)); break;
    case 'u': n = snprintf(buf, sizeof(buf), "%llu", wide ? (unsigned long long)a : (unsigned long long)(unsigned int)a); break;
    case 'x': n = snprintf(buf, sizeof(buf), "%llx", wide ? (unsigned long long)a : (unsigned long long)(unsigned int)a); break;
    case 'X': n = snprintf(buf, sizeof(buf), "%llX", wide ? (unsigned long long)a : (unsigned long long)(unsigned int)a); break;
    case 'o': n = snprintf(buf, sizeof(buf), "%llo", wide ? (unsigned long long)a : (unsigned long long)(unsigned int)a); break;
    case 'p': n = snprintf(buf, sizeof(buf), "%p", (void *)a); break;
    default: guest_errno = 38; return -1;
    }
    if (n < 0 || output(s, (size_t)n) < 0) return -1;
    total += n;
  }
  if (total > INT_MAX) { guest_errno = 75; return -1; }
  return total;
}
static long dispatch(unsigned id, long a, long b, long c, long d, long e, long f) {
  switch (id) {
  case EOM_LC_puts: {
    if (output((const char *)a, strlen((const char *)a)) < 0 || output("\n", 1) < 0) return -1;
    return 0;
  }
  case EOM_LC_putchar: { char ch = (char)a; return output(&ch, 1) < 0 ? -1 : (unsigned char)ch; }
  case EOM_LC_printf: return format((const char *)a, (long[]){b,c,d,e,f}, 5);
  case EOM_LC___printf_chk: return format((const char *)b, (long[]){c,d,e,f}, 4);
  case EOM_LC_read: return result(hook_read_g((int)a, (void *)b, (size_t)c));
  case EOM_LC_write: return result(hook_write_g((int)a, (const void *)b, (size_t)c));
  case EOM_LC_open: case EOM_LC_open64: return result(hook_openat(-100,(const char *)a,(int)b,(int)c));
  case EOM_LC_close: return result(hook_close_fd((int)a));
  case EOM_LC_lseek: case EOM_LC_lseek64: return result(hook_lseek((int)a,b,(int)c));
  case EOM_LC_access: return result(hook_faccessat(-100,(const char *)a,(int)b,0));
  case EOM_LC_chdir: return result(hook_chdir((const char *)a));
  case EOM_LC_getcwd:
    if (!a || b <= 0) { guest_errno = 22; return 0; }
    return result(hook_getcwd((char *)a,(size_t)b)) < 0 ? 0 : a;
  case EOM_LC_unlink: return result(hook_unlinkat(-100,(const char *)a,0));
  case EOM_LC_mkdir: return result(hook_mkdirat(-100,(const char *)a,(int)b));
  case EOM_LC_malloc: return alloc_result(eom_stub_malloc((size_t)a),(size_t)a);
  case EOM_LC_calloc: return alloc_result(eom_stub_calloc((size_t)a,(size_t)b),a && b);
  case EOM_LC_realloc: return alloc_result(eom_stub_realloc((void *)a,(size_t)b),(size_t)b);
  case EOM_LC_free: if(eom_stub_free((void *)a)) {guest_errno=22;return -1;} return 0;
  case EOM_LC_memcpy: return (long)memcpy((void *)a,(const void *)b,(size_t)c);
  case EOM_LC_memmove: return (long)memmove((void *)a,(const void *)b,(size_t)c);
  case EOM_LC_memset: return (long)memset((void *)a,(int)b,(size_t)c);
  case EOM_LC_memcmp: return memcmp((const void *)a,(const void *)b,(size_t)c);
  case EOM_LC_strlen: return strlen((const char *)a);
  case EOM_LC_strnlen: return strnlen((const char *)a,(size_t)b);
  case EOM_LC_strcmp: return strcmp((const char *)a,(const char *)b);
  case EOM_LC_strncmp: return strncmp((const char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strcpy: return (long)strcpy((char *)a,(const char *)b);
  case EOM_LC_strncpy: return (long)strncpy((char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strchr: return (long)strchr((const char *)a,(int)b);
  case EOM_LC_strrchr: return (long)strrchr((const char *)a,(int)b);
  case EOM_LC_strdup: return alloc_result(eom_stub_strdup((const char *)a),1);
  case EOM_LC_strtol: { errno=0; long v=strtol((const char *)a,(char **)b,(int)c); if(errno) guest_errno=errno; return v; }
  case EOM_LC_strtoul: { errno=0; unsigned long v=strtoul((const char *)a,(char **)b,(int)c); if(errno) guest_errno=errno; return (long)v; }
  case EOM_LC_atoi: return atoi((const char *)a);
  case EOM_LC_getenv: {
    const char *key=(const char *)a; size_t n=strlen(key);
    if (!n || strchr(key,'=')) return 0;
    for(char **p=startup.env; p && *p; p++)
      if (!strncmp(*p,key,n) && (*p)[n]=='=') return (long)(*p+n+1);
    return 0;
  }
  case EOM_LC___errno_location: return (long)&guest_errno;
  case EOM_LC_getpid: return getpid();
  case EOM_LC_getuid: return hook_getuid();
  case EOM_LC_getgid: return hook_getgid();
  case EOM_LC_geteuid: return hook_geteuid();
  case EOM_LC_getegid: return hook_getegid();
  case EOM_LC_exit: case EOM_LC__exit: case EOM_LC__Exit: _exit((int)a);
  case EOM_LC_abort: case EOM_LC___stack_chk_fail: _exit(134);
  default: guest_errno = 38; return -1;
  }
}
#define X(name) static long call_##name(long a,long b,long c,long d,long e,long f) { return dispatch(EOM_LC_##name,a,b,c,d,e,f); }
#include "libc_stub_symbols.def"
#undef X
static eom_libc_fn hooks[] = {
#define X(name) call_##name,
#include "libc_stub_symbols.def"
#undef X
};
eom_libc_fn eom_libc_hook(long nr) {
  if (!stub_code || nr < EOM_LIBC_NR_BASE || nr >= EOM_LIBC_NR_BASE+EOM_LC_COUNT)
    return NULL;
  return hooks[nr-EOM_LIBC_NR_BASE];
}

#define SLOT 32
#define START_OFFSET (EOM_LC_COUNT*SLOT)
int eom_libc_prepare(void *storage, size_t size) {
  if (stub_code) return 0;
  if (!storage || size < EOM_LIBC_CODE_SIZE) return -1;
  uint8_t *code = storage;
  size_t start_size = (size_t)(eom_stub_start_end - eom_stub_start_begin);
  if (START_OFFSET+16+start_size > size) return -1;
#if defined(__x86_64__)
  memset(code, 0x90, size);
  for (unsigned i=0;i<EOM_LC_COUNT;i++) {
    uint8_t *p=code+i*SLOT;
    uint32_t nr=EOM_LIBC_NR_BASE+i;
    /* Linux syscall ABI uses r10 for the fourth argument. */
    const uint8_t bytes[]={0x49,0x89,0xca,0xb8,0,0,0,0,0x0f,0x05,0xc3};
    memcpy(p,bytes,sizeof(bytes)); memcpy(p+4,&nr,4);
  }
  uint8_t *p=code+START_OFFSET;
  p[0]=0x49; p[1]=0xbb; uint64_t address=(uintptr_t)&startup;
  memcpy(p+2,&address,8);
  memcpy(p+10,eom_stub_start_begin,start_size);
  size_t used=START_OFFSET+10+start_size;
#elif defined(__aarch64__) || defined(__arm64__)
  uint32_t *words=(uint32_t *)code;
  for(size_t i=0;i<size/4;i++) words[i]=0xd503201f; /* nop */
  for(unsigned i=0;i<EOM_LC_COUNT;i++) {
    uint32_t *p=(uint32_t *)(code+i*SLOT);
    p[0]=0xd2800008u|((EOM_LIBC_NR_BASE+i)<<5);
    p[1]=0xd4000001u; p[2]=0xd65f03c0u;
  }
  uint32_t *p=(uint32_t *)(code+START_OFFSET);
  uint64_t address=(uintptr_t)&startup;
  for(unsigned i=0;i<4;i++)
    p[i]=(i ? 0xf2800010u : 0xd2800010u)|(i<<21)|(((address>>(i*16))&0xffff)<<5);
  memcpy(p+4,eom_stub_start_begin,start_size);
  size_t used=START_OFFSET+16+start_size;
#else
  return -1;
#endif
  arch_patch_module(code,(uintptr_t)code,used);
  if (mprotect(code,size,PROT_READ|PROT_EXEC)) return -1;
  __builtin___clear_cache((char *)code,(char *)code+used);
  arc4random_buf(&stack_guard,sizeof(stack_guard));
  stack_guard &= ~(uintptr_t)0xff;
  stub_code=code;
  return 0;
}
uint64_t eom_libc_resolve(const char *name) {
  if (!stub_code || !name) return 0;
  if (!strcmp(name,"__libc_start_main")) return (uintptr_t)(stub_code+START_OFFSET);
  if (!strcmp(name,"environ") || !strcmp(name,"__environ") || !strcmp(name,"_environ"))
    return (uintptr_t)&startup.env;
  if (!strcmp(name,"__stack_chk_guard")) return (uintptr_t)&stack_guard;
  for(unsigned i=0;i<EOM_LC_COUNT;i++)
    if(!strcmp(name,names[i])) return (uintptr_t)(stub_code+i*SLOT);
  return 0;
}
void eom_libc_set_startup(uint64_t init,uint64_t ia,uint64_t ic,
                          uint64_t fini,uint64_t fa,uint64_t fc) {
  startup.init=init; startup.init_array=ia; startup.init_count=ic;
  startup.fini=fini; startup.fini_array=fa; startup.fini_count=fc;
}
