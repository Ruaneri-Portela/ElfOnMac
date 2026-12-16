/* Explicit Linux ABI -> Darwin libc bridge. Never resolve arbitrary dlsym
 * names or pass Linux FILE/pthread/stat/va_list structures to Darwin. */
#define _DARWIN_C_SOURCE
#include "libc_stub.h"
#include "stub_alloc.h"
#include "libc_stub_pure.h"
#include <sys/time.h>
extern int to_linux_errno(int);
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
  case EOM_LC_strtol: { errno=0; long v=strtol((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return v; }
  case EOM_LC_strtoul: { errno=0; unsigned long v=strtoul((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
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
  case EOM_LC_memchr: return (long)memchr((const void *)a,(int)b,(size_t)c);
  case EOM_LC_memrchr: return (long)eom_memrchr((const void *)a,(int)b,(size_t)c);
  case EOM_LC_memmem: return (long)eom_memmem((const void *)a,(size_t)b,(const void *)c,(size_t)d);
  case EOM_LC_mempcpy: return (long)((unsigned char *)memcpy((void *)a,(const void *)b,(size_t)c)+(size_t)c);
  case EOM_LC_bcmp: return memcmp((const void *)a,(const void *)b,(size_t)c);
  case EOM_LC_strcat: return (long)strcat((char *)a,(const char *)b);
  case EOM_LC_strncat: return (long)strncat((char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strstr: return (long)strstr((const char *)a,(const char *)b);
  case EOM_LC_strcasestr: return (long)eom_strcasestr((const char *)a,(const char *)b);
  case EOM_LC_strchrnul: return (long)eom_strchrnul((const char *)a,(int)b);
  case EOM_LC_strspn: return (long)strspn((const char *)a,(const char *)b);
  case EOM_LC_strcspn: return (long)strcspn((const char *)a,(const char *)b);
  case EOM_LC_strpbrk: return (long)strpbrk((const char *)a,(const char *)b);
  case EOM_LC_strcasecmp: return eom_ascii_cmp((const char *)a,(const char *)b,SIZE_MAX);
  case EOM_LC_strncasecmp: return eom_ascii_cmp((const char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strlcpy: return (long)eom_strlcpy((char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strlcat: return (long)eom_strlcat((char *)a,(const char *)b,(size_t)c);
  case EOM_LC_stpcpy: return (long)eom_stpcpy((char *)a,(const char *)b);
  case EOM_LC_stpncpy: return (long)eom_stpncpy((char *)a,(const char *)b,(size_t)c);
  case EOM_LC_strsep: return (long)eom_strsep((char **)a,(const char *)b);
  case EOM_LC_strtok_r: return (long)eom_strtok_r((char *)a,(const char *)b,(char **)c);
  case EOM_LC_index: return (long)strchr((const char *)a,(int)b);
  case EOM_LC_rindex: return (long)strrchr((const char *)a,(int)b);
  case EOM_LC_isalnum: return eom_ascii_alpha((int)a)||eom_ascii_digit((int)a);
  case EOM_LC_isalpha: return eom_ascii_alpha((int)a);
  case EOM_LC_isdigit: return eom_ascii_digit((int)a);
  case EOM_LC_isxdigit: return eom_ascii_xdigit((int)a);
  case EOM_LC_isspace: return eom_ascii_space((int)a);
  case EOM_LC_isblank: return (int)a==' '||(int)a=='\t';
  case EOM_LC_islower: return (int)a>='a'&&(int)a<='z';
  case EOM_LC_isupper: return (int)a>='A'&&(int)a<='Z';
  case EOM_LC_iscntrl: return ((int)a>=0&&(int)a<32)||(int)a==127;
  case EOM_LC_isprint: return (int)a>=32&&(int)a<=126;
  case EOM_LC_isgraph: return (int)a>=33&&(int)a<=126;
  case EOM_LC_ispunct: return (int)a>=33&&(int)a<=126&&!eom_ascii_alpha((int)a)&&!eom_ascii_digit((int)a);
  case EOM_LC_isascii: return (unsigned int)a<=127;
  case EOM_LC_toascii: return (int)a&127;
  case EOM_LC_tolower: return eom_ascii_lower((int)a);
  case EOM_LC_toupper: return eom_ascii_upper((int)a);
  case EOM_LC_abs: return (int)a==INT_MIN?INT_MIN:abs((int)a);
  case EOM_LC_labs: return a==LONG_MIN?LONG_MIN:labs(a);
  case EOM_LC_llabs: return a==LONG_MIN?LONG_MIN:labs(a);
  case EOM_LC_ffs: return (unsigned int)a?__builtin_ffs((int)a):0;
  case EOM_LC_ffsl: return a?__builtin_ffsl(a):0;
  case EOM_LC_ffsll: return a?__builtin_ffsll((long long)a):0;
  case EOM_LC_openat: return result(hook_openat((int)a,(const char *)b,(int)c,(int)d));
  case EOM_LC_openat64: return result(hook_openat((int)a,(const char *)b,(int)c,(int)d));
  case EOM_LC_creat: return result(hook_creat((const char *)a,(int)b));
  case EOM_LC_creat64: return result(hook_creat((const char *)a,(int)b));
  case EOM_LC_pread: return result(hook_pread64((int)a,(void *)b,(size_t)c,d));
  case EOM_LC_pread64: return result(hook_pread64((int)a,(void *)b,(size_t)c,d));
  case EOM_LC_pwrite: return result(hook_pwrite64((int)a,(const void *)b,(size_t)c,d));
  case EOM_LC_pwrite64: return result(hook_pwrite64((int)a,(const void *)b,(size_t)c,d));
  case EOM_LC_readv: return result(hook_readv((int)a,(const struct iovec *)b,(int)c));
  case EOM_LC_writev: return result(hook_writev((int)a,(const struct iovec *)b,(int)c));
  case EOM_LC_dup: return result(hook_dup((int)a));
  case EOM_LC_dup2: return result(hook_dup2((int)a,(int)b));
  case EOM_LC_dup3: return result(hook_dup3((int)a,(int)b,(int)c));
  case EOM_LC_pipe: return result(hook_pipe2((int *)a,0));
  case EOM_LC_pipe2: return result(hook_pipe2((int *)a,(int)b));
  case EOM_LC_fcntl: return result(hook_fcntl_cmd((int)a,(int)b,c));
  case EOM_LC_fcntl64: return result(hook_fcntl_cmd((int)a,(int)b,c));
  case EOM_LC_flock: return result(hook_flock((int)a,(int)b));
  case EOM_LC_fsync: return result(hook_fsync((int)a));
  case EOM_LC_fdatasync: return result(hook_fdatasync((int)a));
  case EOM_LC_truncate: return result(hook_truncate((const char *)a,b));
  case EOM_LC_truncate64: return result(hook_truncate((const char *)a,b));
  case EOM_LC_ftruncate: return result(hook_ftruncate((int)a,b));
  case EOM_LC_ftruncate64: return result(hook_ftruncate((int)a,b));
  case EOM_LC_faccessat: return result(hook_faccessat((int)a,(const char *)b,(int)c,(int)d));
  case EOM_LC_fchdir: return result(hook_fchdir((int)a));
  case EOM_LC_mkdirat: return result(hook_mkdirat((int)a,(const char *)b,(int)c));
  case EOM_LC_rmdir: return result(hook_unlinkat(-100,(const char *)a,0x200));
  case EOM_LC_unlinkat: return result(hook_unlinkat((int)a,(const char *)b,(int)c));
  case EOM_LC_rename: return result(hook_renameat(-100,(const char *)a,-100,(const char *)b));
  case EOM_LC_renameat: return result(hook_renameat((int)a,(const char *)b,(int)c,(const char *)d));
  case EOM_LC_readlink: return result(hook_readlinkat(-100,(const char *)a,(char *)b,(size_t)c));
  case EOM_LC_readlinkat: return result(hook_readlinkat((int)a,(const char *)b,(char *)c,(size_t)d));
  case EOM_LC_symlink: return result(hook_symlinkat((const char *)a,-100,(const char *)b));
  case EOM_LC_symlinkat: return result(hook_symlinkat((const char *)a,(int)b,(const char *)c));
  case EOM_LC_link: return result(hook_linkat(-100,(const char *)a,-100,(const char *)b,0));
  case EOM_LC_linkat: return result(hook_linkat((int)a,(const char *)b,(int)c,(const char *)d,(int)e));
  case EOM_LC_chmod: return result(hook_fchmodat(-100,(const char *)a,(int)b,0));
  case EOM_LC_fchmod: return result(hook_fchmod((int)a,(int)b));
  case EOM_LC_umask: return result(hook_umask((int)a));
  case EOM_LC_getppid: return result(hook_getppid());
  case EOM_LC_gettid: return result(hook_gettid());
  case EOM_LC_getgroups: return result(hook_getgroups((int)a,(int *)b));
  case EOM_LC_getresuid: return result(hook_getresuid((unsigned *)a,(unsigned *)b,(unsigned *)c));
  case EOM_LC_getresgid: return result(hook_getresgid((unsigned *)a,(unsigned *)b,(unsigned *)c));
  case EOM_LC_setuid: return result(hook_setuid((unsigned)a));
  case EOM_LC_setgid: return result(hook_setgid((unsigned)a));
  case EOM_LC_setreuid: return result(hook_setreuid((unsigned)a,(unsigned)b));
  case EOM_LC_setregid: return result(hook_setregid((unsigned)a,(unsigned)b));
  case EOM_LC_setresuid: return result(hook_setresuid((unsigned)a,(unsigned)b,(unsigned)c));
  case EOM_LC_setresgid: return result(hook_setresgid((unsigned)a,(unsigned)b,(unsigned)c));
  case EOM_LC_setgroups: return result(hook_setgroups((size_t)a,(const unsigned *)b));
  case EOM_LC_setfsuid: return result(hook_setfsuid((unsigned)a));
  case EOM_LC_setfsgid: return result(hook_setfsgid((unsigned)a));
  case EOM_LC_getpgrp: return result(hook_getpgid(0));
  case EOM_LC_getpgid: return result(hook_getpgid((int)a));
  case EOM_LC_setpgid: return result(hook_setpgid((int)a,(int)b));
  case EOM_LC_getsid: return result(hook_getsid((int)a));
  case EOM_LC_setsid: return result(hook_setsid());
  case EOM_LC_kill: return result(hook_kill((int)a,(int)b));
  case EOM_LC_waitpid: return result(hook_wait4((int)a,(int *)b,(int)c,NULL));
  case EOM_LC_wait: return result(hook_wait4(-1,(int *)a,0,NULL));
  case EOM_LC_wait4: return result(hook_wait4((int)a,(int *)b,(int)c,(void *)d));
  case EOM_LC_execve: return result(hook_execve((const char *)a,(const char **)b,(const char **)c));
  case EOM_LC_time: return result(hook_time((long *)a));
  case EOM_LC_nanosleep: return result(hook_nanosleep((const struct timespec *)a,(struct timespec *)b));
  case EOM_LC_sched_yield: return result(hook_sched_yield());
  case EOM_LC_mmap: return result((long)hook_mmap2((void *)a,(size_t)b,(int)c,(int)d,(int)e,(off_t)f));
  case EOM_LC_mmap64: return result((long)hook_mmap2((void *)a,(size_t)b,(int)c,(int)d,(int)e,(off_t)f));
  case EOM_LC_munmap: return result(hook_munmap_g((void *)a,(size_t)b));
  case EOM_LC_mprotect: return result(hook_mprotect_g((void *)a,(size_t)b,(int)c));
  case EOM_LC_madvise: return result(hook_madvise((void *)a,(size_t)b,(int)c));
  case EOM_LC_msync: return result(hook_msync((void *)a,(size_t)b,(int)c));
  case EOM_LC_uname: return result(hook_uname((void *)a));
  case EOM_LC_getrlimit: return result(hook_getrlimit((int)a,(struct linux_rlimit *)b));
  case EOM_LC_getrlimit64: return result(hook_getrlimit((int)a,(struct linux_rlimit *)b));
  case EOM_LC_setrlimit: return result(hook_setrlimit((int)a,(const struct linux_rlimit *)b));
  case EOM_LC_setrlimit64: return result(hook_setrlimit((int)a,(const struct linux_rlimit *)b));
  case EOM_LC_bzero: memset((void *)a,0,(size_t)b);return 0;
  case EOM_LC_explicit_bzero: {volatile unsigned char *p=(void *)a;for(size_t n=(size_t)b;n;n--)*p++=0;return 0;}
  case EOM_LC_bcopy: memmove((void *)b,(const void *)a,(size_t)c);return 0;
  case EOM_LC_strtok: {static _Thread_local char *save;return (long)eom_strtok_r((char *)a,(const char *)b,&save);}
  case EOM_LC_strndup: {size_t n=strnlen((const char *)a,(size_t)b);if(n==SIZE_MAX){guest_errno=12;return 0;}char *p=eom_stub_malloc(n+1);if(!p)return alloc_result(NULL,1);memcpy(p,(const void *)a,n);p[n]=0;return (long)p;}
  case EOM_LC_strtoll: {errno=0;long long v=strtoll((const char *)a,(char **)b,(int)c);if(errno)guest_errno=to_linux_errno(errno);return (long)v;}
  case EOM_LC_strtoull: {errno=0;unsigned long long v=strtoull((const char *)a,(char **)b,(int)c);if(errno)guest_errno=to_linux_errno(errno);return (long)v;}
  case EOM_LC_atol: {return strtol((const char *)a,NULL,10);}
  case EOM_LC_atoll: {return (long)strtoll((const char *)a,NULL,10);}
  case EOM_LC_reallocarray: {if((size_t)b&&(size_t)c>SIZE_MAX/(size_t)b){guest_errno=12;return 0;}return alloc_result(eom_stub_realloc((void *)a,(size_t)b*(size_t)c),(size_t)b*(size_t)c);}
  case EOM_LC___memcpy_chk: if((size_t)c>(size_t)d)_exit(134);return (long)memcpy((void *)a,(const void *)b,(size_t)c);
  case EOM_LC___memmove_chk: if((size_t)c>(size_t)d)_exit(134);return (long)memmove((void *)a,(const void *)b,(size_t)c);
  case EOM_LC___memset_chk: if((size_t)c>(size_t)d)_exit(134);return (long)memset((void *)a,(int)b,(size_t)c);
  case EOM_LC___strcpy_chk: if(strlen((const char *)b)>=(size_t)c)_exit(134);return (long)strcpy((char *)a,(const char *)b);
  case EOM_LC___stpcpy_chk: if(strlen((const char *)b)>=(size_t)c)_exit(134);return (long)eom_stpcpy((char *)a,(const char *)b);
  case EOM_LC___strncpy_chk: if((size_t)c>(size_t)d)_exit(134);return (long)strncpy((char *)a,(const char *)b,(size_t)c);
  case EOM_LC___read_chk: if((size_t)c>(size_t)d)_exit(134);return result(hook_read_g((int)a,(void *)b,(size_t)c));
  case EOM_LC___write_chk: if((size_t)c>(size_t)d)_exit(134);return result(hook_write_g((int)a,(const void *)b,(size_t)c));
  case EOM_LC___chk_fail: _exit(134);
  case EOM_LC___fortify_fail: _exit(134);
  case EOM_LC_secure_getenv: {const char *key=(const char *)a;size_t n=strlen(key);if(!n||strchr(key,'='))return 0;for(char **p=startup.env;p&&*p;p++)if(!strncmp(*p,key,n)&&(*p)[n]=='=')return (long)(*p+n+1);return 0;}
  case EOM_LC_clock_gettime: if((unsigned long)a>4){guest_errno=22;return -1;}return result(hook_clock_gettime((int)a,(struct timespec *)b));
  case EOM_LC_clock_getres: if((unsigned long)a>4){guest_errno=22;return -1;}return result(hook_clock_getres((int)a,(struct timespec *)b));
  case EOM_LC_getrandom: if((unsigned long)c&~3UL){guest_errno=22;return -1;}if(!a&&b){guest_errno=14;return -1;}if((unsigned long)b>SSIZE_MAX){guest_errno=22;return -1;}return result(hook_getrandom((void *)a,(size_t)b,(unsigned)c));
  case EOM_LC_getentropy: if((unsigned long)b>256){guest_errno=5;return -1;}if(!a&&b){guest_errno=14;return -1;}if(b)arc4random_buf((void *)a,(size_t)b);return 0;
  case EOM_LC_sleep: {struct timespec req={(unsigned int)a,0},rem={0};long rc=hook_nanosleep(&req,&rem);if(rc<0){guest_errno=(int)-rc;return (unsigned long)rem.tv_sec+(rem.tv_nsec!=0);}return 0;}
  case EOM_LC_usleep: {unsigned int us=(unsigned int)a;struct timespec req={us/1000000,(long)(us%1000000)*1000};return result(hook_nanosleep(&req,NULL));}
  case EOM_LC_gettimeofday: {struct timeval now;if(b){guest_errno=38;return -1;}long rc=hook_gettimeofday(&now,NULL);if(rc<0)return result(rc);if(a){int64_t v[2]={(int64_t)now.tv_sec,(int64_t)now.tv_usec};memcpy((void *)a,v,sizeof(v));}return 0;}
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
_Static_assert(EOM_LIBC_NR_BASE+EOM_LC_COUNT <= 65536,"ARM64 immediate syscall number");
_Static_assert(START_OFFSET+1024 < EOM_LIBC_CODE_SIZE,"libc executable stub capacity");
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
