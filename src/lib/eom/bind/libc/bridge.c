/* Explicit Linux ABI -> Darwin libc bridge. Never resolve arbitrary dlsym
 * names or pass Linux FILE/pthread/stat/va_list structures to Darwin. */
#define _DARWIN_C_SOURCE
#include "eom/bind/libc/libc_stub.h"
#include "eom/bind/audio/openal_bridge.h"
#include "eom/bind/libc/stub_alloc.h"
#include "eom/native_thread_reaper.h"
#include "eom/bind/libc/libc_stub_pure.h"
#include "eom/bind/libc/libc_stat_abi.h"
#include <sys/time.h>
#include "eom/elfonmac.h"
#include "eom/elf.h"
#include "eom/core/elf/dynamic_loader.h"
#include "eom/threading.h"
#include "eom/guest_process.h"
#include "eom/linuxfs.h"
#include <errno.h>
#include <dirent.h>
#include <pthread.h>
#include <locale.h>
#include <xlocale.h>
#include <stdarg.h>
#include <limits.h>
#include <math.h>
#include <ctype.h>
#include <wctype.h>
#include <wchar.h>
#include <search.h>
#include <sched.h>
#include <signal.h>
#include <execinfo.h>
#include <spawn.h>
#include <sys/ipc.h>
#include <malloc/malloc.h>
#include <util.h>
#include <syslog.h>
#include <inttypes.h>
#include <net/if.h>
#include <net/ethernet.h>
#include <ifaddrs.h>
#include <net/if_dl.h>
#include <pwd.h>
#include <grp.h>
#include <fnmatch.h>
#include <netdb.h>
#include <resolv.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/un.h>
#if defined(__aarch64__) || defined(__arm64__)
_Static_assert(sizeof(struct tm)==56,"Darwin/Linux AArch64 struct tm ABI");
_Static_assert(offsetof(struct tm,tm_gmtoff)==40,"struct tm tm_gmtoff ABI");
_Static_assert(offsetof(struct tm,tm_zone)==48,"struct tm tm_zone ABI");
#endif
#include <sys/stat.h>
#include <locale.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <complex.h>
#include <termios.h>
#include <fenv.h>
#include <sys/ioctl.h>
#include <regex.h>
#include <sys/xattr.h>
#include <sys/times.h>
#include <sys/utsname.h>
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
static int *guest_errno_slot(void);
#define guest_errno (*guest_errno_slot())
static _Thread_local int guest_dl_error_pending;
static const char guest_dl_error[]=
    "ElfOnMac libc stub: dynamic host libraries are unavailable";
static const uintptr_t guest_self_handle_value=(uintptr_t)0x454f4d44u;
#define GUEST_SELF_HANDLE ((void *)&guest_self_handle_value)
static const unsigned guest_openal_handle_value = 0x414c4252u;
#define GUEST_OPENAL_HANDLE ((void *)&guest_openal_handle_value)
typedef struct { uintptr_t guest_tp; } libc_host_tls_guard;
static void libc_host_tls_restore(libc_host_tls_guard *guard) {
  eom_host_tls_leave(guard->guest_tp);
}
#define LIBC_HOST_TLS_GUARD \
  libc_host_tls_guard _host_tls __attribute__((cleanup(libc_host_tls_restore))) = \
      {eom_host_tls_enter()}
static uint8_t *stub_code;
static void stub_abort(int line) {
  fprintf(stderr, "[-] libc stub: abort path at line %d\n", line);
  _exit(134);
}
/* Defined with the getopt state below; used by the startup trace above. */
static int *guest_optind_ref;
static int *guest_opterr_ref;
static void stub_reset_getopt(void);
static struct { uint64_t init, init_array, init_count, fini, fini_array, fini_count;
                char **env;
                void (*debug)(long, char **, void *); } startup;
/* Entry-point trace for the copied startup code (offset 56 in startup). */
static void stub_entry_debug(long argc, char **argv, void *main_fn) {
  /* A new main image starts with fresh getopt state. The stub's globals live
   * in the host process and would otherwise leak across an in-process exec
   * (a child inheriting the parent's optind skips its own parsing). Done here,
   * after the image's copy relocations, so the refs are valid. */
  stub_reset_getopt();
  if (!getenv("GLPROCDBG"))
    return;
  uintptr_t off = 0;
  const char *mod = main_fn ? eom_module_name((uintptr_t)main_fn, &off) : NULL;
  uintptr_t wp_site = 0;
  int wp = eom_jit_protect_state(&wp_site);
  fprintf(stderr, "[ENTRY] pid=%d argc=%ld jit_wp=%d main=%p %s+%#lx", getpid(), argc,
          wp, main_fn, mod ? mod : "?", (unsigned long)off);
  for (long i = 0; argv && i < argc && i < 6; i++)
    fprintf(stderr, " argv[%ld]='%s'", i, argv[i] ? argv[i] : "(null)");
  fprintf(stderr, "\n");
}
static uintptr_t stack_guard;
static char *program_invocation_name;
static char *program_invocation_short_name;
typedef struct {
  uint64_t magic;
  int fd;
  unsigned in_use,owned,eof,error;
  unsigned pushed;
  unsigned char push_byte;
} guest_FILE;
static guest_FILE guest_streams[3] = {
  {UINT64_C(0x454f4d46494c0000),0,1,0,0,0},
  {UINT64_C(0x454f4d46494c0000),1,1,0,0,0},
  {UINT64_C(0x454f4d46494c0000),2,1,0,0,0}
};
static guest_FILE guest_files[128];
static void *guest_stdin=&guest_streams[0];
static void *guest_stdout=&guest_streams[1];
static void *guest_stderr=&guest_streams[2];
static uint16_t guest_ctype_b_table[384];
static int32_t guest_ctype_tolower_table[384];
static int32_t guest_ctype_toupper_table[384];
static const uint16_t *guest_ctype_b_pointer=&guest_ctype_b_table[128];
static const int32_t *guest_ctype_tolower_pointer=&guest_ctype_tolower_table[128];
static const int32_t *guest_ctype_toupper_pointer=&guest_ctype_toupper_table[128];
/* Guest-side glibc __locale_struct layout. libstdc++ built for glibc reads
 * __ctype_b/__ctype_tolower/__ctype_toupper straight out of this structure,
 * so a Darwin locale_t cannot be handed back as-is. */
typedef struct guest_locale {
  void *locales[13];             /* 0x00 */
  const uint16_t *ctype_b;       /* 0x68 */
  const int32_t *ctype_tolower;  /* 0x70 */
  const int32_t *ctype_toupper;  /* 0x78 */
  const char *names[13];         /* 0x80 */
  uint32_t magic;
  int32_t refs;
  char *owned_name;
} guest_locale;
#define GUEST_LOCALE_MAGIC UINT32_C(0x454f4d4c)
static _Thread_local guest_locale *guest_current_locale;
typedef struct {
  char *name,*password;
  uint32_t uid,gid;
  char *gecos,*home,*shell;
} guest_passwd_aarch64;
static _Thread_local guest_passwd_aarch64 guest_passwd;
typedef struct {
  uint64_t ino;
  int64_t off;
  uint16_t reclen;
  uint8_t type;
  char name[];
} guest_dirent64;
typedef struct {
  unsigned long f_bsize,f_frsize,f_blocks,f_bfree,f_bavail;
  unsigned long f_files,f_ffree,f_favail,f_fsid,f_flag,f_namemax;
  int32_t f_spare[6];
} guest_statvfs64;
typedef struct {
  long uptime;
  unsigned long loads[3],totalram,freeram,sharedram,bufferram;
  unsigned long totalswap,freeswap;
  uint16_t procs,pad;
  unsigned long totalhigh,freehigh;
  uint32_t mem_unit;
  char _f[20-2*sizeof(long)-sizeof(int)];
} guest_sysinfo;
struct linux_statfs {
  unsigned long f_type,f_bsize,f_blocks,f_bfree,f_bavail;
  unsigned long f_files,f_ffree;
  int f_fsid[2];
  unsigned long f_namelen,f_frsize,f_flags,f_spare[4];
};
#if defined(__aarch64__) || defined(__arm64__)
_Static_assert(sizeof(struct linux_stat)==128,"Linux AArch64 stat ABI");
_Static_assert(offsetof(struct linux_stat,st_size)==48,"stat st_size ABI");
_Static_assert(offsetof(struct linux_stat,st_blocks)==64,"stat st_blocks ABI");
_Static_assert(offsetof(struct linux_stat,atime)==72,"stat timestamp ABI");
_Static_assert(sizeof(guest_statvfs64)==112,"Linux AArch64 statvfs ABI");
_Static_assert(offsetof(guest_statvfs64,f_blocks)==16,"statvfs blocks ABI");
_Static_assert(sizeof(guest_sysinfo)==112,"Linux AArch64 sysinfo ABI");
#endif
typedef struct {
  uint64_t magic;
  int fd;
  size_t used,pos;
  unsigned char buffer[4096];
} guest_DIR;
#define GUEST_DIR_MAGIC UINT64_C(0x454f4d4449523634)
/* glibc AArch64 sigaction layout: handler, 128-byte sigset, flags, restorer.
 * The kernel syscall structure is smaller and is defined separately. */
typedef struct {
  void *handler;
  uint64_t mask[16];
  int32_t flags;
  uint32_t padding;
  void *restorer;
} guest_libc_sigaction;
struct linux_sigaction {
  void *handler;
  unsigned long flags;
  void *restorer;
  uint64_t mask;
};
#if defined(__aarch64__) || defined(__arm64__)
_Static_assert(sizeof(guest_libc_sigaction)==152,"glibc AArch64 sigaction ABI");
_Static_assert(offsetof(guest_libc_sigaction,flags)==136,"sigaction flags ABI");
_Static_assert(offsetof(guest_libc_sigaction,restorer)==144,"sigaction restorer ABI");
#endif
static long result(long r);
static void host_sincosf(float value,float *sine,float *cosine) {
  if(sine)*sine=sinf(value);
  if(cosine)*cosine=cosf(value);
}
static double guest_strtod(const char *text,char **end) {
  LIBC_HOST_TLS_GUARD;
  errno=0;
  double value=strtod(text,end);
  if(errno)guest_errno=errno;
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[STR] pid=%d in='%s' -> %.17g endoff=%ld errno=%d\n", getpid(),
            text ? text : "(null)", value,
            (end && *end && text) ? (long)(*end - text) : -1, errno);
  return value;
}
typedef struct { intmax_t quot, rem; } guest_imaxdiv_t;
static guest_imaxdiv_t guest_imaxdiv(intmax_t n, intmax_t d) {
  guest_imaxdiv_t r = { n / d, n % d };
  return r;
}
static double guest_strtod_l(const char *text,char **end,void *locale) {
  (void)locale;
  return guest_strtod(text,end);
}
static float guest_strtof_l(const char *text,char **end,void *locale) {
  (void)locale;
  return strtof(text,end);
}
static long guest_lroundf(float x) { return lroundf(x); }
static long guest_lrintf(float x) { return lrintf(x); }
static long long guest_llroundf(float x) { return llroundf(x); }
static float guest_erff(float x) { return erff(x); }
static double guest_drand48(void) { return drand48(); }
/* Linux aarch64 `long double` is IEEE binary128 returned in q0; Darwin's is
 * binary64 in d0. Parse as double and widen exactly to binary128. */
double eom_strtold_double(const char *text, char **end) {
  return guest_strtod(text, end);
}

/* ---- minimal iconv (UTF-8, ASCII, Latin-1, wchar_t) ------------------ */
enum { EOM_IC_UTF8, EOM_IC_ASCII, EOM_IC_LATIN1, EOM_IC_WCHAR };
typedef struct { int from, to, ignore; } guest_iconv_state;
static int iconv_encoding(const char *name, int *ignore) {
  if (!name) return -1;
  char buf[32];
  size_t n = 0;
  while (name[n] && name[n] != '/' && n < sizeof(buf) - 1) { buf[n] = name[n]; n++; }
  buf[n] = 0;
  for (const char *p = name + n; *p; p++)
    if (!strncmp(p, "//IGNORE", 8)) *ignore = 1;
  if (!strcasecmp(buf, "UTF-8") || !strcasecmp(buf, "UTF8")) return EOM_IC_UTF8;
  if (!strcasecmp(buf, "ASCII") || !strcasecmp(buf, "US-ASCII") ||
      !strcasecmp(buf, "ANSI_X3.4-1968"))
    return EOM_IC_ASCII;
  if (!strcasecmp(buf, "ISO-8859-1") || !strcasecmp(buf, "ISO8859-1") ||
      !strcasecmp(buf, "LATIN1"))
    return EOM_IC_LATIN1;
  if (!strcasecmp(buf, "WCHAR_T") || !strcasecmp(buf, "WCHAR")) return EOM_IC_WCHAR;
  return -1;
}
/* 1 = decoded, 0 = incomplete input, -1 = invalid sequence. */
static int iconv_next(int enc, const unsigned char **in, size_t *left, unsigned *out) {
  switch (enc) {
  case EOM_IC_UTF8: {
    if (!*left) return 0;
    unsigned c = (*in)[0];
    int n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3
            : (c & 0xf8) == 0xf0 ? 4 : -1;
    if (n < 0) return -1;
    if ((size_t)n > *left) return 0;
    unsigned v = n == 1 ? c : (c & (0x7fu >> n));
    for (int i = 1; i < n; i++) {
      if (((*in)[i] & 0xc0) != 0x80) return -1;
      v = (v << 6) | ((*in)[i] & 0x3f);
    }
    *out = v; *in += n; *left -= (size_t)n; return 1;
  }
  case EOM_IC_ASCII:
    if (!*left) return 0;
    *out = (*in)[0];
    if (*out > 0x7f) return -1;
    (*in)++; (*left)--; return 1;
  case EOM_IC_LATIN1:
    if (!*left) return 0;
    *out = (*in)[0]; (*in)++; (*left)--; return 1;
  case EOM_IC_WCHAR:
    if (*left < 4) return 0;
    memcpy(out, *in, 4); *in += 4; *left -= 4; return 1;
  }
  return -1;
}
/* >0 bytes written, 0 = no space, -1 = unrepresentable. */
static int iconv_put(int enc, unsigned c, unsigned char **out, size_t *left) {
  unsigned char tmp[4];
  int n;
  switch (enc) {
  case EOM_IC_UTF8:
    if (c < 0x80) { tmp[0] = (unsigned char)c; n = 1; }
    else if (c < 0x800) { tmp[0] = (unsigned char)(0xc0 | (c >> 6)); tmp[1] = (unsigned char)(0x80 | (c & 0x3f)); n = 2; }
    else if (c < 0x10000) { tmp[0] = (unsigned char)(0xe0 | (c >> 12)); tmp[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3f)); tmp[2] = (unsigned char)(0x80 | (c & 0x3f)); n = 3; }
    else { tmp[0] = (unsigned char)(0xf0 | (c >> 18)); tmp[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3f)); tmp[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3f)); tmp[3] = (unsigned char)(0x80 | (c & 0x3f)); n = 4; }
    break;
  case EOM_IC_ASCII:
    if (c > 0x7f) return -1;
    tmp[0] = (unsigned char)c; n = 1; break;
  case EOM_IC_LATIN1:
    if (c > 0xff) return -1;
    tmp[0] = (unsigned char)c; n = 1; break;
  case EOM_IC_WCHAR:
    memcpy(tmp, &c, 4); n = 4; break;
  default:
    return -1;
  }
  if ((size_t)n > *left) return 0;
  memcpy(*out, tmp, (size_t)n); *out += n; *left -= (size_t)n;
  return n;
}
static void *guest_iconv_open(const char *to, const char *from) {
  int ignore = 0;
  int t = iconv_encoding(to, &ignore), f = iconv_encoding(from, &ignore);
  if (t < 0 || f < 0) { guest_errno = 22; return (void *)0; }
  guest_iconv_state *h = eom_stub_malloc(sizeof(*h));
  if (!h) { guest_errno = 12; return (void *)0; }
  h->from = f; h->to = t; h->ignore = ignore;
  return h;
}
static long guest_iconv(void *cd, char **inbuf, size_t *inleft, char **outbuf,
                        size_t *outleft) {
  guest_iconv_state *h = cd;
  if (!h) { guest_errno = 9; return -1; }
  if (!inbuf || !*inbuf) return 0; /* reset */
  if (!outbuf || !*outbuf) { guest_errno = 22; return -1; }
  const unsigned char *in = (const unsigned char *)*inbuf;
  size_t left = inleft ? *inleft : 0;
  unsigned char *out = (unsigned char *)*outbuf;
  size_t oleft = outleft ? *outleft : 0;
  long converted = 0;
  for (;;) {
    unsigned c = 0;
    const unsigned char *save = in;
    size_t sleft = left;
    int r = iconv_next(h->from, &in, &left, &c);
    if (r == 0) {
      if (left) { *inbuf = (char *)in; if (inleft) *inleft = left; *outbuf = (char *)out; if (outleft) *outleft = oleft; guest_errno = 22; return -1; }
      break;
    }
    if (r < 0) {
      if (h->ignore) { in++; left--; continue; }
      *inbuf = (char *)in; if (inleft) *inleft = left;
      *outbuf = (char *)out; if (outleft) *outleft = oleft;
      guest_errno = 84; return -1;
    }
    int w = iconv_put(h->to, c, &out, &oleft);
    if (w == 0) {
      in = save; left = sleft;
      *inbuf = (char *)in; if (inleft) *inleft = left;
      *outbuf = (char *)out; if (outleft) *outleft = oleft;
      guest_errno = 7; return -1;
    }
    if (w < 0) {
      if (h->ignore) continue;
      *inbuf = (char *)in; if (inleft) *inleft = left;
      *outbuf = (char *)out; if (outleft) *outleft = oleft;
      guest_errno = 84; return -1;
    }
    converted++;
  }
  *inbuf = (char *)in; if (inleft) *inleft = left;
  *outbuf = (char *)out; if (outleft) *outleft = oleft;
  return converted;
}
static int guest_iconv_close(void *cd) {
  if (cd) eom_stub_free(cd);
  return 0;
}

/* ---- POSIX timers (Darwin has none in libc) -------------------------- */
typedef struct { struct timespec it_interval, it_value; } eom_itimerspec;
typedef struct {
  int used, armed, quit, notify;
  clockid_t clock;
  int signo; /* Darwin signal number */
  struct timespec deadline, interval;
  pthread_t thread;
  pthread_cond_t cond;
} eom_posix_timer;
#define EOM_TIMER_MAX 32
static eom_posix_timer g_timers[EOM_TIMER_MAX];
static pthread_mutex_t g_timer_lock = PTHREAD_MUTEX_INITIALIZER;
static int ts_cmp(const struct timespec *x, const struct timespec *y) {
  return x->tv_sec != y->tv_sec ? (x->tv_sec < y->tv_sec ? -1 : 1)
                              : (x->tv_nsec < y->tv_nsec ? -1 : x->tv_nsec > y->tv_nsec);
}
static void ts_add(struct timespec *x, const struct timespec *y) {
  x->tv_sec += y->tv_sec;
  x->tv_nsec += y->tv_nsec;
  if (x->tv_nsec >= 1000000000L) { x->tv_sec++; x->tv_nsec -= 1000000000L; }
}
static struct timespec ts_sub(const struct timespec *x, const struct timespec *y) {
  struct timespec r = {x->tv_sec - y->tv_sec, x->tv_nsec - y->tv_nsec};
  if (r.tv_nsec < 0) { r.tv_sec--; r.tv_nsec += 1000000000L; }
  if (r.tv_sec < 0) r.tv_sec = r.tv_nsec = 0;
  return r;
}
static void *timer_main(void *arg) {
  eom_posix_timer *t = arg;
  pthread_mutex_lock(&g_timer_lock);
  for (;;) {
    if (t->quit) break;
    if (!t->armed) { pthread_cond_wait(&t->cond, &g_timer_lock); continue; }
    struct timespec now;
    clock_gettime(t->clock, &now);
    if (ts_cmp(&t->deadline, &now) <= 0) {
      int sig = t->notify ? t->signo : 0;
      if (t->interval.tv_sec || t->interval.tv_nsec)
        ts_add(&t->deadline, &t->interval);
      else
        t->armed = 0;
      pthread_mutex_unlock(&g_timer_lock);
      if (getenv("EOM_TIMER_DEBUG"))
        fprintf(stderr, "[TIMER] fire sig=%d pid=%d\n", sig, getpid());
      if (sig) kill(getpid(), sig);
      pthread_mutex_lock(&g_timer_lock);
      continue;
    }
    struct timespec rel = ts_sub(&t->deadline, &now);
    pthread_cond_timedwait_relative_np(&t->cond, &g_timer_lock, &rel);
  }
  pthread_mutex_unlock(&g_timer_lock);
  return NULL;
}
static int guest_timer_create(int clock, const void *lev, void **out) {
  if (!out) return 22;
  int signo = SIGALRM, notify = 0;
  if (lev) {
    memcpy(&signo, (const char *)lev + 8, 4);
    memcpy(&notify, (const char *)lev + 12, 4);
  }
  if (notify == 2) return 22; /* SIGEV_THREAD not bridged */
  pthread_mutex_lock(&g_timer_lock);
  int i;
  for (i = 0; i < EOM_TIMER_MAX; i++)
    if (!g_timers[i].used) break;
  if (i == EOM_TIMER_MAX) { pthread_mutex_unlock(&g_timer_lock); return 11; }
  eom_posix_timer *t = &g_timers[i];
  memset(t, 0, sizeof(*t));
  t->used = 1;
  t->clock = clock == 0 ? CLOCK_REALTIME : CLOCK_MONOTONIC;
  if (getenv("EOM_TIMER_NOOP")) { /* diagnostic: no timer thread */
    *out = t;
    pthread_mutex_unlock(&g_timer_lock);
    return 0;
  }
  t->notify = notify != 1;
  t->signo = eom_signal_to_host(signo);
  pthread_cond_init(&t->cond, NULL);
  int e = pthread_create(&t->thread, NULL, timer_main, t);
  if (e) { t->used = 0; pthread_cond_destroy(&t->cond); pthread_mutex_unlock(&g_timer_lock); return e; }
  *out = t;
  pthread_mutex_unlock(&g_timer_lock);
  return 0;
}
static int guest_timer_settime(eom_posix_timer *t, int flags, const eom_itimerspec *nv,
                               eom_itimerspec *old) {
  if (!t || !t->used) return 22;
  pthread_mutex_lock(&g_timer_lock);
  if (old) {
    memset(old, 0, sizeof(*old));
    if (t->armed) {
      struct timespec now;
      clock_gettime(t->clock, &now);
      old->it_value = ts_sub(&t->deadline, &now);
    }
    old->it_interval = t->interval;
  }
  if (!nv || (!nv->it_value.tv_sec && !nv->it_value.tv_nsec)) {
    t->armed = 0;
  } else {
    struct timespec now;
    clock_gettime(t->clock, &now);
    t->deadline = (flags & 1) ? nv->it_value : now;
    if (!(flags & 1)) ts_add(&t->deadline, &nv->it_value);
    t->interval = nv->it_interval;
    t->armed = 1;
    if (getenv("EOM_TIMER_DEBUG"))
      fprintf(stderr, "[TIMER] arm pid=%d deadline=%ld.%09ld value=%ld.%09ld flags=%d\n",
              getpid(), (long)t->deadline.tv_sec, t->deadline.tv_nsec,
              (long)nv->it_value.tv_sec, nv->it_value.tv_nsec, flags);
  }
  pthread_cond_signal(&t->cond);
  pthread_mutex_unlock(&g_timer_lock);
  return 0;
}
static int guest_timer_delete(eom_posix_timer *t) {
  if (!t || !t->used) return 22;
  pthread_t th;
  pthread_mutex_lock(&g_timer_lock);
  t->quit = 1;
  th = t->thread;
  t->used = 0;
  pthread_cond_signal(&t->cond);
  pthread_mutex_unlock(&g_timer_lock);
  pthread_join(th, NULL);
  pthread_cond_destroy(&t->cond);
  return 0;
}

/* ---- GNU obstack over the stub allocator ---------------------------- */
typedef struct eom_obstack_chunk {
  char *limit;
  struct eom_obstack_chunk *prev;
  char contents[1];
} eom_obstack_chunk;
typedef struct {
  long chunk_size;
  eom_obstack_chunk *chunk;
  char *object_base, *next_free, *chunk_limit;
  union { long i; void *p; } temp;
  int alignment_mask;
  int pad;
  void *chunkfun, *freefun, *extra_arg;
  unsigned use_extra_arg : 1, maybe_empty_object : 1, alloc_failed : 1;
} eom_obstack;
static int guest__obstack_begin(eom_obstack *o, long size, int alignment,
                                void *chunkfun, void *freefun) {
  if (!o) return 0;
  memset(o, 0, sizeof(*o));
  o->chunk_size = size > 0 ? size : 4096;
  o->alignment_mask = alignment > 0 ? alignment - 1 : 0;
  o->chunkfun = chunkfun;
  o->freefun = freefun;
  eom_obstack_chunk *c = eom_stub_malloc((size_t)o->chunk_size);
  if (!c) { o->alloc_failed = 1; return 0; }
  c->limit = (char *)c + o->chunk_size;
  c->prev = 0;
  o->chunk = c;
  o->object_base = o->next_free = c->contents;
  o->chunk_limit = c->limit;
  return 1;
}
static int guest__obstack_begin_1(eom_obstack *o, long size, int alignment,
                                  void *chunkfun, void *freefun, void *arg) {
  int r = guest__obstack_begin(o, size, alignment, chunkfun, freefun);
  if (r) { o->extra_arg = arg; o->use_extra_arg = 1; }
  return r;
}
static void guest__obstack_newchunk(eom_obstack *o, long length) {
  if (!o || !o->chunk) return;
  long obj = (long)(o->next_free - o->object_base);
  long need = obj + length + (long)sizeof(eom_obstack_chunk) + (long)o->alignment_mask;
  long size = o->chunk_size;
  while (size < need) size += o->chunk_size > 0 ? o->chunk_size : 4096;
  eom_obstack_chunk *c = eom_stub_malloc((size_t)size);
  if (!c) { o->alloc_failed = 1; return; }
  c->limit = (char *)c + size;
  c->prev = o->chunk;
  memcpy(c->contents, o->object_base, (size_t)obj);
  o->chunk = c;
  o->object_base = c->contents;
  o->next_free = c->contents + obj;
  o->chunk_limit = c->limit;
  o->maybe_empty_object = 0;
}
static int guest__obstack_allocated_p(eom_obstack *o, const void *obj) {
  for (eom_obstack_chunk *c = o ? o->chunk : 0; c; c = c->prev)
    if ((const char *)obj >= (const char *)c && (const char *)obj < c->limit)
      return 1;
  return 0;
}
static void guest_obstack_free(eom_obstack *o, void *obj) {
  if (!o) return;
  char *target = obj;
  eom_obstack_chunk *c = o->chunk;
  while (c && !(target >= (char *)c->contents && target <= c->limit)) {
    eom_obstack_chunk *prev = c->prev;
    eom_stub_free(c);
    c = prev;
  }
  o->chunk = c;
  if (!c) { o->object_base = o->next_free = o->chunk_limit = 0; return; }
  o->object_base = o->next_free = target;
  o->chunk_limit = c->limit;
}
static long guest__obstack_memory_used(eom_obstack *o) {
  long n = 0;
  for (eom_obstack_chunk *c = o ? o->chunk : 0; c; c = c->prev)
    n += (long)(c->limit - (char *)c);
  return n;
}
static void obstack_append(eom_obstack *o, const char *data, size_t len) {
  if (!o || !o->chunk || !data || !len) return;
  if ((size_t)(o->chunk_limit - o->next_free) < len)
    guest__obstack_newchunk(o, (long)len);
  if ((size_t)(o->chunk_limit - o->next_free) < len) return;
  memcpy(o->next_free, data, len);
  o->next_free += len;
}
static long guest_mallinfo2(void) {
  extern void *eom_cur_frame(void);
  uint64_t *fr = eom_cur_frame();
  void *out = fr ? (void *)(uintptr_t)fr[320 / 8] : NULL; /* saved guest x8 */
  if (!out) return 0;
  memset(out, 0, 80);
  malloc_statistics_t st;
  malloc_zone_statistics(malloc_default_zone(), &st);
  size_t *fields = out;
  fields[0] = st.size_allocated;                     /* arena */
  fields[7] = st.size_in_use;                        /* uordblks */
  fields[8] = st.size_allocated - st.size_in_use;    /* fordblks */
  return (long)out;
}
static long guest_getnetbyaddr_r(uint32_t net, int type, void *ret, char *buf,
                                 size_t buflen, void **result, int *h_err) {
  (void)buf; (void)buflen;
  if (result) *result = NULL;
  struct netent *n = getnetbyaddr(net, type);
  if (!n) { if (h_err) *h_err = 1; return 1; }
  if (ret) memcpy(ret, n, sizeof(*n));
  if (result) *result = ret;
  return 0;
}
#if defined(__aarch64__) || defined(__arm64__)
extern void guest_strtold(void);
__asm__(
    ".globl _guest_strtold\n"
    "_guest_strtold:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  bl _eom_strtold_double\n"
    "  fmov x0, d0\n"
    "  lsr x1, x0, #63\n"
    "  ubfx x2, x0, #52, #11\n"
    "  lsl x3, x0, #12\n"
    "  lsr x3, x3, #12\n"
    "  cbnz x2, 1f\n"
    "  cbnz x3, 2f\n"
    "  lsl x4, x1, #63\n"
    "  mov x5, #0\n"
    "  b 9f\n"
    "1:\n"
    "  cmp x2, #0x7ff\n"
    "  b.eq 3f\n"
    "  mov x6, #15360\n"
    "  add x2, x2, x6\n"
    "  lsl x4, x1, #63\n"
    "  lsl x6, x2, #48\n"
    "  orr x4, x4, x6\n"
    "  lsr x6, x3, #4\n"
    "  orr x4, x4, x6\n"
    "  lsl x5, x3, #60\n"
    "  b 9f\n"
    "2:\n"
    "  clz x6, x3\n"
    "  sub x7, x6, #11\n"
    "  lsl x3, x3, x7\n"
    "  mov x2, #1\n"
    "  sub x2, x2, x7\n"
    "  b 1b\n"
    "3:\n"
    "  lsl x4, x1, #63\n"
    "  mov x6, #0x7fff\n"
    "  lsl x6, x6, #48\n"
    "  orr x4, x4, x6\n"
    "  cbz x3, 4f\n"
    "  lsl x5, x3, #60\n"
    "  b 9f\n"
    "4:\n"
    "  mov x5, #0\n"
    "9:\n"
    "  fmov d0, x5\n"
    "  mov v0.d[1], x4\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n");
#endif
typedef struct guest_addrinfo {
  int flags,family,socktype,protocol;
  uint32_t addrlen;
  uint32_t padding;
  void *addr;
  char *canonname;
  struct guest_addrinfo *next;
} guest_addrinfo;
typedef struct guest_addrinfo_allocation {
  guest_addrinfo *head;
  struct guest_addrinfo_allocation *next;
} guest_addrinfo_allocation;
typedef struct guest_ifaddrs {
  struct guest_ifaddrs *next;
  char *name;
  unsigned flags;
  void *address,*netmask,*if_broadaddr,*if_data;
} guest_ifaddrs;
typedef struct guest_ifaddrs_allocation {
  guest_ifaddrs *head;
  struct guest_ifaddrs_allocation *next;
} guest_ifaddrs_allocation;
static guest_ifaddrs_allocation *guest_ifaddrs_lists;
typedef struct {
  unsigned int if_index;
  char *if_name;
} guest_if_nameindex;
typedef struct guest_if_nameindex_allocation {
  guest_if_nameindex *root;
  size_t count;
  struct guest_if_nameindex_allocation *next;
} guest_if_nameindex_allocation;
static guest_if_nameindex_allocation *guest_if_nameindex_lists;
static guest_addrinfo_allocation *guest_addrinfo_lists;
static void guest_addrinfo_destroy(guest_addrinfo *entry) {
  while(entry) {
    guest_addrinfo *next=entry->next;
    if(entry->addr)eom_stub_free(entry->addr);
    if(entry->canonname)eom_stub_free(entry->canonname);
    eom_stub_free(entry);
    entry=next;
  }
}
static void guest_freeaddrinfo(void *opaque) {
  LIBC_HOST_TLS_GUARD;
  guest_addrinfo *head=opaque;
  if(!head)return;
  guest_addrinfo_allocation **link=&guest_addrinfo_lists;
  while(*link&&(*link)->head!=head)link=&(*link)->next;
  if(!*link)return; /* Unknown pointer: never free arbitrary guest memory. */
  guest_addrinfo_allocation *list=*link;
  *link=list->next;
  guest_addrinfo_destroy(list->head);
  eom_stub_free(list);
}
static int guest_getaddrinfo(const char *node,const char *service,
                             const guest_addrinfo *hints,void **result_ptr) {
  LIBC_HOST_TLS_GUARD;
  if(!result_ptr){guest_errno=22;return -14; /* EAI 非AME */ }
  *result_ptr=NULL;
  struct addrinfo host_hints,*host_result=NULL;
  memset(&host_hints,0,sizeof(host_hints));
  if(hints) {
    host_hints.ai_flags=hints->flags;
    host_hints.ai_family=hints->family;
    host_hints.ai_socktype=hints->socktype;
    host_hints.ai_protocol=hints->protocol;
  }
  int rc=getaddrinfo(node,service,hints?&host_hints:NULL,&host_result);
  if(rc) {
    switch(rc) {
    case EAI_AGAIN:return -3;
    case EAI_BADFLAGS:return -1;
    case EAI_FAMILY:return -6;
    case EAI_MEMORY:guest_errno=12;return -10;
#ifdef EAI_NODATA
    case EAI_NODATA:return -5;
#endif
    case EAI_NONAME:return -2;
    case EAI_SERVICE:return -8;
    case EAI_SOCKTYPE:return -7;
    default:guest_errno=22;return -2;
    }
  }
  guest_addrinfo *head=NULL,**tail=&head;
  for(struct addrinfo *src=host_result;src;src=src->ai_next) {
    guest_addrinfo *dst=eom_stub_calloc(1,sizeof(*dst));
    size_t salen=src->ai_family==AF_INET?16:src->ai_family==AF_INET6?28:0;
    void *sa=salen?eom_stub_calloc(1,salen):NULL;
    if(!dst||(salen&&!sa)) {
      if(dst)eom_stub_free(dst);
      if(sa)eom_stub_free(sa);
      guest_addrinfo_destroy(head);
      freeaddrinfo(host_result);
      guest_errno=12;
      return -10;
    }
    dst->flags=src->ai_flags;dst->family=src->ai_family;
    dst->socktype=src->ai_socktype;dst->protocol=src->ai_protocol;
    dst->addrlen=(uint32_t)salen;dst->addr=sa;
    if(src->ai_family==AF_INET&&src->ai_addr) {
      const struct sockaddr_in *in=(const struct sockaddr_in *)src->ai_addr;
      uint8_t *p=sa;
      uint16_t family=AF_INET;
      memcpy(p,&family,2);memcpy(p+2,&in->sin_port,2);
      memcpy(p+4,&in->sin_addr,4);
    } else if(src->ai_family==AF_INET6&&src->ai_addr) {
      const struct sockaddr_in6 *in6=(const struct sockaddr_in6 *)src->ai_addr;
      uint8_t *p=sa;uint16_t family=AF_INET6;
      memcpy(p,&family,2);memcpy(p+2,&in6->sin6_port,2);
      memcpy(p+4,&in6->sin6_flowinfo,4);
      memcpy(p+8,&in6->sin6_addr,16);memcpy(p+24,&in6->sin6_scope_id,4);
    }
    if(src->ai_canonname) {
      dst->canonname=eom_stub_strdup(src->ai_canonname);
      if(!dst->canonname) {
        dst->next=NULL;*tail=dst;
        guest_addrinfo_destroy(head);
        freeaddrinfo(host_result);guest_errno=12;return -10;
      }
    }
    *tail=dst;tail=&dst->next;
  }
  freeaddrinfo(host_result);
  guest_addrinfo_allocation *list=eom_stub_malloc(sizeof(*list));
  if(!list){guest_addrinfo_destroy(head);guest_errno=12;return -10;}
  list->head=head;list->next=guest_addrinfo_lists;
  guest_addrinfo_lists=list;*result_ptr=head;
  return 0;
}
static void guest_ifaddrs_destroy(guest_ifaddrs *entry) {
  while(entry) {
    guest_ifaddrs *next=entry->next;
    if(entry->name)eom_stub_free(entry->name);
    if(entry->address)eom_stub_free(entry->address);
    if(entry->netmask)eom_stub_free(entry->netmask);
    if(entry->if_broadaddr)eom_stub_free(entry->if_broadaddr);
    eom_stub_free(entry);
    entry=next;
  }
}
static void guest_freeifaddrs(void *opaque) {
  LIBC_HOST_TLS_GUARD;
  guest_ifaddrs *head=opaque;
  if(!head)return;
  guest_ifaddrs_allocation **link=&guest_ifaddrs_lists;
  while(*link&&(*link)->head!=head)link=&(*link)->next;
  if(!*link)return;
  guest_ifaddrs_allocation *list=*link;
  *link=list->next;
  guest_ifaddrs_destroy(list->head);
  eom_stub_free(list);
}
static void *guest_sockaddr_copy(const struct sockaddr *host) {
  if(!host)return NULL;
  size_t length=0;
  if(host->sa_family==AF_INET)length=16;
  else if(host->sa_family==AF_INET6)length=28;
  else if(host->sa_family==AF_LINK)length=20;
  else return NULL;
  uint8_t *linux_sa=eom_stub_calloc(1,length);
  if(!linux_sa)return NULL;
  uint16_t family=(uint16_t)host->sa_family;
  memcpy(linux_sa,&family,2);
  if(host->sa_family==AF_INET) {
    const struct sockaddr_in *in=(const struct sockaddr_in *)host;
    memcpy(linux_sa+2,&in->sin_port,2);
    memcpy(linux_sa+4,&in->sin_addr,4);
  } else if(host->sa_family==AF_INET6) {
    const struct sockaddr_in6 *in6=(const struct sockaddr_in6 *)host;
    memcpy(linux_sa+2,&in6->sin6_port,2);
    memcpy(linux_sa+4,&in6->sin6_flowinfo,4);
    memcpy(linux_sa+8,&in6->sin6_addr,16);
    memcpy(linux_sa+24,&in6->sin6_scope_id,4);
  } else if(host->sa_family==AF_LINK) {
    const struct sockaddr_dl *link=(const struct sockaddr_dl *)host;
    uint16_t packet_family=17,hatype=link->sdl_type;
    uint32_t ifindex=(uint32_t)link->sdl_index;
    linux_sa[0]=(uint8_t)packet_family;
    linux_sa[1]=(uint8_t)(packet_family>>8);
    memcpy(linux_sa+4,&ifindex,4);memcpy(linux_sa+8,&hatype,2);
    linux_sa[11]=link->sdl_alen>8?8:link->sdl_alen;
    if(linux_sa[11])memcpy(linux_sa+12,LLADDR(link),linux_sa[11]);
  }
  return linux_sa;
}
static int guest_getifaddrs(void **result_ptr) {
  LIBC_HOST_TLS_GUARD;
  if(!result_ptr){guest_errno=22;return -1;}
  *result_ptr=NULL;
  struct ifaddrs *host=NULL;
  if(getifaddrs(&host)){guest_errno=to_linux_errno(errno);return -1;}
  guest_ifaddrs *head=NULL,**tail=&head;
  for(struct ifaddrs *src=host;src;src=src->ifa_next) {
    guest_ifaddrs *dst=eom_stub_calloc(1,sizeof(*dst));
    if(!dst)goto no_memory;
    dst->flags=src->ifa_flags;
    if(src->ifa_name&&(dst->name=eom_stub_strdup(src->ifa_name))==NULL) {
      eom_stub_free(dst);goto no_memory;
    }
    if(src->ifa_addr&&(dst->address=guest_sockaddr_copy(src->ifa_addr))==NULL &&
       (src->ifa_addr->sa_family==AF_INET||src->ifa_addr->sa_family==AF_INET6||
        src->ifa_addr->sa_family==AF_LINK)) {
      if(dst->name)eom_stub_free(dst->name);eom_stub_free(dst);goto no_memory;
    }
    if(src->ifa_netmask&&(dst->netmask=guest_sockaddr_copy(src->ifa_netmask))==NULL &&
       (src->ifa_netmask->sa_family==AF_INET||src->ifa_netmask->sa_family==AF_INET6||
        src->ifa_netmask->sa_family==AF_LINK)) {
      if(dst->name)eom_stub_free(dst->name);
      if(dst->address)eom_stub_free(dst->address);
      eom_stub_free(dst);goto no_memory;
    }
    if(src->ifa_broadaddr)
      dst->if_broadaddr=guest_sockaddr_copy(src->ifa_broadaddr);
    *tail=dst;tail=&dst->next;
  }
  freeifaddrs(host);
  guest_ifaddrs_allocation *list=eom_stub_malloc(sizeof(*list));
  if(!list){guest_ifaddrs_destroy(head);guest_errno=12;return -1;}
  list->head=head;list->next=guest_ifaddrs_lists;
  guest_ifaddrs_lists=list;*result_ptr=head;
  return 0;
no_memory:
  freeifaddrs(host);guest_ifaddrs_destroy(head);guest_errno=12;return -1;
}
static void guest_if_nameindex_destroy(guest_if_nameindex *root,size_t count) {
  if(!root)return;
  for(size_t i=0;i<count;i++)
    if(root[i].if_name)eom_stub_free(root[i].if_name);
  eom_stub_free(root);
}
static guest_if_nameindex *guest_if_nameindex_get(void) {
  LIBC_HOST_TLS_GUARD;
  struct if_nameindex *host=if_nameindex();
  if(!host){guest_errno=to_linux_errno(errno);return NULL;}
  size_t count=0;
  while(host[count].if_index&&host[count].if_name)count++;
  if(count>SIZE_MAX/sizeof(guest_if_nameindex)-1) {
    if_freenameindex(host);guest_errno=75;return NULL;
  }
  guest_if_nameindex *root=eom_stub_calloc(count+1,sizeof(*root));
  if(!root){if_freenameindex(host);guest_errno=12;return NULL;}
  for(size_t i=0;i<count;i++) {
    root[i].if_index=host[i].if_index;
    root[i].if_name=eom_stub_strdup(host[i].if_name);
    if(!root[i].if_name) {
      guest_if_nameindex_destroy(root,count);
      if_freenameindex(host);guest_errno=12;return NULL;
    }
  }
  if_freenameindex(host);
  guest_if_nameindex_allocation *owner=eom_stub_malloc(sizeof(*owner));
  if(!owner) {
    guest_if_nameindex_destroy(root,count);guest_errno=12;return NULL;
  }
  owner->root=root;owner->count=count;owner->next=guest_if_nameindex_lists;
  guest_if_nameindex_lists=owner;
  return root;
}
static void guest_if_freenameindex(guest_if_nameindex *root) {
  LIBC_HOST_TLS_GUARD;
  if(!root)return;
  guest_if_nameindex_allocation **link=&guest_if_nameindex_lists;
  while(*link&&(*link)->root!=root)link=&(*link)->next;
  if(!*link)return;
  guest_if_nameindex_allocation *owner=*link;
  *link=owner->next;
  guest_if_nameindex_destroy(owner->root,owner->count);
  eom_stub_free(owner);
}
static int guest_kill(int pid,int sig) {
  return (int)result(hook_kill(pid,sig));
}
static int guest_killpg(int pgrp,int sig) {
  if(pgrp<=0){guest_errno=22;return -1;}
  return (int)result(hook_kill(-pgrp,sig));
}
static char *guest_strerror(int error) {
  LIBC_HOST_TLS_GUARD;
  static _Thread_local char buffer[128];
  static const struct { int number; const char *text; } messages[] = {
    {1,"Operation not permitted"},{2,"No such file or directory"},
    {3,"No such process"},{4,"Interrupted system call"},{5,"I/O error"},
    {6,"No such device or address"},{7,"Argument list too long"},
    {8,"Exec format error"},{9,"Bad file descriptor"},
    {10,"No child processes"},{11,"Resource temporarily unavailable"},
    {12,"Cannot allocate memory"},{13,"Permission denied"},
    {14,"Bad address"},{16,"Device or resource busy"},{17,"File exists"},
    {18,"Invalid cross-device link"},{19,"No such device"},
    {20,"Not a directory"},{21,"Is a directory"},{22,"Invalid argument"},
    {23,"Too many open files in system"},{24,"Too many open files"},
    {25,"Inappropriate ioctl for device"},{26,"Text file busy"},
    {27,"File too large"},{28,"No space left on device"},
    {30,"Read-only file system"},{32,"Broken pipe"},{33,"Numerical argument out of domain"},
    {34,"Numerical result out of range"},{36,"File name too long"},
    {38,"Function not implemented"},{39,"Directory not empty"},
  };
  if(error==0)return (char *)"Success";
  for(size_t i=0;i<sizeof(messages)/sizeof(messages[0]);i++)
    if(messages[i].number==error)return (char *)messages[i].text;
  snprintf(buffer,sizeof(buffer),"Unknown error %d",error);
  return buffer;
}
static char *guest_strsignal(int sig) {
  LIBC_HOST_TLS_GUARD;
  static _Thread_local char buffer[64];
  static const char *const names[] = {
    NULL,"Hangup","Interrupt","Quit","Illegal instruction","Trace/breakpoint trap",
    "Aborted","Bus error","Floating point exception","Killed",
    "User defined signal 1","Segmentation fault","User defined signal 2",
    "Broken pipe","Alarm clock","Terminated","Stack fault",
    "Child status changed","Continued","Stopped (signal)","Stopped",
    "Stopped (tty input)","Stopped (tty output)","Urgent I/O condition",
    "CPU time limit exceeded","File size limit exceeded",
    "Virtual timer expired","Profiling timer expired",
    "Window changed","I/O possible","Power failure","Bad system call",
  };
  if(sig>0&&sig<(int)(sizeof(names)/sizeof(names[0]))&&names[sig])
    return (char *)names[sig];
  snprintf(buffer,sizeof(buffer),"Real-time signal %d",sig);
  return buffer;
}
static int guest_raise(int sig) {
  return guest_kill((int)hook_getpid(),sig);
}
static pid_t guest_getppid(void) {
  return (pid_t)hook_getppid();
}
static int guest_nanosleep(const struct timespec *request,
                           struct timespec *remaining) {
  int r = (int)result(hook_nanosleep(request, remaining));
  if (getenv("GLPROCDBG")) {
    extern void *eom_cur_frame(void);
    uint64_t *fr = eom_cur_frame();
    uintptr_t lr = fr ? fr[496 / 8] : 0, off = 0;
    const char *mod = lr ? eom_module_name(lr - 4, &off) : NULL;
    uint64_t raw[2] = {0, 0};
    if (request)
      memcpy(raw, request, sizeof(raw));
    fprintf(stderr,
            "[NS] pid=%d reqp=%p raw=%#llx,%#llx req=%ld.%09ld -> %d errno=%d caller=%s+%#lx\n",
            getpid(), (const void *)request, (unsigned long long)raw[0],
            (unsigned long long)raw[1], request ? (long)request->tv_sec : -1,
            request ? request->tv_nsec : -1, r, guest_errno, mod ? mod : "?",
            (unsigned long)off);
  }
  return r;
}
/* ---- guest pthreads -------------------------------------------------
 * pthread_create spawns a real Darwin thread running the guest start
 * routine; each thread gets its own ELF TLS block and guest TP shadow
 * slot. Guest pthread_t is the address of the descriptor. */
typedef struct guest_thread {
  pthread_t host;
  void *(*start)(void *);
  void *arg;
  void *retval;
  uintptr_t tls_tp;
  void *tls_map;
  size_t tls_size;
  struct eom_native_mapping_set private_mappings;
  int detached, joined, is_main;
} guest_thread;
static _Thread_local guest_thread *g_guest_self;
static _Thread_local uintptr_t g_thread_tls_base;

static uintptr_t guest_tls_base(void) {
  return g_thread_tls_base ? g_thread_tls_base : g_guest_tp;
}
/* errno lives in the guest TLS synthetic module so binaries that import it as
 * a TLS symbol share the same slot as the stub's own errno. */
static int *guest_errno_slot(void) {
  extern uint64_t eom_tls_symbol_offset(const char *);
  uint64_t off = eom_tls_symbol_offset("errno");
  uintptr_t tp = guest_tls_base();
  if (off && tp)
    return (int *)(tp + off);
  static _Thread_local int fallback;
  return &fallback;
}

/* Call a guest function from host C code with the guest x18 in place. In
 * native mode the active trampoline frame holds the guest x18; in rewrite
 * mode the per-thread shadow is authoritative. */
static long eom_call_guest_fn(long (*fn)(long, long, long), long a, long b,
                              long c) {
  if (!fn)
    return 0;
#if defined(__arm64__) || defined(__aarch64__)
  extern int eom_x18_native_abi(void);
  extern void eom_x18_guest_enter(void);
  extern void eom_x18_guest_leave(void);
  extern uintptr_t eom_shadow_x18(void);
  extern void eom_shadow_x18_set(uintptr_t);
  extern void *eom_cur_frame(void);
  long ret;
  if (eom_x18_native_abi()) {
    uint64_t *frame = eom_cur_frame();
    uintptr_t guest_x18 = frame ? frame[400 / 8] : eom_shadow_x18();
    eom_x18_guest_enter();
    __asm__ volatile("mov x18, %0" ::"r"(guest_x18));
    ret = fn(a, b, c);
    __asm__ volatile("mov %0, x18" : "=r"(guest_x18));
    eom_x18_guest_leave();
    if (frame)
      frame[400 / 8] = guest_x18;
    else
      eom_shadow_x18_set(guest_x18);
  } else {
    ret = fn(a, b, c);
  }
  return ret;
#else
  return fn(a, b, c);
#endif
}
extern uint64_t eom_tls_thread_size(void);
extern int eom_tls_copy_thread(uintptr_t tp);
extern uint64_t eom_tls_thread_tp(void *base);
extern void eom_tls_freeze_layout(void);
static void guest_thread_cleanup(void *p) {
  guest_thread *t=p;
  extern void arch_unregister_tp(void);
  arch_unregister_tp();
  eom_native_thread_take_mappings(&t->private_mappings);
}

static void guest_thread_keys_run(void);
static void *guest_thread_main(void *p) {
  guest_thread *t = p;
  g_guest_self = t;
  g_thread_tls_base = t->tls_tp;
  extern void arch_register_tp(uintptr_t tp);
  arch_register_tp(t->tls_tp);
  void *r=NULL;
  pthread_cleanup_push(guest_thread_cleanup,t);
  r=t->start(t->arg);
  guest_thread_keys_run();
  t->retval=r;
  pthread_cleanup_pop(1);
  return r;
}

static guest_thread *guest_thread_self(void) {
  if (!g_guest_self) {
    guest_thread *m = eom_stub_malloc(sizeof(*m));
    if (!m)
      return NULL;
    memset(m, 0, sizeof(*m));
    m->is_main = 1;
    m->host = pthread_self();
    g_guest_self = m;
  }
  return g_guest_self;
}

static int guest_pthread_create(uint64_t *thread, const void *attributes,
                                void *(*start)(void *), void *argument) {
  if (!thread || !start)
    return 22;
  guest_thread *t = eom_stub_malloc(sizeof(*t));
  if (!t)
    return 12;
  memset(t, 0, sizeof(*t));
  t->start = start;
  t->arg = argument;
  eom_tls_freeze_layout();
  size_t tls_size = (size_t)eom_tls_thread_size();
  void *tls = mmap(NULL, tls_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  if (tls == MAP_FAILED) {
    eom_stub_free(t);
    return 11;
  }
  t->tls_map=tls;
  t->tls_size=tls_size;
  t->tls_tp=(uintptr_t)eom_tls_thread_tp(tls);
  if(eom_tls_copy_thread(t->tls_tp)) {
    munmap(tls,tls_size);
    eom_stub_free(t);
    return 12;
  }
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  size_t stack_size = attributes && *(const size_t *)attributes
                          ? *(const size_t *)attributes
                          : (8u << 20);
  if (stack_size < (1u << 16))
    stack_size = 1u << 16;
  pthread_attr_setstacksize(&attr, stack_size);
  int rc = pthread_create(&t->host, &attr, guest_thread_main, t);
  pthread_attr_destroy(&attr);
  if (rc) {
    munmap(tls, tls_size);
    eom_stub_free(t);
    return rc;
  }
  *thread = (uint64_t)(uintptr_t)t;
  return 0;
}

static void guest_thread_release(guest_thread *t) {
  eom_native_thread_release_mappings(&t->private_mappings);
  munmap(t->tls_map,t->tls_size);
  eom_stub_free(t);
}
static int guest_pthread_join(uint64_t thread, void **retval) {
  guest_thread *t=(guest_thread *)(uintptr_t)thread;
  if(!t||t->is_main)return 22;
  int expected=0;
  if(!__atomic_compare_exchange_n(&t->joined,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
    return 22;
  void *result=NULL;
  int rc=pthread_join(t->host,&result);
  if(rc){__atomic_store_n(&t->joined,0,__ATOMIC_RELEASE);return to_linux_errno(rc);}
  if(retval)*retval=result;
  guest_thread_release(t);
  return 0;
}
/* ---- guest pthread synchronisation ----------------------------------
 * The stub is the guest libc, so it owns these layouts; they only have to
 * fit the storage sizes from the musl headers (mutex 40, cond 48, rwlock
 * 56, once 4 bytes on aarch64). Futexes are Darwin __ulock_wait/wake. */
#define EOM_UL_COMPARE_AND_WAIT 1u
#define EOM_ULF_WAKE_ALL 0x100u
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value,
                        uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t flags);

/* Overlay of the musl pthread_mutex_t storage (40 bytes on aarch64). */
typedef struct {
  int state;      /* 0 free, 1 locked, 2 contended (futex word) */
  int kind;       /* 0 normal, 1 recursive */
  uintptr_t owner;
  unsigned count;
} guest_mutex_words;
static int guest_mutex_lock(void *m) {
  guest_mutex_words *g = m;
  uintptr_t self = (uintptr_t)pthread_self();
  if (g->kind == 1 && g->owner == self) {
    g->count++;
    return 0;
  }
  int expected = 0;
  if (__atomic_compare_exchange_n(&g->state, &expected, 1, 0, __ATOMIC_ACQUIRE,
                                  __ATOMIC_RELAXED)) {
    g->owner = self;
    g->count = 1;
    return 0;
  }
  for (;;) {
    if (__atomic_exchange_n(&g->state, 2, __ATOMIC_ACQUIRE) == 0) {
      g->owner = self;
      g->count = 1;
      return 0;
    }
    __ulock_wait(EOM_UL_COMPARE_AND_WAIT, &g->state, 2, 0);
  }
}
static int guest_mutex_unlock(void *m) {
  guest_mutex_words *g = m;
  if (g->kind == 1 && g->count > 1) {
    g->count--;
    return 0;
  }
  g->owner = 0;
  g->count = 0;
  if (__atomic_exchange_n(&g->state, 0, __ATOMIC_RELEASE) != 1)
    __ulock_wake(EOM_UL_COMPARE_AND_WAIT, &g->state, 0);
  return 0;
}
static int guest_pthread_mutex_init(void *m, const void *attr) {
  if (!m) return 22;
  guest_mutex_words *g = m;
  memset(g, 0, sizeof(*g));
  g->kind = attr ? (*(const int *)(uintptr_t)attr) & 3 : 0; /* 1 = recursive */
  return 0;
}
static int guest_pthread_mutex_lock(void *m) {
  return m ? guest_mutex_lock((int *)m) : 22;
}
static int guest_pthread_mutex_trylock(void *m) {
  if (!m) return 22;
  int expected = 0;
  return __atomic_compare_exchange_n((int *)m, &expected, 1, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)
             ? 0
             : 16;
}
static int guest_pthread_mutex_unlock(void *m) {
  return m ? guest_mutex_unlock((int *)m) : 22;
}
static int guest_pthread_cond_init(void *c, const void *attr) {
  (void)attr;
  if (!c) return 22;
  *(int *)c = 0;
  return 0;
}
static int guest_pthread_cond_wait(void *c, void *m) {
  if (!c || !m) return 22;
  int r = elf_cond_wait((uint32_t *)c, (uint32_t *)m, NULL);
  return r < 0 ? -r : r;
}
static int guest_pthread_cond_timedwait(void *c, void *m, const struct timespec *ts) {
  if (!c || !m) return 22;
  int r = elf_cond_wait((uint32_t *)c, (uint32_t *)m, ts);
  return r < 0 ? -r : r;
}
static int guest_pthread_cond_signal(void *c) {
  return c ? elf_cond_signal((uint32_t *)c) : 22;
}
static int guest_pthread_cond_broadcast(void *c) {
  return c ? elf_cond_broadcast((uint32_t *)c) : 22;
}
static int guest_pthread_mutexattr_init(void *a) {
  if (!a) return 22;
  *(int *)a = 0;
  return 0;
}
static int guest_pthread_mutexattr_settype(void *a, int t) {
  if (!a) return 22;
  *(int *)a = t;
  return 0;
}
static int guest_pthread_mutexattr_gettype(const void *a, int *t) {
  if (!a || !t) return 22;
  *t = *(const int *)a;
  return 0;
}
static int guest_pthread_mutex_destroy(void *m) { (void)m; return 0; }
static int guest_pthread_mutexattr_destroy(void *a) { (void)a; return 0; }
static int guest_pthread_mutexattr_setpshared(void *a, int v) { (void)a; (void)v; return 0; }
static int guest_pthread_mutexattr_getpshared(const void *a, int *v) { (void)a; if (v) *v = 0; return 0; }
/* Darwin MAP_JIT write-protect toggle, exported to guests (FEX toggles it
 * around JIT emission so code writes do not fault once per instruction). */
static int guest_pthread_jit_write_protect_supported_np(void) {
  return pthread_jit_write_protect_supported_np();
}
static int guest_pthread_jit_write_protect_np(int enable) {
  if (pthread_jit_write_protect_supported_np())
    pthread_jit_write_protect_np(enable);
  return 0;
}

static int guest_pthread_cond_destroy(void *c) { (void)c; return 0; }
static int guest_pthread_condattr_init(void *a) { if (a) *(unsigned *)a = 0; return 0; }
static int guest_pthread_condattr_destroy(void *a) { (void)a; return 0; }

/* rwlock: state >= 0 readers, -1 writer. */
static int guest_rw_rdlock(int *s, int tryonly) {
  for (;;) {
    int v = __atomic_load_n(s, __ATOMIC_ACQUIRE);
    if (v < 0) {
      if (tryonly) return 16; /* EBUSY */
      __ulock_wait(EOM_UL_COMPARE_AND_WAIT, s, (uint64_t)(uint32_t)v, 0);
      continue;
    }
    if (__atomic_compare_exchange_n(s, &v, v + 1, 0, __ATOMIC_ACQUIRE,
                                   __ATOMIC_RELAXED))
      return 0;
  }
}
static int guest_rw_wrlock(int *s, int tryonly) {
  for (;;) {
    int v = __atomic_load_n(s, __ATOMIC_ACQUIRE);
    if (v != 0) {
      if (tryonly) return 16;
      __ulock_wait(EOM_UL_COMPARE_AND_WAIT, s, (uint64_t)(uint32_t)v, 0);
      continue;
    }
    if (__atomic_compare_exchange_n(s, &v, -1, 0, __ATOMIC_ACQUIRE,
                                   __ATOMIC_RELAXED))
      return 0;
  }
}
static int guest_rw_unlock(int *s) {
  int v = __atomic_load_n(s, __ATOMIC_ACQUIRE);
  if (v < 0) {
    __atomic_store_n(s, 0, __ATOMIC_RELEASE);
    __ulock_wake(EOM_UL_COMPARE_AND_WAIT, s, EOM_ULF_WAKE_ALL);
    return 0;
  }
  int now = __atomic_sub_fetch(s, 1, __ATOMIC_RELEASE);
  if (now == 0)
    __ulock_wake(EOM_UL_COMPARE_AND_WAIT, s, EOM_ULF_WAKE_ALL);
  return 0;
}
static int guest_pthread_rwlock_init(void *l, const void *attr) {
  (void)attr;
  if (!l) return 22;
  *(int *)l = 0;
  return 0;
}
static int guest_pthread_rwlock_destroy(void *l) { (void)l; return 0; }
static int guest_pthread_rwlock_rdlock(void *l) { return l ? guest_rw_rdlock(l, 0) : 22; }
static int guest_pthread_rwlock_wrlock(void *l) { return l ? guest_rw_wrlock(l, 0) : 22; }
static int guest_pthread_rwlock_tryrdlock(void *l) { return l ? guest_rw_rdlock(l, 1) : 22; }
static int guest_pthread_rwlock_trywrlock(void *l) { return l ? guest_rw_wrlock(l, 1) : 22; }
static int guest_pthread_rwlock_unlock(void *l) { return l ? guest_rw_unlock(l) : 22; }
static int guest_pthread_rwlock_timedrdlock(void *l, const void *ts) {
  (void)ts;
  return l ? guest_rw_rdlock(l, 0) : 22;
}
static int guest_pthread_rwlock_timedwrlock(void *l, const void *ts) {
  (void)ts;
  return l ? guest_rw_wrlock(l, 0) : 22;
}
static int guest_pthread_attr_setinheritsched(void *a, int v) { (void)a; (void)v; return 0; }
static int guest_pthread_condattr_setpshared(void *a, int v) { (void)a; (void)v; return 0; }
static int guest_pthread_condattr_getpshared(const void *a, int *v) {
  (void)a;
  if (v) *v = 0;
  return 0;
}
/* glibc exports the cleanup stack primitives; the guest supplies the
 * buffer, so mirror the public struct layout. */
typedef struct guest_cleanup_buffer {
  void (*routine)(void *);
  void *arg;
  int canceltype;
  int pad;
  struct guest_cleanup_buffer *prev;
} guest_cleanup_buffer;
static _Thread_local guest_cleanup_buffer *guest_cleanup_top;
static void guest__pthread_cleanup_push(void *buf, void (*routine)(void *),
                                       void *arg) {
  guest_cleanup_buffer *b = (guest_cleanup_buffer *)buf;
  if (!b) return;
  b->routine = routine;
  b->arg = arg;
  b->canceltype = 0;
  b->prev = guest_cleanup_top;
  guest_cleanup_top = b;
}
static void guest__pthread_cleanup_pop(void *buf, int execute) {
  guest_cleanup_buffer *b = (guest_cleanup_buffer *)buf;
  if (!b) return;
  if (guest_cleanup_top == b) guest_cleanup_top = b->prev;
  if (execute && b->routine) b->routine(b->arg);
}

/* pthread keys: destructors run at thread exit (guest_thread_main/exit). */
#define EOM_PTHREAD_KEYS 128
static struct { void (*destructor)(void *); int used; } g_guest_keys[EOM_PTHREAD_KEYS];
static _Thread_local void *g_guest_key_values[EOM_PTHREAD_KEYS];
static _Thread_local unsigned char g_guest_key_owned[EOM_PTHREAD_KEYS];
static void guest_thread_keys_run(void) {
  for (int round = 0; round < 4; round++)
    for (int i = 1; i < EOM_PTHREAD_KEYS; i++)
      if (g_guest_key_owned[i]) {
        void (*dtor)(void *) = g_guest_keys[i].destructor;
        void *v = g_guest_key_values[i];
        g_guest_key_values[i] = NULL;
        g_guest_key_owned[i] = 0;
        if (dtor)
          dtor(v);
      }
}
static int guest_pthread_key_create(unsigned *key, void (*destructor)(void *)) {
  if (!key) return 22;
  for (int i = 1; i < EOM_PTHREAD_KEYS; i++) {
    int expected = 0;
    if (__atomic_compare_exchange_n(&g_guest_keys[i].used, &expected,
                                   destructor ? 2 : 1, 0, __ATOMIC_ACQ_REL,
                                   __ATOMIC_ACQUIRE)) {
      g_guest_keys[i].destructor = destructor;
      *key = (unsigned)i;
      return 0;
    }
  }
  return 11; /* EAGAIN */
}
static int guest_pthread_key_delete(unsigned key) {
  if (key < EOM_PTHREAD_KEYS)
    __atomic_store_n(&g_guest_keys[key].used, 0, __ATOMIC_RELEASE);
  return 0;
}
static int guest_pthread_setspecific(unsigned key, const void *value) {
  if (key >= EOM_PTHREAD_KEYS || !__atomic_load_n(&g_guest_keys[key].used, __ATOMIC_ACQUIRE))
    return 22;
  g_guest_key_values[key] = (void *)value;
  g_guest_key_owned[key] = value != NULL;
  return 0;
}
static void *guest_pthread_getspecific(unsigned key) {
  if (key >= EOM_PTHREAD_KEYS) return NULL;
  return g_guest_key_values[key];
}
static int guest_pthread_once(int *once, void (*init)(void)) {
  if (!once || !init) return 22;
  if (__atomic_load_n(once, __ATOMIC_ACQUIRE) == 1) return 0;
  int expected = 0;
  if (__atomic_compare_exchange_n(once, &expected, 2, 0, __ATOMIC_ACQ_REL,
                                 __ATOMIC_ACQUIRE)) {
    init();
    __atomic_store_n(once, 1, __ATOMIC_RELEASE);
    __ulock_wake(EOM_UL_COMPARE_AND_WAIT, once, EOM_ULF_WAKE_ALL);
    return 0;
  }
  while (__atomic_load_n(once, __ATOMIC_ACQUIRE) != 1)
    __ulock_wait(EOM_UL_COMPARE_AND_WAIT, once, 2, 0);
  return 0;
}

/* thread identity / lifetime */
static uint64_t guest_pthread_self(void) {
  return (uint64_t)(uintptr_t)guest_thread_self();
}
static int guest_pthread_equal(uint64_t a, uint64_t b) { return a == b; }
static void *guest_detached_reap(void *opaque) {
  guest_thread *t=opaque;
  if(!pthread_join(t->host,NULL))guest_thread_release(t);
  return NULL;
}
static int guest_pthread_detach(uint64_t thread) {
  guest_thread *t=(guest_thread *)(uintptr_t)thread;
  if(!t)return 22;
  if(t->is_main)return 0;
  int expected=0;
  if(!__atomic_compare_exchange_n(&t->joined,&expected,2,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
    return 22;
  pthread_attr_t attr;
  int rc=pthread_attr_init(&attr);
  if(!rc) {
    rc=pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED);
    pthread_t reaper;
    if(!rc)rc=pthread_create(&reaper,&attr,guest_detached_reap,t);
    pthread_attr_destroy(&attr);
  }
  if(rc)__atomic_store_n(&t->joined,0,__ATOMIC_RELEASE);
  return rc?to_linux_errno(rc):0;
}
static void guest_pthread_exit(void *retval) {
  guest_thread *t = guest_thread_self();
  if (t && !t->is_main) t->retval = retval;
  guest_thread_keys_run();
  pthread_exit(retval);
}
static int guest_pthread_attr_init(void *attr) { if (attr) memset(attr, 0, 56); return 0; }
static int guest_pthread_attr_destroy(void *attr) { (void)attr; return 0; }
static int guest_pthread_attr_setstacksize(void *attr, size_t size) {
  if (!attr) return 22;
  *(size_t *)attr = size;
  return 0;
}
static int guest_pthread_attr_getstacksize(const void *attr, size_t *size) {
  if (size) *size = attr && *(const size_t *)attr ? *(const size_t *)attr : (8u << 20);
  return 0;
}
static int guest_pthread_attr_getstack(const void *attr, void **addr, size_t *size) {
  if (addr) *addr = NULL;
  return guest_pthread_attr_getstacksize(attr, size);
}
static int guest_pthread_attr_getguardsize(const void *attr, size_t *size) {
  (void)attr;
  if (size) *size = 4096;
  return 0;
}
/* glibc scratch_buffer: data/length followed by 1 KiB inline space. */
typedef struct {
  void *data;
  size_t length;
  char space[1024];
} guest_scratch_buffer;
static int guest_scratch_buffer_grow(void *p) {
  guest_scratch_buffer *b = (guest_scratch_buffer *)p;
  if (!b) return 0;
  size_t n = b->length ? b->length * 2 : sizeof(b->space);
  if (n < b->length) return 0;
  void *np = eom_stub_malloc(n);
  if (!np) return 0;
  if (b->data && b->length) memcpy(np, b->data, b->length);
  if (b->data && b->data != b->space) eom_stub_free(b->data);
  b->data = np;
  b->length = n;
  return 1;
}
static int guest_pthread_getattr_np(uint64_t thread, void *attr) {
  if (!attr) return 22;
  memset(attr, 0, 56);
  (void)thread;
  *(size_t *)attr = 8u << 20;
  return 0;
}
static int guest_pthread_attr_setdetachstate(void *attr, int state) {
  if (attr) ((int *)attr)[2] = state;
  return 0;
}
static int guest_pthread_attr_getdetachstate(const void *attr, int *state) {
  if (state) *state = attr ? ((const int *)attr)[2] : 0;
  return 0;
}
static int guest_openat64(int dirfd,const char *path,int flags,unsigned mode) {
  return (int)result(hook_openat(dirfd,path,flags,(int)mode));
}
static char *guest_realpath_chk(const char *path,char *resolved,size_t capacity) {
  (void)path;(void)resolved;(void)capacity;
  guest_errno=38;
  return NULL;
}
static char *guest_realpath(const char *path,char *resolved) {
  (void)path;(void)resolved;guest_errno=38;return NULL;
}
static ssize_t guest_pread64(int fd,void *buffer,size_t count,int64_t offset) {
  return (ssize_t)result(hook_pread64(fd,buffer,count,(long)offset));
}
static ssize_t guest_sendfile64(int output_fd,int input_fd,int64_t *offset,
                                size_t count) {
  return (ssize_t)result(hook_sendfile(output_fd,input_fd,(long *)offset,count));
}
static ssize_t guest_sendto(int fd,const void *buffer,size_t length,int flags,
                            const void *address,uint32_t address_length) {
  return (ssize_t)result(hook_sendto(fd,buffer,length,flags,address,
                                     (long)address_length));
}
static ssize_t guest_send(int fd,const void *buffer,size_t length,int flags) {
  return (ssize_t)result(hook_sendto(fd,buffer,length,flags,NULL,0));
}
static int guest_clock_gettime(int clock_id,struct timespec *time_value) {
  return (int)result(hook_clock_gettime(clock_id,time_value));
}
static ssize_t guest_recvfrom(int fd,void *buffer,size_t length,int flags,
                              void *address,uint32_t *address_length) {
  return (ssize_t)result(hook_recvfrom(fd,buffer,length,flags,address,
                                       address_length));
}
static ssize_t guest_recv(int fd,void *buffer,size_t length,int flags) {
  return (ssize_t)result(hook_recvfrom(fd,buffer,length,flags,NULL,NULL));
}
static ssize_t guest_readlink(const char *path,char *buffer,size_t capacity) {
  return (ssize_t)result(hook_readlinkat(-100,path,buffer,capacity));
}
static ssize_t guest_readlinkat(int dirfd,const char *path,char *buffer,
                                size_t capacity) {
  return (ssize_t)result(hook_readlinkat(dirfd,path,buffer,capacity));
}
static int guest_socket(int domain,int type,int protocol) {
  return (int)result(hook_socket(domain,type,protocol));
}
static int guest_sockaddr_to_host(const void *guest_address,uint32_t length,
                                  struct sockaddr_storage *host_storage,
                                  socklen_t *host_length) {
  if(!guest_address||length<2){guest_errno=22;return -1;}
  uint16_t family;
  memcpy(&family,guest_address,sizeof(family));
  memset(host_storage,0,sizeof(*host_storage));
  *host_length=0;
  const uint8_t *bytes=guest_address;
  if(family==AF_INET) {
    if(length<16){guest_errno=22;return -1;}
    struct sockaddr_in *in=(struct sockaddr_in *)host_storage;
    in->sin_len=sizeof(*in);in->sin_family=AF_INET;
    memcpy(&in->sin_port,bytes+2,2);memcpy(&in->sin_addr,bytes+4,4);
    *host_length=sizeof(*in);
  } else if(family==AF_INET6) {
    if(length<28){guest_errno=22;return -1;}
    struct sockaddr_in6 *in6=(struct sockaddr_in6 *)host_storage;
    in6->sin6_len=sizeof(*in6);in6->sin6_family=AF_INET6;
    memcpy(&in6->sin6_port,bytes+2,2);
    memcpy(&in6->sin6_flowinfo,bytes+4,4);
    memcpy(&in6->sin6_addr,bytes+8,16);
    memcpy(&in6->sin6_scope_id,bytes+24,4);
    *host_length=sizeof(*in6);
  } else if(family==AF_UNIX) {
    if(length>sizeof(struct sockaddr_un)){guest_errno=22;return -1;}
    if(length>2&&bytes[2]==0){guest_errno=97;return -1;}
    struct sockaddr_un *un=(struct sockaddr_un *)host_storage;
    un->sun_len=(uint8_t)length;un->sun_family=AF_UNIX;
    size_t path_length=length-2;
    memcpy(un->sun_path,bytes+2,path_length);
    *host_length=(socklen_t)length;
  } else {guest_errno=97;return -1;}
  return 0;
}
static int guest_bind(int fd,const void *guest_address,uint32_t length) {
  struct sockaddr_storage host;
  socklen_t host_length;
  if(guest_sockaddr_to_host(guest_address,length,&host,&host_length)<0)
    return -1;
  return (int)result(hook_bind(fd,(struct sockaddr *)&host,host_length));
}
static int guest_connect(int fd,const void *guest_address,uint32_t length) {
  struct sockaddr_storage host;
  socklen_t host_length;
  if(guest_sockaddr_to_host(guest_address,length,&host,&host_length)<0)
    return -1;
  return (int)result(hook_connect(fd,(struct sockaddr *)&host,host_length));
}
static int guest_getsockopt(int fd,int level,int option,void *value,
                            uint32_t *length) {
  return (int)result(hook_getsockopt(fd,level,option,value,length));
}
static int guest_getsockname(int fd,void *address,uint32_t *length) {
  return (int)result(hook_getsockname(fd,address,length));
}
static int guest_setsockopt(int fd,int level,int option,const void *value,
                            uint32_t length) {
  return (int)result(hook_setsockopt(fd,level,option,value,(long)length));
}
typedef struct {
  void *name;
  uint32_t namelen;
  uint32_t padding;
  struct iovec *iov;
  uint64_t iovlen;
  void *control;
  uint64_t controllen;
  int32_t flags;
  uint32_t tail_padding;
} guest_msghdr;
#if defined(__aarch64__) || defined(__arm64__)
_Static_assert(sizeof(guest_msghdr)==56,"Linux AArch64 msghdr ABI");
_Static_assert(offsetof(guest_msghdr,iov)==16,"msghdr iov ABI");
_Static_assert(offsetof(guest_msghdr,control)==32,"msghdr control ABI");
#endif
static ssize_t guest_sendmsg(int fd,const guest_msghdr *guest_message,
                             int flags) {
  if(!guest_message){guest_errno=14;return -1;}
  guest_msghdr guest;
  memcpy(&guest,guest_message,sizeof(guest));
  if(guest.controllen||guest.control){guest_errno=95;return -1;}
  if(guest.iovlen>IOV_MAX){guest_errno=22;return -1;}
  struct iovec *iov=guest.iovlen?calloc((size_t)guest.iovlen,sizeof(*iov)):NULL;
  if(guest.iovlen&&!iov){guest_errno=12;return -1;}
  for(uint64_t i=0;i<guest.iovlen;i++) {
    memcpy(&iov[i],(uint8_t *)guest.iov+i*sizeof(*iov),sizeof(*iov));
  }
  struct msghdr host_message;
  memset(&host_message,0,sizeof(host_message));
  host_message.msg_name=guest.name;
  host_message.msg_namelen=(socklen_t)guest.namelen;
  host_message.msg_iov=iov;
  host_message.msg_iovlen=(int)guest.iovlen;
  long rc=hook_sendmsg(fd,&host_message,flags);
  free(iov);
  return (ssize_t)result(rc);
}
typedef struct {
  int32_t fd;
  int16_t events;
  int16_t revents;
} guest_pollfd;
static short guest_poll_events_to_host(short events) {
  short out=0;
  if(events&0x001)out|=POLLIN;
  if(events&0x002)out|=POLLPRI;
  if(events&0x004)out|=POLLOUT;
#ifdef POLLRDNORM
  if(events&0x040)out|=POLLRDNORM;
#endif
#ifdef POLLRDBAND
  if(events&0x080)out|=POLLRDBAND;
#endif
#ifdef POLLWRNORM
  if(events&0x100)out|=POLLWRNORM;
#endif
#ifdef POLLWRBAND
  if(events&0x200)out|=POLLWRBAND;
#endif
  return out;
}
static short guest_poll_events_to_linux(short events) {
  short out=0;
  if(events&POLLIN)out|=0x001;
  if(events&POLLPRI)out|=0x002;
  if(events&POLLOUT)out|=0x004;
  if(events&POLLERR)out|=0x008;
  if(events&POLLHUP)out|=0x010;
  if(events&POLLNVAL)out|=0x020;
#ifdef POLLRDNORM
  if(events&POLLRDNORM)out|=0x040;
#endif
#ifdef POLLRDBAND
  if(events&POLLRDBAND)out|=0x080;
#endif
#ifdef POLLWRNORM
  if(events&POLLWRNORM)out|=0x100;
#endif
#ifdef POLLWRBAND
  if(events&POLLWRBAND)out|=0x200;
#endif
  return out;
}
static int guest_poll(guest_pollfd *guest_fds,unsigned long count,int timeout_ms) {
  if(count>65536){guest_errno=22;return -1;}
  struct pollfd *host_fds=count?calloc(count,sizeof(*host_fds)):NULL;
  if(count&&!host_fds){guest_errno=12;return -1;}
  for(unsigned long i=0;i<count;i++) {
    host_fds[i].fd=guest_fds[i].fd;
    host_fds[i].events=guest_poll_events_to_host(guest_fds[i].events);
  }
  struct timespec timeout,*timeout_ptr=NULL;
  if(timeout_ms>=0) {
    timeout.tv_sec=timeout_ms/1000;
    timeout.tv_nsec=(long)(timeout_ms%1000)*1000000L;
    timeout_ptr=&timeout;
  }
  long rc=hook_ppoll(host_fds,(unsigned)count,timeout_ptr,NULL,0);
  if(rc>=0)
    for(unsigned long i=0;i<count;i++)
      guest_fds[i].revents=guest_poll_events_to_linux(host_fds[i].revents);
  free(host_fds);
  return (int)result(rc);
}
static guest_passwd_aarch64 *guest_getpwuid(uint32_t uid) {
  LIBC_HOST_TLS_GUARD;
  struct passwd *host=getpwuid((uid_t)uid);
  if(!host){guest_errno=2;return NULL;}
  guest_passwd=(guest_passwd_aarch64){
    .name=host->pw_name,.password=host->pw_passwd,
    .uid=(uint32_t)host->pw_uid,.gid=(uint32_t)host->pw_gid,
    .gecos=host->pw_gecos,.home=host->pw_dir,.shell=host->pw_shell
  };
  return &guest_passwd;
}
static void *guest_getpwnam(const char *name) {
  LIBC_HOST_TLS_GUARD;
  if(!name){guest_errno=22;return NULL;}
  struct passwd *host=getpwnam(name);
  if(!host){guest_errno=2;return NULL;}
  guest_passwd=(guest_passwd_aarch64){
    .name=host->pw_name,.password=host->pw_passwd,
    .uid=(uint32_t)host->pw_uid,.gid=(uint32_t)host->pw_gid,
    .gecos=host->pw_gecos,.home=host->pw_dir,.shell=host->pw_shell
  };
  return &guest_passwd;
}
static int pw_copy(char **dst, char **buf, size_t *left, const char *src) {
  if (!src) src = "";
  size_t n = strlen(src) + 1;
  if (n > *left) return 34; /* ERANGE */
  memcpy(*buf, src, n);
  *dst = *buf;
  *buf += n;
  *left -= n;
  return 0;
}
static int guest_pw_r(const char *name, uint32_t uid, int byname,
                      guest_passwd_aarch64 *out, char *buf, size_t buflen,
                      guest_passwd_aarch64 **result) {
  if (!out || !result) return 22;
  *result = NULL;
  guest_passwd_aarch64 *src = byname ? (guest_passwd_aarch64 *)guest_getpwnam(name)
                                     : guest_getpwuid(uid);
  if (!src) return 0; /* not found */
  guest_passwd_aarch64 tmp = *src;
  size_t left = buf ? buflen : 0;
  int e;
  if ((e = pw_copy(&tmp.name, &buf, &left, src->name)) ||
      (e = pw_copy(&tmp.password, &buf, &left, src->password)) ||
      (e = pw_copy(&tmp.gecos, &buf, &left, src->gecos)) ||
      (e = pw_copy(&tmp.home, &buf, &left, src->home)) ||
      (e = pw_copy(&tmp.shell, &buf, &left, src->shell)))
    return e;
  *out = tmp;
  *result = out;
  return 0;
}
typedef struct {
  char *name,*password;
  uint32_t gid,padding;
  char **members;
} guest_group_aarch64;
static _Thread_local guest_group_aarch64 guest_group;
static guest_group_aarch64 *guest_getgrnam(const char *name);
static guest_group_aarch64 *guest_getgrgid(uint32_t gid);
static int guest_gr_r(const char *name, uint32_t gid, int byname,
                      guest_group_aarch64 *out, char *buf, size_t buflen,
                      guest_group_aarch64 **result) {
  if (!out || !result) return 22;
  *result = NULL;
  guest_group_aarch64 *src = byname ? (guest_group_aarch64 *)guest_getgrnam(name)
                                    : (guest_group_aarch64 *)guest_getgrgid(gid);
  if (!src) return 0;
  uintptr_t p = (uintptr_t)buf, end = p + (buf ? buflen : 0);
  guest_group_aarch64 tmp = *src;
  /* Copy strings manually, keeping the pointer cursor in p. */
  const char *strs[2] = {src->name, src->password};
  char **dsts[2] = {&tmp.name, &tmp.password};
  for (int i = 0; i < 2; i++) {
    const char *s = strs[i] ? strs[i] : "";
    size_t n = strlen(s) + 1;
    if ((uintptr_t)n > end - p) return 34;
    memcpy((void *)p, s, n);
    *dsts[i] = (char *)p;
    p += n;
  }
  char *members[128];
  size_t nm = 0;
  for (; src->members && src->members[nm] && nm < 127; nm++) {
    size_t n = strlen(src->members[nm]) + 1;
    if ((uintptr_t)n > end - p) return 34;
    memcpy((void *)p, src->members[nm], n);
    members[nm] = (char *)p;
    p += n;
  }
  p = (p + 7) & ~(uintptr_t)7;
  if (end - p < (nm + 1) * sizeof(char *)) return 34;
  char **arr = (char **)p;
  for (size_t i = 0; i < nm; i++) arr[i] = members[i];
  arr[nm] = 0;
  tmp.members = arr;
  *out = tmp;
  *result = out;
  return 0;
}
static guest_group_aarch64 *guest_getgrnam(const char *name) {
  LIBC_HOST_TLS_GUARD;
  if(!name){guest_errno=22;return NULL;}
  struct group *host=getgrnam(name);
  if(!host){guest_errno=2;return NULL;}
  guest_group=(guest_group_aarch64){host->gr_name,host->gr_passwd,
                                     (uint32_t)host->gr_gid,0,host->gr_mem};
  return &guest_group;
}
static guest_group_aarch64 *guest_getgrgid(uint32_t gid) {
  LIBC_HOST_TLS_GUARD;
  struct group *host=getgrgid((gid_t)gid);
  if(!host){guest_errno=2;return NULL;}
  guest_group=(guest_group_aarch64){host->gr_name,host->gr_passwd,
                                     (uint32_t)host->gr_gid,0,host->gr_mem};
  return &guest_group;
}
static void guest_setutxent(void) {}
static void guest_endutxent(void) {}
static void *guest_getutxent(void) {
  /* No Linux utmp database is mounted by the stub runtime. Do not return a
   * Darwin struct utmpx through the incompatible Linux structure layout. */
  guest_errno=2; /* ENOENT */
  return NULL;
}
static int guest_sigaction(int signal_number,const guest_libc_sigaction *action,
                           guest_libc_sigaction *old_action) {
  struct linux_sigaction kernel_action={0},kernel_old={0};
  if(action){
    kernel_action.handler=action->handler;
    kernel_action.flags=(unsigned long)(uint32_t)action->flags;
    kernel_action.restorer=action->restorer;
    kernel_action.mask=action->mask[0];
  }
  long rc=hook_rt_sigaction(signal_number,action?&kernel_action:NULL,
                            old_action?&kernel_old:NULL,sizeof(uint64_t));
  if(rc<0)return (int)result(rc);
  if(old_action){
    memset(old_action,0,sizeof(*old_action));
    old_action->handler=kernel_old.handler;
    old_action->flags=(int32_t)kernel_old.flags;
    old_action->restorer=kernel_old.restorer;
    old_action->mask[0]=kernel_old.mask;
  }
  return 0;
}
static void init_ctype_tables(void) {
  for(int c=-128;c<256;c++){
    unsigned index=(unsigned)(c+128);
    guest_ctype_tolower_table[index]=c;
    guest_ctype_toupper_table[index]=c;
    if(c<0||c>127)continue; /* C locale: high bytes are not classified. */
    uint16_t flags=0;
    if(c==' '||c=='\t')flags|=0x0001; /* _ISblank */
    if(c<0x20||c==0x7f)flags|=0x0002; /* _IScntrl */
    if(c>='A'&&c<='Z'){flags|=0x0100|0x0400;guest_ctype_tolower_table[index]=c+32;}
    if(c>='a'&&c<='z'){flags|=0x0200|0x0400;guest_ctype_toupper_table[index]=c-32;}
    if(c>='0'&&c<='9')flags|=0x0800;
    if((c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f'))
      flags|=0x1000; /* _ISxdigit */
    if(c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f'||c=='\v')
      flags|=0x2000; /* _ISspace */
    if(c>=0x20&&c<=0x7e)flags|=0x4000; /* _ISprint */
    if(c>=0x21&&c<=0x7e)flags|=0x8000; /* _ISgraph */
    if((flags&0x8000)&&!(flags&(0x0100|0x0200|0x0800)))
      flags|=0x0004; /* _ISpunct */
    if(flags&(0x0100|0x0200|0x0800))flags|=0x0008; /* _ISalnum */
    guest_ctype_b_table[index]=flags;
  }
}
static const uint16_t **guest_ctype_b_loc(void) {
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[CTYPE] b_loc -> %p\n", (void *)guest_ctype_b_pointer);
  return &guest_ctype_b_pointer;
}
static const int32_t **guest_ctype_tolower_loc(void) {
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[CTYPE] tolower_loc -> %p\n", (void *)guest_ctype_tolower_pointer);
  return &guest_ctype_tolower_pointer;
}
static const int32_t **guest_ctype_toupper_loc(void) {
  return &guest_ctype_toupper_pointer;
}
static guest_DIR *guest_fdopendir(int fd) {
  LIBC_HOST_TLS_GUARD;
  if(fd<0){guest_errno=9;return NULL;}
  guest_DIR *dir=eom_stub_calloc(1,sizeof(*dir));
  if(!dir){guest_errno=12;return NULL;}
  dir->fd=fd;
  long n=hook_getdents64(fd,dir->buffer,sizeof(dir->buffer));
  if(n<0){
    guest_errno=(int)-n;
    eom_stub_free(dir);
    return NULL;
  }
  dir->magic=GUEST_DIR_MAGIC;
  dir->used=(size_t)n;
  return dir;
}
static guest_DIR *guest_opendir(const char *path) {
  LIBC_HOST_TLS_GUARD;
  long fd=hook_openat(-100,path,0x10000|0x80000,0); /* DIRECTORY|CLOEXEC */
  if(fd<0){guest_errno=(int)-fd;return NULL;}
  guest_DIR *dir=guest_fdopendir((int)fd);
  if(!dir)(void)hook_close_fd((int)fd);
  return dir;
}
static guest_dirent64 *guest_readdir64(guest_DIR *dir) {
  if(!dir||dir->magic!=GUEST_DIR_MAGIC){guest_errno=9;return NULL;}
  if(dir->pos>=dir->used){
    long n=hook_getdents64(dir->fd,dir->buffer,sizeof(dir->buffer));
    if(n<0){guest_errno=(int)-n;return NULL;}
    if(!n)return NULL;
    dir->used=(size_t)n;
    dir->pos=0;
  }
  if(dir->used-dir->pos<offsetof(guest_dirent64,name)+1){
    guest_errno=5;return NULL;
  }
  guest_dirent64 *entry=(guest_dirent64 *)(dir->buffer+dir->pos);
  if(entry->reclen<offsetof(guest_dirent64,name)+1||
     entry->reclen>dir->used-dir->pos){guest_errno=5;return NULL;}
  dir->pos+=entry->reclen;
  return entry;
}
static int guest_closedir(guest_DIR *dir) {
  LIBC_HOST_TLS_GUARD;
  if(!dir||dir->magic!=GUEST_DIR_MAGIC){guest_errno=9;return -1;}
  int fd=dir->fd;
  dir->magic=0;
  eom_stub_free(dir);
  return (int)result(hook_close_fd(fd));
}
static int guest_dirfd(const guest_DIR *dir) {
  if(!dir||dir->magic!=GUEST_DIR_MAGIC){guest_errno=9;return -1;}
  return dir->fd;
}
static guest_FILE *guest_file_get(const void *handle) {
  for(size_t i=0;i<3;i++)
    if(guest_streams[i].in_use&&handle==&guest_streams[i])return &guest_streams[i];
  for(size_t i=0;i<sizeof(guest_files)/sizeof(guest_files[0]);i++)
    if(guest_files[i].in_use&&handle==&guest_files[i])return &guest_files[i];
  guest_errno=22;
  return NULL;
}
static guest_FILE *guest_file_new(int fd) {
  for(size_t i=0;i<sizeof(guest_files)/sizeof(guest_files[0]);i++)
    if(!guest_files[i].in_use){
      guest_files[i]=(guest_FILE){UINT64_C(0x454f4d46494c0000),fd,1,1,0,0};
      return &guest_files[i];
    }
  guest_errno=24; /* EMFILE */
  return NULL;
}
static guest_FILE *guest_fopen(const char *path,const char *mode) {
  LIBC_HOST_TLS_GUARD;
  if(getenv("EOM_FOPEN_DEBUG"))
    fprintf(stderr,"[FOPEN] path=%s mode=%s\n",path?path:"(null)",mode?mode:"(null)");
  if(!path||!mode||!*mode){guest_errno=22;return NULL;}
  int flags=0,access_mode;
  if(mode[0]=='r')access_mode=0;
  else if(mode[0]=='w'){access_mode=1;flags|=0x40|0x200;}
  else if(mode[0]=='a'){access_mode=1;flags|=0x40|0x400;}
  else {guest_errno=22;return NULL;}
  for(const char *p=mode+1;*p;p++){
    if(*p=='+')access_mode=2;
    else if(*p=='e')flags|=0x80000;
    else if(*p=='x')flags|=0x80;
    else if(*p!='b'&&*p!='t'){guest_errno=22;return NULL;}
  }
  flags|=access_mode;
  long fd=hook_openat(-100,path,flags,0666);
  if(fd<0){guest_errno=(int)-fd;return NULL;}
  guest_FILE *file=guest_file_new((int)fd);
  if(!file)(void)hook_close_fd((int)fd);
  if(getenv("EOM_FOPEN_DEBUG"))
    fprintf(stderr,"[FOPEN] -> fd=%d file=%p\n",(int)fd,(void *)file);
  return file;
}
static size_t guest_fread(void *buffer,size_t size,size_t count,void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(!file)return 0;
  if(!size||!count)return 0;
  if(count>SIZE_MAX/size){guest_errno=75;file->error=1;return 0;}
  size_t bytes=size*count;
  size_t done=0;
  if(file->pushed){
    *(unsigned char *)buffer=file->push_byte;file->pushed=0;done=1;
  }
  while(done<bytes){
    long n=hook_read_g(file->fd,(unsigned char *)buffer+done,bytes-done);
    if(n==-4)continue;
    if(n<0){result(n);file->error=1;break;}
    if(!n){file->eof=1;break;}
    done+=(size_t)n;
  }
  return done/size;
}
static size_t guest_fwrite(const void *buffer,size_t size,size_t count,
                           void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(!file)return 0;
  if(!size||!count)return 0;
  if(count>SIZE_MAX/size){guest_errno=75;file->error=1;return 0;}
  if(file->pushed){
    if(hook_lseek(file->fd,-1,1)<0){guest_errno=29;file->error=1;return 0;}
    file->pushed=0;
  }
  size_t bytes=size*count,done=0;
  while(done<bytes){
    long n=hook_write_g(file->fd,(const unsigned char *)buffer+done,bytes-done);
    if(n==-4)continue;
    if(n<=0){result(n?n:-5);file->error=1;break;}
    done+=(size_t)n;
  }
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[FWRITE] pid=%d fd=%d bytes=%zu done=%zu err=%d\n",getpid(),
            file->fd,bytes,done,file->error);
  if(getenv("EOM_FOPEN_DEBUG")&&bytes)
    fprintf(stderr,"[FREAD] fd=%d want=%zu got=%zu first=%02x %02x %02x %02x\n",
            file->fd,bytes,done,((unsigned char *)buffer)[0],((unsigned char *)buffer)[1],
            ((unsigned char *)buffer)[2],((unsigned char *)buffer)[3]);
  return done/size;
}
static int guest_ferror(void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[FERROR] pid=%d stream=%p file=%p err=%d\n",getpid(),stream,
            (void*)file,file?file->error:1);
  return file?file->error:1;
}
static int guest_fputc(int character,void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(!file)return -1;
  char c=(char)character;
  long n=result(hook_write_g(file->fd,&c,1));
  if(n!=1){file->error=1;return -1;}
  return (unsigned char)c;
}
static int guest_putc(int character,void *stream) {
  return guest_fputc(character,stream);
}
static int guest_fputs(const char *string,void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(!file||!string)return -1;
  size_t length=strlen(string),done=0;
  while(done<length){
    long n=result(hook_write_g(file->fd,string+done,length-done));
    if(n<=0){file->error=1;return -1;}
    done+=(size_t)n;
  }
  return 0;
}
static ssize_t guest_getdelim(char **line_pointer,size_t *capacity,
                              int delimiter,void *stream) {
  LIBC_HOST_TLS_GUARD;
  if(!line_pointer||!capacity){guest_errno=22;return -1;}
  char *line=*line_pointer;
  size_t allocated=*capacity,used=0;
  if(!line||!allocated){
    allocated=128;
    line=eom_stub_realloc(line,allocated);
    if(!line){guest_errno=12;return -1;}
    *line_pointer=line;*capacity=allocated;
  }
  for(;;){
    char byte;
    if(guest_fread(&byte,1,1,stream)!=1){
      if(guest_ferror(stream)||!used)return -1;
      break;
    }
    if(used+2>allocated){
      if(allocated>SIZE_MAX/2){guest_errno=75;return -1;}
      size_t next=allocated*2;
      char *grown=eom_stub_realloc(line,next);
      if(!grown){guest_errno=12;return -1;}
      line=grown;allocated=next;*line_pointer=line;*capacity=allocated;
    }
    line[used++]=byte;
    if((unsigned char)byte==(unsigned char)delimiter)break;
  }
  line[used]=0;
  return (ssize_t)used;
}
static ssize_t guest_getline(char **line_pointer,size_t *capacity,void *stream) {
  return guest_getdelim(line_pointer,capacity,'\n',stream);
}
static int guest_fgetc(void *stream) {
  unsigned char byte;
  if(guest_fread(&byte,1,1,stream)!=1)return -1; /* EOF or error */
  return byte;
}
/* Minimal UTF-8 decoder for getwc/fgetwc over the guest FILE. */
static int guest_fgetwc(void *stream) {
  int c = guest_fgetc(stream);
  if (c < 0) return -1;
  if (c < 0x80) return c;
  int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : -1;
  if (extra < 0) return -1;
  int wc = c & (0x3f >> extra);
  for (int i = 0; i < extra; i++) {
    int n = guest_fgetc(stream);
    if (n < 0 || (n & 0xc0) != 0x80) return -1;
    wc = (wc << 6) | (n & 0x3f);
  }
  return wc;
}
/* UTF-8 encoder for putwc/fputwc/fputws over the guest FILE. */
static int guest_fputwc(int wc, void *stream) {
  unsigned char buf[4];
  int n;
  if (wc < 0) return -1;
  if (wc < 0x80) { buf[0] = (unsigned char)wc; n = 1; }
  else if (wc < 0x800) {
    buf[0] = (unsigned char)(0xc0 | (wc >> 6));
    buf[1] = (unsigned char)(0x80 | (wc & 0x3f));
    n = 2;
  } else if (wc < 0x10000) {
    buf[0] = (unsigned char)(0xe0 | (wc >> 12));
    buf[1] = (unsigned char)(0x80 | ((wc >> 6) & 0x3f));
    buf[2] = (unsigned char)(0x80 | (wc & 0x3f));
    n = 3;
  } else {
    buf[0] = (unsigned char)(0xf0 | (wc >> 18));
    buf[1] = (unsigned char)(0x80 | ((wc >> 12) & 0x3f));
    buf[2] = (unsigned char)(0x80 | ((wc >> 6) & 0x3f));
    buf[3] = (unsigned char)(0x80 | (wc & 0x3f));
    n = 4;
  }
  for (int i = 0; i < n; i++)
    if (guest_fputc(buf[i], stream) < 0) return -1;
  return wc;
}
static int guest_fputws(const int *ws, void *stream) {
  if (!ws || !stream) return -1;
  for (; *ws; ws++)
    if (guest_fputwc(*ws, stream) < 0) return -1;
  return 0;
}
typedef struct {
  char *name,*directory,*type,*options;
  int frequency,passno;
} guest_mntent;
static int guest_fclose(void *stream);
static guest_mntent guest_mount_entry;
static char *guest_mount_line;
static size_t guest_mount_capacity;
static int guest_fclose(void *stream);
static guest_FILE *guest_setmntent(const char *path,const char *type) {
  return guest_fopen(path,type);
}
static guest_mntent *guest_getmntent(guest_FILE *stream) {
  LIBC_HOST_TLS_GUARD;
  ssize_t n=guest_getdelim(&guest_mount_line,&guest_mount_capacity,'\n',stream);
  if(n<0)return NULL;
  char *fields[6],*p=guest_mount_line;
  for(unsigned i=0;i<6;i++){
    while(*p&&isspace((unsigned char)*p))p++;
    if(!*p){guest_errno=22;return NULL;}
    fields[i]=p;
    while(*p&&!isspace((unsigned char)*p))p++;
    if(*p)*p++=0;
  }
  guest_mount_entry.name=fields[0];
  guest_mount_entry.directory=fields[1];
  guest_mount_entry.type=fields[2];
  guest_mount_entry.options=fields[3];
  guest_mount_entry.frequency=(int)strtol(fields[4],NULL,10);
  guest_mount_entry.passno=(int)strtol(fields[5],NULL,10);
  return &guest_mount_entry;
}
static int guest_endmntent(guest_FILE *stream) {
  (void)guest_fclose(stream);
  return 1;
}
static char *guest_hasmntopt(const guest_mntent *entry,const char *option) {
  if(!entry||!entry->options||!option)return NULL;
  size_t n=strlen(option);
  for(char *p=entry->options;*p;){
    char *end=strchr(p,',');
    size_t len=end?(size_t)(end-p):strlen(p);
    if(len>=n&&!memcmp(p,option,n)&&(len==n||p[n]=='='))return p;
    if(!end)break;
    p=end+1;
  }
  return NULL;
}
static int guest_feof(void *stream) {
  guest_FILE *file=guest_file_get(stream);
  return file?file->eof:0;
}
static int guest_fflush(void *stream) {
  int r=stream&&!guest_file_get(stream)?-1:0;
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[FFLUSH] pid=%d stream=%p -> %d\n",getpid(),stream,r);
  return r;
}
static int guest_fclose(void *stream) {
  LIBC_HOST_TLS_GUARD;
  guest_FILE *file=guest_file_get(stream);
  if(!file)return -1;
  int fd=file->fd,owned=file->owned;
  file->in_use=0;file->fd=-1;
  int cr=owned?(int)result(hook_close_fd(fd)):0;
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[FCLOSE] pid=%d fd=%d owned=%d rc=%d errno=%d\n",getpid(),fd,owned,cr,
            guest_errno);
  return cr;
}
static int guest_fseek(void *stream,long offset,int whence) {
  guest_FILE *file=guest_file_get(stream);
  if(!file)return -1;
  if(file->pushed&&whence==1){
    if(offset==LONG_MIN){guest_errno=75;return -1;}
    offset--;
  }
  long rc=result(hook_lseek(file->fd,offset,whence));
  if(rc<0)return -1;
  file->pushed=0;file->eof=0;return 0;
}
static long guest_ftell(void *stream) {
  guest_FILE *file=guest_file_get(stream);
  if(!file)return -1;
  long n=result(hook_lseek(file->fd,0,1));
  return n>=0&&file->pushed?n-1:n;
}
static char *guest_fgets(char *buf,int n,void *stream){
  if(!buf||n<=0){guest_errno=22;return NULL;}
  if(!guest_file_get(stream))return NULL;
  int i=0;
  while(i<n-1){int c=guest_fgetc(stream);if(c<0)break;buf[i++]=(char)c;if(c=='\n')break;}
  if(guest_ferror(stream)||(!i&&n>1))return NULL;
  buf[i]=0;return buf;
}
/* Legacy Linux utmp API: entries are fixed 384-byte records. */
static void *guest_utmp_stream;
static char guest_utmp_path[4096] = "/var/run/utmp";
static unsigned char guest_utmp_entry[384];
static void *guest_utmp_open(void) {
  if (!guest_utmp_stream) guest_utmp_stream = guest_fopen(guest_utmp_path, "r");
  return guest_utmp_stream;
}
static void guest_utmp_rewind(void) {
  if (guest_utmp_open()) guest_fseek(guest_utmp_stream, 0, SEEK_SET);
}
static void guest_utmp_close(void) {
  if (guest_utmp_stream) guest_fclose(guest_utmp_stream);
  guest_utmp_stream = NULL;
}
static unsigned char *guest_utmp_next(void) {
  void *f = guest_utmp_open();
  if (!f || guest_fread(guest_utmp_entry, 1, sizeof(guest_utmp_entry), f) !=
                sizeof(guest_utmp_entry))
    return NULL;
  return guest_utmp_entry;
}
static int guest_ungetc(int c,void *stream){
  guest_FILE *f=guest_file_get(stream);
  if(!f||c==-1||f->pushed)return -1;
  f->pushed=1;f->push_byte=(unsigned char)c;f->eof=0;
  return f->push_byte;
}
static void guest_clearerr(void *stream){
  guest_FILE *f=guest_file_get(stream);if(f)f->eof=f->error=0;
}
static void guest_rewind(void *stream){
  (void)guest_fseek(stream,0,0);guest_clearerr(stream);
}
static guest_FILE *guest_fdopen(int fd,const char *mode){
  if(!mode||!strchr("rwa",*mode)||!*mode){guest_errno=22;return NULL;}
  int access_mode=*mode=='r'?0:1,append=*mode=='a',cloexec=0;
  for(const char *p=mode+1;*p;p++){
    if(*p=='+')access_mode=2;
    else if(*p=='e')cloexec=1;
    else if(*p!='b'){guest_errno=22;return NULL;}
  }
  long flags=hook_fcntl_cmd(fd,3,0);
  if(flags<0){result(flags);return NULL;}
  int actual=(int)flags&3;
  if(actual==3||(actual!=2&&actual!=access_mode)){guest_errno=22;return NULL;}
  guest_FILE *f=guest_file_new(fd);if(!f)return NULL;
  if(append&&result(hook_fcntl_cmd(fd,4,flags|0x400))<0)goto failed;
  if(cloexec&&result(hook_fcntl_cmd(fd,2,1))<0)goto failed;
  return f;
failed:
  f->in_use=0;return NULL;
}
static int guest_setvbuf(void *stream,char *buffer,int mode,size_t size) {
  (void)buffer;(void)size;
  if(!guest_file_get(stream))return -1;
  /* Streams are unbuffered; do not claim support for buffering modes. */
  if(mode!=2){guest_errno=38;return -1;}
  return 0;
}
static int guest_munmap(void *address,size_t length) {
  return (int)result(hook_munmap_g(address,length));
}
static int guest_dup2(int oldfd,int newfd) {
  return (int)result(hook_dup2(oldfd,newfd));
}
static int guest_dup(int fd) {
  return (int)result(hook_dup(fd));
}
static int guest_pipe2(int fds[2],int flags) {
  return (int)result(hook_pipe2(fds,flags));
}
static int guest_waitpid(int pid,int *status,int options) {
  return (int)result(hook_wait4(pid,status,options,NULL));
}
static int guest_wait3(int *status,int options,void *rusage) {
  return (int)result(hook_wait4(-1,status,options,rusage));
}
#define EOM_ATFORK_MAX 16
static struct { void (*prepare)(void), (*parent)(void), (*child)(void); } g_atfork[EOM_ATFORK_MAX];
static int g_atfork_count;
static void atfork_run(int which) {
  for (int i = g_atfork_count - 1; i >= 0; i--) {
    void (*fn)(void) = which == 0 ? g_atfork[i].prepare
                       : which == 1 ? g_atfork[i].parent
                                    : g_atfork[i].child;
    if (fn) fn();
  }
}
static int guest_pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void)) {
  if (g_atfork_count == EOM_ATFORK_MAX) return 12; /* ENOMEM */
  g_atfork[g_atfork_count].prepare = prepare;
  g_atfork[g_atfork_count].parent = parent;
  g_atfork[g_atfork_count].child = child;
  g_atfork_count++;
  return 0;
}
static int guest_fork(void) {
  atfork_run(0);
  int pid = (int)result(hook_fork_safe());
  if (pid == 0) atfork_run(2);
  else if (pid > 0) atfork_run(1);
  return pid;
}
static int guest_vfork(void) {
  /* The guest fork duplicates the whole guest state; vfork's shared-address
   * space suspension is not reproduced, but the child still execs safely. */
  return guest_fork();
}
static long guest_times(void *buf) {
  LIBC_HOST_TLS_GUARD;
  struct tms host;
  clock_t ticks=times(&host);
  if(ticks==(clock_t)-1)return -1;
  if(buf){
    /* Linux exposes CLK_TCK=100 through sysconf; Darwin counts 1e6/s. */
    long *out=buf;
    out[0]=(long)((uint64_t)host.tms_utime*100/CLOCKS_PER_SEC);
    out[1]=(long)((uint64_t)host.tms_stime*100/CLOCKS_PER_SEC);
    out[2]=(long)((uint64_t)host.tms_cutime*100/CLOCKS_PER_SEC);
    out[3]=(long)((uint64_t)host.tms_cstime*100/CLOCKS_PER_SEC);
  }
  return (long)((uint64_t)ticks*100/CLOCKS_PER_SEC);
}
/* ---- GNU userland support ------------------------------------------------
 * These helpers follow glibc semantics on the AArch64 SysV ABI. Darwin and
 * Linux share the AAPCS64 hardware convention, so scalar arguments and the
 * variadic save area are interchangeable; structures are translated below. */
static int guest_optind_value=1, guest_opterr_value=1, guest_optopt_value;
/* glibc data symbols: 0 keeps the locked paths (the guest has threads). */
static char guest_single_threaded;
static int guest_optreset;
static struct in6_addr guest_in6addr_any;
static struct in6_addr guest_in6addr_loopback;
static long guest_timezone;
static int guest_daylight;
static char guest_tz_utc[] = "UTC";
static char *guest_tzname[2] = {guest_tz_utc, guest_tz_utc};
static const char guest_intl_domainname[] = "libc";
/* Data symbols referenced by glibc consumers. */
static unsigned guest_error_message_count;
static void (*guest_error_print_progname)(void);
static int guest_argp_err_exit_status = 64; /* EX_USAGE */
static char *guest_optarg_value;
/* COPY relocations give the guest its own storage for these globals. getopt
 * must update that storage, so record the guest addresses during linking. */
static int *guest_optind_ref=&guest_optind_value;
static int *guest_opterr_ref=&guest_opterr_value;
static int *guest_optopt_ref=&guest_optopt_value;
static char **guest_optarg_ref=&guest_optarg_value;
static void stub_reset_getopt(void) {
  *guest_optind_ref = 1;
  *guest_opterr_ref = 1;
  *guest_optopt_ref = 0;
  *guest_optarg_ref = NULL;
}
void eom_libc_note_copy(const char *name,void *dst) {
  if(!name||!dst)return;
  if(getenv("EOM_GETOPT_DEBUG"))
    fprintf(stderr,"[GETOPT] copy %s dst=%p default_optind=%p\n",name,dst,
            (void *)&guest_optind_value);
  if(!strcmp(name,"optind"))guest_optind_ref=dst;
  else if(!strcmp(name,"opterr"))guest_opterr_ref=dst;
  else if(!strcmp(name,"optopt"))guest_optopt_ref=dst;
  else if(!strcmp(name,"optarg"))guest_optarg_ref=dst;
}
typedef struct { const char *name; int has_arg; int *flag; int val; } guest_option;
static char *guest_getopt_next;
static void getopt_trace(const char *where,int argc){
  if(!getenv("EOM_GETOPT_DEBUG"))return;
  fprintf(stderr,"[GETOPT] %s argc=%d optind=%d optarg=%s next=%s\n",where,argc,
          *guest_optind_ref,*guest_optarg_ref?*guest_optarg_ref:"(null)",
          guest_getopt_next?guest_getopt_next:"-");
}
static int guest_getopt(int argc,char *const argv[],const char *optstring,
                        const guest_option *longopts,int *longindex){
  LIBC_HOST_TLS_GUARD;
  if(argc<0||!argv||!optstring){guest_errno=22;return -1;}
  /* glibc permutes the vector in place despite the const signature. */
  char **args=(char **)(void *)argv;
  if(*guest_optind_ref==0)*guest_optind_ref=1;
  *guest_optarg_ref=NULL;
  if(argc==0)return -1; /* glibc: scanning an empty vector yields -1 */
  if(!guest_getopt_next||!*guest_getopt_next){
    if(*guest_optind_ref>=argc){getopt_trace("end",argc);return -1;}
    char *arg=args[*guest_optind_ref];
    if(!arg||arg[0]!='-'||!arg[1]){
      /* Leading '-' in optstring: return non-options in order as code 1
       * (binutils relies on this to receive its input file names). */
      if(optstring[0]=='-'){
        *guest_optarg_ref=arg;
        (*guest_optind_ref)++;
        getopt_trace("return-in-order",argc);
        return 1;
      }
      /* Permute non-options to the end unless POSIXLY_CORRECT or '+'
       * is requested, matching glibc's default behavior. */
      if(getenv("POSIXLY_CORRECT")||optstring[0]=='+')return -1;
      int next=*guest_optind_ref+1;
      while(next<argc&&(!args[next]||args[next][0]!='-'||!args[next][1]))
        next++;
      if(next>=argc){getopt_trace("permute-end",argc);return -1;}
      char *option=args[next];
      for(int k=next;k>*guest_optind_ref;k--)args[k]=args[k-1];
      args[*guest_optind_ref]=option;
      arg=option;
    }
    if(!strcmp(arg,"--")){
      (*guest_optind_ref)++;
      getopt_trace("dashdash",argc);
      return -1;
    }
    if(arg[1]=='-'){
      /* long option */
      const char *name=arg+2;
      const char *eq=strchr(name,'=');
      size_t length=eq?(size_t)(eq-name):strlen(name);
      int found=-1,ambiguous=0;
      for(int i=0;longopts&&longopts[i].name;i++){
        if(strncmp(longopts[i].name,name,length))continue;
        if(strlen(longopts[i].name)==length){found=i;ambiguous=0;break;}
        if(found<0)found=i;
        else ambiguous=1;
      }
      if(found<0||ambiguous){
        (*guest_optind_ref)++;
        if(*guest_opterr_ref)
          fprintf(stderr,"%s: %s option '--%s'\n",
                  program_invocation_name?program_invocation_name:"?",
                  ambiguous?"ambiguous":"unrecognized",name);
        return '?';
      }
      (*guest_optind_ref)++;
      if(longopts[found].has_arg==0){
        if(eq){
          if(*guest_opterr_ref)
            fprintf(stderr,"%s: option '--%s' doesn't allow an argument\n",
                    program_invocation_name?program_invocation_name:"?",
                    longopts[found].name);
          return '?';
        }
        *guest_optarg_ref=NULL;
      }else if(longopts[found].has_arg==1){
        if(eq)*guest_optarg_ref=(char *)eq+1;
        else if(*guest_optind_ref<argc)*guest_optarg_ref=argv[(*guest_optind_ref)++];
        else{
          if(*guest_opterr_ref)
            fprintf(stderr,"%s: option '--%s' requires an argument\n",
                    program_invocation_name?program_invocation_name:"?",
                    longopts[found].name);
          return optstring[0]==':'?':':'?';
        }
      }else{
        *guest_optarg_ref=eq?(char *)eq+1:NULL;
      }
      if(longindex)*longindex=found;
      if(longopts[found].flag){
        *longopts[found].flag=longopts[found].val;
        return 0;
      }
      return longopts[found].val;
    }
    /* short option cluster */
    guest_getopt_next=arg+1;
  }
  int c=(unsigned char)*guest_getopt_next++;
  const char *spec=strchr(optstring,c);
  if(!spec||c==':'){
    *guest_optopt_ref=c;
    if(!*guest_getopt_next)(*guest_optind_ref)++;
    if(*guest_opterr_ref)
      fprintf(stderr,"%s: invalid option -- '%c'\n",
              program_invocation_name?program_invocation_name:"?",c);
    return '?';
  }
  if(spec[1]==':'){
    if(*guest_getopt_next){
      *guest_optarg_ref=guest_getopt_next;
      guest_getopt_next=NULL;
      (*guest_optind_ref)++;
    }else if(*guest_optind_ref+1<argc){
      *guest_optarg_ref=argv[(*guest_optind_ref)+1];
      (*guest_optind_ref)+=2;
      guest_getopt_next=NULL;
    }else{
      (*guest_optind_ref)++;
      guest_getopt_next=NULL;
      *guest_optopt_ref=c;
      if(*guest_opterr_ref)
        fprintf(stderr,"%s: option requires an argument -- '%c'\n",
                program_invocation_name?program_invocation_name:"?",c);
      return optstring[0]==':'?':':'?';
    }
  }else{
    *guest_optarg_ref=NULL;
    if(!*guest_getopt_next)(*guest_optind_ref)++;
  }
  getopt_trace("option",argc);
  return c;
}
static int guest_getopt_long(int argc,char *const argv[],const char *optstring,
                             const guest_option *longopts,int *longindex){
  return guest_getopt(argc,argv,optstring,longopts,longindex);
}
static int guest_getopt_short(int argc,char *const argv[],const char *optstring){
  return guest_getopt(argc,argv,optstring,NULL,NULL);
}
static int guest_fileno(void *stream) {
  guest_FILE *file=guest_file_get(stream);
  return file?file->fd:-1;
}
static int guest_fseeko(void *stream,long long offset,int whence) {
  guest_FILE *file=guest_file_get(stream);
  if(!file){guest_errno=9;return -1;}
  return (int)result(hook_lseek(file->fd,(off_t)offset,whence));
}
static int guest_fputc_unlocked(int c,void *stream) { return guest_fputc(c,stream); }
static int guest_fputs_unlocked(const char *s,void *stream) { return guest_fputs(s,stream); }
static int guest_overflow(void *stream,int c) { return guest_fputc(c,stream); }
static size_t guest_fpending(void *stream) {
  /* guest_FILE is unbuffered: no pending output bytes. */
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[FPEND] pid=%d stream=%p\n",getpid(),stream);
  (void)stream;
  return 0;
}
static int guest_freading(void *stream) {
  guest_FILE *file=guest_file_get(stream);
  return file&&!file->eof&&!file->error?0:0;
}
static void *guest_aligned_alloc(size_t alignment,size_t size) {
  LIBC_HOST_TLS_GUARD;
  if(!alignment||(alignment&(alignment-1))){guest_errno=22;return NULL;}
  return eom_stub_aligned_alloc(alignment,size);
}
static int guest_getpagesize(void) { return (int)g_guest_page_size; }
static size_t guest_mb_cur_max(void) {
  /* setlocale only supports C: one byte per character. */
  return 1;
}
static int guest_mbsinit(const void *state) { (void)state; return 1; }
static uint32_t guest_btowc(int c) {
  if(c==-1||(unsigned)c>=0x80)return 0xffffffffu; /* WEOF */
  return (uint32_t)(unsigned char)c;
}
static size_t guest_mbrtowc(uint32_t *wc,const char *s,size_t n,void *state) {
  (void)state;
  if(!s){if(wc)*wc=0;return 0;}
  if(!n)return (size_t)-2;
  unsigned char c=(unsigned char)s[0];
  if(!c){if(wc)*wc=0;return 0;}
  if(c>=0x80){guest_errno=84;return (size_t)-1;} /* EILSEQ in the C locale */
  if(wc)*wc=c;
  return 1;
}
static size_t guest_mbstowcs(uint32_t *dst,const char *src,size_t n) {
  if(!src){guest_errno=14;return (size_t)-1;}
  size_t count=0;
  for(;;){
    unsigned char c=(unsigned char)src[count];
    if(c>=0x80){guest_errno=84;return (size_t)-1;}
    if(dst){
      if(n&&count>=n)return count;
      dst[count]=c;
    }
    if(!c)return count;
    count++;
  }
}
static size_t guest_wcstombs(char *dst,const uint32_t *src,size_t n) {
  if(!src){guest_errno=14;return (size_t)-1;}
  size_t count=0;
  for(;;){
    uint32_t c=src[count];
    if(c>0x7f){guest_errno=84;return (size_t)-1;}
    if(dst){
      if(n&&count>=n)return count;
      dst[count]=(char)c;
    }
    if(!c)return count;
    count++;
  }
}
static int guest_iswprint(uint32_t wc) {
  return wc>=0x20&&wc<0x7f;
}
/* C-locale wide character classification: ASCII only. */
static int guest_iswcntrl(uint32_t c) { return c<0x20||c==0x7f; }
static int guest_iswspace(uint32_t c) { return c==' '||(c>=0x09&&c<=0x0d); }
static int guest_iswupper(uint32_t c) { return c>='A'&&c<='Z'; }
static int guest_iswlower(uint32_t c) { return c>='a'&&c<='z'; }
static int guest_iswalpha(uint32_t c) { return guest_iswupper(c)||guest_iswlower(c); }
static int guest_iswdigit(uint32_t c) { return c>='0'&&c<='9'; }
static int guest_iswxdigit(uint32_t c) {
  return guest_iswdigit(c)||(c>='A'&&c<='F')||(c>='a'&&c<='f');
}
static int guest_iswblank(uint32_t c) { return c==' '||c=='\t'; }
static int guest_iswgraph(uint32_t c) { return c>0x20&&c<0x7f; }
static int guest_iswpunct(uint32_t c) {
  return guest_iswgraph(c)&&!guest_iswalpha(c)&&!guest_iswdigit(c);
}
static uint32_t guest_towupper(uint32_t c) { return c>='a'&&c<='z'?c-32:c; }
static uint32_t guest_towlower(uint32_t c) { return c>='A'&&c<='Z'?c+32:c; }
static int guest_wcwidth(uint32_t wc) {
  if(wc==0)return 0;
  if(wc<0x20||(wc>=0x7f&&wc<0xa0))return -1;
  return wc<0x7f?1:-1; /* C locale: only ASCII is printable */
}
static int guest_wcswidth(const uint32_t *s,size_t n) {
  int total=0;
  if(!s)return 0;
  for(size_t i=0;i<n;i++){
    int w=guest_wcwidth(s[i]);
    if(w<0)return -1;
    total+=w;
  }
  return total;
}
static int guest_rpmatch(const char *response) {
  /* C locale: glibc accepts yesexpr ^[yY] and noexpr ^[nN]. */
  if(!response)return -1;
  if(*response=='y'||*response=='Y')return 1;
  if(*response=='n'||*response=='N')return 0;
  return -1;
}
/* SELinux is not enforced on macOS. Report "disabled"/"no context" with
 * Linux errno values instead of forwarding Darwin objects to the guest.
 * Each entry point keeps its real libselinux arity: getfilecon(path, con),
 * fgetfilecon(fd, con), getcon(con), setfilecon(path, con). */
static int guest_selinux_enabled(void) { return 0; }
static int guest_selinux_getcon_one(char **con) {
  if(con)*con=NULL;
  guest_errno=61; /* ENODATA */
  return -1;
}
static int guest_selinux_getfilecon(const char *path,char **con) {
  (void)path;
  return guest_selinux_getcon_one(con);
}
static int guest_selinux_fgetfilecon(int fd,char **con) {
  (void)fd;
  return guest_selinux_getcon_one(con);
}
static int guest_selinux_setcon_one(const char *con) {
  (void)con;
  guest_errno=95; /* EOPNOTSUPP */
  return -1;
}
static int guest_selinux_setfilecon(const char *path,const char *con) {
  (void)path;(void)con;
  guest_errno=95;
  return -1;
}
static void guest_selinux_freecon(char *con) { (void)con; }
static int guest_selinux_init_load_policy(int *enforce) {
  if (enforce) *enforce = 0;
  return 0;
}
static char *guest_selinux_path = (char *)"/etc/selinux";
static int guest_nl_msg_cat_cntr;
static int guest_h_errno;
static char *guest_selinux_policy_root = (char *)"/etc/selinux";
static char guest_selinux_policy_root_buf[4096];
static int guest_selinux_set_policy_root(const char *path) {
  if (!path) return -1;
  snprintf(guest_selinux_policy_root_buf, sizeof(guest_selinux_policy_root_buf),
           "%s", path);
  guest_selinux_policy_root = guest_selinux_policy_root_buf;
  return 0;
}
static char *guest_selinux_binary_policy_path =
    (char *)"/etc/selinux/targeted/policy/policy.33";
static char *guest_selinux_file_context_path =
    (char *)"/etc/selinux/targeted/contexts/files/file_contexts";
static int guest_selinux_matchpathcon(const char *path, unsigned mode,
                                      char **con) {
  (void)path; (void)mode;
  if (con) *con = NULL;
  guest_errno = 61; /* ENODATA */
  return -1;
}
static char *guest_selinux_netfilter_context_path =
    (char *)"/etc/selinux/targeted/contexts/files/file_contexts";
static void *guest_resolv_context_get(void) { return NULL; }
static int guest_selinux_boolean_names(char ***names, int *len) {
  if (names) *names = NULL;
  if (len) *len = 0;
  return 0;
}
static void guest_resolv_context_put(void *ctx) { (void)ctx; }
static int guest_selinux_boolean_active(const char *name) { (void)name; return 0; }
static int guest_selinux_set_boolean_list(unsigned len, char **names,
                                          char *values, int permanent) {
  (void)len; (void)names; (void)values; (void)permanent;
  return 0;
}
static int guest_selinux_set_callback(int type,void *callback) {
  (void)type;(void)callback;
  return 0;
}
static int guest_security_check_context(const char *con) {
  (void)con;
  return -1;
}
static int guest_security_compute_av(const char *scon,const char *tcon,
                                     uint32_t tclass,uint32_t requested,
                                     void *decision) {
  (void)scon;(void)tcon;(void)tclass;(void)requested;(void)decision;
  return -1;
}
static int guest_security_compute_create(const char *scon,const char *tcon,
                                         uint32_t tclass,char **newcon) {
  (void)scon;(void)tcon;(void)tclass;
  if(newcon)*newcon=NULL;
  return -1;
}
static int guest_security_deny_unknown(void) { return 0; }
static int guest_security_get_initial_context(const char *name,char **con) {
  (void)name;
  if(con)*con=NULL;
  return -1;
}
static int guest_security_getenforce(void) { return 0; }
static int guest_selinux_check_access(const char *scon,const char *tcon,
                                      const char *tclass,const char *perm,
                                      void *auditdata) {
  (void)scon;(void)tcon;(void)tclass;(void)perm;(void)auditdata;
  return 0; /* permissive: no SELinux policy on the host */
}
static int guest_selinux_file_context_cmp(const char *a,const char *b) {
  if(!a)return b?1:0;
  if(!b)return 1;
  return strcmp(a,b);
}
static int guest_selinux_status_open(int fallback) {
  (void)fallback;
  return -1;
}
static int guest_selinux_status_getenforce(void) { return 0; }
static int guest_selinux_status_policyload(void) { return 0; }
static int guest_selinux_status_updated(void) { return 0; }
static void guest_selinux_status_close(void) {}
typedef struct { char *text; char *type; } guest_selinux_context;
static void *guest_selinux_context_new(const char *text) {
  guest_selinux_context *context=eom_stub_calloc(1,sizeof(*context));
  if(!context)return NULL;
  context->text=eom_stub_strdup(text?text:"unconfined_u:object_r:unlabeled_t:s0");
  context->type=eom_stub_strdup("unlabeled_t");
  if(!context->text||!context->type){eom_stub_free(context->text);eom_stub_free(context->type);eom_stub_free(context);return NULL;}
  return context;
}
static char *guest_selinux_context_str(guest_selinux_context *context) {
  return context?context->text:NULL;
}
static void guest_selinux_context_free(guest_selinux_context *context) {
  if(!context)return;
  eom_stub_free(context->text);eom_stub_free(context->type);eom_stub_free(context);
}
static int guest_selinux_context_type_get(guest_selinux_context *context,
                                          char **type) {
  if(!context||!type)return -1;
  *type=context->type;
  return 0;
}
static int guest_selinux_context_type_set(guest_selinux_context *context,
                                          const char *type) {
  if(!context||!type)return -1;
  char *copy=eom_stub_strdup(type);
  if(!copy)return -1;
  eom_stub_free(context->type);
  context->type=copy;
  return 0;
}
static unsigned guest_selinux_mode_to_class(unsigned mode) {
  (void)mode;
  return 0; /* SECCLASS_NULL */
}
static void *guest_selinux_label_open(unsigned backend,const void *options,
                                      unsigned count) {
  (void)backend;(void)options;(void)count;
  guest_errno=95;
  return NULL;
}
static int guest_selinux_label_lookup(void *handle,char **con,const char *key,
                                      int type) {
  (void)handle;(void)key;(void)type;
  if(con)*con=NULL;
  guest_errno=95;
  return -1;
}
static int guest_setenv(const char *name,const char *value,int overwrite) {
  LIBC_HOST_TLS_GUARD;
  if(!name||!*name||strchr(name,'=')||!value){guest_errno=22;return -1;}
  if(!overwrite&&getenv(name))return 0;
  if(setenv(name,value,1)<0){guest_errno=errno;return -1;}
  extern char **environ;
  startup.env=environ;
  return 0;
}
static int guest_unsetenv(const char *name) {
  LIBC_HOST_TLS_GUARD;
  if(!name||!*name||strchr(name,'=')){guest_errno=22;return -1;}
  if(unsetenv(name)<0){guest_errno=errno;return -1;}
  extern char **environ;
  startup.env=environ;
  return 0;
}
static int guest_putenv(char *string) {
  LIBC_HOST_TLS_GUARD;
  if(!string||!strchr(string,'=')){guest_errno=22;return -1;}
  if(putenv(string)<0){guest_errno=errno;return -1;}
  extern char **environ;
  startup.env=environ;
  return 0;
}
static long guest_xattr_unsupported(const char *path,const char *name,
                                    void *value,size_t size) {
  (void)path;(void)name;(void)value;(void)size;
  guest_errno=95; /* EOPNOTSUPP: no Linux extended-attribute namespace */
  return -1;
}
static int guest_strcoll(const char *a,const char *b) {
  /* C locale: collation is byte order. */
  return strcmp(a?a:"",b?b:"");
}
static size_t guest_strxfrm(char *dst,const char *src,size_t n) {
  size_t length=src?strlen(src):0;
  if(dst&&n){
    size_t copy=length<n-1?length:n-1;
    memcpy(dst,src,copy);
    dst[copy]=0;
  }
  return length;
}
static int guest_gethostname(char *name,size_t len) {
  LIBC_HOST_TLS_GUARD;
  if(!name||!len){guest_errno=22;return -1;}
  struct utsname u;
  memset(&u,0,sizeof(u));
  if(uname(&u)<0){guest_errno=errno;return -1;}
  size_t n=strnlen(u.nodename,len-1);
  memcpy(name,u.nodename,n);
  name[n]=0;
  if(n==len-1&&u.nodename[n]){guest_errno=36;return -1;} /* ENAMETOOLONG */
  return 0;
}
static int guest_clock_settime(int id,const void *tp) {
  (void)id;(void)tp;
  guest_errno=1; /* EPERM: the guest cannot change the host clock */
  return -1;
}
static int guest_settimeofday(const void *tv,const void *tz) {
  (void)tv;(void)tz;
  guest_errno=1;
  return -1;
}
static void guest_tzset(void) {
  LIBC_HOST_TLS_GUARD;
  tzset();
}
static void *guest_host_gmtime_r(const void *clock,void *out) {
  LIBC_HOST_TLS_GUARD;
  return gmtime_r((const time_t *)clock,(struct tm *)out);
}
static void *guest_host_localtime(const void *clock) {
  LIBC_HOST_TLS_GUARD;
  return localtime((const time_t *)clock);
}
static long guest_host_mktime(void *tm) {
  LIBC_HOST_TLS_GUARD;
  return (long)mktime((struct tm *)tm);
}
static void guest_host_qsort(void *base,size_t count,size_t size,
                             int (*compare)(const void *,const void *)) {
  LIBC_HOST_TLS_GUARD;
  qsort(base,count,size,compare);
}
static char *guest_host_strcasestr(const char *haystack,const char *needle) {
  LIBC_HOST_TLS_GUARD;
  return strcasestr(haystack,needle);
}
static void *guest_host_memmem(const void *haystack,size_t haystack_len,
                               const void *needle,size_t needle_len) {
  LIBC_HOST_TLS_GUARD;
  return memmem(haystack,haystack_len,needle,needle_len);
}
static void *guest_host_memchr(const void *s,int c,size_t n) {
  LIBC_HOST_TLS_GUARD;
  return memchr(s,c,n);
}
static char *guest_host_strstr(const char *haystack,const char *needle) {
  LIBC_HOST_TLS_GUARD;
  return strstr(haystack,needle);
}
static void *guest_host_localtime_r(const void *clock,void *out) {
  LIBC_HOST_TLS_GUARD;
  return localtime_r((const time_t *)clock,(struct tm *)out);
}
static size_t guest_host_strftime(char *buffer,size_t capacity,
                                  const char *format,const void *tm) {
  LIBC_HOST_TLS_GUARD;
  return strftime(buffer,capacity,format,(const struct tm *)tm);
}
static char *guest_nl_langinfo(int item);
static char *guest_nl_langinfo_l(int item, void *locale) {
  (void)locale;
  return guest_nl_langinfo(item);
}
static char *guest_nl_langinfo(int item) {
  /* glibc encodes items as (category << 16) | index; values below come from
   * the C locale tables. Category numbers match glibc's <locale.h>. */
  static const char *const abdays[7]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
  static const char *const days[7]={"Sunday","Monday","Tuesday","Wednesday",
                                   "Thursday","Friday","Saturday"};
  static const char abmonth_storage[12][16]={"Jan","Feb","Mar","Apr","May","Jun",
                                             "Jul","Aug","Sep","Oct","Nov","Dec"};
  static const char *const abmonths[12]={abmonth_storage[0],abmonth_storage[1],
    abmonth_storage[2],abmonth_storage[3],abmonth_storage[4],abmonth_storage[5],
    abmonth_storage[6],abmonth_storage[7],abmonth_storage[8],abmonth_storage[9],
    abmonth_storage[10],abmonth_storage[11]};
  static const char *const months[12]={"January","February","March","April",
                                      "May","June","July","August",
                                      "September","October","November","December"};
  int category=item>>16, index=item&0xffff;
  if(category==2){ /* LC_TIME */
    if(index<7)return (char *)abdays[index];
    if(index<14)return (char *)days[index-7];
    if(index<26)return (char *)abmonths[index-14];
    if(index<38)return (char *)months[index-26];
    switch(index){
    case 38:return (char *)"AM";
    case 39:return (char *)"PM";
    case 40:return (char *)"%a %b %e %H:%M:%S %Y";
    case 41:return (char *)"%m/%d/%y";
    case 42:return (char *)"%H:%M:%S";
    case 43:return (char *)"%I:%M:%S %p";
    default:return (char *)"";
    }
  }
  if(category==0)return index==14?(char *)"ANSI_X3.4-1968":(char *)"";
  if(category==1)return index==0?(char *)".":(char *)"";
  if(category==5){ /* LC_MESSAGES */
    switch(index){
    case 0:return (char *)"^[yY]";
    case 1:return (char *)"^[nN]";
    case 2:return (char *)"yes";
    case 3:return (char *)"no";
    default:return (char *)"";
    }
  }
  return (char *)"";
}
/* glibc's struct lconv layout, filled with C-locale values. Darwin's struct
 * has a different field order, so it is never handed to the guest. */
typedef struct {
  char *decimal_point,*thousands_sep,*grouping;
  char *int_curr_symbol,*currency_symbol;
  char *mon_decimal_point,*mon_thousands_sep,*mon_grouping;
  char *positive_sign,*negative_sign;
  char int_frac_digits,frac_digits;
  char p_cs_precedes,p_sep_by_space,n_cs_precedes,n_sep_by_space;
  char p_sign_posn,n_sign_posn;
  char int_p_cs_precedes,int_p_sep_by_space;
  char int_n_cs_precedes,int_n_sep_by_space;
  char int_p_sign_posn,int_n_sign_posn;
} guest_lconv;
static guest_lconv guest_lconv_data;
static int guest_lconv_ready;
static guest_lconv *guest_localeconv(void) {
  if(!guest_lconv_ready){
    static char empty[]="", dot[]=".";
    guest_lconv_data.decimal_point=dot;
    guest_lconv_data.thousands_sep=empty;
    guest_lconv_data.grouping=empty;
    guest_lconv_data.int_curr_symbol=empty;
    guest_lconv_data.currency_symbol=empty;
    guest_lconv_data.mon_decimal_point=empty;
    guest_lconv_data.mon_thousands_sep=empty;
    guest_lconv_data.mon_grouping=empty;
    guest_lconv_data.positive_sign=empty;
    guest_lconv_data.negative_sign=empty;
    guest_lconv_data.int_frac_digits=127; /* CHAR_MAX */
    guest_lconv_data.frac_digits=127;
    guest_lconv_data.p_cs_precedes=127;
    guest_lconv_data.p_sep_by_space=127;
    guest_lconv_data.n_cs_precedes=127;
    guest_lconv_data.n_sep_by_space=127;
    guest_lconv_data.p_sign_posn=127;
    guest_lconv_data.n_sign_posn=127;
    guest_lconv_data.int_p_cs_precedes=127;
    guest_lconv_data.int_p_sep_by_space=127;
    guest_lconv_data.int_n_cs_precedes=127;
    guest_lconv_data.int_n_sep_by_space=127;
    guest_lconv_data.int_p_sign_posn=127;
    guest_lconv_data.int_n_sign_posn=127;
    guest_lconv_ready=1;
  }
  return &guest_lconv_data;
}
static char *guest_bindtextdomain(const char *domain,const char *directory) {
  (void)domain;
  return (char *)directory;
}
static char *guest_textdomain(const char *domain) {
  (void)domain;
  return (char *)"messages";
}
static char *guest_dcgettext(const char *domain,const char *message,int category) {
  (void)domain;(void)category;
  return (char *)message;
}
static char *guest_dcngettext(const char *domain,const char *singular,
                              const char *plural,unsigned long count,
                              int category) {
  (void)domain;(void)category;
  return (char *)(count==1?singular:plural);
}
static char *guest_gettext(const char *message) { return (char *)message; }
static char *guest_dgettext(const char *domain,const char *message) {
  (void)domain;
  return (char *)message;
}
static char *guest_ngettext(const char *singular,const char *plural,
                            unsigned long count) {
  return (char *)(count==1?singular:plural);
}
static void guest_assert_fail(const char *assertion,const char *file,
                              unsigned line,const char *function) {
  LIBC_HOST_TLS_GUARD;
  fprintf(stderr,"%s: %s:%u: %s: Assertion `%s' failed.\n",
          program_invocation_short_name?program_invocation_short_name:"?",
          file?file:"?",line,function?function:"?",
          assertion?assertion:"?");
  stub_abort(__LINE__);
}
static int guest_posix_fadvise(int fd,long long offset,long long length,
                               int advice) {
  (void)fd;(void)offset;(void)length;(void)advice;
  return 0; /* advice only */
}
static long guest_copy_file_range(int fd_in,long long *off_in,int fd_out,
                                  long long *off_out,size_t length,
                                  unsigned flags) {
  if(flags){guest_errno=22;return -1;}
  size_t done=0;
  char buffer[65536];
  while(done<length){
    size_t chunk=length-done<sizeof(buffer)?length-done:sizeof(buffer);
    long r;
    if(off_in){
      long pos=hook_lseek(fd_in,(off_t)*off_in,0);
      if(pos<0)return done?(long)done:result(pos);
      r=hook_read_g(fd_in,buffer,chunk);
      if(r>0)*off_in+=r;
    }else r=hook_read_g(fd_in,buffer,chunk);
    if(r<0)return done?(long)done:result(r);
    if(!r)break;
    size_t written=0;
    while(written<(size_t)r){
      long k;
      if(off_out){
        long pos=hook_lseek(fd_out,(off_t)*off_out,0);
        if(pos<0)return done?(long)done:result(pos);
        k=hook_write_g(fd_out,buffer+written,(size_t)r-written);
      }else k=hook_write_g(fd_out,buffer+written,(size_t)r-written);
      if(k<0)return done?(long)done:result(k);
      if(!k)return done?(long)done:-1;
      written+=(size_t)k;
      if(off_out)*off_out+=k;
    }
    done+=(size_t)r;
    if((size_t)r<chunk)break;
  }
  return (long)done;
}
static void *guest_rawmemchr(const void *s,int c) {
  const unsigned char *p=(const unsigned char *)s;
  if(!s)return NULL;
  if(c==0){while(*p)p++;return (void *)p;}
  while(*p!=(unsigned char)c)p++;
  return (void *)p;
}
static int guest_open_2(const char *path,int flags) {
  if(flags&0x40){guest_errno=22;return -1;} /* O_CREAT needs a mode */
  return (int)result(hook_openat(-100,path,flags,0));
}
static int guest_isatty(int fd) {
  if(fd<0){guest_errno=9;return 0;}
  if(fd>2){guest_errno=25;return 0;}
  if(isatty(fd))return 1;
  guest_errno=25;
  return 0;
}
static char *guest_ttyname(int fd) {
  static char linux_tty_name[]="/dev/tty";
  if(fd<0){guest_errno=9;return NULL;}
  if(fd>2||!isatty(fd)){guest_errno=25;return NULL;}
  return linux_tty_name;
}
static int guest_ioctl(int fd,unsigned long request,unsigned long argument) {
  return (int)result(hook_ioctl(fd,request,argument));
}
static pid_t guest_tcgetpgrp(int fd) {
  int pgrp=0;
  long rc=hook_ioctl(fd,0x540f,(unsigned long)(uintptr_t)&pgrp);
  return rc<0?(pid_t)result(rc):(pid_t)pgrp;
}
static int guest_tcsetpgrp(int fd,pid_t pgrp) {
  int value=(int)pgrp;
  return (int)result(hook_ioctl(fd,0x5410,(unsigned long)(uintptr_t)&value));
}
typedef struct {
  uint32_t iflag,oflag,cflag,lflag;
  uint8_t line,cc[32];
  uint32_t ispeed,ospeed;
} guest_termios;
typedef struct {
  uint32_t iflag,oflag,cflag,lflag;
  uint8_t line,cc[19];
} guest_kernel_termios;
static int guest_tcgetattr(int fd,guest_termios *term) {
  if(!term){guest_errno=14;return -1;}
  guest_kernel_termios kernel;
  memset(&kernel,0,sizeof(kernel));
  long rc=hook_ioctl(fd,0x5401,(unsigned long)(uintptr_t)&kernel);
  if(rc<0)return (int)result(rc);
  memset(term,0,sizeof(*term));
  term->iflag=kernel.iflag;term->oflag=kernel.oflag;
  term->cflag=kernel.cflag;term->lflag=kernel.lflag;
  term->line=kernel.line;memcpy(term->cc,kernel.cc,sizeof(kernel.cc));
  return 0;
}
static int guest_tcsetattr(int fd,int action,const guest_termios *term) {
  if(!term){guest_errno=14;return -1;}
  if(action!=0){guest_errno=38;return -1;} /* only Linux TCSANOW is bridged */
  guest_kernel_termios kernel;
  memset(&kernel,0,sizeof(kernel));
  kernel.iflag=term->iflag;kernel.oflag=term->oflag;
  kernel.cflag=term->cflag;kernel.lflag=term->lflag;
  kernel.line=term->line;memcpy(kernel.cc,term->cc,sizeof(kernel.cc));
  long rc=hook_ioctl(fd,0x5402,(unsigned long)(uintptr_t)&kernel);
  return (int)result(rc);
}
static void *guest_memcpy_chk(void *destination,const void *source,
                              size_t length,size_t destination_size) {
  if(length>destination_size){guest_errno=75;return NULL;}
  return memcpy(destination,source,length);
}
static char *guest_strcpy_chk(char *destination,const char *source,
                              size_t destination_size) {
  if(!destination||!source){guest_errno=14;return NULL;}
  size_t length=strlen(source);
  if(length==SIZE_MAX||length+1>destination_size){guest_errno=75;return NULL;}
  memcpy(destination,source,length+1);
  return destination;
}
static void *guest_memrchr(const void *memory,int byte,size_t length) {
  const unsigned char *p=memory;
  while(length)if(p[--length]==(unsigned char)byte)return (void *)(p+length);
  return NULL;
}
static int guest_faccessat(int dirfd,const char *path,int mode,int flags) {
  return (int)result(hook_faccessat(dirfd,path,mode,flags));
}
#define EOM_ATEXIT_MAX 64
static struct { void (*fn)(void *); void *arg; } g_atexit_list[EOM_ATEXIT_MAX];
static int g_atexit_count;
static void guest_atexit_run(void) {
  while (g_atexit_count > 0) {
    g_atexit_count--;
    void (*fn)(void *) = g_atexit_list[g_atexit_count].fn;
    void *arg = g_atexit_list[g_atexit_count].arg;
    if (fn)
      fn(arg);
  }
}
static int guest_cxa_atexit(void (*destructor)(void *),void *argument,
                            void *dso_handle) {
  (void)dso_handle;
  if (!destructor)
    return 0;
  if (g_atexit_count == EOM_ATEXIT_MAX)
    return -1;
  g_atexit_list[g_atexit_count].fn = destructor;
  g_atexit_list[g_atexit_count].arg = argument;
  g_atexit_count++;
  return 0;
}
static int guest_stat_finish(long rc,const struct linux_stat *st,void *out){
  if(rc<0)return (int)result(rc);
#if defined(__x86_64__)
  eom_stat_copy(out,st,1);
#else
  eom_stat_copy(out,st,0);
#endif
  return 0;
}
static int guest_lchmod(const char *path,int mode) {
  return (int)result(hook_fchmodat(-100,path,mode,0x100));
}
static int guest_chown(const char *path,int uid,int gid) {
  return (int)result(hook_fchownat(-100,path,uid,gid,0));
}
static int guest_lchown(const char *path,int uid,int gid) {
  return (int)result(hook_fchownat(-100,path,uid,gid,0x100));
}
static int guest_fchown(int fd,int uid,int gid) {
  return (int)result(hook_fchown(fd,uid,gid));
}
static int guest_fstatat64(int dirfd,const char *path,void *buffer,int flags){
  LIBC_HOST_TLS_GUARD;
  if(!buffer){guest_errno=14;return -1;}
  struct linux_stat st;
  long rc=hook_newfstatat(dirfd,path,&st,flags);
  return guest_stat_finish(rc,&st,buffer);
}
static int guest_stat64(const char *path,void *buffer){
  return guest_fstatat64(-100,path,buffer,0);
}
static int guest_lstat64(const char *path,void *buffer){
  return guest_fstatat64(-100,path,buffer,0x100);
}
static int guest_fstat64(int fd,void *buffer){
  LIBC_HOST_TLS_GUARD;
  if(!buffer){guest_errno=14;return -1;}
  struct linux_stat st;
  long rc=hook_fstat(fd,&st);
  return guest_stat_finish(rc,&st,buffer);
}
static int guest_statfs_fn(const char *path,struct linux_statfs *buffer) {
  if(!buffer){guest_errno=14;return -1;}
  return (int)result(hook_statfs(path,buffer));
}
static int guest_fstatfs_fn(int fd,struct linux_statfs *buffer) {
  if(!buffer){guest_errno=14;return -1;}
  return (int)result(hook_fstatfs(fd,buffer));
}
static void guest_statvfs_from_statfs(guest_statvfs64 *out,
                                      const struct linux_statfs *in) {
  memset(out,0,sizeof(*out));
  out->f_bsize=in->f_bsize;out->f_frsize=in->f_frsize;
  out->f_blocks=in->f_blocks;out->f_bfree=in->f_bfree;
  out->f_bavail=in->f_bavail;out->f_files=in->f_files;
  out->f_ffree=in->f_ffree;out->f_favail=in->f_ffree;
  out->f_fsid=(unsigned long)(uint32_t)in->f_fsid[0] |
              ((unsigned long)(uint32_t)in->f_fsid[1]<<32);
  out->f_flag=in->f_flags;out->f_namemax=in->f_namelen;
}
static int guest_statvfs64_fn(const char *path,guest_statvfs64 *out) {
  if(!out){guest_errno=14;return -1;}
  struct linux_statfs linux_fs;
  long rc=hook_statfs(path,&linux_fs);
  if(rc<0)return (int)result(rc);
  guest_statvfs_from_statfs(out,&linux_fs);
  return 0;
}
static int guest_fstatvfs64_fn(int fd,guest_statvfs64 *out) {
  if(!out){guest_errno=14;return -1;}
  struct linux_statfs linux_fs;
  long rc=hook_fstatfs(fd,&linux_fs);
  if(rc<0)return (int)result(rc);
  guest_statvfs_from_statfs(out,&linux_fs);
  return 0;
}
static int guest_sysinfo_fn(guest_sysinfo *out) {
  if(!out){guest_errno=14;return -1;}
  return (int)result(hook_sysinfo(out));
}
typedef struct {
  uint64_t word_count;
  char **word_vector;
  uint64_t word_offset;
} guest_wordexp_t;
static int guest_wordexp(const char *word,guest_wordexp_t *result,int flags) {
  (void)flags;
  if(!word||!result){guest_errno=14;return 5; /* WRDE_SYNTAX */ }
  /* Do not delegate shell parsing or command substitution to the host.
   * This stub intentionally has no shell-expansion engine. */
  memset(result,0,sizeof(*result));
  if(strstr(word,"$(")||strchr(word,'`'))return 4; /* WRDE_CMDSUB */
  return 5; /* WRDE_SYNTAX: expansion is unsupported */
}
static void guest_wordfree(guest_wordexp_t *result) {
  /* wordexp never returns an allocated vector, and arbitrary guest pointers
   * must not be freed using the host allocator. */
  if(result&&(result->word_count||result->word_vector||result->word_offset))
    guest_errno=22;
}
static int guest_shutdown(int fd,int how) {
  return (int)result(hook_shutdown(fd,how));
}
static int guest_sigemptyset(uint64_t *set) {
  if(!set){guest_errno=22;return -1;}
  memset(set,0,128);return 0;
}
static int guest_sigaddset(uint64_t *set,int sig) {
  if(!set||sig<1||sig>64){guest_errno=22;return -1;}
  set[(unsigned)(sig-1)/64]|=UINT64_C(1)<<((unsigned)(sig-1)%64);
  return 0;
}
static int guest_sigdelset(uint64_t *set,int sig) {
  if(!set||sig<1||sig>64){guest_errno=22;return -1;}
  set[(unsigned)(sig-1)/64]&=~(UINT64_C(1)<<((unsigned)(sig-1)%64));
  return 0;
}
static int guest_sigismember(const uint64_t *set,int sig) {
  if(!set||sig<1||sig>64){guest_errno=22;return -1;}
  return !!(set[(unsigned)(sig-1)/64]&
            (UINT64_C(1)<<((unsigned)(sig-1)%64)));
}
static int guest_sigprocmask(int how,const uint64_t *set,uint64_t *old_set) {
  uint64_t linux_old=0,linux_set=0;
  if(set)memcpy(&linux_set,set,sizeof(linux_set));
  long rc=hook_rt_sigprocmask(how,set?&linux_set:NULL,
                              old_set?&linux_old:NULL,sizeof(uint64_t));
  if(rc<0)return (int)result(rc);
  if(old_set){
    memset(old_set,0,128); /* glibc sigset_t remains 128 bytes */
    memcpy(old_set,&linux_old,sizeof(linux_old));
  }
  return 0;
}
static int guest_pselect(int nfds, void *r, void *w, void *e,
                         const struct timespec *ts, const uint64_t *mask) {
  uint64_t old = 0;
  int have_old = 0;
  if (mask) {
    uint64_t m = 0;
    memcpy(&m, mask, sizeof(m));
    if (hook_rt_sigprocmask(2 /* SETMASK */, &m, &old, sizeof(m)) < 0)
      return (int)result(-1);
    have_old = 1;
  }
  struct timeval tv, *tvp = NULL;
  if (ts) {
    tv.tv_sec = ts->tv_sec;
    tv.tv_usec = ts->tv_nsec / 1000;
    tvp = &tv;
  }
  int rc = select(nfds, (fd_set *)r, (fd_set *)w, (fd_set *)e, tvp);
  int saved = errno;
  if (have_old)
    hook_rt_sigprocmask(2, &old, NULL, sizeof(old));
  errno = saved;
  return (int)result(rc);
}
static int guest_sigfillset(uint64_t *set) {
  if(!set){guest_errno=22;return -1;}
  memset(set,0,128);
  set[0]=~UINT64_C(0);
  set[1]=~UINT64_C(0);
  return 0;
}
static int guest_sigsuspend(const uint64_t *set) {
  if(!set){guest_errno=14;return -1;}
  return (int)result(hook_rt_sigsuspend(set,sizeof(uint64_t)));
}
static void *guest_signal(int signal_number,void *handler) {
  struct linux_sigaction action={0},old={0};
  action.handler=handler;
  long rc=hook_rt_sigaction(signal_number,&action,&old,sizeof(uint64_t));
  if(rc<0){guest_errno=(int)-rc;return (void *)(intptr_t)-1;}
  return old.handler;
}
static int guest_sigsetmask(int mask) {
  uint64_t set=(uint32_t)mask,old=0;
  long rc=hook_rt_sigprocmask(2,&set,&old,sizeof(uint64_t)); /* SIG_SETMASK */
  if(rc<0)return (int)result(rc);
  return (int)old;
}
static char guest_locale_name[]="C";
static char *guest_setlocale(int category,const char *locale) {
  /* Keep locale behavior deterministic in the C locale. Do not pass Linux
   * category numbers to Darwin's setlocale, whose category values differ. */
  if(category<0||category>6)return NULL;
  if(!locale||!locale[0]||!strcmp(locale,"C")||!strcmp(locale,"POSIX"))
    return guest_locale_name;
  return NULL;
}
static char *guest_xpg_basename(const char *path) {
  static _Thread_local char basename_buffer[4096];
  if(!path||!*path){basename_buffer[0]='.';basename_buffer[1]=0;return basename_buffer;}
  size_t length=strlen(path);
  while(length>1&&path[length-1]=='/')length--;
  size_t start=length;
  while(start&&path[start-1]!='/')start--;
  if(start==length)start=0;
  size_t n=length-start;
  if(n>=sizeof(basename_buffer)){guest_errno=36;return NULL;}
  if(!n){basename_buffer[0]='/';n=1;}
  memcpy(basename_buffer,path+start,n);
  basename_buffer[n]=0;
  return basename_buffer;
}
static void *guest_dlopen(const char *filename,int flags) {
  LIBC_HOST_TLS_GUARD;
  (void)flags;
  if(!filename)return GUEST_SELF_HANDLE;
  if(eom_openal_soname(filename) && eom_openal_available())return GUEST_OPENAL_HANDLE;
  {
    extern int eom_libc_dlopen(const char *name);
    int ok = eom_libc_dlopen(filename);
    if(getenv("GLPROCDBG"))
      fprintf(stderr, "[DLOPEN] %s -> %d\n", filename, ok);
    if(ok)return (void *)(uintptr_t)(0x45000000u | (unsigned)ok); /* loaded */
  }
  guest_dl_error_pending=1;
  return NULL;
}
static void *guest_dlsym(void *handle,const char *symbol);
static void *guest_dlvsym(void *handle, const char *symbol, const char *version) {
  (void)version;
  return guest_dlsym(handle, symbol);
}
static char *guest_selinux_boolean_sub(const char *name) {
  if (!name) return NULL;
  size_t len = strlen(name) + 1;
  char *out = eom_stub_malloc(len);
  if (out) memcpy(out, name, len);
  return out;
}
static int guest_res_dnok(const char *dn) { return dn && *dn ? 1 : 0; }
static int guest_res_hnok(const char *hn) { return hn && *hn ? 1 : 0; }
static void guest_res_iclose(void *state, int free_res) { (void)state; (void)free_res; }
static void *guest_res_get_nsaddr(void *ctx, unsigned n) { (void)ctx; (void)n; return NULL; }
static long guest_res_context_fail(void) { guest_errno = 2; return -1; }
static const char *guest_res_context_hostalias(void *ctx, const char *name,
                                              char *dst, size_t dstsize) {
  (void)ctx; (void)name; (void)dst; (void)dstsize;
  return NULL;
}
static void *guest_dlsym(void *handle,const char *symbol) {
  LIBC_HOST_TLS_GUARD;
  if(!symbol){guest_dl_error_pending=1;return NULL;}
  void *ret=NULL;
  if(handle==GUEST_OPENAL_HANDLE) {
    uintptr_t address=eom_openal_resolve(symbol);
    if(address)return (void *)address;
  }
  if(handle==GUEST_SELF_HANDLE||handle==NULL) {
    uint64_t address=eom_libc_resolve(symbol);
    if(address)ret=(void *)(uintptr_t)address;
  } else if(((uintptr_t)handle & 0xff000000u) == 0x45000000u) {
    extern uint64_t elf_dyn_resolve_in(int idx, const char *name);
    extern uint64_t elf_dyn_resolve(const char *name);
    int idx=(int)((uintptr_t)handle & 0xffffffu)-1;
    uint64_t address=elf_dyn_resolve_in(idx,symbol);
    if(!address)address=elf_dyn_resolve(symbol);
    if(address)ret=(void *)(uintptr_t)address;
  } else {
    extern uint64_t elf_dyn_resolve(const char *name);
    uint64_t address=0;
    /* RTLD_NEXT must not hand a library its own allocator interposer. */
    if(!strcmp(symbol,"malloc")||!strcmp(symbol,"free")||
       !strcmp(symbol,"calloc")||!strcmp(symbol,"realloc")||
       !strcmp(symbol,"reallocarray")||!strcmp(symbol,"memalign")||
       !strcmp(symbol,"posix_memalign")||!strcmp(symbol,"aligned_alloc")||
       !strcmp(symbol,"valloc")||!strcmp(symbol,"malloc_usable_size")||
       !strcmp(symbol,"mallinfo2"))
      address=eom_libc_resolve(symbol);
    if(!address)address=elf_dyn_resolve(symbol);
    /* RTLD_NEXT (and other opaque handles): the guest's libc may not be a
     * dlsym-visible object in the link map, but the stub still provides the
     * Linux entry point. Chromium resolves close() this way. */
    if(!address)address=eom_libc_resolve(symbol);
    if(address)ret=(void *)(uintptr_t)address;
  }
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[DLSYM] %s handle=%p -> %p\n",symbol,handle,ret);
  if(ret)return ret;
  guest_dl_error_pending=1;
  return NULL;
}
static int guest_dlclose(void *handle) {
  LIBC_HOST_TLS_GUARD;
  if(handle==GUEST_SELF_HANDLE||handle==GUEST_OPENAL_HANDLE)return 0;
  if (((uintptr_t)handle & ~(uintptr_t)0x00ffffffu) == 0x45000000u) {
    extern uintptr_t elf_dyn_object_base(int);
    int idx=(int)((uintptr_t)handle & 0xffffffu)-1;
    /* Objects are retained because dependent relocations/TLS may reference
     * them. This is NODELETE-style close, not destructor/unload support. */
    if (idx>=0 && elf_dyn_object_base(idx)) return 0;
  }
  guest_dl_error_pending=1;
  return -1;
}
static char *guest_dlerror(void) {
  LIBC_HOST_TLS_GUARD;
  if(!guest_dl_error_pending)return NULL;
  guest_dl_error_pending=0;
  return (char *)guest_dl_error;
}
static size_t guest_c16rtomb(char *out,uint16_t input,void *state_ptr) {
  static uint32_t internal_state;
  uint32_t *state=state_ptr?(uint32_t *)state_ptr:&internal_state;
  if(!out){*state=0;return 1;}
  uint32_t cp=input;
  if(input>=0xd800&&input<=0xdbff){
    *state=input;
    return 0;
  }
  if(input>=0xdc00&&input<=0xdfff){
    if(*state<0xd800||*state>0xdbff){*state=0;guest_errno=84;return SIZE_MAX;}
    cp=0x10000+((*state-0xd800)<<10)+(input-0xdc00);
    *state=0;
  }else if(*state){
    *state=0;guest_errno=84;return SIZE_MAX;
  }
  if(cp<0x80){out[0]=(char)cp;return 1;}
  if(cp<0x800){
    out[0]=(char)(0xc0|(cp>>6));out[1]=(char)(0x80|(cp&0x3f));return 2;
  }
  if(cp<0x10000){
    out[0]=(char)(0xe0|(cp>>12));out[1]=(char)(0x80|((cp>>6)&0x3f));
    out[2]=(char)(0x80|(cp&0x3f));return 3;
  }
  out[0]=(char)(0xf0|(cp>>18));out[1]=(char)(0x80|((cp>>12)&0x3f));
  out[2]=(char)(0x80|((cp>>6)&0x3f));out[3]=(char)(0x80|(cp&0x3f));return 4;
}
static int guest_get_nprocs(void) {
  long n=sysconf(_SC_NPROCESSORS_ONLN);
  return n>0?(n>INT_MAX?INT_MAX:(int)n):1;
}
static int guest_get_nprocs_conf(void) {
  long n=sysconf(_SC_NPROCESSORS_CONF);
  return n>0?(n>INT_MAX?INT_MAX:(int)n):1;
}
static long guest_sysconf(int name) {
  int host_name;
  switch(name) {
  case 0: host_name=_SC_ARG_MAX;break;
  case 1: host_name=_SC_CHILD_MAX;break;
  case 2: host_name=_SC_CLK_TCK;break;
  case 4: host_name=_SC_OPEN_MAX;break;
  case 30: return (long)g_guest_page_size;
  case 69: host_name=_SC_GETGR_R_SIZE_MAX;break;
  case 70: host_name=_SC_GETPW_R_SIZE_MAX;break;
  case 83: host_name=_SC_NPROCESSORS_CONF;break;
  case 84: host_name=_SC_NPROCESSORS_ONLN;break;
  case 85: host_name=_SC_PHYS_PAGES;break;
  default: guest_errno=22;return -1;
  }
  errno=0;
  long value=sysconf(host_name);
  if(value<0&&errno)guest_errno=to_linux_errno(errno);
  return value;
}
/* Linux posix_spawn action/attribute objects are opaque glibc layouts and
 * cannot be forwarded to Darwin. Keep their lifetime calls local and make
 * spawn fail with the Linux ENOSYS error, without inspecting those objects. */
typedef struct guest_spawn_action {
  struct guest_spawn_action *next;
  int type; /* 0 open, 1 dup2, 2 close */
  int fd, from, to, oflag;
  unsigned mode;
  char *path;
} guest_spawn_action;
typedef struct { guest_spawn_action *head, *tail; } guest_spawn_list;
static guest_spawn_list *spawn_list(void *actions, int create) {
  if (!actions) return NULL;
  void **slot = (void **)((char *)actions + 8); /* posix_spawn_file_actions_t.__actions */
  if (!*slot && create) {
    guest_spawn_list *l = eom_stub_malloc(sizeof(*l));
    if (!l) return NULL;
    memset(l, 0, sizeof(*l));
    *slot = l;
  }
  return (guest_spawn_list *)*slot;
}
static int guest_spawn_actions_init(void *actions) {
  if (!actions) return 22;
  memset(actions, 0, 80);
  return 0;
}
static int guest_spawn_actions_destroy(void *actions) {
  guest_spawn_list *l = spawn_list(actions, 0);
  if (l) {
    for (guest_spawn_action *a = l->head, *next; a; a = next) {
      next = a->next;
      if (a->path) eom_stub_free(a->path);
      eom_stub_free(a);
    }
    eom_stub_free(l);
    *(void **)((char *)actions + 8) = NULL;
  }
  return actions ? 0 : 22;
}
static int spawn_action_add(void *actions, int type, int fd, int from, int to,
                            const char *path, int oflag, unsigned mode) {
  guest_spawn_list *l = spawn_list(actions, 1);
  if (!l) return 12;
  guest_spawn_action *a = eom_stub_malloc(sizeof(*a));
  if (!a) return 12;
  memset(a, 0, sizeof(*a));
  a->type = type; a->fd = fd; a->from = from; a->to = to;
  a->oflag = oflag; a->mode = mode;
  if (path) {
    size_t n = strlen(path) + 1;
    a->path = eom_stub_malloc(n);
    if (!a->path) { eom_stub_free(a); return 12; }
    memcpy(a->path, path, n);
  }
  if (l->tail) l->tail->next = a; else l->head = a;
  l->tail = a;
  return 0;
}
static int guest_spawn_actions_adddup2(void *actions,int from,int to) {
  return actions ? spawn_action_add(actions, 1, -1, from, to, NULL, 0, 0) : 22;
}
static int guest_spawn_actions_addopen(void *actions,int fd,const char *path,int oflag,unsigned mode) {
  return actions && path ? spawn_action_add(actions, 0, fd, 0, 0, path, oflag, mode) : 22;
}
static int guest_spawn_actions_addclose(void *actions,int fd) {
  return actions ? spawn_action_add(actions, 2, fd, 0, 0, NULL, 0, 0) : 22;
}
static int guest_spawn_actions_addchdir(void *actions,const char *path) {
  if (!path) return 22;
  return actions ? spawn_action_add(actions, 3, -1, 0, 0, path, 0, 0) : 22;
}
/* glibc posix_spawnattr_t layout: short flags; pid_t pgrp; sigset_t sd, ss
 * (128 bytes each); sched_param; policy; pad[16] -> 336 bytes. */
static int guest_spawnattr_init(void *attr) {
  if (!attr) return 22;
  memset(attr, 0, 336);
  return 0;
}
static int guest_spawnattr_destroy(void *attr) { (void)attr; return 0; }
static int guest_spawnattr_setflags(void *attr, short flags) {
  if (!attr) return 22;
  *(short *)attr = flags;
  return 0;
}
static int guest_spawnattr_getflags(const void *attr, short *flags) {
  if (!attr || !flags) return 22;
  *flags = *(const short *)attr;
  return 0;
}
static int guest_spawnattr_setpgroup(void *attr, int pgrp) {
  if (!attr) return 22;
  *(int *)((char *)attr + 4) = pgrp;
  return 0;
}
static int guest_spawnattr_getpgroup(const void *attr, int *pgrp) {
  if (!attr || !pgrp) return 22;
  *pgrp = *(const int *)((char *)attr + 4);
  return 0;
}
static int guest_spawnattr_setsigmask(void *attr, const void *mask) {
  (void)attr; (void)mask;
  return 0;
}
static int guest_spawnattr_getsigmask(const void *attr, void *mask) {
  (void)attr;
  if (mask) memset(mask, 0, 128);
  return 0;
}
static int guest_spawnattr_setsigdefault(void *attr, const void *mask) {
  (void)attr; (void)mask;
  return 0;
}
static int guest_spawnattr_getsigdefault(const void *attr, void *mask) {
  (void)attr;
  if (mask) memset(mask, 0, 128);
  return 0;
}
static int guest_posix_spawn_sigdef_reset(void) { return 0; }
static int guest_posix_spawnp(int *pid,const char *file,const void *actions,
                              const void *attributes,char *const argv[],
                              char *const envp[]) {
  if (!pid || !file) return 22;
  char resolved[4096];
  const char *path = file;
  if (!strchr(file, '/')) {
    const char *search = getenv("PATH");
    if (!search) search = "/usr/local/bin:/usr/bin:/bin";
    int found = 0;
    const char *q = search;
    while (!found) {
      const char *end = strchr(q, ':');
      size_t n = end ? (size_t)(end - q) : strlen(q);
      int fits = n + strlen(file) + 2 < sizeof(resolved);
      if (fits) {
        if (n) { memcpy(resolved, q, n); resolved[n] = '/'; strcpy(resolved + n + 1, file); }
        else strcpy(resolved, file);
        if (!hook_faccessat(-100, resolved, 0, 0)) found = 1;
      }
      if (!end || !end[1]) break;
      q = end + 1;
    }
    if (!found) return 2; /* ENOENT */
    path = resolved;
  }
  int child = guest_fork();
  if (child < 0) return -child;
  if (child == 0) {
    guest_spawn_list *l = spawn_list((void *)actions, 0);
    for (guest_spawn_action *a = l ? l->head : NULL; a; a = a->next) {
      if (a->type == 0) {
        int fd = (int)hook_openat(-100, a->path, a->oflag, a->mode);
        if (fd >= 0 && fd != a->fd) { hook_dup2(fd, a->fd); hook_close_fd(fd); }
      } else if (a->type == 1) {
        hook_dup2(a->from, a->to);
      } else if (a->type == 3) {
        hook_chdir(a->path);
      } else {
        hook_close_fd(a->fd);
      }
    }
    hook_execve(path, argv, envp);
    _exit(127);
  }
  *pid = child;
  return 0;
}
/* Guest va_list cursor, decoded in the guest's own ABI layout: AAPCS64 on
 * AArch64 (five fields) and System V on x86-64 (four fields). Darwin's
 * va_list representation is deliberately not involved. */
#if defined(__aarch64__) || defined(__arm64__)
typedef struct {
  uint8_t *stack, *gr_top, *vr_top;
  int32_t gr_offs, vr_offs;
} guest_va_list;
static uint64_t guest_va_gp(guest_va_list *ap) {
  uint64_t value=0;
  if(ap->gr_offs<0){
    memcpy(&value,ap->gr_top+ap->gr_offs,sizeof(value));
    ap->gr_offs+=8;
  }else{
    memcpy(&value,ap->stack,sizeof(value));
    ap->stack+=8;
  }
  return value;
}
static double guest_va_fp(guest_va_list *ap) {
  double value=0;
  if(ap->vr_offs<0){
    memcpy(&value,ap->vr_top+ap->vr_offs,sizeof(value));
    ap->vr_offs+=16;
  }else{
    uintptr_t stack=((uintptr_t)ap->stack+7)&~(uintptr_t)7;
    memcpy(&value,(void *)stack,sizeof(value));
    ap->stack=(uint8_t *)(stack+8);
  }
  return value;
}
#else
/* x86-64 System V: { gp_offset, fp_offset, overflow_arg_area,
 * reg_save_area }. Six GP and eight SSE registers live in the save area. */
typedef struct {
  uint32_t gp_offset, fp_offset;
  void *overflow_arg_area, *reg_save_area;
} guest_va_list;
static uint64_t guest_va_gp(guest_va_list *ap) {
  uint64_t value = 0;
  if (ap->gp_offset <= 40) {
    memcpy(&value, (uint8_t *)ap->reg_save_area + ap->gp_offset, sizeof(value));
    ap->gp_offset += 8;
  } else {
    memcpy(&value, ap->overflow_arg_area, sizeof(value));
    ap->overflow_arg_area = (uint8_t *)ap->overflow_arg_area + 8;
  }
  return value;
}
static double guest_va_fp(guest_va_list *ap) {
  double value = 0;
  if (ap->fp_offset <= 160) {
    memcpy(&value, (uint8_t *)ap->reg_save_area + ap->fp_offset, sizeof(value));
    ap->fp_offset += 16;
  } else {
    memcpy(&value, ap->overflow_arg_area, sizeof(value));
    ap->overflow_arg_area = (uint8_t *)ap->overflow_arg_area + 8;
  }
  return value;
}
#endif
/* Register save area handed to guest_va_gp()/guest_va_fp(). On x86-64 the
 * System V cursor expects GP registers at offsets 0..47 and SSE registers at
 * 48..175, so gp[6] is followed directly by the eight XMM slots. */
typedef struct {
#if defined(__aarch64__) || defined(__arm64__)
  uint64_t gp[8];
#else
  uint64_t gp[6];
#endif
  uint64_t fp[8][2];
} guest_variadic_regs;

static int guest_variadic_ap(int fixed_gp, guest_va_list *ap,
                             guest_variadic_regs *regs) {
#if defined(__aarch64__) || defined(__arm64__)
  extern void *eom_cur_frame(void);
  uint8_t *frame = eom_cur_frame();
  if (!frame || fixed_gp < 0 || fixed_gp > 7)
    return -1;
  static const int offset[8] = {520, 256, 272, 280, 288, 296, 304, 312};
  int n = 8 - fixed_gp;
  for (int i = 0; i < n; i++)
    memcpy(&regs->gp[i], frame + offset[fixed_gp + i], 8);
  for (int i = 0; i < 8; i++)
    memcpy(regs->fp[i], frame + i * 16, 16);
  uint64_t saved_sp = 0;
  memcpy(&saved_sp, frame + 480, 8);
  ap->stack = (uint8_t *)(uintptr_t)(saved_sp + 16);
  ap->gr_top = (uint8_t *)(regs->gp + n);
  ap->vr_top = (uint8_t *)(regs->fp + 8);
  ap->gr_offs = -8 * n;
  ap->vr_offs = -128;
  return 0;
#else
  /* x86-64: eom_cur_frame() publishes the six SysV GP argument registers,
   * the guest SP and xmm0-7. The register save area is laid out exactly as
   * the System V va_list expects. */
  extern void *eom_cur_frame(void);
  const eom_amd64_arg_frame_t *f = eom_cur_frame();
  if (!f || fixed_gp < 0 || fixed_gp > 6)
    return -1;
  for (int i = 0; i < 6; i++)
    regs->gp[i] = f->gp[i];
  for (int i = 0; i < 8; i++)
    memcpy(regs->fp[i], f->xmm[i], 16);
  ap->gp_offset = (uint32_t)(fixed_gp * 8);
  ap->fp_offset = 48;
  ap->reg_save_area = regs;
  ap->overflow_arg_area = (void *)(uintptr_t)(f->sp + 8);
  return 0;
#endif
}

static int guest_vsscanf(const char *input,const char *format,
                         guest_va_list *ap) {
  if(!input||!format||!ap){guest_errno=22;return -1;}
  const char *src=input,*fmt=format;
  int assigned=0,conversions=0;
  while(*fmt){
    if(isspace((unsigned char)*fmt)){
      while(isspace((unsigned char)*fmt))fmt++;
      while(isspace((unsigned char)*src))src++;
      continue;
    }
    if(*fmt!='%'){
      if(*src!=*fmt)return assigned?assigned:-1;
      src++;fmt++;continue;
    }
    fmt++;
    if(*fmt=='%'){
      if(*src!='%')return assigned?assigned:-1;
      src++;fmt++;continue;
    }
    int suppress=0;
    if(*fmt=='*'){suppress=1;fmt++;}
    size_t width=0;
    while(*fmt>='0'&&*fmt<='9'){
      if(width>(SIZE_MAX-(size_t)(*fmt-'0'))/10){guest_errno=75;return -1;}
      width=width*10+(size_t)(*fmt++-'0');
    }
    if(!width)width=SIZE_MAX;
    char length=0;
    if(*fmt&&strchr("hlzjtL",*fmt)){
      length=*fmt++;
      if((*fmt=='h'||*fmt=='l')&&*fmt==length)fmt++;
    }
    char conv=*fmt++;
    if(!conv){guest_errno=22;return -1;}
    if(conv!='c'&&conv!='['&&conv!='n')
      while(isspace((unsigned char)*src))src++;
    if(conv=='n'){
      if(!suppress){
        void *out=(void *)(uintptr_t)guest_va_gp(ap);
        if(!out){guest_errno=14;return -1;}
        if(length=='h')*(short *)out=(short)(src-input);
        else if(length=='l'||length=='z'||length=='t'||length=='j')
          *(long *)out=(long)(src-input);
        else *(int *)out=(int)(src-input);
      }
      continue;
    }
    if(conv=='d'||conv=='i'||conv=='u'||conv=='o'||conv=='x'||conv=='X'){
      char *end=NULL;int base=conv=='o'?8:(conv=='x'||conv=='X'?16:0);
      if(conv=='i')base=0;
      if(conv=='d'||conv=='i'){
        long long value=strtoll(src,&end,base);
        if(end==src||(size_t)(end-src)>width)return assigned?assigned:-1;
        if(!suppress){
          void *out=(void *)(uintptr_t)guest_va_gp(ap);if(!out){guest_errno=14;return -1;}
          if(length=='h')*(short *)out=(short)value;
          else if(length=='l'||length=='z'||length=='t'||length=='j')*(long *)out=(long)value;
          else *(int *)out=(int)value;
          assigned++;
        }
        src=end;
      }else{
        unsigned long long value=strtoull(src,&end,base);
        if(end==src||(size_t)(end-src)>width)return assigned?assigned:-1;
        if(!suppress){
          void *out=(void *)(uintptr_t)guest_va_gp(ap);if(!out){guest_errno=14;return -1;}
          if(length=='h')*(unsigned short *)out=(unsigned short)value;
          else if(length=='l'||length=='z'||length=='t'||length=='j')*(unsigned long *)out=(unsigned long)value;
          else *(unsigned int *)out=(unsigned int)value;
          assigned++;
        }
        src=end;
      }
      conversions++;
      continue;
    }
    if(conv=='s'||conv=='c'){
      const char *begin=src;size_t n=0;
      if(conv=='c'){
        if(width==SIZE_MAX)width=1;
        while(n<width&&src[n])n++;
        if(n<width)return assigned?assigned:-1;
      }else{
        while(src[n]&&!isspace((unsigned char)src[n])&&n<width)n++;
        if(!n)return assigned?assigned:-1;
      }
      if(!suppress){
        char *out=(char *)(uintptr_t)guest_va_gp(ap);
        if(!out){guest_errno=14;return -1;}
        memcpy(out,begin,n);
        if(conv=='s')out[n]=0;
        assigned++;
      }
      src+=n;conversions++;
      continue;
    }
    if(strchr("aAeEfFgG",conv)){
      char *end=NULL;double value=strtod(src,&end);
      if(end==src||(size_t)(end-src)>width)return assigned?assigned:-1;
      if(!suppress){
        void *out=(void *)(uintptr_t)guest_va_gp(ap);if(!out){guest_errno=14;return -1;}
        if(length=='L'){guest_errno=38;return assigned?assigned:-1;}
        if(length=='l')*(double *)out=value;else *(float *)out=(float)value;
        assigned++;
      }
      src=end;conversions++;
      continue;
    }
    guest_errno=38;return assigned?assigned:-1;
  }
  if(!conversions&&!*src)return -1;
  return assigned;
}
/* Builds the guest AAPCS64 va_list cursor for a variadic entry point from
 * the JIT save frame: fixed_gp named arguments consumed x0..x(fixed_gp-1),
 * the remaining GP registers and every FP register belong to the varargs. */
/* ---- tsearch family (POSIX binary tree) ----------------------------- */
typedef struct guest_tnode {
  const void *key;
  struct guest_tnode *left, *right;
} guest_tnode;

static void *guest_tsearch(const void *key, void **rootp,
                           int (*compar)(const void *, const void *)) {
  if (!rootp || !compar) { guest_errno = 22; return NULL; }
  guest_tnode **link = (guest_tnode **)rootp;
  while (*link) {
    int c = compar(key, (*link)->key);
    if (!c) return (void *)(*link)->key;
    link = c < 0 ? &(*link)->left : &(*link)->right;
  }
  guest_tnode *node = eom_stub_malloc(sizeof(*node));
  if (!node) { guest_errno = 12; return NULL; }
  node->key = key; node->left = node->right = NULL;
  *link = node;
  return (void *)key;
}
static void *guest_tfind(const void *key, void *const *rootp,
                         int (*compar)(const void *, const void *)) {
  if (!rootp || !compar) { guest_errno = 22; return NULL; }
  guest_tnode *node = *(guest_tnode *const *)rootp;
  while (node) {
    int c = compar(key, node->key);
    if (!c) return (void *)node->key;
    node = c < 0 ? node->left : node->right;
  }
  return NULL;
}
static void *guest_tdelete(const void *key, void **rootp,
                           int (*compar)(const void *, const void *)) {
  if (!rootp || !compar) { guest_errno = 22; return NULL; }
  guest_tnode **link = (guest_tnode **)rootp;
  while (*link) {
    int c = compar(key, (*link)->key);
    if (!c) break;
    link = c < 0 ? &(*link)->left : &(*link)->right;
  }
  guest_tnode *node = *link;
  if (!node) return NULL;
  void *ret = (void *)node->key;
  if (!node->left) {
    *link = node->right;
  } else if (!node->right) {
    *link = node->left;
  } else {
    guest_tnode **sub = &node->right;
    while ((*sub)->left) sub = &(*sub)->left;
    guest_tnode *next = *sub;
    *sub = next->right;
    next->left = node->left;
    next->right = node->right;
    *link = next;
  }
  eom_stub_free(node);
  return ret;
}
static void guest_twalk_node(const guest_tnode *node,
                             void (*action)(const void *, int, int), int depth) {
  if (!node || !action) return;
  if (depth) action(node->key, 0, depth);          /* preorder */
  guest_twalk_node(node->left, action, depth + 1);
  action(node->key, 1, depth);                     /* between */
  guest_twalk_node(node->right, action, depth + 1);
  if (depth) action(node->key, 2, depth);          /* postorder */
  else action(node->key, 3, depth);                /* leaf */
}
static void guest_twalk(const void *root, void (*action)(const void *, int, int)) {
  guest_twalk_node((const guest_tnode *)root, action, 0);
}
static void guest_tdestroy(guest_tnode *node, void (*freef)(void *)) {
  if (!node) return;
  guest_tdestroy(node->left, freef);
  guest_tdestroy(node->right, freef);
  if (freef) freef((void *)node->key);
  eom_stub_free(node);
}
static void *guest_lfind(const void *key, const void *base, size_t *nelp,
                         size_t width, int (*compar)(const void *, const void *)) {
  if (!base || !nelp || !width || !compar) { guest_errno = 22; return NULL; }
  const char *p = base;
  for (size_t i = 0; i < *nelp; i++, p += width)
    if (!compar(key, p)) return (void *)p;
  return NULL;
}
static void *guest_lsearch(const void *key, void *base, size_t *nelp,
                           size_t width, int (*compar)(const void *, const void *)) {
  void *found = guest_lfind(key, base, nelp, width, compar);
  if (found) return found;
  if (!base || !nelp || !width) { guest_errno = 22; return NULL; }
  char *slot = (char *)base + *nelp * width;
  memcpy(slot, key, width);
  (*nelp)++;
  return slot;
}

static int guest_vsnprintf_chk(char *dst,size_t capacity,int flag,
                               size_t object_size,const char *format,
                               guest_va_list *ap) {
  LIBC_HOST_TLS_GUARD;
  if(!format||(!dst&&capacity)){guest_errno=22;return -1;}
  if(flag&&capacity>object_size){guest_errno=75;return -1;}
  size_t total=0;
  const char *p=format;
  while(*p){
    if(*p!='%'){
      const char *end=strchr(p,'%');
      size_t n=end?(size_t)(end-p):strlen(p);
      if(capacity&&total<capacity-1){
        size_t copy=n<capacity-1-total?n:capacity-1-total;
        memcpy(dst+total,p,copy);
      }
      if(n>SIZE_MAX-total){guest_errno=75;return -1;}
      total+=n;p+=n;continue;
    }
    if(p[1]=='%'){
      if(capacity&&total<capacity-1)dst[total]='%';
      total++;p+=2;continue;
    }
    char spec[96];size_t used=0;
    spec[used++]='%';p++;
    while(*p&&strchr("-+ #0'",*p)&&used+2<sizeof(spec))spec[used++]=*p++;
    if(*p=='*'){
      int width=(int)guest_va_gp(ap);p++;
      int n=snprintf(spec+used,sizeof(spec)-used,"%d",width);
      if(n<0||(size_t)n>=sizeof(spec)-used){guest_errno=75;return -1;}
      used+=(size_t)n;
    }else while(*p>='0'&&*p<='9'&&used+2<sizeof(spec))spec[used++]=*p++;
    if(*p=='.'){
      spec[used++]=*p++;
      if(*p=='*'){
        int precision=(int)guest_va_gp(ap);p++;
        int n=snprintf(spec+used,sizeof(spec)-used,"%d",precision);
        if(n<0||(size_t)n>=sizeof(spec)-used){guest_errno=75;return -1;}
        used+=(size_t)n;
      }else while(*p>='0'&&*p<='9'&&used+2<sizeof(spec))spec[used++]=*p++;
    }
    char length[3]={0};size_t llen=0;
    if(*p&&strchr("hlzjtL",*p)){
      length[llen++]=*p++;
      if((length[0]=='h'||length[0]=='l')&&*p==length[0]&&llen<2)
        length[llen++]=*p++;
    }
    if(!*p||used+llen+2>=sizeof(spec)){guest_errno=22;return -1;}
    char conv=*p++;spec[used]=0;
    if(used+llen+2>sizeof(spec)){guest_errno=75;return -1;}
    memcpy(spec+used,length,llen);used+=llen;
    spec[used++]=conv;spec[used]=0;
    size_t remaining=capacity&&total<capacity?capacity-total:0;
    char *out=remaining?dst+total:NULL;
    size_t avail=remaining?remaining:0;
    int n=-1;
    if(conv=='s'){
      const char *v=(const char *)(uintptr_t)guest_va_gp(ap);
      n=snprintf(out,avail,spec,v?v:"(null)");
    }else if(conv=='c'){
      int v=(int)guest_va_gp(ap);n=snprintf(out,avail,spec,v);
    }else if(conv=='p'){
      void *v=(void *)(uintptr_t)guest_va_gp(ap);
      n=snprintf(out,avail,spec,v);
    }else if(conv=='d'||conv=='i'){
      uint64_t raw=guest_va_gp(ap);
      if(length[0]=='l'||length[0]=='z'||length[0]=='t'||length[0]=='j')
        n=snprintf(out,avail,spec,(long)(int64_t)raw);
      else n=snprintf(out,avail,spec,(int)(int64_t)raw);
    }else if(conv=='u'||conv=='o'||conv=='x'||conv=='X'){
      uint64_t v=guest_va_gp(ap);
      if(length[0]=='l'||length[0]=='z'||length[0]=='t'||length[0]=='j')
        n=snprintf(out,avail,spec,(unsigned long)v);
      else n=snprintf(out,avail,spec,(unsigned int)v);
    }else if(strchr("aAeEfFgG",conv)){
      if(length[0]=='L'){guest_errno=38;return -1;}
      double v=guest_va_fp(ap);
      n=snprintf(out,avail,spec,v);
    }else if(conv=='n'){
      void *v=(void *)(uintptr_t)guest_va_gp(ap);
      if(!v){guest_errno=14;return -1;}
      if(length[0]=='h')*(short *)v=(short)total;
      else if(length[0]=='l'||length[0]=='z'||length[0]=='t'||length[0]=='j')
        *(long *)v=(long)total;
      else *(int *)v=(int)total;
      continue;
    }else{guest_errno=38;return -1;}
    if(n<0){guest_errno=22;return -1;}
    if((size_t)n>SIZE_MAX-total){guest_errno=75;return -1;}
    total+=(size_t)n;
  }
  if(capacity)dst[total<capacity?total:capacity-1]=0;
  if(total>INT_MAX){guest_errno=75;return -1;}
  return (int)total;
}
static int guest_vfprintf_chk(void *stream,int flag,const char *format,
                              const guest_va_list *guest_ap) {
  LIBC_HOST_TLS_GUARD;
  guest_FILE *file=guest_file_get(stream);
  if(!file||!format||!guest_ap){guest_errno=22;return -1;}
  guest_va_list ap;
  memcpy(&ap,guest_ap,sizeof(ap));
  int required=guest_vsnprintf_chk(NULL,0,flag,SIZE_MAX,format,&ap);
  if(required<0)return -1;
  if((size_t)required==SIZE_MAX){guest_errno=75;return -1;}
  char *buffer=eom_stub_malloc((size_t)required+1);
  if(!buffer){guest_errno=12;return -1;}
  memcpy(&ap,guest_ap,sizeof(ap));
  int produced=guest_vsnprintf_chk(buffer,(size_t)required+1,flag,
                                   (size_t)required+1,format,&ap);
  if(produced<0){eom_stub_free(buffer);return -1;}
  size_t done=0;
  while(done<(size_t)produced) {
    long n=hook_write_g(file->fd,buffer+done,(size_t)produced-done);
    if(n<=0){eom_stub_free(buffer);return (int)result(n<0?n:-5);}
    done+=(size_t)n;
  }
  eom_stub_free(buffer);
  return produced;
}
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
static int guest_vsnprintf_chk(char *dst,size_t capacity,int flag,
                               size_t object_size,const char *format,
                               guest_va_list *ap);
/* Limited integer/string printf; no host variadic ABI is exposed to guests.
 * The conversion spec is rebuilt and each field is formatted by the host
 * snprintf, so flags, '*', width and precision behave like glibc's. */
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
    char spec[96]; size_t used = 0;
    spec[used++] = '%';
    while (*p && strchr("-+ #0'", *p) && used + 2 < sizeof(spec))
      spec[used++] = *p++;
    if (*p == '*') {
      if (index == count) { guest_errno = 38; return -1; }
      int width = (int)args[index++]; p++;
      int n = snprintf(spec + used, sizeof(spec) - used, "%d", width);
      if (n < 0 || (size_t)n >= sizeof(spec) - used) { guest_errno = 75; return -1; }
      used += (size_t)n;
    } else while (*p >= '0' && *p <= '9' && used + 2 < sizeof(spec))
      spec[used++] = *p++;
    if (*p == '.') {
      spec[used++] = *p++;
      if (*p == '*') {
        if (index == count) { guest_errno = 38; return -1; }
        int precision = (int)args[index++]; p++;
        int n = snprintf(spec + used, sizeof(spec) - used, "%d", precision);
        if (n < 0 || (size_t)n >= sizeof(spec) - used) { guest_errno = 75; return -1; }
        used += (size_t)n;
      } else while (*p >= '0' && *p <= '9' && used + 2 < sizeof(spec))
        spec[used++] = *p++;
    }
    char length[3] = {0}; size_t llen = 0;
    if (*p && strchr("hlzjtL", *p)) {
      length[llen++] = *p++;
      if ((length[0] == 'h' || length[0] == 'l') && *p == length[0] && llen < 2)
        length[llen++] = *p++;
    }
    if (!*p || used + llen + 2 >= sizeof(spec)) { guest_errno = 22; return -1; }
    char conv = *p++;
    memcpy(spec + used, length, llen); used += llen;
    spec[used++] = conv; spec[used] = 0;
    if (index == count) { guest_errno = 38; return -1; }
    long a = args[index++];
    char buf[256];
    int n = -1;
    switch (conv) {
    case 's': n = snprintf(buf, sizeof(buf), spec, a ? (const char *)a : "(null)"); break;
    case 'c': n = snprintf(buf, sizeof(buf), spec, (int)a); break;
    case 'p': n = snprintf(buf, sizeof(buf), spec, (void *)a); break;
    case 'd': case 'i':
      if (length[0] == 'l' || length[0] == 'z' || length[0] == 't' || length[0] == 'j')
        n = snprintf(buf, sizeof(buf), spec, (long)a);
      else n = snprintf(buf, sizeof(buf), spec, (int)a);
      break;
    case 'u': case 'o': case 'x': case 'X':
      if (length[0] == 'l' || length[0] == 'z' || length[0] == 't' || length[0] == 'j')
        n = snprintf(buf, sizeof(buf), spec, (unsigned long)a);
      else n = snprintf(buf, sizeof(buf), spec, (unsigned int)a);
      break;
    default: guest_errno = 38; return -1;
    }
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) { guest_errno = 75; return -1; }
    if (output(buf, (size_t)n) < 0) return -1;
    total += n;
  }
  if (total > INT_MAX) { guest_errno = 75; return -1; }
  return total;
}

static uint64_t guest_rand_seed;
static void guest_swap_bytes(char *a, char *b, size_t n) {
  while (n--) { char t = *a; *a++ = *b; *b++ = t; }
}
static int guest_cmp_call(void *fn, const void *x, const void *y, void *arg,
                          int three) {
  return (int)eom_call_guest_fn((long (*)(long, long, long))fn,
                                (long)(uintptr_t)x, (long)(uintptr_t)y,
                                three ? (long)(uintptr_t)arg : 0);
}
static void guest_sift(char *base, size_t root, size_t n, size_t width,
                       void *cmp, void *arg, int three) {
  while (2 * root + 1 < n) {
    size_t child = 2 * root + 1;
    if (child + 1 < n &&
        guest_cmp_call(cmp, base + child * width, base + (child + 1) * width,
                       arg, three) < 0)
      child++;
    if (guest_cmp_call(cmp, base + root * width, base + child * width, arg,
                       three) < 0) {
      guest_swap_bytes(base + root * width, base + child * width, width);
      root = child;
    } else {
      break;
    }
  }
}
/* glibc-style qsort_r: comparator receives the user argument last. */
static void guest_qsort_common(void *base, size_t n, size_t width, void *cmp,
                               void *arg, int three) {
  char *p = base;
  if (!p || n < 2 || !width || !cmp) return;
  for (size_t start = n / 2; start-- > 0;)
    guest_sift(p, start, n, width, cmp, arg, three);
  for (size_t end = n - 1; end > 0; end--) {
    guest_swap_bytes(p, p + end * width, width);
    guest_sift(p, 0, end, width, cmp, arg, three);
  }
}
static void guest_qsort_r(void *base, size_t n, size_t width,
                          int (*cmp)(const void *, const void *, void *), void *arg) {
  guest_qsort_common(base, n, width, (void *)cmp, arg, 1);
}
static void guest_qsort(void *base, size_t n, size_t width,
                        int (*cmp)(const void *, const void *)) {
  guest_qsort_common(base, n, width, (void *)cmp, NULL, 0);
}
static void *guest_bsearch(const void *key, const void *base, size_t n,
                           size_t width, void *cmp) {
  const char *b = base;
  while (n) {
    size_t mid = n / 2;
    const char *p = b + mid * width;
    int r = guest_cmp_call(cmp, key, p, NULL, 0);
    if (!r) return (void *)p;
    if (r > 0) { b = p + width; n -= mid + 1; }
    else n = mid;
  }
  return NULL;
}
static char *eom_dirname(char *s) {
  if (!s || !*s) return (char *)".";
  size_t n = strlen(s);
  while (n > 1 && s[n - 1] == '/') s[--n] = 0;
  char *slash = strrchr(s, '/');
  if (!slash) return (char *)".";
  if (slash == s) return (char *)"/";
  while (slash > s && slash[-1] == '/') slash--;
  *slash = 0;
  return s;
}
static int eom_strverscmp(const char *l0, const char *r0) {
  const unsigned char *l = (const unsigned char *)l0, *r = (const unsigned char *)r0;
  size_t i, dp = 0, j;
  int z = 1;
  for (i = 0; l[i] == r[i]; i++) {
    int c = l[i];
    if (!c) return 0;
    if (!isdigit(c)) { dp = i + 1; z = 1; }
    else if (c != '0') z = 0;
  }
  if (l[dp] != '0' && r[dp] != '0') {
    for (j = i; isdigit(l[j]); j++)
      if (!isdigit(r[j])) return 1;
    if (isdigit(r[j])) return -1;
  } else if (z && dp < i && (isdigit(l[i]) || isdigit(r[i]))) {
    return (int)(l[i] - '0') - (int)(r[i] - '0');
  }
  return (int)l[i] - (int)r[i];
}
static void eom_temp_name(char *tmpl, size_t n, unsigned counter) {
  static const char alphabet[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  unsigned v = counter * 2654435761u ^ (unsigned)getpid();
  for (size_t k = 0; k < 6; k++) {
    tmpl[n - 6 + k] = alphabet[(v >> (k * 5)) % (sizeof(alphabet) - 1)];
    v = v / (sizeof(alphabet) - 1) + counter;
  }
}
static int eom_temp_suffix(const char *tmpl, size_t *n) {
  if (!tmpl) return -1;
  size_t len = strlen(tmpl);
  if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX")) return -1;
  *n = len;
  return 0;
}
/* Double-returning libc entry points (math, strtod): the guest ABI passes
 * arguments and returns in d0-d7, which the integer dispatch cannot carry.
 * The syscall trampoline hands the handler x6=resume pc and x7=save frame,
 * so read q0/q1 from the frame, compute, and patch q0 before the trampoline
 * restores the guest registers. */
static _Thread_local unsigned g_math_op;
static _Thread_local int g_math_float;
static void guest_error(int status,int errnum,const char *format,...) {
  LIBC_HOST_TLS_GUARD;
  char buffer[1024];
  guest_variadic_regs regs;
  guest_va_list ap;
  buffer[0]=0;
  int ar=guest_variadic_ap(3, &ap, &regs);
  if(!ar)
    guest_vsnprintf_chk(buffer,sizeof(buffer),0,SIZE_MAX,format?format:"",&ap);
  if(getenv("GLPROCDBG"))
    fprintf(stderr,"[ERR] pid=%d status=%d errnum=%d ap=%d gp0=%#llx fmt='%s' buf='%s'\n",
            getpid(),status,errnum,ar,(unsigned long long)regs.gp[0],
            format?format:"(null)",buffer);
  if(errnum)
    fprintf(stderr,"%s: %s: %s\n",
            program_invocation_name?program_invocation_name:"?",buffer,
            guest_strerror(errnum));
  else
    fprintf(stderr,"%s: %s\n",
            program_invocation_name?program_invocation_name:"?",buffer);
  if(status)_exit(status);
}
/* ---- GNU regex API over Darwin's regex ------------------------------ */
typedef struct {
  void *bufp;
  char *pattern;
  regex_t re;
  int compiled;
} guest_regex;
#define EOM_RE_MAX 32
static guest_regex g_regex[EOM_RE_MAX];
static pthread_mutex_t g_regex_lock = PTHREAD_MUTEX_INITIALIZER;
static const char guest_regex_error[] = "Invalid regular expression";
static guest_regex *guest_regex_slot(void *bufp) {
  if (!bufp) return NULL;
  guest_regex *free_slot = NULL;
  for (int i = 0; i < EOM_RE_MAX; i++) {
    if (g_regex[i].bufp == bufp) return &g_regex[i];
    if (!g_regex[i].bufp && !free_slot) free_slot = &g_regex[i];
  }
  if (free_slot) free_slot->bufp = bufp;
  return free_slot;
}
static void guest_regex_regs(void *regs, long so, long eo) {
  if (!regs) return;
  unsigned num = *(unsigned *)regs;
  int *starts = *(int **)((char *)regs + 8);
  int *ends = *(int **)((char *)regs + 16);
  if (num > 0 && starts) starts[0] = (int)so;
  if (num > 0 && ends) ends[0] = (int)eo;
}
static long guest_re_compile_pattern(const char *pattern, size_t length, void *bufp) {
  if (!pattern || !bufp) return (long)guest_regex_error;
  pthread_mutex_lock(&g_regex_lock);
  guest_regex *r = guest_regex_slot(bufp);
  int ok = 0;
  if (r) {
    free(r->pattern);
    r->pattern = malloc(length + 1);
    if (r->pattern) {
      memcpy(r->pattern, pattern, length);
      r->pattern[length] = 0;
      if (r->compiled) { regfree(&r->re); r->compiled = 0; }
      ok = regcomp(&r->re, r->pattern, REG_EXTENDED) == 0;
      r->compiled = ok;
      if (ok) ((size_t *)bufp)[6] = r->re.re_nsub; /* glibc re_nsub offset */
    }
  }
  pthread_mutex_unlock(&g_regex_lock);
  return ok ? 0 : (long)guest_regex_error;
}
static long guest_re_search(void *bufp, const char *string, long length, long start,
                            long range, void *regs) {
  if (!string || length < 0 || start < 0 || start > length) return -1;
  pthread_mutex_lock(&g_regex_lock);
  guest_regex *r = guest_regex_slot(bufp);
  int compiled = r && r->compiled;
  regex_t re = compiled ? r->re : (regex_t){0};
  pthread_mutex_unlock(&g_regex_lock);
  if (!compiled) return -1;
  long end = range >= 0 ? start + range : length;
  if (end > length) end = length;
  if (end < start) end = start;
  regmatch_t pm = {(regoff_t)start, (regoff_t)end};
  if (range >= 0) {
    if (regexec(&re, string, 1, &pm, REG_STARTEND)) return -1;
    guest_regex_regs(regs, (long)pm.rm_so, (long)pm.rm_eo);
    return (long)pm.rm_so;
  }
  for (long s = start; s >= start + range && s >= 0; s--) {
    pm.rm_so = (regoff_t)s;
    pm.rm_eo = (regoff_t)end;
    if (!regexec(&re, string, 1, &pm, REG_STARTEND) && (long)pm.rm_so == s) {
      guest_regex_regs(regs, (long)pm.rm_so, (long)pm.rm_eo);
      return s;
    }
  }
  return -1;
}
static long guest_re_match(void *bufp, const char *string, long length, long start,
                           void *regs) {
  if (!string || length < 0 || start < 0 || start > length) return -1;
  pthread_mutex_lock(&g_regex_lock);
  guest_regex *r = guest_regex_slot(bufp);
  int compiled = r && r->compiled;
  regex_t re = compiled ? r->re : (regex_t){0};
  pthread_mutex_unlock(&g_regex_lock);
  if (!compiled) return -1;
  regmatch_t pm = {(regoff_t)start, (regoff_t)length};
  if (regexec(&re, string, 1, &pm, REG_STARTEND) || (long)pm.rm_so != start) return -1;
  guest_regex_regs(regs, (long)pm.rm_so, (long)pm.rm_eo);
  return (long)(pm.rm_eo - pm.rm_so);
}

/* ---- glob ---------------------------------------------------------- */
typedef struct { size_t gl_pathc; char **gl_pathv; size_t gl_offs; int gl_flags; } guest_glob_t;
typedef struct { char **v; size_t n, cap; } glob_matches;
static int glob_add(glob_matches *m, const char *s) {
  if (m->n == m->cap) {
    size_t cap = m->cap ? m->cap * 2 : 16;
    char **nv = realloc(m->v, cap * sizeof(*nv));
    if (!nv) return 1;
    m->v = nv;
    m->cap = cap;
  }
  m->v[m->n] = strdup(s);
  if (!m->v[m->n]) return 1;
  m->n++;
  return 0;
}
static int glob_walk(const char *base, const char *pat, glob_matches *m) {
  while (*pat == '/') { base = "/"; pat++; }
  const char *slash = strchr(pat, '/');
  size_t n = slash ? (size_t)(slash - pat) : strlen(pat);
  char comp[512];
  if (n >= sizeof(comp)) return 1;
  memcpy(comp, pat, n);
  comp[n] = 0;
  char next[4096];
  int magic = strpbrk(comp, "*?[") != NULL;
  if (!magic) {
    if (!base || !base[0])
      snprintf(next, sizeof(next), "%s", comp);
    else if (!strcmp(base, "/"))
      snprintf(next, sizeof(next), "/%s", comp);
    else
      snprintf(next, sizeof(next), "%s/%s", base, comp);
    if (slash) return glob_walk(next, slash + 1, m);
    return glob_add(m, next);
  }
  char host[4096];
  const char *hp = map_guest_path(base && base[0] ? base : "/", host, sizeof(host));
  if (!hp) return 0;
  DIR *d = opendir(hp);
  if (!d) return 0;
  struct dirent *de;
  int r = 0;
  while (!r && (de = readdir(d))) {
    if (de->d_name[0] == '.' && comp[0] != '.') continue;
    if (fnmatch(comp, de->d_name, 0)) continue;
    if (!base || !base[0])
      snprintf(next, sizeof(next), "%s", de->d_name);
    else if (!strcmp(base, "/"))
      snprintf(next, sizeof(next), "/%s", de->d_name);
    else
      snprintf(next, sizeof(next), "%s/%s", base, de->d_name);
    r = slash ? glob_walk(next, slash + 1, m) : glob_add(m, next);
  }
  closedir(d);
  return r;
}
static long guest_glob(const char *pat, int flags, void *errfunc, void *pglob) {
  (void)errfunc;
  if (!pat || !pglob) { guest_errno = 22; return 1; /* GLOB_NOSPACE */ }
  guest_glob_t *g = pglob;
  glob_matches m = {0};
  if (glob_walk("", pat, &m) || (!m.n && !(flags & 0x10 /* GLOB_NOCHECK */))) {
    for (size_t i = 0; i < m.n; i++) free(m.v[i]);
    free(m.v);
    return m.n ? 1 : 3; /* GLOB_NOSPACE / GLOB_NOMATCH */
  }
  if (!m.n && glob_add(&m, pat)) { free(m.v); return 1; }
  size_t offs = (flags & 8 /* GLOB_DOOFFS */) ? g->gl_offs : 0;
  char **v = calloc(m.n + offs + 1, sizeof(*v));
  if (!v) { for (size_t i = 0; i < m.n; i++) free(m.v[i]); free(m.v); return 1; }
  for (size_t i = 0; i < m.n; i++) v[offs + i] = m.v[i];
  free(m.v);
  g->gl_pathv = v;
  g->gl_pathc = m.n;
  return 0;
}
static long guest_globfree(void *pglob) {
  guest_glob_t *g = pglob;
  if (g && g->gl_pathv) {
    size_t offs = (g->gl_flags & 8) ? g->gl_offs : 0;
    for (size_t i = 0; i < g->gl_pathc; i++) free(g->gl_pathv[offs + i]);
    free(g->gl_pathv);
    g->gl_pathv = NULL;
    g->gl_pathc = 0;
  }
  return 0;
}

/* ---- ftw ----------------------------------------------------------- */
typedef int (*ftw_fn)(const char *, const void *, int);
static int ftw_walk(const char *path, ftw_fn fn) {
  if (!path || !fn) { guest_errno = 22; return -1; }
  linux_stat_t st;
  if (hook_newfstatat(-100, path, (struct linux_stat *)&st, 0x100 /* NOFOLLOW */) < 0)
    return fn(path, NULL, 3 /* FTW_NS */);
  int type = S_ISLNK(st.mode) ? 4 /* FTW_SL */ : S_ISDIR(st.mode) ? 1 /* FTW_D */ : 0 /* FTW_F */;
  int r = fn(path, &st, type);
  if (r || type != 1)
    return r;
  char host[4096];
  const char *hp = map_guest_path(path, host, sizeof(host));
  if (!hp)
    return -1;
  DIR *dir = opendir(hp);
  if (!dir)
    return fn(path, &st, 2 /* FTW_DNR */);
  struct dirent *de;
  int rc = 0;
  while (!rc && (de = readdir(dir))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
      continue;
    char child[4096];
    if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >= (int)sizeof(child)) {
      rc = -1;
      break;
    }
    rc = ftw_walk(child, fn);
  }
  closedir(dir);
  return rc;
}

typedef int (*nftw_fn)(const char *, const void *, int, void *);
static int nftw_walk(const char *path, nftw_fn fn, int level, int flags) {
  if (!path || !fn) { guest_errno = 22; return -1; }
  linux_stat_t st;
  int have = hook_newfstatat(-100, path, (struct linux_stat *)&st, 0x100) == 0;
  int type = !have ? 3 : S_ISLNK(st.mode) ? 4 : S_ISDIR(st.mode) ? 1 : 0;
  struct { int base, level; } info = {0, level};
  int r = 0;
  if (!(flags & 4) /* FTW_DEPTH */)
    r = fn(path, have ? &st : NULL, type, &info);
  if (!r && have && type == 1) {
    char host[4096];
    const char *hp = map_guest_path(path, host, sizeof(host));
    DIR *dir = hp ? opendir(hp) : NULL;
    if (!dir) {
      r = fn(path, &st, 2 /* FTW_DNR */, &info);
    } else {
      struct dirent *de;
      while (!r && (de = readdir(dir))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
          continue;
        char child[4096];
        if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >= (int)sizeof(child)) {
          r = -1;
          break;
        }
        r = nftw_walk(child, fn, level + 1, flags);
      }
      closedir(dir);
    }
  }
  if (!r && (flags & 4))
    r = fn(path, have ? &st : NULL, type, &info);
  return r;
}

/* ---- extra libc helpers -------------------------------------------- */
/* DNS name compression without the pointer table: valid, just larger. */
static int guest_dn_expand(const unsigned char *msg, const unsigned char *eom,
                           const unsigned char *src, char *dst, int len) {
  if (!msg || !eom || !src || !dst || len <= 0) return -1;
  const unsigned char *p = src;
  int used = 0, jumped = 0, ret = 0, hops = 0;
  for (;;) {
    if (p >= eom || ++hops > 64) return -1;
    unsigned c = *p;
    if ((c & 0xc0) == 0xc0) {
      if (p + 1 >= eom) return -1;
      unsigned off = ((c & 0x3f) << 8) | p[1];
      if (!jumped) ret = (int)(p + 2 - src);
      p = msg + off;
      jumped = 1;
      continue;
    }
    if (c == 0) {
      if (!jumped) ret = (int)(p + 1 - src);
      break;
    }
    if (c > 63 || p + 1 + c > eom) return -1;
    if (used) dst[used++] = '.';
    if (used + (int)c >= len) return -1;
    memcpy(dst + used, p + 1, c);
    used += (int)c;
    p += 1 + c;
  }
  dst[used] = 0;
  return ret;
}
static guest_passwd_aarch64 *guest_getpwent(void) {
  struct passwd *h = getpwent();
  if (!h) return NULL;
  guest_passwd = (guest_passwd_aarch64){
      h->pw_name, h->pw_passwd, (uint32_t)h->pw_uid, (uint32_t)h->pw_gid,
      h->pw_gecos, h->pw_dir, h->pw_shell};
  return &guest_passwd;
}
static int guest_dn_comp(const char *name, unsigned char *dst, int len,
                         void *dnptrs, void *lastdnptr) {
  (void)dnptrs; (void)lastdnptr;
  if (!name || !dst || len <= 0) return -1;
  int used = 0;
  const char *p = name;
  while (*p) {
    const char *dot = strchr(p, '.');
    int l = dot ? (int)(dot - p) : (int)strlen(p);
    if (l <= 0) break;
    if (l > 63 || used + 1 + l + 1 > len) return -1;
    dst[used++] = (unsigned char)l;
    memcpy(dst + used, p, (size_t)l);
    used += l;
    if (!dot) break;
    p = dot + 1;
  }
  if (used >= len) return -1;
  dst[used++] = 0;
  return used;
}
typedef struct tls_dtor { struct tls_dtor *next; void (*fn)(void *); void *obj; } tls_dtor;
static pthread_key_t g_tls_dtor_key;
static pthread_once_t g_tls_dtor_once = PTHREAD_ONCE_INIT;
static void tls_dtor_run(void *p) {
  while (p) {
    tls_dtor *d = p;
    p = d->next;
    if (d->fn) d->fn(d->obj);
    free(d);
  }
}
static void tls_dtor_make(void) { pthread_key_create(&g_tls_dtor_key, tls_dtor_run); }
static void tls_dtor_main_exit(void) {
  if (pthread_once(&g_tls_dtor_once, tls_dtor_make)) return;
  tls_dtor_run(pthread_getspecific(g_tls_dtor_key));
  pthread_setspecific(g_tls_dtor_key, NULL);
}
static int guest_cxa_thread_atexit_impl(void (*fn)(void *), void *obj, void *dso) {
  (void)dso;
  if (pthread_once(&g_tls_dtor_once, tls_dtor_make)) return -1;
  static int registered;
  if (!registered) { registered = 1; atexit(tls_dtor_main_exit); }
  tls_dtor *d = malloc(sizeof(*d));
  if (!d) return -1;
  d->fn = fn; d->obj = obj;
  d->next = pthread_getspecific(g_tls_dtor_key);
  pthread_setspecific(g_tls_dtor_key, d);
  return 0;
}
static long guest_scandir_stream(guest_DIR *stream, void ***namelist,
                                 int (*filter)(const void *),
                                 int (*compar)(const void *, const void *)) {
  size_t count = 0, cap = 64;
  void **list = eom_stub_malloc(cap * sizeof(*list));
  if (!list) { guest_closedir(stream); guest_errno = 12; return -1; }
  guest_dirent64 *entry;
  while ((entry = guest_readdir64(stream))) {
    if (filter && !filter(entry)) continue;
    size_t size = entry->reclen;
    if (size < offsetof(guest_dirent64, name) + 1)
      size = offsetof(guest_dirent64, name) + strlen(entry->name) + 1;
    void *copy = eom_stub_malloc(size);
    if (!copy) break;
    memcpy(copy, entry, size);
    if (count == cap) {
      cap *= 2;
      void **grown = eom_stub_malloc(cap * sizeof(*list));
      if (!grown) { eom_stub_free(copy); break; }
      memcpy(grown, list, count * sizeof(*list));
      eom_stub_free(list);
      list = grown;
    }
    list[count++] = copy;
  }
  guest_closedir(stream);
  if (compar) qsort(list, count, sizeof(*list), compar);
  *namelist = list;
  return (long)count;
}
static guest_group_aarch64 *guest_getgrent(void) {
  LIBC_HOST_TLS_GUARD;
  struct group *host = getgrent();
  if (!host) return NULL;
  guest_group = (guest_group_aarch64){host->gr_name, host->gr_passwd,
                                      (uint32_t)host->gr_gid, 0, host->gr_mem};
  return &guest_group;
}
static int guest_putpwent(const guest_passwd_aarch64 *p, void *stream) {
  if (!p || !stream) { guest_errno = 22; return -1; }
  char line[4096];
  int n = snprintf(line, sizeof(line), "%s:%s:%u:%u:%s:%s:%s\n",
                   p->name ? p->name : "", p->password ? p->password : "",
                   (unsigned)p->uid, (unsigned)p->gid, p->gecos ? p->gecos : "",
                   p->home ? p->home : "", p->shell ? p->shell : "");
  if (n < 0 || (size_t)n >= sizeof(line)) { guest_errno = 34; return -1; }
  return guest_fputs(line, stream) < 0 ? -1 : 0;
}
typedef struct {
  char *name, *passwd;
  long lstchg, min, max, warn, inact, expire;
  unsigned long flag;
} guest_spwd_aarch64;
static void shadow_field(char *out, size_t cap, long v) {
  if (v < 0) out[0] = 0;
  else snprintf(out, cap, "%ld", v);
}
static int guest_putspent(const guest_spwd_aarch64 *p, void *stream) {
  if (!p || !stream) { guest_errno = 22; return -1; }
  char a[24], b[24], c[24], e[24], f[24], g[24], h[24];
  shadow_field(a, sizeof(a), p->lstchg);
  shadow_field(b, sizeof(b), p->min);
  shadow_field(c, sizeof(c), p->max);
  shadow_field(e, sizeof(e), p->warn);
  shadow_field(f, sizeof(f), p->inact);
  shadow_field(g, sizeof(g), p->expire);
  shadow_field(h, sizeof(h), (long)p->flag);
  char line[4096];
  int n = snprintf(line, sizeof(line), "%s:%s:%s:%s:%s:%s:%s:%s:%s\n",
                   p->name ? p->name : "", p->passwd ? p->passwd : "", a, b, c, e, f, g, h);
  if (n < 0 || (size_t)n >= sizeof(line)) { guest_errno = 34; return -1; }
  return guest_fputs(line, stream) < 0 ? -1 : 0;
}
static guest_spwd_aarch64 guest_spwd;
static char guest_spwd_buf[512];
static guest_spwd_aarch64 *guest_sgetspent(const char *s) {
  if (!s) { guest_errno = 22; return NULL; }
  size_t n = strlen(s);
  while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) n--;
  if (n >= sizeof(guest_spwd_buf)) { guest_errno = 34; return NULL; }
  memcpy(guest_spwd_buf, s, n);
  guest_spwd_buf[n] = 0;
  char *fields[9] = {0};
  int k = 0;
  fields[k++] = guest_spwd_buf;
  for (char *q = guest_spwd_buf; *q && k < 9; q++)
    if (*q == ':') { *q = 0; fields[k++] = q + 1; }
  guest_spwd.name = fields[0];
  guest_spwd.passwd = fields[1];
  long v[6];
  for (int i = 0; i < 6; i++)
    v[i] = fields[i + 2] && fields[i + 2][0] ? strtol(fields[i + 2], NULL, 10) : -1;
  guest_spwd.lstchg = v[0]; guest_spwd.min = v[1]; guest_spwd.max = v[2];
  guest_spwd.warn = v[3]; guest_spwd.inact = v[4]; guest_spwd.expire = v[5];
  guest_spwd.flag = fields[8] ? strtoul(fields[8], NULL, 10) : 0;
  return &guest_spwd;
}
static guest_spwd_aarch64 *guest_getspnam(const char *name) {
  if (!name) { guest_errno = 22; return NULL; }
  void *f = guest_fopen("/etc/shadow", "r");
  if (!f) return NULL;
  char line[512];
  guest_spwd_aarch64 *found = NULL;
  while (guest_fgets(line, sizeof(line), f)) {
    guest_spwd_aarch64 *sp = guest_sgetspent(line);
    if (sp && sp->name && !strcmp(sp->name, name)) { found = sp; break; }
  }
  guest_fclose(f);
  return found;
}
static size_t guest_wcsftime_l(uint32_t *s, size_t max, const uint32_t *fmt,
                               const struct tm *tm) {
  if (!s || !max || !fmt || !tm) return 0;
  char mbfmt[1024], mbout[1024];
  if (guest_wcstombs(mbfmt, fmt, sizeof(mbfmt)) == (size_t)-1) return 0;
  size_t n = strftime(mbout, sizeof(mbout), mbfmt, tm);
  if (!n) return 0;
  size_t w = guest_mbstowcs(s, mbout, max);
  return w == (size_t)-1 ? 0 : w;
}
static size_t guest_mbrlen(const char *s, size_t n, void *ps) {
  (void)ps;
  if (!s) return 0;
  unsigned char c = (unsigned char)s[0];
  size_t need = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3
                : (c & 0xf8) == 0xf0 ? 4 : 0;
  if (!need) return (size_t)-1;
  if (n < need) return (size_t)-2;
  for (size_t i = 1; i < need; i++)
    if (((unsigned char)s[i] & 0xc0) != 0x80) return (size_t)-1;
  return need;
}
static guest_passwd_aarch64 *guest_fgetpwent(void *stream) {
  static char line[4096];
  if (!guest_fgets(line, sizeof(line), stream)) return NULL;
  size_t l = strlen(line);
  while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
  char *f[7] = {0};
  int k = 0;
  f[k++] = line;
  for (char *q = line; *q && k < 7; q++)
    if (*q == ':') { *q = 0; f[k++] = q + 1; }
  guest_passwd = (guest_passwd_aarch64){
      f[0], f[1],
      (uint32_t)strtoul(f[2] ? f[2] : "0", NULL, 10),
      (uint32_t)strtoul(f[3] ? f[3] : "0", NULL, 10),
      f[4], f[5], f[6]};
  return &guest_passwd;
}
static int guest_putgrent(const guest_group_aarch64 *g, void *stream) {
  if (!g || !stream) { guest_errno = 22; return -1; }
  char line[8192];
  int n = snprintf(line, sizeof(line), "%s:%s:%u:", g->name ? g->name : "",
                   g->password ? g->password : "", (unsigned)g->gid);
  for (int i = 0; n > 0 && (size_t)n < sizeof(line) && g->members && g->members[i]; i++)
    n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%s", i ? "," : "",
                  g->members[i]);
  if (n < 0 || (size_t)n >= sizeof(line) - 1) { guest_errno = 34; return -1; }
  line[n++] = '\n';
  line[n] = 0;
  return guest_fputs(line, stream) < 0 ? -1 : 0;
}
static guest_group_aarch64 *guest_fgetgrent(void *stream) {
  static char line[8192];
  static char *members[64];
  if (!guest_fgets(line, sizeof(line), stream)) return NULL;
  size_t l = strlen(line);
  while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
  char *f[4] = {0};
  int k = 0;
  f[k++] = line;
  for (char *q = line; *q && k < 4; q++)
    if (*q == ':') { *q = 0; f[k++] = q + 1; }
  int nm = 0;
  if (k >= 4 && f[3])
    for (char *p = f[3]; *p && nm < 63;) {
      members[nm++] = p;
      char *comma = strchr(p, ',');
      if (!comma) break;
      *comma = 0;
      p = comma + 1;
    }
  members[nm] = 0;
  guest_group = (guest_group_aarch64){
      f[0], f[1],
      (uint32_t)strtoul(k >= 3 && f[2] ? f[2] : "0", NULL, 10), 0, members};
  return &guest_group;
}
static size_t guest_mbsnrtowcs(uint32_t *dst, const char **src, size_t nms,
                               size_t len, void *ps) {
  (void)ps;
  if (!src || !*src) return 0;
  const unsigned char *s = (const unsigned char *)*src;
  size_t produced = 0, consumed = 0;
  while (consumed < nms && s[consumed]) {
    unsigned char c = s[consumed];
    size_t need = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3
                  : (c & 0xf8) == 0xf0 ? 4 : 0;
    if (!need || consumed + need > nms) break;
    unsigned wc = need == 1 ? c : (unsigned)(c & (0x7fu >> need));
    size_t i;
    for (i = 1; i < need; i++) {
      if ((s[consumed + i] & 0xc0) != 0x80) break;
      wc = (wc << 6) | (unsigned)(s[consumed + i] & 0x3f);
    }
    if (i < need) break;
    if (dst) {
      if (produced >= len) break;
      dst[produced] = wc;
    }
    produced++;
    consumed += need;
  }
  if (dst)
    *src = s[consumed] ? (const char *)(s + consumed) : NULL;
  return produced;
}
static long guest_gethostbyaddr_r(const void *addr, unsigned len, int type,
                                  void *ret, char *buf, size_t buflen) {
  extern void *eom_cur_frame(void);
  uint64_t *fr = eom_cur_frame();
  void **result = fr ? (void **)fr[304 / 8] : NULL; /* x6 */
  int *h_err = fr ? (int *)fr[312 / 8] : NULL;      /* x7 */
  (void)buf; (void)buflen;
  if (result) *result = NULL;
  struct hostent *h = gethostbyaddr(addr, (socklen_t)len, type);
  if (!h) { if (h_err) *h_err = 1; return 1; }
  if (ret) memcpy(ret, h, sizeof(*h));
  if (result) *result = ret;
  return 0;
}
static long guest_gethostent_r(void *ret, char *buf, size_t buflen,
                                void **result, int *h_err) {
  (void)buf; (void)buflen;
  if (result) *result = NULL;
  struct hostent *h = gethostent();
  if (!h) { if (h_err) *h_err = 1; return 1; }
  if (ret) memcpy(ret, h, sizeof(*h));
  if (result) *result = ret;
  return 0;
}
static long guest_getprotobyname_r(const char *name, void *ret, char *buf,
                                   size_t buflen, void **result) {
  (void)buf; (void)buflen;
  if (result) *result = NULL;
  struct protoent *p = getprotobyname(name);
  if (!p) return 2;
  if (ret) memcpy(ret, p, sizeof(*p));
  if (result) *result = ret;
  return 0;
}
static long guest_gethostbyname_r(const char *name, void *ret, char *buf,
                                  size_t buflen) {
  extern void *eom_cur_frame(void);
  uint64_t *fr = eom_cur_frame();
  void **result = fr ? (void **)fr[304 / 8] : NULL;
  int *h_err = fr ? (int *)fr[312 / 8] : NULL;
  (void)buf; (void)buflen;
  if (result) *result = NULL;
  struct hostent *h = gethostbyname(name);
  if (!h) { if (h_err) *h_err = 1; return 1; }
  if (ret) memcpy(ret, h, sizeof(*h));
  if (result) *result = ret;
  return 0;
}
static size_t guest_wcsnrtombs(char *dst, const wchar_t **src, size_t nwc,
                               size_t len, void *ps) {
  (void)ps;
  if (!src || !*src) return 0;
  const wchar_t *s = *src;
  size_t produced = 0, consumed = 0;
  while (consumed < nwc && s[consumed]) {
    unsigned wc = (unsigned)s[consumed];
    unsigned char tmp[4];
    int n;
    if (wc < 0x80) { tmp[0] = (unsigned char)wc; n = 1; }
    else if (wc < 0x800) { tmp[0] = (unsigned char)(0xc0 | (wc >> 6)); tmp[1] = (unsigned char)(0x80 | (wc & 0x3f)); n = 2; }
    else if (wc < 0x10000) { tmp[0] = (unsigned char)(0xe0 | (wc >> 12)); tmp[1] = (unsigned char)(0x80 | ((wc >> 6) & 0x3f)); tmp[2] = (unsigned char)(0x80 | (wc & 0x3f)); n = 3; }
    else { tmp[0] = (unsigned char)(0xf0 | (wc >> 18)); tmp[1] = (unsigned char)(0x80 | ((wc >> 12) & 0x3f)); tmp[2] = (unsigned char)(0x80 | ((wc >> 6) & 0x3f)); tmp[3] = (unsigned char)(0x80 | (wc & 0x3f)); n = 4; }
    if (dst) {
      if (produced + (size_t)n > len) break;
      memcpy(dst + produced, tmp, (size_t)n);
    }
    produced += (size_t)n;
    consumed++;
  }
  if (dst)
    *src = s[consumed] ? s + consumed : NULL;
  else
    *src = s + consumed;
  return produced;
}

static long guest__obstack_printf_chk(eom_obstack *o, int flag, const char *fmt) {
  guest_variadic_regs regs;
  guest_va_list ap;
  if (!o || !fmt) return -1;
  if (guest_variadic_ap(3, &ap, &regs)) return -1;
  char msg[2048];
  int n = guest_vsnprintf_chk(msg, sizeof(msg), flag, SIZE_MAX, fmt, &ap);
  if (n < 0) return -1;
  if ((size_t)n >= sizeof(msg)) n = (int)sizeof(msg) - 1;
  obstack_append(o, msg, (size_t)n);
  return n;
}

static long guest_obstack_vprintf(eom_obstack *o, const char *fmt,
                                  guest_va_list *ap) {
  if (!o || !fmt || !ap) return -1;
  char msg[2048];
  int n = guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, fmt, ap);
  if (n < 0) return -1;
  if ((size_t)n >= sizeof(msg)) n = (int)sizeof(msg) - 1;
  obstack_append(o, msg, (size_t)n);
  return n;
}

/* ---- hsearch_r over the stub allocator ------------------------------- */
typedef struct { char *key; void *data; } guest_hsearch_entry;
typedef struct {
  size_t size, used;
  guest_hsearch_entry *slots;
} guest_hsearch_table;
static unsigned guest_hsearch_hash(const char *s) {
  unsigned h = 5381;
  while (*s) h = h * 33 + (unsigned char)*s++;
  return h;
}
static int guest_hcreate_r(size_t nel, void *htab) {
  if (!htab || nel > SIZE_MAX / 4) return 0;
  size_t size = 8;
  while (size < nel * 2 + 1) size <<= 1;
  guest_hsearch_table *t = eom_stub_malloc(sizeof(*t));
  if (!t) return 0;
  t->slots = eom_stub_calloc(size, sizeof(*t->slots));
  if (!t->slots) { eom_stub_free(t); return 0; }
  t->size = size;
  t->used = 0;
  *(void **)htab = t;
  return 1;
}
static int guest_hsearch_r(char *key, void *data, int action, void **retval,
                           void *htab) {
  guest_hsearch_table *t = htab ? *(guest_hsearch_table **)htab : NULL;
  if (retval) *retval = NULL;
  if (!t || !key) return 0;
  size_t i = guest_hsearch_hash(key) & (t->size - 1);
  for (size_t n = 0; n < t->size; n++, i = (i + 1) & (t->size - 1)) {
    guest_hsearch_entry *e = &t->slots[i];
    if (!e->key) {
      if (action == 0) return 0; /* FIND */
      size_t len = strlen(key) + 1;
      e->key = eom_stub_malloc(len);
      if (!e->key) return 0;
      memcpy(e->key, key, len);
      e->data = data;
      t->used++;
      if (retval) *retval = e;
      return 1;
    }
    if (!strcmp(e->key, key)) { if (retval) *retval = e; return 1; }
  }
  return 0;
}
static int guest_hdestroy_r(void *htab) {
  guest_hsearch_table *t = htab ? *(guest_hsearch_table **)htab : NULL;
  if (!t) return 0;
  for (size_t i = 0; i < t->size; i++)
    if (t->slots[i].key) eom_stub_free(t->slots[i].key);
  eom_stub_free(t->slots);
  eom_stub_free(t);
  *(void **)htab = NULL;
  return 1;
}

/* binary128 <-> binary64 conversions. Darwin's long double is binary64, so
 * long-double math the host cannot compute natively goes through double. */
static double eom_binary128_to_double(unsigned __int128 v) {
  uint64_t lo = (uint64_t)v, hi = (uint64_t)(v >> 64);
  uint64_t sign = hi >> 63, ex = (hi >> 48) & 0x7fff;
  uint64_t frac = hi & 0xffffffffffffULL;
  uint64_t out;
  if (ex == 0x7fff) {
    out = (sign << 63) | (0x7ffULL << 52) | ((frac || lo) ? (1ULL << 51) : 0);
  } else if (ex == 0) {
    /* |x| < 2^-16382: below the binary64 range. */
    out = sign << 63;
  } else {
    int de = (int)ex - 16383 + 1023;
    if (de >= 0x7ff)
      out = (sign << 63) | (0x7ffULL << 52);
    else if (de <= 0)
      out = sign << 63;
    else
      out = (sign << 63) | ((uint64_t)de << 52) | (frac << 4) | (lo >> 60);
  }
  double d;
  memcpy(&d, &out, sizeof d);
  return d;
}
static unsigned __int128 eom_double_to_binary128(double d) {
  uint64_t bits;
  memcpy(&bits, &d, sizeof bits);
  uint64_t sign = bits >> 63, ex = (bits >> 52) & 0x7ff;
  uint64_t m = bits & ((1ULL << 52) - 1);
  if (ex == 0x7ff) {
    uint64_t hi = (sign << 63) | (0x7fffULL << 48) | (m ? (1ULL << 47) : 0);
    return (unsigned __int128)hi << 64;
  }
  if (ex == 0)
    return (unsigned __int128)(sign << 63) << 64;
  unsigned qx = (unsigned)ex - 1023 + 16383;
  unsigned __int128 frac = (unsigned __int128)m << 60;
  uint64_t hi = (sign << 63) | ((uint64_t)qx << 48) | (uint64_t)(frac >> 64);
  return ((unsigned __int128)hi << 64) | (uint64_t)frac;
}

/* floor() for the guest's IEEE binary128 long double, bit-exact. */
static unsigned __int128 guest_floor_binary128(unsigned __int128 bits) {
  int sign = (int)(bits >> 127);
  int exp = (int)((bits >> 112) & 0x7fff);
  unsigned __int128 frac_mask = (((unsigned __int128)1) << 112) - 1;
  unsigned __int128 minus_one = ((unsigned __int128)0xbfff) << 112;
  if (exp == 0x7fff) return bits; /* infinity or NaN */
  if (exp == 0) /* zero or subnormal: |x| < 1 */
    return (bits & frac_mask) ? (sign ? minus_one : 0) : bits;
  if (exp < 16383) return sign ? minus_one : 0;
  int shift = exp - 16383; /* mantissa bits above the binary point */
  if (shift >= 112) return bits;
  int drop = 112 - shift; /* fractional mantissa bits */
  unsigned __int128 keep = ~((((unsigned __int128)1) << drop) - 1);
  unsigned __int128 frac = bits & ~keep;
  unsigned __int128 out = bits & keep;
  if (sign && frac) out += ((unsigned __int128)1) << drop;
  return out;
}

/* round-to-nearest-even (default mode) for IEEE binary128. */
static unsigned __int128 guest_rint_binary128(unsigned __int128 bits) {
  int sign = (int)(bits >> 127);
  int exp = (int)((bits >> 112) & 0x7fff);
  unsigned __int128 frac_mask = (((unsigned __int128)1) << 112) - 1;
  unsigned __int128 one = ((unsigned __int128)0x3fff) << 112;
  if (exp == 0x7fff || exp == 0) return bits;
  if (exp < 16382) return sign << 127;
  if (exp == 16382) { /* [0.5, 1) */
    unsigned __int128 m = bits & frac_mask;
    unsigned __int128 half = ((unsigned __int128)1) << 111;
    if (m > half) return (sign << 127) | one;
    return sign << 127; /* exactly 0.5 ties to even 0 */
  }
  int shift = exp - 16383;
  if (shift >= 112) return bits;
  int drop = 112 - shift;
  unsigned __int128 keep = ~((((unsigned __int128)1) << drop) - 1);
  unsigned __int128 frac = bits & ~keep;
  unsigned __int128 out = bits & keep;
  unsigned __int128 half = ((unsigned __int128)1) << (drop - 1);
  if (frac > half || (frac == half && (out & (((unsigned __int128)1) << drop))))
    out += ((unsigned __int128)1) << drop;
  return out;
}

static long math_dispatch(long a, long b, long c, long d, long e, long f,
                          long resume, uint64_t *frame) {
  (void)c;(void)d;(void)e;(void)f;(void)resume;
  double x = 0, y = 0, r = 0;
  if (frame) { memcpy(&x, &frame[0], sizeof x); memcpy(&y, &frame[1], sizeof y); }
  if (g_math_op == EOM_LC_ilogb || g_math_op == EOM_LC_ilogbf) {
    /* int result: the trampoline restores x0 from frame[520/8]. */
    int out;
    if (g_math_op == EOM_LC_ilogbf) {
      float v = 0;
      if (frame) memcpy(&v, &frame[0], sizeof v);
      out = ilogbf(v);
    } else {
      out = ilogb(x);
    }
    int64_t v64 = out;
    if (frame) memcpy(&frame[520 / 8], &v64, sizeof v64);
    return 0;
  }
  if (g_math_float) {
    /* float variants: arguments and result are the low 32 bits of q0/q1. */
    float fx = 0, fy = 0, fr = 0;
    if (frame) { memcpy(&fx, &frame[0], sizeof fx); memcpy(&fy, &frame[1], sizeof fy); }
    switch (g_math_op) {
    case EOM_LC_acosf: fr = acosf(fx); break;
    case EOM_LC_asinf: fr = asinf(fx); break;
    case EOM_LC_atanf: fr = atanf(fx); break;
    case EOM_LC_tanf: fr = tanf(fx); break;
    case EOM_LC_sinhf: fr = sinhf(fx); break;
    case EOM_LC_coshf: fr = coshf(fx); break;
    case EOM_LC_tanhf: fr = tanhf(fx); break;
    case EOM_LC_floorf: fr = floorf(fx); break;
    case EOM_LC_ceilf: fr = ceilf(fx); break;
    case EOM_LC_roundf: fr = roundf(fx); break;
    case EOM_LC_truncf: fr = truncf(fx); break;
    case EOM_LC_log10f: fr = log10f(fx); break;
    case EOM_LC_log2f: fr = log2f(fx); break;
    case EOM_LC_cbrtf: fr = cbrtf(fx); break;
    case EOM_LC_exp2f: fr = exp2f(fx); break;
    case EOM_LC_exp10f: fr = powf(10.0f, fx); break;
    case EOM_LC_expm1f: fr = expm1f(fx); break;
    case EOM_LC_log1pf: fr = log1pf(fx); break;
    case EOM_LC_acoshf: fr = acoshf(fx); break;
    case EOM_LC_asinhf: fr = asinhf(fx); break;
    case EOM_LC_atanhf: fr = atanhf(fx); break;
    case EOM_LC_fmodf: fr = fmodf(fx, fy); break;
    case EOM_LC_fminf: fr = fminf(fx, fy); break;
    case EOM_LC_fmaxf: fr = fmaxf(fx, fy); break;
    case EOM_LC_hypotf: fr = hypotf(fx, fy); break;
    case EOM_LC_copysignf: fr = copysignf(fx, fy); break;
    case EOM_LC_powf: fr = powf(fx, fy); break;
    case EOM_LC_atan2f: fr = atan2f(fx, fy); break;
    case EOM_LC_nanf: fr = nanf((const char *)(uintptr_t)a); break;
    case EOM_LC_erff: fr = erff(fx); break;
    case EOM_LC_erfcf: fr = erfcf(fx); break;
    case EOM_LC_nearbyintf: fr = nearbyintf(fx); break;
    case EOM_LC_nextafterf: fr = nextafterf(fx, fy); break;
    case EOM_LC_modff: {
      int e = 0;
      fr = modff(fx, &fy);
      (void)e;
      if (a) *(float *)(uintptr_t)a = fy;
      break;
    }
    case EOM_LC_cabsf: {
      float _Complex z;
      if (frame) memcpy(&z, &frame[0], sizeof z);
      else z = fx;
      fr = cabsf(z);
      break;
    }
    case EOM_LC_ldexpf: fr = ldexpf(fx, (int)a); break;
    case EOM_LC_frexpf: {
      int e = 0;
      fr = frexpf(fx, &e);
      if (a) *(int *)(uintptr_t)a = e;
      break;
    }
    case EOM_LC_logf: fr = logf(fx); break;
    case EOM_LC_expf: fr = expf(fx); break;
    case EOM_LC_sinf: fr = sinf(fx); break;
    case EOM_LC_cosf: fr = cosf(fx); break;
    case EOM_LC_sqrtf: fr = sqrtf(fx); break;

    case EOM_LC_sincosf: {
      float sf = sinf(fx), cf = cosf(fx);
      if (a) *(float *)(uintptr_t)a = sf;
      if (b) *(float *)(uintptr_t)b = cf;
      return 0;
    }
    default: break;
    }
    if (frame) memcpy(&frame[0], &fr, sizeof fr);
    return 0;
  }
  if (g_math_op == EOM_LC_lrint || g_math_op == EOM_LC_lround ||
      g_math_op == EOM_LC_llrint || g_math_op == EOM_LC_llround) {
    long v = g_math_op == EOM_LC_lrint ? lrint(x)
             : g_math_op == EOM_LC_lround ? lround(x)
             : g_math_op == EOM_LC_llrint ? (long)llrint(x) : (long)llround(x);
    uint64_t u = (uint64_t)v;
    if (frame) memcpy(&frame[520 / 8], &u, sizeof u);
    return 0;
  }
  if (g_math_op == EOM_LC___fpclassify || g_math_op == EOM_LC___fpclassifyf ||
      g_math_op == EOM_LC___signbit || g_math_op == EOM_LC___signbitf ||
      g_math_op == EOM_LC___isnan || g_math_op == EOM_LC___isnanf) {
    /* Classification returns int in w0: patch the x0 slot, not q0. */
    int isf = g_math_op == EOM_LC___fpclassifyf ||
              g_math_op == EOM_LC___signbitf || g_math_op == EOM_LC___isnanf;
    int out = 0;
    if (isf) {
      float v = 0;
      if (frame) memcpy(&v, &frame[0], sizeof v);
      if (g_math_op == EOM_LC___fpclassifyf) {
        int c = fpclassify(v);
        out = c == FP_NAN ? 0 : c == FP_INFINITE ? 1 : c == FP_ZERO ? 2
              : c == FP_SUBNORMAL ? 3 : 4;
      } else if (g_math_op == EOM_LC___signbitf) {
        out = signbit(v) != 0;
      } else {
        out = isnan(v) != 0;
      }
    } else {
      if (g_math_op == EOM_LC___fpclassify) {
        int c = fpclassify(x);
        out = c == FP_NAN ? 0 : c == FP_INFINITE ? 1 : c == FP_ZERO ? 2
              : c == FP_SUBNORMAL ? 3 : 4;
      } else if (g_math_op == EOM_LC___signbit) {
        out = signbit(x) != 0;
      } else {
        out = isnan(x) != 0;
      }
    }
    uint64_t v64 = (uint64_t)(int64_t)out;
    if (frame) memcpy(&frame[520 / 8], &v64, sizeof v64);
    return 0;
  }
  if (g_math_op == EOM_LC_powl) {
    /* binary128 operands in q0/q1; computed in double precision. */
    if (!frame) return 0;
    unsigned __int128 x, y;
    memcpy(&x, &frame[0], sizeof x);
    memcpy(&y, &frame[2], sizeof y);
    unsigned __int128 out =
        eom_double_to_binary128(pow(eom_binary128_to_double(x),
                                   eom_binary128_to_double(y)));
    memcpy(&frame[0], &out, sizeof out);
    return 0;
  }
  if (g_math_op == EOM_LC_ldexpl) {
    /* binary128 in q0: scale by 2^a through the exponent field. */
    if (!frame) return 0;
    uint64_t lo = frame[0], hi = frame[1];
    int e = (int)a;
    unsigned ex = (unsigned)((hi >> 48) & 0x7fff);
    if (ex != 0 && ex != 0x7fff) {
      long ne = (long)ex + e;
      if (ne >= 0x7fff)
        hi = (hi & 0x8000000000000000ULL) | (0x7fffULL << 48);
      else if (ne <= 0) {
        hi &= 0x8000000000000000ULL;
        lo = 0;
      } else
        hi = (hi & 0x8000ffffffffffffULL) | ((uint64_t)ne << 48);
    }
    frame[0] = lo;
    frame[1] = hi;
    return 0;
  }
  if (g_math_op == EOM_LC_strtof) {
    /* float return lives in s0: write 32 bits, not a double. */
    char *end = 0;
    float rf = strtof((const char *)(uintptr_t)a, &end);
    if (b) *(char **)(uintptr_t)b = end;
    uint32_t bits;
    memcpy(&bits, &rf, sizeof bits);
    if (frame) memcpy(&frame[0], &bits, sizeof bits);
    return 0;
  }
  switch (g_math_op) {
  case EOM_LC_sin: r = sin(x); break;
  case EOM_LC_j1: r = j1(x); break;
  case EOM_LC_cexp: {
    double complex w = cexp(x + I * y);
    if (frame) {
      double re = creal(w), im = cimag(w);
      memcpy(&frame[0], &re, sizeof re);
      memcpy(&frame[1], &im, sizeof im);
    }
    return 0;
  }
  case EOM_LC_cabs: r = cabs(x + I * y); break;
  case EOM_LC_cos: r = cos(x); break;
  case EOM_LC_exp: r = exp(x); break;
  case EOM_LC_log: r = log(x); break;
  case EOM_LC_log10: r = log10(x); break;
  case EOM_LC_pow: r = pow(x, y); break;
  case EOM_LC_atan2: r = atan2(x, y); break;
  case EOM_LC_atof: r = atof((const char *)(uintptr_t)a); break;
  case EOM_LC_ldexp: r = ldexp(x, (int)a); break;
  case EOM_LC_modf: r = modf(x, (double *)(uintptr_t)a); break;
  case EOM_LC_acos: r = acos(x); break;
  case EOM_LC_asin: r = asin(x); break;
  case EOM_LC_atan: r = atan(x); break;
  case EOM_LC_tan: r = tan(x); break;
  case EOM_LC_sinh: r = sinh(x); break;
  case EOM_LC_cosh: r = cosh(x); break;
  case EOM_LC_tanh: r = tanh(x); break;
  case EOM_LC_floor: r = floor(x); break;
  case EOM_LC_ceil: r = ceil(x); break;
  case EOM_LC_round: r = round(x); break;
  case EOM_LC_trunc: r = trunc(x); break;
  case EOM_LC_nearbyint: r = nearbyint(x); break;
  case EOM_LC_rint: r = rint(x); break;
    case EOM_LC_log2: r = log2(x); break;
  case EOM_LC_cbrt: r = cbrt(x); break;
  case EOM_LC_erf: r = erf(x); break;
  case EOM_LC_erfc: r = erfc(x); break;
  case EOM_LC_tgamma: r = tgamma(x); break;
  case EOM_LC_lgamma: r = lgamma(x); break;
  case EOM_LC_fmod: r = fmod(x, y); break;
  case EOM_LC_hypot: r = hypot(x, y); break;
  case EOM_LC_copysign: r = copysign(x, y); break;
  case EOM_LC_remainder: r = remainder(x, y); break;
  case EOM_LC_nan: r = nan((const char *)(uintptr_t)a); break;
  case EOM_LC_acosh: r = acosh(x); break;
  case EOM_LC_asinh: r = asinh(x); break;
  case EOM_LC_atanh: r = atanh(x); break;
  case EOM_LC_exp2: r = exp2(x); break;
  case EOM_LC_exp10: r = pow(10.0, x); break;
  case EOM_LC_expm1: r = expm1(x); break;
  case EOM_LC_log1p: r = log1p(x); break;
  case EOM_LC_difftime: r = difftime((time_t)a, (time_t)b); break;
  case EOM_LC_logb: r = logb(x); break;
  case EOM_LC_scalbn: r = scalbn(x, (int)a); break;
  case EOM_LC_nextafter: r = nextafter(x, y); break;
  case EOM_LC_fmax: r = fmax(x, y); break;
  case EOM_LC_fmin: r = fmin(x, y); break;
  case EOM_LC_ilogb:
    if (frame) {
      uint64_t v = (uint64_t)(int64_t)ilogb(x);
      memcpy(&frame[520 / 8], &v, 8); /* integer return lives in x0 */
    }
    return 0;
  case EOM_LC_fabs: r = fabs(x); break;
  case EOM_LC_sincos: {
    double sv = sin(x), cv = cos(x);
    if (a) *(double *)(uintptr_t)a = sv;
    if (b) *(double *)(uintptr_t)b = cv;
    return 0;
  }
  default: break;
  }
  if (frame) memcpy(&frame[0], &r, sizeof r);
  return 0;
}
static struct { void *stream; int pid; } g_popen_slots[16];
static void popen_remember(void *stream, int pid) {
  for (int i = 0; i < 16; i++)
    if (!g_popen_slots[i].stream) { g_popen_slots[i].stream = stream; g_popen_slots[i].pid = pid; return; }
}
static int popen_take(void *stream) {
  for (int i = 0; i < 16; i++)
    if (g_popen_slots[i].stream == stream) {
      int pid = g_popen_slots[i].pid;
      g_popen_slots[i].stream = 0;
      g_popen_slots[i].pid = 0;
      return pid;
    }
  return -1;
}
/* Recent-call ring for diagnosing guest aborts. */
#define EOM_LC_LOG 64
static _Thread_local struct { unsigned id; long a, b; } g_lc_log[EOM_LC_LOG];
static _Thread_local unsigned g_lc_log_pos, g_lc_log_total;
static void lc_log_record(unsigned id, long a, long b) {
  g_lc_log[g_lc_log_pos].id = id;
  g_lc_log[g_lc_log_pos].a = a;
  g_lc_log[g_lc_log_pos].b = b;
  g_lc_log_pos = (g_lc_log_pos + 1) % EOM_LC_LOG;
  if (g_lc_log_total < EOM_LC_LOG)
    g_lc_log_total++;
}
static void lc_log_dump(void) {
  fprintf(stderr, "[-] libc stub: last %u calls (oldest first):\n", g_lc_log_total);
  unsigned start = (g_lc_log_pos + EOM_LC_LOG - g_lc_log_total) % EOM_LC_LOG;
  for (unsigned k = 0; k < g_lc_log_total; k++) {
    unsigned i = (start + k) % EOM_LC_LOG;
    fprintf(stderr, "    %s(%#lx, %#lx)\n",
            g_lc_log[i].id < EOM_LC_COUNT ? names[g_lc_log[i].id] : "?",
            g_lc_log[i].a, g_lc_log[i].b);
  }
}
typedef struct {
  uint64_t dlpi_addr;
  const char *dlpi_name;
  const void *dlpi_phdr;
  uint16_t dlpi_phnum, pad;
  uint64_t dlpi_adds, dlpi_subs, dlpi_tls_modid;
  void *dlpi_tls_data;
} guest_phdr_info;
/* Read-only dump of what the unwinder receives (GLPROCDBG). */
static void phdr_dump(const char *name, uint64_t addr, const void *phdr, unsigned num) {
  if (!getenv("GLPROCDBG") || !phdr)
    return;
  fprintf(stderr, "[PHDR] %s addr=%#llx n=%u\n", name ? name : "?", (unsigned long long)addr, num);
  for (unsigned i = 0; i < num; i++) {
    const unsigned char *e = (const unsigned char *)phdr + (size_t)i * 56;
    uint32_t type = 0;
    uint64_t vaddr = 0, memsz = 0;
    memcpy(&type, e, 4);
    memcpy(&vaddr, e + 16, 8);
    memcpy(&memsz, e + 40, 8);
    if (type != 1 || !memsz)
      continue;
    fprintf(stderr, "[PHDR]   [%#llx,%#llx)\n",
            (unsigned long long)(addr + vaddr),
            (unsigned long long)(addr + vaddr + memsz));
  }
}

/* The C++ unwinder walks loaded objects through this to find FDEs. */
static int guest_dl_iterate_phdr(int (*cb)(guest_phdr_info *, size_t, void *),
                                void *data) {
  extern const void *eom_main_phdr(unsigned *num, uintptr_t *addr);
  extern int elf_dyn_object_count(void);
  extern int elf_dyn_object(int idx, uintptr_t *addr, const char **name,
                            const void **phdr, unsigned *phnum);
  if (!cb) return 0;
  guest_phdr_info info;
  unsigned num = 0;
  uintptr_t addr = 0;
  const void *ph = eom_main_phdr(&num, &addr);
  if (ph) {
    memset(&info, 0, sizeof info);
    info.dlpi_addr = addr;
    info.dlpi_name = "";
    info.dlpi_phdr = ph;
    info.dlpi_phnum = (uint16_t)num;
    phdr_dump("(main)", addr, ph, num);
    int rc = cb(&info, sizeof info, data);
    if (rc) return rc;
  }
  int objects = elf_dyn_object_count();
  if (getenv("GLPROCDBG"))
    fprintf(stderr, "[DLITER] enter objects=%d\n", objects);
  for (int i = 0; i < objects; i++) {
    uintptr_t a2 = 0;
    const char *name = 0;
    const void *p2 = 0;
    unsigned n2 = 0;
    if (elf_dyn_object(i, &a2, &name, &p2, &n2)) continue;
    memset(&info, 0, sizeof info);
    info.dlpi_addr = a2;
    info.dlpi_name = name;
    info.dlpi_phdr = p2;
    info.dlpi_phnum = (uint16_t)n2;
    phdr_dump(name, a2, p2, n2);
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[DLITER] %d/%d %s addr=%#lx phnum=%u\n", i, objects,
              name ? name : "?", (unsigned long)a2, n2);
    int rc = cb(&info, sizeof info, data);
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[DLITER] %d returned %d\n", i, rc);
    if (rc) return rc;
  }
  return 0;
}

/* Linux passes a bitmask of LC_* categories. The guest ABI expects a glibc
 * __locale_struct, so keep handles in that layout and only borrow the host
 * for the name lookup. */
static guest_locale *guest_locale_handle(void *p) {
  guest_locale *l = (guest_locale *)p;
  return l && l->magic == GUEST_LOCALE_MAGIC ? l : NULL;
}

static guest_locale *guest_locale_new(const char *name) {
  guest_locale *l = (guest_locale *)calloc(1, sizeof(*l));
  if (!l) return NULL;
  l->magic = GUEST_LOCALE_MAGIC;
  l->refs = 1;
  l->ctype_b = guest_ctype_b_pointer;
  l->ctype_tolower = guest_ctype_tolower_pointer;
  l->ctype_toupper = guest_ctype_toupper_pointer;
  l->owned_name = strdup(name && *name ? name : "C");
  for (int i = 0; i < 13; i++) l->names[i] = l->owned_name ? l->owned_name : "C";
  return l;
}

static void *guest_newlocale(int mask, const char *name, void *base) {
  (void)mask;
  guest_locale *old = guest_locale_handle(base);
  if (!name) {
    if (!old) { guest_errno = 22; /* EINVAL */ return NULL; }
    name = old->names[0];
  }
  guest_locale *l = guest_locale_new(name);
  if (!l) return NULL;
  if (old) memcpy(l->locales, old->locales, sizeof(l->locales));
  return l;
}

static void *guest_duplocale(void *p) {
  if (p == (void *)-1) return guest_locale_new("C");
  guest_locale *src = guest_locale_handle(p);
  if (!src) return NULL;
  guest_locale *l = guest_locale_new(src->names[0]);
  if (!l) return NULL;
  memcpy(l->locales, src->locales, sizeof(l->locales));
  return l;
}

static void guest_freelocale(void *p) {
  guest_locale *l = guest_locale_handle(p);
  if (!l) return;
  if (--l->refs <= 0) { free(l->owned_name); free(l); }
}

static void *guest_uselocale(void *p) {
  guest_locale *old = guest_current_locale;
  if (p) {
    if (p == (void *)-1) guest_current_locale = NULL;
    else {
      guest_locale *l = guest_locale_handle(p);
      if (!l) return (void *)-1;
      guest_current_locale = l;
    }
  }
  return old ? (void *)old : (void *)-1;
}

/* ---- POSIX entry points exercised by real-world guests ---------------- */

/* glibc posix_spawnattr_t layout (see guest_spawnattr_init): sched_param at
 * 264, policy at 268. The stub's spawn ignores scheduling, but the setters
 * must validate and store like glibc so callers can round-trip them. */
static int guest_spawnattr_setschedpolicy(void *attr, int policy) {
  if (!attr) return 22;
  if (policy != 0 && policy != 1 && policy != 2) return 22;
  *(int *)((char *)attr + 268) = policy;
  return 0;
}
static int guest_spawnattr_setschedparam(void *attr, const void *param) {
  if (!attr || !param) return 22;
  *(int *)((char *)attr + 264) = *(const int *)param;
  return 0;
}
static int guest_fexecve(int fd, char *const argv[], char *const envp[]) {
  LIBC_HOST_TLS_GUARD;
  char path[PATH_MAX];
  if (fd < 0 || fcntl(fd, F_GETPATH, path) < 0) { guest_errno = 9; return -1; }
  return (int)result(hook_execve(path, (const char **)argv,
                                 (const char **)envp));
}
static int guest_sigwaitinfo(const void *set, void *info) {
  if (!set) { guest_errno = 22; return -1; }
  const uint64_t *mask = (const uint64_t *)set;
  sigset_t host;
  sigemptyset(&host);
  for (int s = 1; s < 32; s++)
    if (mask[(s - 1) / 64] & (UINT64_C(1) << ((s - 1) % 64)))
      sigaddset(&host, s);
  int sig = 0, rc = sigwait(&host, &sig);
  if (rc) { guest_errno = rc; return -1; }
  if (info) {
    memset(info, 0, 128); /* Linux siginfo_t */
    ((int *)info)[0] = sig;
    ((int *)info)[2] = 0; /* SI_USER */
  }
  return sig;
}
static int guest_login_tty(int fd) {
  LIBC_HOST_TLS_GUARD;
  if (fd < 0) { guest_errno = 9; return -1; }
  if (setsid() < 0) return -1;
  ioctl(fd, TIOCSCTTY, 0);
  hook_dup2(fd, 0); hook_dup2(fd, 1); hook_dup2(fd, 2);
  if (fd > 2) hook_close_fd(fd);
  return 0;
}
static int guest_sched_setparam(int pid, const void *param) {
  if (!param) { guest_errno = 22; return -1; }
  if (pid != 0 && pid != getpid()) { guest_errno = 3; return -1; }
  return 0; /* Darwin has no Linux priority model; accept the request. */
}
static int guest_sched_rr_get_interval(int pid, struct timespec *ts) {
  if (!ts) { guest_errno = 14; return -1; }
  if (pid != 0 && pid != getpid()) { guest_errno = 3; return -1; }
  ts->tv_sec = 0;
  ts->tv_nsec = 100000000; /* Linux sched_rr_timeslice_ms default */
  return 0;
}
static int guest_pthread_attr_setscope(void *attr, int scope) {
  (void)attr;
  return scope == 0 /* PTHREAD_SCOPE_SYSTEM (musl) */ ? 0 : 22;
}
static int guest_flt_rounds(void) {
  switch (fegetround()) {
  case FE_TONEAREST: return 1;
  case FE_UPWARD: return 2;
  case FE_DOWNWARD: return 3;
  case FE_TOWARDZERO: return 0;
  default: return -1;
  }
}

static long dispatch(unsigned id, long a, long b, long c, long d, long e,
                      long f);

/* PATH search shared by execvp/execvpe; envp supplies PATH. */
static long guest_exec_search(const char *file, long argv, long envp) {
  if (!file) { guest_errno = 22; return -1; }
  if (strchr(file, '/'))
    return dispatch(EOM_LC_execve, (long)(uintptr_t)file, argv, envp, 0, 0, 0);
  const char *path = 0;
  for (char **e = (char **)(uintptr_t)envp; e && *e; e++)
    if (!strncmp(*e, "PATH=", 5)) { path = *e + 5; break; }
  if (!path) path = "/usr/local/bin:/usr/bin:/bin";
  size_t need = strlen(path) + strlen(file) + 3;
  char *buf = eom_stub_malloc(need);
  if (!buf) { guest_errno = 12; return -1; }
  long r = -1;
  const char *q = path;
  for (;;) {
    const char *end = strchr(q, ':');
    size_t n = end ? (size_t)(end - q) : strlen(q);
    if (n) {
      memcpy(buf, q, n);
      buf[n] = '/';
      memcpy(buf + n + 1, file, strlen(file) + 1);
    } else {
      memcpy(buf, file, strlen(file) + 1);
    }
    r = dispatch(EOM_LC_execve, (long)(uintptr_t)buf, argv, envp, 0, 0, 0);
    if (guest_errno != 2 && guest_errno != 20) break; /* ENOENT/ENOTDIR */
    if (!end || !end[1]) break;
    q = end + 1;
  }
  eom_stub_free(buf);
  return r;
}

static long dispatch(unsigned id, long a, long b, long c, long d, long e, long f) {
  if (getenv("GLPROCDBG") && id < EOM_LC_COUNT)
    fprintf(stderr, "[DISP] pid=%d %s\n", getpid(), names[id]);
  /* Direct guest libc calls bypass syscall trampolines; keep Darwin libc and
   * allocator calls on the host TLS even when dispatch was entered with guest TP. */
  LIBC_HOST_TLS_GUARD;
  switch (id) {
  case EOM_LC_syscall: {
#if defined(__aarch64__) || defined(__arm64__)
    extern void *eom_cur_frame(void);
    uint8_t *frame=eom_cur_frame();
    if(!frame){guest_errno=38;return -1;}
    uint64_t arg[6];
    for(unsigned i=0;i<6;i++) {
      size_t offset=i?264+i*8:256; /* x1 is isolated; x2..x7 start at 272 */
      memcpy(&arg[i],frame+offset,sizeof(arg[i]));
    }
    long rc;
    switch(a) {
    case 56: rc=hook_openat((int)arg[0],(const char *)(uintptr_t)arg[1],
                            (int)arg[2],(int)arg[3]);break;
    case 57: rc=hook_close_fd((int)arg[0]);break;
    case 63: rc=hook_read_g((int)arg[0],(void *)(uintptr_t)arg[1],
                            (size_t)arg[2]);break;
    case 64: rc=hook_write_g((int)arg[0],(const void *)(uintptr_t)arg[1],
                             (size_t)arg[2]);break;
    case 113: rc=hook_clock_gettime((int)arg[0],
                                    (struct timespec *)(uintptr_t)arg[1]);break;
    case 124: rc=hook_sched_yield();break;
    case 123: rc=hook_sched_getaffinity((int)arg[0],(size_t)arg[1],
                                       (void *)(uintptr_t)arg[2]);break;
    case 160: rc=hook_uname((void *)(uintptr_t)arg[0]);break;
    case 172: rc=hook_getpid();break;
    case 174: rc=hook_getuid();break;
    case 175: rc=hook_geteuid();break;
    case 176: rc=hook_getgid();break;
    case 177: rc=hook_getegid();break;
    case 178: rc=hook_gettid();break;
    case 222: {
      void *mapped=hook_mmap2((void *)(uintptr_t)arg[0],(size_t)arg[1],
                              (int)arg[2],(int)arg[3],(int)arg[4],
                              (off_t)arg[5]);
      rc=(long)(intptr_t)mapped;
      break;
    }
    case 278: rc=hook_getrandom((void *)(uintptr_t)arg[0],(size_t)arg[1],
                                (unsigned int)arg[2]);break;
    default: rc=-38;break;
    }
    return result(rc);
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC___isoc99_sscanf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) { guest_errno = 38; return -1; }
    return guest_vsscanf((const char *)a, (const char *)b, &ap);
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC___fprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_FILE *stream=guest_file_get((void *)(uintptr_t)a);
    if(!stream)return -1;
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) { guest_errno = 38; return -1; }
    size_t capacity=65536;
    char *buffer=eom_stub_malloc(capacity);
    if(!buffer){guest_errno=12;return -1;}
    int length=guest_vsnprintf_chk(buffer,capacity,0,SIZE_MAX,
                                   (const char *)c,&ap);
    if(length<0){eom_stub_free(buffer);return -1;}
    size_t written=0,limit=(size_t)length<capacity?(size_t)length:capacity-1;
    while(written<limit){
      long n=hook_write_g(stream->fd,buffer+written,limit-written);
      if(n<=0){eom_stub_free(buffer);return result(n<0?n:-5);}
      written+=(size_t)n;
    }
    eom_stub_free(buffer);
    return length;
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC___vasprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    char **output_ptr=(char **)(uintptr_t)a;
    const guest_va_list *guest_ap=
        (const guest_va_list *)(uintptr_t)d;
    if(!output_ptr||!guest_ap){guest_errno=22;return -1;}
    *output_ptr=NULL;
    guest_va_list ap;
    memcpy(&ap,guest_ap,sizeof(ap));
    int required=guest_vsnprintf_chk(NULL,0,(int)b,SIZE_MAX,
                                     (const char *)c,&ap);
    if(required<0)return -1;
    if((size_t)required==SIZE_MAX){guest_errno=75;return -1;}
    char *buffer=eom_stub_malloc((size_t)required+1);
    if(!buffer){guest_errno=12;return -1;}
    memcpy(&ap,guest_ap,sizeof(ap));
    int written=guest_vsnprintf_chk(buffer,(size_t)required+1,(int)b,
                                    (size_t)required+1,(const char *)c,&ap);
    if(written<0){eom_stub_free(buffer);return -1;}
    *output_ptr=buffer;
    return written;
#else
    (void)a;(void)b;(void)c;guest_errno=38;return -1;
#endif
  }
  case EOM_LC___sprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    if(!a){guest_errno=22;return -1;}
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(4, &ap, &regs)) { guest_errno = 38; return -1; }
    size_t bound=(size_t)c;
    size_t capacity=bound==SIZE_MAX?SIZE_MAX:bound;
    int length=guest_vsnprintf_chk((char *)(uintptr_t)a,capacity,(int)b,
                                   bound,(const char *)d,&ap);
    if(length<0)return -1;
    if(bound!=SIZE_MAX&&(size_t)length>=bound){guest_errno=75;return -1;}
    return length;
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC___snprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(5, &ap, &regs)) { guest_errno = 38; return -1; }
    return guest_vsnprintf_chk((char *)(uintptr_t)a,(size_t)b,(int)c,
                               (size_t)d,(const char *)e,&ap);
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC_vsprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    if (!c) { guest_errno = 22; return -1; }
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)c, sizeof(ap));
    return guest_vsnprintf_chk((char *)(uintptr_t)a, SIZE_MAX, 0, SIZE_MAX,
                               (const char *)(uintptr_t)b, &ap);
#else
    guest_errno = 38;
    return -1;
#endif
  }
  case EOM_LC_vsnprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    if (!d) { guest_errno = 22; return -1; }
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)d, sizeof(ap));
    return guest_vsnprintf_chk((char *)(uintptr_t)a, (size_t)b, 0, SIZE_MAX,
                               (const char *)(uintptr_t)c, &ap);
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_vfprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    if (!c) { guest_errno = 22; return -1; }
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)c, sizeof(ap));
    return guest_vfprintf_chk((void *)(uintptr_t)a, 0,
                              (const char *)(uintptr_t)b, &ap);
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_vprintf:
    return dispatch(EOM_LC_vfprintf, (long)(uintptr_t)guest_stdout, a, b, 0, 0, 0);
  case EOM_LC_vasprintf:
    return dispatch(EOM_LC___vasprintf_chk, a, 0, b, c, 0, 0);
  case EOM_LC_sscanf:
    return dispatch(EOM_LC___isoc99_sscanf, a, b, c, d, e, f);
  case EOM_LC_snprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) { guest_errno = 38; return -1; }
    return guest_vsnprintf_chk((char *)(uintptr_t)a, (size_t)b, 0, SIZE_MAX,
                               (const char *)(uintptr_t)c, &ap);
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_sprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) { guest_errno = 38; return -1; }
    return guest_vsnprintf_chk((char *)(uintptr_t)a, SIZE_MAX, 0, SIZE_MAX,
                               (const char *)(uintptr_t)b, &ap);
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_fprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) { guest_errno = 38; return -1; }
    return guest_vfprintf_chk((void *)(uintptr_t)a, 0,
                              (const char *)(uintptr_t)b, &ap);
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_dprintf: {
#if defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__)
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) { guest_errno = 38; return -1; }
    const char *format = (const char *)(uintptr_t)b;
    int required = guest_vsnprintf_chk(NULL, 0, 0, SIZE_MAX, format, &ap);
    if (required < 0) return -1;
    if ((size_t)required == SIZE_MAX) { guest_errno = 75; return -1; }
    char *buffer = eom_stub_malloc((size_t)required + 1);
    if (!buffer) { guest_errno = 12; return -1; }
    if (guest_variadic_ap(2, &ap, &regs)) { eom_stub_free(buffer); return -1; }
    int produced = guest_vsnprintf_chk(buffer, (size_t)required + 1, 0,
                                      (size_t)required + 1, format, &ap);
    if (produced < 0) { eom_stub_free(buffer); return -1; }
    size_t done = 0;
    while (done < (size_t)produced) {
      long n = hook_write_g((int)a, buffer + done, (size_t)produced - done);
      if (n <= 0) { eom_stub_free(buffer); return result(n < 0 ? n : -5); }
      done += (size_t)n;
    }
    eom_stub_free(buffer);
    return produced;
#else
    guest_errno = 38; return -1;
#endif
  }
  case EOM_LC_perror: {
    int saved = guest_errno;
    const char *msg = strerror(saved);
    char line[512];
    int n = snprintf(line, sizeof line, "%s%s%s\n", a ? (const char *)(uintptr_t)a : "",
                     a ? ": " : "", msg ? msg : "unknown error");
    if (n > 0) output(line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
    return 0;
  }
  case EOM_LC_setbuf:
    return 0;
  case EOM_LC_puts: {
    if (output((const char *)a, strlen((const char *)a)) < 0 || output("\n", 1) < 0) return -1;
    return 0;
  }
  case EOM_LC_putchar: { char ch = (char)a; return output(&ch, 1) < 0 ? -1 : (unsigned char)ch; }
  case EOM_LC_printf: return format((const char *)a, (long[]){b,c,d,e,f}, 5);
  case EOM_LC___printf_chk: {
    long r = format((const char *)b, (long[]){c, d, e, f}, 4);
    if (r < 0 && getenv("GLPROCDBG"))
      fprintf(stderr, "[PRINTF-FAIL] fmt='%s' errno=%d\n", (const char *)b, guest_errno);
    return r;
  }
  case EOM_LC_read: return result(hook_read_g((int)a, (void *)b, (size_t)c));
  case EOM_LC_write: return result(hook_write_g((int)a, (const void *)b, (size_t)c));
  case EOM_LC_open: case EOM_LC_open64: return result(hook_openat(-100,(const char *)a,(int)b,(int)c));
  case EOM_LC_close: return result(hook_close_fd((int)a));
  case EOM_LC_lseek: case EOM_LC_lseek64: return result(hook_lseek((int)a,b,(int)c));
  case EOM_LC_access: return result(hook_faccessat(-100,(const char *)a,(int)b,0));
  case EOM_LC_euidaccess: return result(hook_faccessat(-100,(const char *)a,(int)b,0x200));
  case EOM_LC_setgrent: setgrent(); return 0;
  case EOM_LC_endgrent: endgrent(); return 0;
  case EOM_LC_getgrent: return (long)guest_getgrent();
  case EOM_LC_endpwent: case EOM_LC_setpwent: return 0;
  case EOM_LC_putpwent: return guest_putpwent((const guest_passwd_aarch64 *)a, (void *)b);
  case EOM_LC_putspent: return guest_putspent((const guest_spwd_aarch64 *)a, (void *)b);
  case EOM_LC_sgetspent: return (long)guest_sgetspent((const char *)a);
  case EOM_LC_fgetspent: {
    char line[4096];
    if (!guest_fgets(line, sizeof(line), (void *)a)) return 0;
    return (long)guest_sgetspent(line);
  }
  case EOM_LC_endspent: case EOM_LC_setspent: return 0;
  case EOM_LC___strxfrm_l:
    return (long)strxfrm((char *)a, (const char *)b, (size_t)c);
  case EOM_LC_fgetpwent: return (long)guest_fgetpwent((void *)a);
  case EOM_LC_putgrent: return guest_putgrent((const guest_group_aarch64 *)a, (void *)b);
  case EOM_LC_wcsrtombs:
    return (long)guest_wcsnrtombs((char *)a, (const wchar_t **)b, SIZE_MAX,
                                  (size_t)c, (void *)d);
  case EOM_LC_getspnam: return (long)guest_getspnam((const char *)a);
  case EOM_LC___wcsftime_l:
    return (long)guest_wcsftime_l((uint32_t *)a, (size_t)b, (const uint32_t *)c,
                                  (const struct tm *)d);
  case EOM_LC___mbrlen: return (long)guest_mbrlen((const char *)a, (size_t)b, (void *)c);
  case EOM_LC_getpass: return (long)getpass((const char *)a);
  case EOM_LC___iswctype_l:
    return iswctype((wint_t)a, (wctype_t)b);
  case EOM_LC_fgetgrent: return (long)guest_fgetgrent((void *)a);
  case EOM_LC_mbsnrtowcs:
    return (long)guest_mbsnrtowcs((uint32_t *)a, (const char **)b, (size_t)c,
                                  (size_t)d, (void *)e);
  case EOM_LC_gethostbyaddr_r:
    return guest_gethostbyaddr_r((const void *)a, (unsigned)b, (int)c, (void *)d,
                                 (char *)e, (size_t)f);
  case EOM_LC_gethostbyname_r:
    return guest_gethostbyname_r((const char *)a, (void *)b, (char *)c, (size_t)d);
  case EOM_LC_wcsnrtombs:
    return (long)guest_wcsnrtombs((char *)a, (const wchar_t **)b, (size_t)c,
                                  (size_t)d, (void *)e);
  case EOM_LC_lckpwdf: case EOM_LC_ulckpwdf: return 0;
  case EOM_LC_nice: return nice((int)a);
  case EOM_LC_getxattr: case EOM_LC_lgetxattr: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    if (!p) return -1;
    return result(getxattr(p, (const char *)b, (void *)c, (size_t)d, 0,
                            id == EOM_LC_lgetxattr ? XATTR_NOFOLLOW : 0));
  }
  case EOM_LC_fgetxattr:
    return result(fgetxattr((int)a, (const char *)b, (void *)c, (size_t)d, 0, 0));
  case EOM_LC_setxattr: case EOM_LC_lsetxattr: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    if (!p) return -1;
    int opts = (e & 1 ? XATTR_CREATE : 0) | (e & 2 ? XATTR_REPLACE : 0) |
               (id == EOM_LC_lsetxattr ? XATTR_NOFOLLOW : 0);
    return result(setxattr(p, (const char *)b, (const void *)c, (size_t)d, 0, opts));
  }
  case EOM_LC_fsetxattr:
    return result(fsetxattr((int)a, (const char *)b, (const void *)c, (size_t)d, 0,
                            (e & 1 ? XATTR_CREATE : 0) | (e & 2 ? XATTR_REPLACE : 0)));
  case EOM_LC_listxattr: case EOM_LC_llistxattr: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    if (!p) return -1;
    return result(listxattr(p, (char *)b, (size_t)c,
                            id == EOM_LC_llistxattr ? XATTR_NOFOLLOW : 0));
  }
  case EOM_LC_flistxattr:
    return result(flistxattr((int)a, (char *)b, (size_t)c, 0));
  case EOM_LC_removexattr: case EOM_LC_lremovexattr: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    if (!p) return -1;
    return result(removexattr(p, (const char *)b,
                              id == EOM_LC_lremovexattr ? XATTR_NOFOLLOW : 0));
  }
  case EOM_LC_fremovexattr:
    return result(fremovexattr((int)a, (const char *)b, 0));
  case EOM_LC_iswctype: return iswctype((wint_t)a, (wctype_t)b);
  case EOM_LC_getloadavg: return getloadavg((double *)a, (int)b);
  case EOM_LC_sched_get_priority_max: return sched_get_priority_max((int)a);
  case EOM_LC_sched_get_priority_min: return sched_get_priority_min((int)a);
  case EOM_LC___register_atfork:
    return pthread_atfork((void (*)(void))(uintptr_t)a, (void (*)(void))(uintptr_t)b,
                          (void (*)(void))(uintptr_t)c);
  case EOM_LC___sched_cpualloc: {
    size_t bits = (size_t)a;
    return (long)calloc(1, ((bits + 63) / 64) * 8);
  }
  case EOM_LC_pathconf: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    return p ? result(pathconf(p, (int)b)) : -1;
  }
  case EOM_LC___xpg_strerror_r:
    return strerror_r((int)a, (char *)b, (size_t)c);
  case EOM_LC_utmpxname: return 0;
  case EOM_LC_putwchar: return putwchar((wchar_t)a);
  case EOM_LC_fputwc: return guest_fputwc((int)a, (void *)(uintptr_t)b);
  case EOM_LC_putwc: return guest_fputwc((int)a, (void *)(uintptr_t)b);
  case EOM_LC_twalk:
    twalk((const void *)a, (void (*)(const void *, VISIT, int))(uintptr_t)b);
    return 0;
  case EOM_LC___fdelt_chk: return (long)((unsigned long)a / 64);
  case EOM_LC___explicit_bzero_chk:
    memset((void *)a, 0, (size_t)b);
    return a;
  case EOM_LC_canonicalize_file_name: return (long)guest_realpath((const char *)a, 0);
  case EOM_LC_fchmodat: return result(hook_fchmodat((int)a, (const char *)b, (int)c, (int)d));
  case EOM_LC_fchownat:
    return result(hook_fchownat((int)a, (const char *)b, (int)c, (int)d, (int)e));
  case EOM_LC_futimesat: {
    const struct timeval *tv = (const struct timeval *)c;
    if (!b)
      return result(futimes((int)a, tv));
    struct timespec ts[2];
    if (!tv) {
      return result(hook_utimensat((int)a, (const char *)b, NULL, 0));
    }
    ts[0].tv_sec = tv[0].tv_sec; ts[0].tv_nsec = tv[0].tv_usec * 1000;
    ts[1].tv_sec = tv[1].tv_sec; ts[1].tv_nsec = tv[1].tv_usec * 1000;
    return result(hook_utimensat((int)a, (const char *)b, ts, 0));
  }
  case EOM_LC___fsetlocking: return 0; /* FSETLOCKING_INTERNAL */
  case EOM_LC_freopen: case EOM_LC_freopen64: {
    if (!a) return c; /* freopen(NULL, mode, stream): keep the stream */
    guest_FILE *f = guest_file_get((void *)(uintptr_t)c);
    guest_FILE *nf = guest_fopen((const char *)a, (const char *)b);
    if (!nf) return 0;
    if (!f) return (long)(uintptr_t)nf;
    (void)hook_close_fd(f->fd);
    *f = *nf;
    memset(nf, 0, sizeof(*nf));
    return (long)(uintptr_t)f;
  }
  case EOM_LC__obstack_begin:
    return guest__obstack_begin((eom_obstack *)a, (long)b, (int)c, (void *)d, (void *)e);
  case EOM_LC__obstack_begin_1:
    return guest__obstack_begin_1((eom_obstack *)a, (long)b, (int)c, (void *)d, (void *)e,
                                  (void *)f);
  case EOM_LC__obstack_newchunk:
    guest__obstack_newchunk((eom_obstack *)a, (long)b);
    return 0;
  case EOM_LC__obstack_allocated_p:
    return guest__obstack_allocated_p((eom_obstack *)a, (const void *)b);
  case EOM_LC_obstack_free:
    guest_obstack_free((eom_obstack *)a, (void *)b);
    return 0;
  case EOM_LC__obstack_memory_used: return guest__obstack_memory_used((eom_obstack *)a);
  case EOM_LC_timer_create:
    return guest_timer_create((int)a, (const void *)b, (void **)c);
  case EOM_LC_timer_settime:
    return guest_timer_settime((eom_posix_timer *)a, (int)b,
                               (const eom_itimerspec *)c, (eom_itimerspec *)d);
  case EOM_LC_timer_delete: return guest_timer_delete((eom_posix_timer *)a);
  case EOM_LC_timer_gettime: {
    eom_posix_timer *t = (eom_posix_timer *)a;
    eom_itimerspec *o = (eom_itimerspec *)b;
    if (!t || !t->used || !o) return 22;
    pthread_mutex_lock(&g_timer_lock);
    memset(o, 0, sizeof(*o));
    if (t->armed) {
      struct timespec now;
      clock_gettime(t->clock, &now);
      o->it_value = ts_sub(&t->deadline, &now);
    }
    o->it_interval = t->interval;
    pthread_mutex_unlock(&g_timer_lock);
    return 0;
  }
  case EOM_LC_timer_getoverrun: return 0;
  case EOM_LC_error:
    guest_error((int)a, (int)b, (const char *)(uintptr_t)c);
    return 0;
  case EOM_LC_open_memstream:
    return (long)open_memstream((char **)a, (size_t *)b);
  case EOM_LC_newlocale: case EOM_LC___newlocale:
    return (long)guest_newlocale((int)a, (const char *)b, (void *)c);
  case EOM_LC_duplocale: case EOM_LC___duplocale:
    return (long)guest_duplocale((void *)a);
  case EOM_LC_freelocale: case EOM_LC___freelocale:
    guest_freelocale((void *)a);
    return 0;
  case EOM_LC_getservent: return (long)getservent();
  case EOM_LC_setservent: setservent((int)a); return 0;
  case EOM_LC_msgsnd:
    return result(hook_msgsnd((int)a, (const void *)b, (size_t)c, (int)d));
  case EOM_LC___strcoll_l:
    return strcoll((const char *)a, (const char *)b);
  case EOM_LC___wctype_l: return (long)wctype((const char *)a);
  case EOM_LC___cxa_thread_atexit_impl:
    return guest_cxa_thread_atexit_impl((void (*)(void *))(uintptr_t)a, (void *)b, (void *)c);
  case EOM_LC___strftime_l:
    return (long)strftime((char *)a, (size_t)b, (const char *)c, (const struct tm *)d);
  case EOM_LC_strftime_l:
    return (long)strftime((char *)a, (size_t)b, (const char *)c, (const struct tm *)d);
  case EOM_LC___wcsxfrm_l: {
    uint32_t *dst = (uint32_t *)a;
    const uint32_t *src = (const uint32_t *)b;
    size_t n = (size_t)c;
    if (!src) return 0;
    size_t len = 0;
    while (src[len]) len++;
    if (dst && n) {
      size_t copy = len < n - 1 ? len : n - 1;
      memcpy(dst, src, copy * 4);
      dst[copy] = 0;
    }
    return (long)len;
  }
  case EOM_LC___towupper_l: return (long)towupper((wint_t)a);
  case EOM_LC___towlower_l: return (long)towlower((wint_t)a);
  case EOM_LC_confstr: return (long)confstr((int)a, (char *)b, (size_t)c);
  case EOM_LC_updwtmpx: return 0; /* no Linux utmp database on the host */
  case EOM_LC_pthread_rwlockattr_init:
    if (!a) return 22;
    memset((void *)a, 0, 8);
    return 0;
  case EOM_LC_pthread_rwlockattr_destroy: return 0;
  case EOM_LC_get_current_dir_name: {
    char cwd[4096];
    if (hook_getcwd(cwd, sizeof(cwd)) < 0) return 0;
    char *copy = eom_stub_malloc(strlen(cwd) + 1);
    if (copy) memcpy(copy, cwd, strlen(cwd) + 1);
    return (long)copy;
  }
  case EOM_LC_dn_skipname: {
    const unsigned char *p = (const unsigned char *)a, *eom = (const unsigned char *)b;
    if (!p || !eom) return -1;
    const unsigned char *start = p;
    while (p < eom) {
      if ((*p & 0xc0) == 0xc0) { p += 2; return (long)(p - start); }
      if (*p == 0) { p++; return (long)(p - start); }
      p += 1 + *p;
    }
    return -1;
  }
  case EOM_LC_sigisemptyset: {
    const uint64_t *s = (const uint64_t *)a;
    if (s)
      for (int i = 0; i < 16; i++)
        if (s[i]) return 0;
    return 1;
  }
  case EOM_LC_sigandset: case EOM_LC_sigorset: {
    uint64_t *dst = (uint64_t *)a;
    const uint64_t *l = (const uint64_t *)b, *r = (const uint64_t *)c;
    if (!dst || !l || !r) return 22;
    for (int i = 0; i < 16; i++)
      dst[i] = id == EOM_LC_sigandset ? (l[i] & r[i]) : (l[i] | r[i]);
    return 0;
  }
  case EOM_LC_name_to_handle_at:
    return result(hook_name_to_handle_at((int)a, (const char *)b, (void *)c,
                                         (int *)d, (int)e));
  case EOM_LC_open_by_handle_at:
    return result(hook_open_by_handle_at((int)a, (void *)b, (int)c));
  case EOM_LC_close_range:
    return result(hook_close_range((unsigned)a, (unsigned)b, (unsigned)c));
  case EOM_LC_mq_getattr: return result(hook_mq_getsetattr((int)a, NULL, (void *)b));
  case EOM_LC_mq_setattr:
    return result(hook_mq_getsetattr((int)a, (const void *)b, (void *)c));
  case EOM_LC_dn_comp:
    return guest_dn_comp((const char *)a, (unsigned char *)b, (int)c, (void *)d, (void *)e);
  case EOM_LC_mallinfo2: return guest_mallinfo2();
  case EOM_LC___obstack_printf_chk:
    return guest__obstack_printf_chk((eom_obstack *)a, (int)b, (const char *)c);
  case EOM_LC_obstack_vprintf:
    return guest_obstack_vprintf((eom_obstack *)a, (const char *)b,
                                 (guest_va_list *)(uintptr_t)c);
  case EOM_LC_obstack_printf: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) return -1;
    return guest_obstack_vprintf((eom_obstack *)a, (const char *)b, &ap);
  }
  case EOM_LC_hcreate_r: return guest_hcreate_r((size_t)a, (void *)b);
  case EOM_LC_hsearch_r:
    return guest_hsearch_r((char *)a, (void *)b, (int)c, (void **)d, (void *)e);
  case EOM_LC_hdestroy_r: return guest_hdestroy_r((void *)a);
  case EOM_LC_random_r:
    if (b) *(int32_t *)(uintptr_t)b = random();
    return 0;
  case EOM_LC_srandom_r: srandom((unsigned)a); return 0;
  case EOM_LC_initstate_r: srandom((unsigned)a); return 0;
  case EOM_LC_setstate_r: return 0;
  case EOM_LC_pthread_setconcurrency: return 0;
  case EOM_LC_clone: {
    void *(*fn)(void *) = (void *(*)(void *))(uintptr_t)a;
    if (!fn) { /* raw syscall form: the trampoline resume state is absent */
      guest_errno = 38;
      return -1;
    }
    uint64_t thread = 0;
    int rc = guest_pthread_create(&thread, (const void *)(uintptr_t)b, fn,
                                  (void *)(uintptr_t)d);
    return rc ? -1 : (long)thread;
  }
  case EOM_LC_ether_ntoa_r: {
    char *s = ether_ntoa((const struct ether_addr *)(uintptr_t)a);
    if (!b) return 0;
    if (s) strcpy((char *)(uintptr_t)b, s);
    return (long)(uintptr_t)b;
  }
  case EOM_LC_string_to_security_class: return 0; /* SECCLASS_NULL */
  case EOM_LC_getprotoent_r: {
    if (d) *(void **)d = NULL;
    struct protoent *p = getprotoent();
    if (!p) return 1;
    if (a) memcpy((void *)a, p, sizeof(*p));
    if (d) *(void **)d = (void *)a;
    return 0;
  }
  case EOM_LC_getprotobynumber_r: {
    if (e) *(void **)(uintptr_t)e = NULL;
    struct protoent *p = getprotobynumber((int)a);
    if (!p) return 2; /* ENOENT */
    if (!b || !c) return 34; /* ERANGE */
    char *dst = (char *)(uintptr_t)c;
    size_t cap = (size_t)d, name_len = strlen(p->p_name) + 1;
    size_t aliases = 0;
    while (p->p_aliases && p->p_aliases[aliases]) aliases++;
    size_t alias_array = (aliases + 1) * sizeof(char *);
    size_t alias_bytes = 0;
    for (size_t i = 0; i < aliases; i++) alias_bytes += strlen(p->p_aliases[i]) + 1;
    size_t array_at = (name_len + sizeof(char *) - 1) & ~(sizeof(char *) - 1);
    if (array_at + alias_array + alias_bytes > cap) return 34;
    memcpy(dst, p->p_name, name_len);
    char **out_aliases = (char **)(dst + array_at);
    char *strings = (char *)(out_aliases + aliases + 1);
    for (size_t i = 0; i < aliases; i++) {
      out_aliases[i] = strings;
      size_t n = strlen(p->p_aliases[i]) + 1;
      memcpy(strings, p->p_aliases[i], n);
      strings += n;
    }
    out_aliases[aliases] = NULL;
    struct protoent *out = (struct protoent *)(uintptr_t)b;
    out->p_name = dst;
    out->p_aliases = out_aliases;
    out->p_proto = p->p_proto;
    if (e) *(void **)(uintptr_t)e = out;
    return 0;
  }
  case EOM_LC_setbuffer: return 0; /* guest FILEs are unbuffered */
  case EOM_LC_gnu_dev_major:
    return (long)((((uint64_t)a >> 8) & 0xfff) | (((uint64_t)a >> 32) & ~0xfffULL));
  case EOM_LC_gnu_dev_minor:
    return (long)(((uint64_t)a & 0xff) | (((uint64_t)a >> 12) & ~0xffULL));
  case EOM_LC_gnu_dev_makedev:
    return (long)(((uint64_t)a & 0xfff) << 8 | ((uint64_t)b & 0xff) |
                  (((uint64_t)a & ~0xfffULL) << 32) | (((uint64_t)b & ~0xffULL) << 12));
  case EOM_LC___res_context_search:
    guest_errno = 2; /* no resolver context on this host */
    return -1;
  case EOM_LC_avc_open: return 0; /* SELinux is permissive/absent */
  case EOM_LC_avc_has_perm: return 0;
  case EOM_LC_avc_destroy: return 0;
  case EOM_LC_getseuserbyname:
    if (b) *(char **)(uintptr_t)b = NULL;
    if (c) *(char **)(uintptr_t)c = NULL;
    return -1;
  case EOM_LC___gconv_get_modules_db: return 0;
  case EOM_LC___gconv_get_alias_db: return 0;
  case EOM_LC_avc_netlink_check_nb: return 0;
  case EOM_LC_getaliasent: return 0;
  case EOM_LC_setaliasent: case EOM_LC_endaliasent: return 0;
  case EOM_LC_getaliasbyname: return 0;
  case EOM_LC___gconv_create_spec: return 0;
  case EOM_LC_avc_sid_to_context:
    if (b) *(char **)(uintptr_t)b = NULL;
    return -1;
  case EOM_LC_avc_netlink_release_fd: return 0;
  case EOM_LC_getrpcbyname:
    return (long)(uintptr_t)getrpcbyname((const char *)(uintptr_t)a);
  case EOM_LC_getrpcbynumber:
    return (long)(uintptr_t)getrpcbynumber((int)a);
  case EOM_LC_setrpcent: setrpcent((int)a); return 0;
  case EOM_LC_endrpcent: endrpcent(); return 0;
  case EOM_LC_getprotoent: return (long)(uintptr_t)getprotoent();
  case EOM_LC_endnetgrent: endnetgrent(); return 0;
  case EOM_LC_getnetgrent:
    return getnetgrent((char **)(uintptr_t)a, (char **)(uintptr_t)b,
                       (char **)(uintptr_t)c);
  case EOM_LC___nss_configure_lookup: return 0;
  case EOM_LC_getsgnam: return 0;
  case EOM_LC_gethostent: return (long)(uintptr_t)gethostent();
  case EOM_LC_get_default_context_with_level:
    if (d) *(void **)(uintptr_t)d = NULL;
    return -1;
  case EOM_LC_get_ordered_context_list_with_level:
    if (d) *(void **)(uintptr_t)d = NULL;
    return -1;
  case EOM_LC___gconv_get_cache: return 0;
  case EOM_LC_mtrace: return 0;
  case EOM_LC_setusershell: return 0;
  case EOM_LC_getutent_r: {
    unsigned char *e = guest_utmp_next();
    void *ubuf = (void *)(uintptr_t)a;
    void **ubufp = (void **)(uintptr_t)b;
    if (!e) {
      if (ubufp) *ubufp = NULL;
      guest_errno = 2; /* ENOENT */
      return -1;
    }
    if (ubuf) memcpy(ubuf, e, sizeof(guest_utmp_entry));
    if (ubufp) *ubufp = ubuf;
    return 0;
  }
  case EOM_LC_argz_create_sep: {
    const char *s = (const char *)(uintptr_t)a;
    int sep = (int)b;
    char **argz = (char **)(uintptr_t)c;
    size_t *lenp = (size_t *)(uintptr_t)d;
    if (!s || !argz || !lenp) return 22;
    size_t len = strlen(s);
    if (!len) { *argz = NULL; *lenp = 0; return 0; }
    char *out = eom_stub_malloc(len + 1);
    if (!out) return 12;
    for (size_t i = 0; i < len; i++) out[i] = s[i] == sep ? 0 : s[i];
    out[len] = 0;
    *argz = out;
    *lenp = len + 1;
    return 0;
  }
  case EOM_LC___libc_dynarray_resize: {
    typedef struct { void *array; size_t element_size, allocated, length; } dynarray;
    dynarray *d = (dynarray *)(uintptr_t)a;
    size_t n = (size_t)b;
    if (!d || !d->element_size) return -1;
    if (n > d->allocated) {
      void *p = eom_stub_realloc(d->array, n * d->element_size);
      if (!p) { guest_errno = 12; return -1; }
      d->array = p;
      d->allocated = n;
    }
    d->length = n;
    return 0;
  }
  case EOM_LC_vwarnx: {
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX,
                        (const char *)(uintptr_t)a,
                        (guest_va_list *)(uintptr_t)b);
    fprintf(stderr, "%s: %s\n",
            program_invocation_short_name ? program_invocation_short_name : "?", msg);
    return 0;
  }
  case EOM_LC_inet_nsap_ntoa: {
    int ec = (int)a;
    const unsigned char *cp = (const unsigned char *)(uintptr_t)b;
    char *buf = (char *)(uintptr_t)c, *tmp = buf;
    if (!buf) return 0;
    if (ec < 0) ec = 0;
    *tmp++ = '0';
    *tmp++ = 'x';
    static const char hexdig[] = "0123456789abcdef";
    for (int cnt = 0; cp && cnt < ec; cnt++) {
      if (cnt && (cnt & 1) == 0) *tmp++ = '.';
      *tmp++ = hexdig[cp[cnt] >> 4];
      *tmp++ = hexdig[cp[cnt] & 15];
    }
    *tmp = 0;
    return (long)(uintptr_t)buf;
  }
  case EOM_LC_getpeercon:
    if (b) *(char **)b = NULL;
    return -1;
  case EOM_LC_getpeercon_raw:
    if (a) *(char **)(uintptr_t)a = NULL;
    return -1;
  case EOM_LC___open_catalog:
    /* No message catalog database: report ENOENT so callers (e.g. gencat)
     * take their "catalog does not exist yet" path instead of reading an
     * uninitialized descriptor. */
    guest_errno = 2;
    return -1;
  case EOM_LC_catopen:
    guest_errno = 2;
    return -1; /* (nl_catd)-1 */
  case EOM_LC_catgets:
    /* Default message: the fourth argument. */
    return (long)(uintptr_t)d;
  case EOM_LC_catclose:
    return (long)a == -1 ? -1 : 0;
  case EOM_LC_innetgr:
    return innetgr((const char *)a, (const char *)b, (const char *)c, (const char *)d);
  case EOM_LC_pcre2_compile_context_free_8:
  case EOM_LC_pcre2_set_compile_extra_options_8: return 0;
  case EOM_LC_getnetbyname_r: {
    if (d) *(void **)d = NULL;
    struct netent *n = getnetbyname((const char *)a);
    if (!n) return 1;
    if (b) memcpy((void *)b, n, sizeof(*n));
    if (d) *(void **)d = (void *)b;
    return 0;
  }
  case EOM_LC_string_to_av_perm: return 0; /* SECCLASS_NULL */
  case EOM_LC_getnetent: return (long)getnetent();
  case EOM_LC___gconv_open:
    if (c) *(void **)c = NULL;
    return 2; /* GCONV_NOCONV */
  case EOM_LC_setnetgrent: setnetgrent((const char *)a); return 0;
  case EOM_LC_getservent_r: {
    if (d) *(void **)d = NULL;
    struct servent *s = getservent();
    if (!s) return 1;
    if (a) memcpy((void *)a, s, sizeof(*s));
    if (d) *(void **)d = (void *)a;
    return 0;
  }
  case EOM_LC_splice: {
    int in = (int)a, out = (int)d;
    int64_t *off_in = (int64_t *)b, *off_out = (int64_t *)e;
    size_t len = (size_t)f, total = 0;
    char tmp[8192];
    while (total < len) {
      size_t want = len - total;
      if (want > sizeof(tmp)) want = sizeof(tmp);
      ssize_t n = off_in ? pread(in, tmp, want, (off_t)(*off_in + (int64_t)total))
                         : read(in, tmp, want);
      if (n <= 0) break;
      ssize_t done = 0;
      while (done < n) {
        ssize_t k = off_out ? pwrite(out, tmp + done, (size_t)(n - done),
                                    (off_t)(*off_out + (int64_t)total + done))
                            : write(out, tmp + done, (size_t)(n - done));
        if (k <= 0) { n = -1; break; }
        done += k;
      }
      if (n < 0) break;
      total += (size_t)n;
      if ((size_t)n < want) break;
    }
    if (off_in && total) *off_in += (int64_t)total;
    if (off_out && total) *off_out += (int64_t)total;
    return (long)total;
  }
  case EOM_LC_lutimes: {
    char m[4096];
    const char *p = map_guest_path((const char *)a, m, sizeof(m));
    return p ? result(lutimes(p, (const struct timeval *)b)) : -1;
  }
  case EOM_LC_wcstok:
    return (long)wcstok((wchar_t *)a, (const wchar_t *)b, (wchar_t **)c);
  case EOM_LC_getrpcent: return (long)getrpcent();
  case EOM_LC_getnetent_r: {
    if (d) *(void **)d = NULL;
    struct netent *n = getnetent();
    if (!n) { if (e) *(int *)e = 1; return 1; }
    if (a) memcpy((void *)a, n, sizeof(*n));
    if (d) *(void **)d = (void *)a;
    return 0;
  }
  case EOM_LC_avc_netlink_acquire_fd: return -1;
  case EOM_LC_pcre2_jit_stack_assign_8: return 0;
  case EOM_LC_sync_file_range: return 0; /* writeback hint */
  case EOM_LC_alphasort64: {
    const unsigned char *x = *(const unsigned char *const *)(uintptr_t)a;
    const unsigned char *y = *(const unsigned char *const *)(uintptr_t)b;
    return strcoll((const char *)(x + 19), (const char *)(y + 19));
  }
  case EOM_LC_sigqueue: return kill((pid_t)a, (int)b);
  case EOM_LC_getspent: {
    static void *shadow;
    if (!shadow) shadow = guest_fopen("/etc/shadow", "r");
    char line[512];
    if (!shadow || !guest_fgets(line, sizeof(line), shadow)) return 0;
    return (long)guest_sgetspent(line);
  }
  case EOM_LC_getgrent_r: {
    struct group *h = getgrent();
    if (!h) { if (d) *(void **)d = NULL; return 0; }
    return guest_gr_r(h->gr_name, 0, 1, (guest_group_aarch64 *)a, (char *)b, (size_t)c,
                      (guest_group_aarch64 **)d);
  }
  case EOM_LC_wcspbrk:
    return (long)wcspbrk((const wchar_t *)a, (const wchar_t *)b);
  case EOM_LC___res_ninit: case EOM_LC___res_nclose: return 0;
  case EOM_LC_dngettext:
    return (long)((unsigned long)c == 1 ? (const char *)a : (const char *)b);
  case EOM_LC_unlockpt: return unlockpt((int)a);
  case EOM_LC_grantpt: return grantpt((int)a);
  case EOM_LC_posix_openpt: return posix_openpt((int)a);
  case EOM_LC_ptsname: return (long)ptsname((int)a);
  case EOM_LC_ptsname_r: {
    const char *n = ptsname((int)a);
    if (!n) return guest_errno ? guest_errno : 22;
    size_t len = strlen(n) + 1;
    if (len > (size_t)c) return 34; /* ERANGE */
    memcpy((char *)b, n, len);
    return 0;
  }
  /* The host resolver lacks the BIND9 entry point; report no answer. */
  case EOM_LC_res_nquery: return -1;
  case EOM_LC_gethostent_r:
    return guest_gethostent_r((void *)a, (char *)b, (size_t)c, (void **)d, (int *)e);
  case EOM_LC_pthread_timedjoin_np:
    return guest_pthread_join((uint64_t)a, (void **)b);
  case EOM_LC_context_user_set: return -1;
  case EOM_LC_sched_getparam: {
    struct sched_param *p = (struct sched_param *)b;
    if (p) memset(p, 0, sizeof(*p));
    return 0;
  }
  case EOM_LC_quick_exit: _exit((int)a); return 0;
  case EOM_LC_at_quick_exit: return 0;
  case EOM_LC_context_range_set: return -1;
  case EOM_LC_getnetbyaddr_r: {
    extern void *eom_cur_frame(void);
    uint64_t *fr = eom_cur_frame();
    return guest_getnetbyaddr_r((uint32_t)a, (int)b, (void *)c, (char *)d, (size_t)e,
                                (void **)f, fr ? (int *)(uintptr_t)fr[304 / 8] : NULL);
  }
  case EOM_LC_dn_expand: case EOM_LC___libc_dn_expand:
    return guest_dn_expand((const unsigned char *)a, (const unsigned char *)b,
                           (const unsigned char *)c, (char *)d, (int)e);
  case EOM_LC_tempnam: {
    const char *dir = (const char *)(uintptr_t)a;
    const char *pfx = (const char *)(uintptr_t)b;
    if (!dir || !*dir) dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp";
    char tpl[4096];
    if (snprintf(tpl, sizeof(tpl), "%s/%sXXXXXX", dir, pfx && *pfx ? pfx : "tmp")
        >= (int)sizeof(tpl))
      return 0;
    int fd = mkstemp(tpl);
    if (fd < 0) return 0;
    close(fd);
    unlink(tpl);
    size_t len = strlen(tpl) + 1;
    char *out = eom_stub_malloc(len);
    if (out) memcpy(out, tpl, len);
    return (long)(uintptr_t)out;
  }
  case EOM_LC_ctermid: return (long)ctermid((char *)a);
  case EOM_LC_getpwent_r: {
    struct passwd *h = getpwent();
    if (!h) { if (d) *(void **)d = NULL; return 0; }
    return guest_pw_r(h->pw_name, 0, 1, (guest_passwd_aarch64 *)a, (char *)b,
                      (size_t)c, (guest_passwd_aarch64 **)d);
  }
  case EOM_LC_getttynam: return 0; /* no ttyent database */
  case EOM_LC_tcflow: return result(tcflow((int)a, (int)b + 1)); /* Linux 0..3 → Darwin 1..4 */
  case EOM_LC_strerror_l: return (long)guest_strerror((int)a);
  case EOM_LC_vhangup: return 0;
  case EOM_LC_pthread_rwlockattr_setkind_np:
    if (!a) return 22;
    *(int *)a = (int)b;
    return 0;
  case EOM_LC_pthread_rwlockattr_getkind_np:
    if (!a || !b) return 22;
    *(int *)b = *(const int *)a;
    return 0;
  case EOM_LC_uselocale: case EOM_LC___uselocale:
    return (long)guest_uselocale((void *)a);
  case EOM_LC_getgrnam_r:
    return guest_gr_r((const char *)a, 0, 1, (guest_group_aarch64 *)b, (char *)c, (size_t)d,
                      (guest_group_aarch64 **)e);
  case EOM_LC_getgrgid_r:
    return guest_gr_r(NULL, (uint32_t)a, 0, (guest_group_aarch64 *)b, (char *)c, (size_t)d,
                      (guest_group_aarch64 **)e);
  case EOM_LC_getpwnam_r:
    return guest_pw_r((const char *)a, 0, 1, (guest_passwd_aarch64 *)b, (char *)c, (size_t)d,
                      (guest_passwd_aarch64 **)e);
  case EOM_LC_getpwuid_r:
    return guest_pw_r(NULL, (uint32_t)a, 0, (guest_passwd_aarch64 *)b, (char *)c, (size_t)d,
                      (guest_passwd_aarch64 **)e);
  case EOM_LC_basename: {
    /* GNU basename: no modification, trailing slashes ignored. */
    const char *p = (const char *)a, *base = p;
    if (!p) return 0;
    for (; *p; p++)
      if (*p == '/' && p[1]) base = p + 1;
    return (long)base;
  }
  case EOM_LC_fgetpos: {
    guest_FILE *f = guest_file_get((void *)a);
    if (!f) return -1;
    off_t o = lseek(f->fd, 0, SEEK_CUR);
    if (o < 0) return -1;
    *(long long *)b = (long long)o;
    return 0;
  }
  case EOM_LC_fsetpos: {
    guest_FILE *f = guest_file_get((void *)a);
    if (!f) return -1;
    return lseek(f->fd, (off_t)*(long long *)b, SEEK_SET) < 0 ? -1 : 0;
  }
  case EOM_LC_error_at_line: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(5, &ap, &regs)) { guest_errno = 38; return -1; }
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, (const char *)(uintptr_t)e, &ap);
    if (c)
      fprintf(stderr, "%s:%u: %s: %s\n", (const char *)(uintptr_t)c, (unsigned)d, msg,
              strerror((int)b));
    else
      fprintf(stderr, "%s: %s\n", msg, strerror((int)b));
    if (a)
      dispatch(EOM_LC_exit, a, 0, 0, 0, 0, 0);
    return 0;
  }
  case EOM_LC_asctime: return (long)asctime((const struct tm *)a);
  case EOM_LC_asctime_r: return (long)asctime_r((const struct tm *)a, (char *)b);
  case EOM_LC_dl_iterate_phdr:
    return guest_dl_iterate_phdr((int (*)(guest_phdr_info *, size_t, void *))(uintptr_t)a,
                                (void *)(uintptr_t)b);
  case EOM_LC__dl_find_object: return -1; /* not found: unwinder falls back */
  case EOM_LC_arc4random: return (long)arc4random();
  case EOM_LC_arc4random_uniform: return (long)arc4random_uniform((uint32_t)a);
  case EOM_LC_arc4random_buf:
    arc4random_buf((void *)a, (size_t)b);
    return 0;
  case EOM_LC_sethostent: case EOM_LC_endhostent: case EOM_LC_endservent: return 0;
  case EOM_LC_waitid: return result(hook_waitid((int)a, (int)b, (void *)c, (int)d));
  case EOM_LC___vsprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__)
    if (!e) { guest_errno = 22; return -1; }
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)e, sizeof(ap));
    return guest_vsnprintf_chk((char *)(uintptr_t)a, SIZE_MAX, (int)b, SIZE_MAX,
                               (const char *)(uintptr_t)d, &ap);
#else
    guest_errno = 38;
    return -1;
#endif
  }
  /* SELinux is not present on the host: report no label. */
  case EOM_LC_selabel_open:
    if (d) *(void **)(uintptr_t)d = NULL;
    return 0;
  case EOM_LC_selabel_close: return 0;
  case EOM_LC_getlogin: return (long)getlogin();
  case EOM_LC_bind_textdomain_codeset: {
    static char codeset[64];
    if (b) {
      size_t n = strlen((const char *)(uintptr_t)b);
      if (n >= sizeof(codeset)) n = sizeof(codeset) - 1;
      memcpy(codeset, (const char *)(uintptr_t)b, n);
      codeset[n] = 0;
    }
    return codeset[0] ? (long)codeset : 0;
  }
  case EOM_LC_jrand48: return jrand48((unsigned short *)(uintptr_t)a);
  case EOM_LC_srandom: srandom((unsigned)a); return 0;
  case EOM_LC_setnetent: case EOM_LC_endnetent: return 0;
  case EOM_LC_pututxline: return a; /* no persistent utmp on this host */
  case EOM_LC___dprintf_chk: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) return -1;
    char msg[2048];
    int n = guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, (const char *)(uintptr_t)c, &ap);
    if (n < 0) return -1;
    if (n > (int)sizeof(msg) - 1) n = (int)sizeof(msg) - 1;
    return result(hook_write_g((int)a, msg, (size_t)n));
  }
  case EOM_LC___vdprintf_chk: {
    char msg[2048];
    int n = guest_vsnprintf_chk(msg, sizeof(msg), (int)b, (size_t)c,
                                (const char *)(uintptr_t)d,
                                (guest_va_list *)(uintptr_t)e);
    if (n < 0) return -1;
    if (n > (int)sizeof(msg) - 1) n = (int)sizeof(msg) - 1;
    return result(hook_write_g((int)a, msg, (size_t)n));
  }
  case EOM_LC___vsyslog_chk: {
    if (!d) return -1;
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)d, sizeof(ap));
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, (const char *)(uintptr_t)c, &ap);
    syslog((int)a, "%s", msg);
    return 0;
  }
  case EOM_LC_setprotoent: case EOM_LC_endprotoent: return 0;
  case EOM_LC___wcscoll_l:
    return wcscoll((const wchar_t *)(uintptr_t)a, (const wchar_t *)(uintptr_t)b);
  case EOM_LC_msgrcv:
    return result(hook_msgrcv((int)a, (void *)b, (size_t)c, (long)d, (int)e));
  case EOM_LC___syslog_chk: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) return -1;
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, (const char *)(uintptr_t)c, &ap);
    syslog((int)a, "%s", msg);
    return 0;
  }
  case EOM_LC_argp_help: {
    guest_FILE *stream = guest_file_get((void *)(uintptr_t)b);
    const char *name = (const char *)(uintptr_t)d;
    if (!stream) stream = guest_file_get(guest_stderr);
    char msg[1024];
    snprintf(msg, sizeof(msg), "Usage: %s [OPTION...]\n",
             name && *name ? name : (program_invocation_short_name ? program_invocation_short_name : "?"));
    if (stream) guest_fputs(msg, stream);
    return 0;
  }
  case EOM_LC_glob: return guest_glob((const char *)a, (int)b, (void *)c, (void *)d);
  case EOM_LC_globfree: return guest_globfree((void *)a);
  case EOM_LC_getdents64:
    return hook_getdents64((int)a, (void *)(uintptr_t)b, (size_t)c);
  case EOM_LC_glob64: return guest_glob((const char *)a, (int)b, (void *)c, (void *)d);
  case EOM_LC_globfree64: return guest_globfree((void *)a);
  case EOM_LC_selabel_lookup_raw: return -1;
  case EOM_LC_context_role_set: return -1;
  case EOM_LC_getprevcon_raw: return -1; /* no SELinux context */
  case EOM_LC_setexecfilecon: return 0;
  case EOM_LC_pselect:
    return guest_pselect((int)a, (void *)b, (void *)c, (void *)d,
                         (const struct timespec *)e, (const uint64_t *)f);
  case EOM_LC_parse_printf_format: return 0;
  case EOM_LC_signalfd: case EOM_LC_signalfd4:
    return result(hook_signalfd4((int)a, (const uint64_t *)b, 8, (int)c));
  case EOM_LC_setlinebuf: return 0; /* line buffering is not tracked for guest FILEs */
  case EOM_LC_fputws: return guest_fputws((const int *)a, (void *)(uintptr_t)b);
  case EOM_LC___getauxval: case EOM_LC_getauxval: {
    extern const uint64_t *g_guest_auxv;
    long ret = 0;
    int found = 0;
    if (g_guest_auxv)
      for (size_t k = 0; g_guest_auxv[k]; k += 2)
        if (g_guest_auxv[k] == (uint64_t)a) { ret = (long)g_guest_auxv[k + 1]; found = 1; break; }
    if (!found) guest_errno = 2;
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[ENV] getauxval(%#lx) -> %#lx\n", (unsigned long)a, (unsigned long)ret);
    return ret;
  }
  case EOM_LC_pthread_mutex_init: return guest_pthread_mutex_init((void *)a, (const void *)b);
  case EOM_LC_pthread_mutex_lock: return guest_pthread_mutex_lock((void *)a);
  case EOM_LC_pthread_mutex_trylock: return guest_pthread_mutex_trylock((void *)a);
  case EOM_LC_pthread_mutex_unlock: return guest_pthread_mutex_unlock((void *)a);
  case EOM_LC_pthread_mutex_destroy: return 0;
  case EOM_LC_pthread_cond_init: return guest_pthread_cond_init((void *)a, (const void *)b);
  case EOM_LC_pthread_cond_wait: return guest_pthread_cond_wait((void *)a, (void *)b);
  case EOM_LC_pthread_cond_timedwait:
    return guest_pthread_cond_timedwait((void *)a, (void *)b, (const struct timespec *)c);
  case EOM_LC_pthread_cond_signal: return guest_pthread_cond_signal((void *)a);
  case EOM_LC_pthread_cond_broadcast: return guest_pthread_cond_broadcast((void *)a);
  case EOM_LC_pthread_cond_destroy: return 0;
  case EOM_LC_pthread_mutexattr_init: return guest_pthread_mutexattr_init((void *)a);
  case EOM_LC_pthread_mutexattr_destroy: return 0;
  case EOM_LC_pthread_mutexattr_settype:
    return guest_pthread_mutexattr_settype((void *)a, (int)b);
  case EOM_LC_pthread_mutexattr_gettype:
    return guest_pthread_mutexattr_gettype((const void *)a, (int *)b);
  case EOM_LC_re_set_syntax: {
    static unsigned long syn;
    unsigned long old = syn;
    syn = (unsigned long)a;
    return (long)old;
  }
  /* glibc stdio internals: the stub's FILE is not a Darwin FILE. */
  case EOM_LC___fwriting: return 0;
  case EOM_LC_seekdir: seekdir((DIR *)a, b); return 0;
  case EOM_LC_telldir: return telldir((DIR *)a);
  case EOM_LC___sched_cpufree: free((void *)a); return 0;
  case EOM_LC_wctype: return (long)wctype((const char *)a);
  case EOM_LC_gai_strerror: return (long)gai_strerror((int)a);
  case EOM_LC___uflow: return guest_fgetc((void *)(uintptr_t)a);
  case EOM_LC_closelog: closelog(); return 0;
  case EOM_LC_tmpfile: {
    char name[] = "/tmp/eomtmpXXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) return 0;
    unlink(name);
    guest_FILE *f = guest_file_new(fd);
    if (!f) { close(fd); return 0; }
    return (long)(uintptr_t)f;
  }
  case EOM_LC_mkfifo: {
    char mapped[4096];
    const char *p = map_guest_path((const char *)a, mapped, sizeof(mapped));
    return p ? result(mkfifo(p, (mode_t)b)) : -1;
  }
  case EOM_LC_getgrouplist: {
    if (!a || !c || !d) { guest_errno = 14; return -1; }
    int ng = *(int *)d;
    int r = getgrouplist((const char *)a, (int)b, (int *)c, &ng);
    *(int *)d = ng;
    return r;
  }
  case EOM_LC_brk: {
    void *r = hook_brk_g((void *)a);
    if (a && ((uintptr_t)r < (uintptr_t)a || r == (void *)-12)) {
      guest_errno = 12;
      return -1;
    }
    return 0;
  }
  case EOM_LC_sbrk: {
    static uintptr_t cur;
    if (!cur) cur = (uintptr_t)hook_brk_g(0);
    uintptr_t want = cur + (intptr_t)b;
    void *r = hook_brk_g((void *)want);
    if ((uintptr_t)r < want || r == (void *)-12) { guest_errno = 12; return -1; }
    uintptr_t old = cur;
    cur = (uintptr_t)r;
    return (long)old;
  }
  case EOM_LC_mkstemps: {
    char *tmpl = (char *)a;
    int suffix = (int)b;
    if (!tmpl) { guest_errno = 14; return -1; }
    size_t len = strlen(tmpl);
    if (suffix < 0 || (size_t)suffix > len || len - (size_t)suffix < 6) {
      guest_errno = 22;
      return -1;
    }
    char *xx = tmpl + len - (size_t)suffix - 6;
    if (memcmp(xx, "XXXXXX", 6)) { guest_errno = 22; return -1; }
    static const char alnum[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    static unsigned counter;
    uint64_t seed = ((uint64_t)getpid() << 32) ^ (uint64_t)time(0) ^ counter++;
    for (int try = 0; try < 1000; try++) {
      uint64_t v = seed + (uint64_t)try * 0x9e3779b97f4a7c15ULL;
      for (int k = 0; k < 6; k++) { xx[k] = alnum[v % 62]; v /= 62; }
      long fd = hook_openat(-100, tmpl, 0xc2 /* O_RDWR|O_CREAT|O_EXCL */, 0600);
      if (fd >= 0) return fd;
      int e = fd < 0 && fd >= -4095 ? (int)-fd : 5;
      if (e != 17) { guest_errno = e; return -1; }
    }
    guest_errno = 17;
    return -1;
  }
  case EOM_LC_chdir: return result(hook_chdir((const char *)a));
  case EOM_LC_getcwd:
    if (b < 0) { guest_errno = 22; return 0; }
    if (!a) {
      /* glibc extension: getcwd(NULL, 0) allocates a buffer with malloc. */
      size_t cap = b > 0 ? (size_t)b : 4096;
      char *buffer = eom_stub_malloc(cap);
      if (!buffer) { guest_errno = 12; return 0; }
      if (hook_getcwd(buffer, cap) < 0) {
        int saved = guest_errno;
        eom_stub_free(buffer);
        guest_errno = saved;
        return 0;
      }
      return (long)(uintptr_t)buffer;
    }
    if (b <= 0) { guest_errno = 22; return 0; }
    return result(hook_getcwd((char *)a,(size_t)b)) < 0 ? 0 : a;
  case EOM_LC_unlink: return result(hook_unlinkat(-100,(const char *)a,0));
  case EOM_LC_mkdir: return result(hook_mkdirat(-100,(const char *)a,(int)b));
  case EOM_LC_malloc: return alloc_result(eom_stub_malloc((size_t)a),(size_t)a);
  case EOM_LC_calloc: return alloc_result(eom_stub_calloc((size_t)a,(size_t)b),a && b);
  case EOM_LC_realloc: return alloc_result(eom_stub_realloc((void *)a,(size_t)b),(size_t)b);
  case EOM_LC_free: if(eom_stub_free((void *)a)) {guest_errno=22;return -1;} return 0;
  case EOM_LC_malloc_usable_size:
    return (long)eom_stub_malloc_usable_size((const void *)a);
  case EOM_LC_memcpy: case EOM_LC_memmove: case EOM_LC_memset: {
    /* Guests also copy into their own JIT pages (LuaJIT mcode): the thread
     * runs in "execute" mode, so writes there need the write toggle. */
    int toggle = pthread_jit_write_protect_supported_np();
    if (toggle)
      eom_jit_protect(0);
    long r;
    if (id == EOM_LC_memcpy)
      r = (long)memcpy((void *)a, (const void *)b, (size_t)c);
    else if (id == EOM_LC_memmove)
      r = (long)memmove((void *)a, (const void *)b, (size_t)c);
    else
      r = (long)memset((void *)a, (int)b, (size_t)c);
    /* The destination may be executable JIT code (self-modifying guests):
     * publish the new instructions while the page is writable, then restore
     * the steady RX state that guest execution needs. */
    if (toggle) {
      __builtin___clear_cache((char *)a, (char *)a + (size_t)c);
      eom_jit_protect(1);
    }
    return r;
  }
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
  case EOM_LC_strtoimax: { errno=0; intmax_t v=strtoimax((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
  case EOM_LC_strtoumax: { errno=0; uintmax_t v=strtoumax((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
  case EOM_LC_strtol: { errno=0; long v=strtol((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return v; }
  case EOM_LC_strtoul: { errno=0; unsigned long v=strtoul((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
  case EOM_LC_strtoul_l: { errno=0; unsigned long v=strtoul((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
  case EOM_LC_atoi: return atoi((const char *)a);
  case EOM_LC_getenv: {
    const char *key=(const char *)a; size_t n=strlen(key);
    long ret=0;
    if (!n || strchr(key,'=')) ret=0;
    else for(char **p=startup.env; p && *p; p++)
      if (!strncmp(*p,key,n) && (*p)[n]=='=') { ret=(long)(*p+n+1); break; }
    if (getenv("GLPROCDBG"))
      fprintf(stderr,"[DISP-RET] getenv(%s) -> %#lx\n",key?key:"?",(unsigned long)ret);
    return ret;
  }
  case EOM_LC___errno_location:
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[ERRNO] pid=%d &guest_errno=%p\n", getpid(),
              (void *)&guest_errno);
    return (long)&guest_errno;
  case EOM_LC_getpid: return getpid();
  case EOM_LC_getuid: return hook_getuid();
  case EOM_LC_getgid: return hook_getgid();
  case EOM_LC_geteuid: return hook_geteuid();
  case EOM_LC_getegid: return hook_getegid();
  case EOM_LC_exit: guest_atexit_run(); _exit((int)a);
  case EOM_LC__exit: case EOM_LC__Exit: _exit((int)a);
  case EOM_LC_abort:
    fprintf(stderr, "[-] libc stub: abort() called by guest\n");
    lc_log_dump();
    abort();
  case EOM_LC___stack_chk_fail:
    fprintf(stderr, "[-] libc stub: stack smashing detected\n");
    _exit(134);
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
  case EOM_LC_isalnum_l: return eom_ascii_alpha((int)a)||eom_ascii_digit((int)a);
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
  case EOM_LC_process_vm_readv:
    return result(hook_process_vm_readv((int)a,(const struct iovec *)b,
                                        (unsigned long)c,(const struct iovec *)d,
                                        (unsigned long)e,(unsigned long)f));
  case EOM_LC_process_vm_writev:
    return result(hook_process_vm_writev((int)a,(const struct iovec *)b,
                                         (unsigned long)c,(const struct iovec *)d,
                                         (unsigned long)e,(unsigned long)f));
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
  case EOM_LC_strtoll_l: {errno=0;long long v=strtoll((const char *)a,(char **)b,(int)c);if(errno)guest_errno=to_linux_errno(errno);return (long)v;}
  case EOM_LC_strtoull: {errno=0;unsigned long long v=strtoull((const char *)a,(char **)b,(int)c);if(errno)guest_errno=to_linux_errno(errno);return (long)v;}
  case EOM_LC_strtoull_l: {errno=0;unsigned long long v=strtoull((const char *)a,(char **)b,(int)c);if(errno)guest_errno=to_linux_errno(errno);return (long)v;}
  case EOM_LC_atol: {return strtol((const char *)a,NULL,10);}
  case EOM_LC_atoll: {return (long)strtoll((const char *)a,NULL,10);}
  case EOM_LC_reallocarray: {if((size_t)b&&(size_t)c>SIZE_MAX/(size_t)b){guest_errno=12;return 0;}return alloc_result(eom_stub_realloc((void *)a,(size_t)b*(size_t)c),(size_t)b*(size_t)c);}
  case EOM_LC___memcpy_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return (long)memcpy((void *)a,(const void *)b,(size_t)c);
  case EOM_LC___memmove_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return (long)memmove((void *)a,(const void *)b,(size_t)c);
  case EOM_LC___memset_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return (long)memset((void *)a,(int)b,(size_t)c);
  case EOM_LC___strcpy_chk: if(strlen((const char *)b)>=(size_t)c)stub_abort(__LINE__);return (long)strcpy((char *)a,(const char *)b);
  case EOM_LC___stpcpy_chk: if(strlen((const char *)b)>=(size_t)c)stub_abort(__LINE__);return (long)eom_stpcpy((char *)a,(const char *)b);
  case EOM_LC___strncpy_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return (long)strncpy((char *)a,(const char *)b,(size_t)c);
  case EOM_LC___read_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return result(hook_read_g((int)a,(void *)b,(size_t)c));
  case EOM_LC___write_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return result(hook_write_g((int)a,(const void *)b,(size_t)c));
  case EOM_LC___chk_fail: stub_abort(__LINE__);
  case EOM_LC___fortify_fail: stub_abort(__LINE__);
  case EOM_LC_secure_getenv: {const char *key=(const char *)a;size_t n=strlen(key);if(!n||strchr(key,'='))return 0;for(char **p=startup.env;p&&*p;p++)if(!strncmp(*p,key,n)&&(*p)[n]=='=')return (long)(*p+n+1);return 0;}
  case EOM_LC_clock_gettime: if((unsigned long)a>4){guest_errno=22;return -1;}return result(hook_clock_gettime((int)a,(struct timespec *)b));
  case EOM_LC_clock_getres: if((unsigned long)a>4){guest_errno=22;return -1;}return result(hook_clock_getres((int)a,(struct timespec *)b));
  case EOM_LC_getrandom: if((unsigned long)c&~3UL){guest_errno=22;return -1;}if(!a&&b){guest_errno=14;return -1;}if((unsigned long)b>SSIZE_MAX){guest_errno=22;return -1;}return result(hook_getrandom((void *)a,(size_t)b,(unsigned)c));
  case EOM_LC_getentropy: if((unsigned long)b>256){guest_errno=5;return -1;}if(!a&&b){guest_errno=14;return -1;}if(b)arc4random_buf((void *)a,(size_t)b);return 0;
  case EOM_LC_sleep: {struct timespec req={(unsigned int)a,0},rem={0};long rc=hook_nanosleep(&req,&rem);if(rc<0){guest_errno=(int)-rc;return (unsigned long)rem.tv_sec+(rem.tv_nsec!=0);}return 0;}
  case EOM_LC_usleep: {unsigned int us=(unsigned int)a;struct timespec req={us/1000000,(long)(us%1000000)*1000};return result(hook_nanosleep(&req,NULL));}
  case EOM_LC_gettimeofday: {
    /* Linux accepts a non-NULL tz (filled with zeros by the kernel); many
     * programs pass a timezone pointer, so never fail on it. */
    struct timeval now;
    long rc = hook_gettimeofday(&now, NULL);
    if (rc < 0) return result(rc);
    if (a) {
      int64_t v[2] = {(int64_t)now.tv_sec, (int64_t)now.tv_usec};
      memcpy((void *)a, v, sizeof(v));
    }
    if (b) {
      int32_t tz[2] = {0, 0};
      memcpy((void *)b, tz, sizeof(tz));
    }
    return 0;
  }
  case EOM_LC_posix_memalign: {if(!a||(size_t)b<sizeof(void *)||((size_t)b&((size_t)b-1)))return 22;void *p=eom_stub_memalign((size_t)b,(size_t)c);if(!p)return errno==EINVAL?22:12;*(void **)a=p;return 0;}
  case EOM_LC_aligned_alloc: {if(!b&&a<=0){guest_errno=22;return 0;}if(a<=0||((size_t)a&((size_t)a-1))||(size_t)b%(size_t)a){guest_errno=22;return 0;}size_t al=(size_t)a<sizeof(void *)?sizeof(void *):(size_t)a;return alloc_result(eom_stub_memalign(al,(size_t)b),1);}
  case EOM_LC_memalign: {if(a<=0||((size_t)a&((size_t)a-1))){guest_errno=22;return 0;}return alloc_result(eom_stub_memalign((size_t)a<sizeof(void *)?sizeof(void *):(size_t)a,(size_t)b),1);}
  case EOM_LC_valloc: {extern uint64_t g_guest_page_size;return alloc_result(eom_stub_memalign((size_t)g_guest_page_size,(size_t)a),1);}
  case EOM_LC_pvalloc: {extern uint64_t g_guest_page_size;size_t p=(size_t)g_guest_page_size,n=(size_t)a;if(!p||n>SIZE_MAX-(p-1)){guest_errno=12;return 0;}n=n?(n+p-1)&~(p-1):p;return alloc_result(eom_stub_memalign(p,n),1);}
  case EOM_LC___libc_malloc: return alloc_result(eom_stub_malloc((size_t)a),(size_t)a);
  case EOM_LC___libc_calloc: return alloc_result(eom_stub_calloc((size_t)a,(size_t)b),a&&b);
  case EOM_LC___libc_realloc: return alloc_result(eom_stub_realloc((void *)a,(size_t)b),(size_t)b);
  case EOM_LC___libc_free: if(eom_stub_free((void *)a)){guest_errno=22;return -1;}return 0;
  case EOM_LC___libc_memalign: return dispatch(EOM_LC_memalign,a,b,c,d,e,f);
  case EOM_LC___strdup: return alloc_result(eom_stub_strdup((const char *)a),1);
  case EOM_LC___strndup: return dispatch(EOM_LC_strndup,a,b,c,d,e,f);
  case EOM_LC___strtok_r: return (long)eom_strtok_r((char *)a,(const char *)b,(char **)c);
  case EOM_LC___errno: return (long)&guest_errno;
  case EOM_LC___strcat_chk: {size_t n=strnlen((const char *)a,(size_t)c);if(n==(size_t)c||strlen((const char *)b)>=(size_t)c-n)stub_abort(__LINE__);return (long)strcat((char *)a,(const char *)b);}
  case EOM_LC___strncat_chk: {size_t n=strnlen((const char *)a,(size_t)d),m=strnlen((const char *)b,(size_t)c);if(n==(size_t)d||m>=(size_t)d-n)stub_abort(__LINE__);return (long)strncat((char *)a,(const char *)b,(size_t)c);}
  case EOM_LC___mempcpy_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return (long)((char *)memcpy((void *)a,(const void *)b,(size_t)c)+(size_t)c);
  case EOM_LC___open_2: if((b&0x40)||((b&0x410000)==0x410000))stub_abort(__LINE__);return result(hook_openat(-100,(const char *)a,(int)b,0));
  case EOM_LC___open64_2: return dispatch(EOM_LC___open_2,a,b,c,d,e,f);
  case EOM_LC___openat_2: if((c&0x40)||((c&0x410000)==0x410000))stub_abort(__LINE__);return result(hook_openat((int)a,(const char *)b,(int)c,0));
  case EOM_LC___openat64_2: return dispatch(EOM_LC___openat_2,a,b,c,d,e,f);
  case EOM_LC___readlink_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return result(hook_readlinkat(-100,(const char *)a,(char *)b,(size_t)c));
  case EOM_LC___readlinkat_chk: if((size_t)d>(size_t)e)stub_abort(__LINE__);return result(hook_readlinkat((int)a,(const char *)b,(char *)c,(size_t)d));
  case EOM_LC___pread_chk: if((size_t)c>(size_t)e)stub_abort(__LINE__);return result(hook_pread64((int)a,(void *)b,(size_t)c,d));
  case EOM_LC___pread64_chk: return dispatch(EOM_LC___pread_chk,a,b,c,d,e,f);
  case EOM_LC___getcwd_chk: if((size_t)b>(size_t)c)stub_abort(__LINE__);return dispatch(EOM_LC_getcwd,a,b,c,d,e,f);
  case EOM_LC_getpagesize: {extern uint64_t g_guest_page_size;return (long)g_guest_page_size;}
  case EOM_LC_sendfile: return result(hook_sendfile((int)a,(int)b,(long *)c,(size_t)d));
  case EOM_LC_preadv: return result(hook_preadv((int)a,(const struct iovec *)b,(int)c,d));
  case EOM_LC_pwritev: case EOM_LC_pwritev64:
    return result(hook_pwritev((int)a,(const struct iovec *)b,(int)c,d));
  case EOM_LC_eventfd: return result(hook_eventfd2((unsigned)a,(int)b));
  case EOM_LC_memfd_create: return result(hook_memfd_create((const char *)a,(unsigned)b));
  case EOM_LC_fallocate: return result(hook_fallocate((int)a,(int)b,c,d));
  case EOM_LC_fallocate64: return result(hook_fallocate((int)a,(int)b,c,d));
  case EOM_LC_posix_fallocate: {long rc=hook_fallocate((int)a,0,b,c);return rc<0?-rc:0;}
  case EOM_LC_posix_fallocate64: return dispatch(EOM_LC_posix_fallocate,a,b,c,d,e,f);
  case EOM_LC_mincore: return result(hook_mincore((void *)a,(size_t)b,(unsigned char *)c));
  case EOM_LC_statfs: return result(hook_statfs((const char *)a,(struct linux_statfs *)b));
  case EOM_LC_statfs64: return result(hook_statfs((const char *)a,(struct linux_statfs *)b));
  case EOM_LC_fstatfs: return result(hook_fstatfs((int)a,(struct linux_statfs *)b));
  case EOM_LC_fstatfs64: return result(hook_fstatfs((int)a,(struct linux_statfs *)b));
  case EOM_LC_statx: return result(hook_statx((int)a,(const char *)b,(int)c,(unsigned)d,(void *)e));
  case EOM_LC_listen: return result(hook_listen((int)a,(int)b));
  case EOM_LC_accept: return result(hook_accept((int)a,(void *)b,(void *)c));
  case EOM_LC_socketpair: return result(hook_socketpair((int)a,(int)b,(int)c,(int *)d));
  case EOM_LC_getpeername: return result(hook_getpeername((int)a,(void *)b,(void *)c));
  case EOM_LC_tgkill: return result(hook_tgkill((int)a,(int)b,(int)c));
  case EOM_LC_raise: return result(hook_tgkill((int)hook_getpid(),(int)hook_gettid(),(int)a));
  case EOM_LC_getrusage: return result(hook_getrusage((int)a,(struct linux_rusage *)b));
  case EOM_LC_prlimit: return result(hook_prlimit64((int)a,(int)b,(const struct linux_rlimit *)c,(struct linux_rlimit *)d));
  case EOM_LC_prlimit64: return dispatch(EOM_LC_prlimit,a,b,c,d,e,f);
  case EOM_LC_readahead: return result(hook_readahead((int)a,b,(size_t)c));
  case EOM_LC_sync: return result(hook_sync());
  case EOM_LC_strcoll: return strcmp((const char *)a,(const char *)b);
  case EOM_LC_strxfrm: {size_t n=strlen((const char *)b);if((size_t)c>n)memcpy((void *)a,(const void *)b,n+1);else if(c)memcpy((void *)a,(const void *)b,(size_t)c);return n;}
  case EOM_LC_strxfrm_l: {size_t n=strlen((const char *)b);if((size_t)c>n)memcpy((void *)a,(const void *)b,n+1);else if(c)memcpy((void *)a,(const void *)b,(size_t)c);return n;}
  case EOM_LC_stat: return guest_stat64((const char *)a,(void *)b);
  case EOM_LC_lstat: return guest_lstat64((const char *)a,(void *)b);
  case EOM_LC_lstat64: return guest_lstat64((const char *)a,(void *)b);
  case EOM_LC_fstat: return guest_fstat64((int)a,(void *)b);
  case EOM_LC_fstatat: return guest_fstatat64((int)a,(const char *)b,(void *)c,(int)d);
  case EOM_LC___xstat: if(a!=0&&a!=1){guest_errno=22;return -1;}return guest_stat64((const char *)b,(void *)c);
  case EOM_LC___xstat64: return dispatch(EOM_LC___xstat,a,b,c,d,e,f);
  case EOM_LC___lxstat: if(a!=0&&a!=1){guest_errno=22;return -1;}return guest_lstat64((const char *)b,(void *)c);
  case EOM_LC___lxstat64: return dispatch(EOM_LC___lxstat,a,b,c,d,e,f);
  case EOM_LC___fxstat: if(a!=0&&a!=1){guest_errno=22;return -1;}return guest_fstat64((int)b,(void *)c);
  case EOM_LC___fxstat64: return dispatch(EOM_LC___fxstat,a,b,c,d,e,f);
  case EOM_LC___fxstatat: if(a!=0&&a!=1){guest_errno=22;return -1;}return guest_fstatat64((int)b,(const char *)c,(void *)d,(int)e);
  case EOM_LC___fxstatat64: return dispatch(EOM_LC___fxstatat,a,b,c,d,e,f);
  case EOM_LC_fdopen: return (long)guest_fdopen((int)a,(const char *)b);
  case EOM_LC_fileno: {guest_FILE *f=guest_file_get((void *)a);return f?f->fd:-1;}
  case EOM_LC_fileno_unlocked: return dispatch(EOM_LC_fileno,a,b,c,d,e,f);
  case EOM_LC_fgetc: return guest_fgetc((void *)a);
  case EOM_LC_getc: return guest_fgetc((void *)a);
  case EOM_LC_getchar: return guest_fgetc(guest_stdin);
  case EOM_LC_fgetc_unlocked: return guest_fgetc((void *)a);
  case EOM_LC_getc_unlocked: return guest_fgetc((void *)a);
  case EOM_LC_getchar_unlocked: return guest_fgetc(guest_stdin);
  case EOM_LC_fgets: return (long)guest_fgets((char *)a,(int)b,(void *)c);
  case EOM_LC_fgets_unlocked: return (long)guest_fgets((char *)a,(int)b,(void *)c);
  case EOM_LC_ungetc: return guest_ungetc((int)a,(void *)b);
  case EOM_LC_clearerr: guest_clearerr((void *)a);return 0;
  case EOM_LC_clearerr_unlocked: guest_clearerr((void *)a);return 0;
  case EOM_LC_feof_unlocked: return guest_feof((void *)a);
  case EOM_LC_ferror_unlocked: return guest_ferror((void *)a);
  case EOM_LC_fread_unlocked: return guest_fread((void *)a,(size_t)b,(size_t)c,(void *)d);
  case EOM_LC___fread_unlocked_chk:
    if (c && ((size_t)d > SIZE_MAX / (size_t)c ||
              (size_t)c * (size_t)d > (size_t)b))
      stub_abort(__LINE__);
    return guest_fread((void *)a, (size_t)c, (size_t)d, (void *)e);
  case EOM_LC___vprintf_chk:
    return guest_vfprintf_chk(guest_stdout, (int)a, (const char *)(uintptr_t)b,
                              (guest_va_list *)(uintptr_t)c);
  case EOM_LC___libc_scratch_buffer_grow:
    return guest_scratch_buffer_grow((void *)(uintptr_t)a);
  case EOM_LC_fwrite_unlocked: return guest_fwrite((const void *)a,(size_t)b,(size_t)c,(void *)d);
  case EOM_LC_fputc_unlocked: return guest_fputc((int)a,(void *)b);
  case EOM_LC_putc_unlocked: return guest_fputc((int)a,(void *)b);
  case EOM_LC_putchar_unlocked: return guest_fputc((int)a,guest_stdout);
  case EOM_LC_fputs_unlocked: return guest_fputs((const char *)a,(void *)b);
  case EOM_LC_fflush_unlocked: return guest_fflush((void *)a);
  case EOM_LC_rewind: guest_rewind((void *)a);return 0;
  case EOM_LC_fseeko: return guest_fseek((void *)a,b,(int)c);
  case EOM_LC_fseeko64: return guest_fseek((void *)a,b,(int)c);
  case EOM_LC_ftello: return guest_ftell((void *)a);
  case EOM_LC_ftello64: return guest_ftell((void *)a);
  case EOM_LC_getline: return guest_getdelim((char **)a,(size_t *)b,'\n',(void *)c);
  case EOM_LC_getdelim: return guest_getdelim((char **)a,(size_t *)b,(int)c,(void *)d);
  case EOM_LC___fgets_chk: if(b<0||(size_t)c>(size_t)b)stub_abort(__LINE__);return (long)guest_fgets((char *)a,(int)c,(void *)d);
  case EOM_LC___fread_chk: if(c&&((size_t)d>SIZE_MAX/(size_t)c||(size_t)c*(size_t)d>(size_t)b))stub_abort(__LINE__);return guest_fread((void *)a,(size_t)c,(size_t)d,(void *)e);
  case EOM_LC_readdir: return (long)guest_readdir64((guest_DIR *)a);
  case EOM_LC_readdir_r: {
    guest_dirent64 *src = guest_readdir64((guest_DIR *)a);
    guest_dirent64 *dst = (guest_dirent64 *)(uintptr_t)b;
    guest_dirent64 **result = (guest_dirent64 **)(uintptr_t)c;
    if (!src) { if (result) *result = NULL; return 0; }
    if (dst) memcpy(dst, src, src->reclen);
    if (result) *result = dst;
    return 0;
  }
  case EOM_LC_tcgetwinsize:
    return ioctl((int)a, TIOCGWINSZ, (struct winsize *)(uintptr_t)b);
  case EOM_LC_tcsetwinsize:
    return ioctl((int)a, TIOCSWINSZ, (const struct winsize *)(uintptr_t)b);
  case EOM_LC_fanotify_mark:
    guest_errno = 38; /* ENOSYS: no fanotify on the host */
    return -1;
  case EOM_LC_res_search:
    guest_errno = 2;
    return -1;
  case EOM_LC_res_send:
    guest_errno = 2;
    return -1;
  case EOM_LC_verrx: {
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX,
                        (const char *)(uintptr_t)b,
                        (guest_va_list *)(uintptr_t)c);
    fprintf(stderr, "%s: %s\n",
            program_invocation_short_name ? program_invocation_short_name : "?", msg);
    exit((int)a);
  }
  case EOM_LC_vwarn: {
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX,
                        (const char *)(uintptr_t)a,
                        (guest_va_list *)(uintptr_t)b);
    fprintf(stderr, "%s: %s: %s\n",
            program_invocation_short_name ? program_invocation_short_name : "?",
            msg, strerror(guest_errno));
    return 0;
  }
  case EOM_LC_verr: {
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX,
                        (const char *)(uintptr_t)b,
                        (guest_va_list *)(uintptr_t)c);
    fprintf(stderr, "%s: %s: %s\n",
            program_invocation_short_name ? program_invocation_short_name : "?",
            msg, strerror(guest_errno));
    exit((int)a);
  }
  case EOM_LC_fanotify_init:
    guest_errno = 38; /* ENOSYS */
    return -1;
  case EOM_LC_pthread_mutexattr_setprotocol:
    return a && (int)b >= 0 && (int)b <= 2 ? 0 : 22;
  case EOM_LC_pthread_mutexattr_setrobust: {
    if (!a) return 22;
    int v = (int)b;
    if (v != 0 && v != 1) return 22;
    *(int *)((char *)(uintptr_t)a + 4) = v;
    return 0;
  }
  case EOM_LC_pthread_attr_setschedpolicy: return 0;
  case EOM_LC_pthread_attr_setschedparam: return 0;
  case EOM_LC_pthread_attr_getschedparam:
    if (b) memset((void *)(uintptr_t)b, 0, 8); /* { SCHED_OTHER, 0 } */
    return 0;
  case EOM_LC_pthread_attr_getschedpolicy:
    if (b) *(int *)(uintptr_t)b = 0; /* SCHED_OTHER */
    return 0;
  case EOM_LC_rewinddir: {guest_DIR *dir=(guest_DIR *)a;if(!dir||dir->magic!=GUEST_DIR_MAGIC){guest_errno=9;return 0;}if(result(hook_lseek(dir->fd,0,0))>=0)dir->used=dir->pos=0;return 0;}
  case EOM_LC_sigfillset: if(!a){guest_errno=22;return -1;}memset((void *)a,0,128);*(uint64_t *)a=UINT64_MAX&~(UINT64_C(3)<<31);return 0;
  case EOM_LC_sigpending: {if(!a){guest_errno=14;return -1;}uint64_t bits=0;long rc=hook_rt_sigpending(&bits,8);if(rc<0)return result(rc);memset((void *)a,0,128);memcpy((void *)a,&bits,8);return 0;}
  case EOM_LC_sigsuspend: return result(hook_rt_sigsuspend((const uint64_t *)a,8));
  case EOM_LC_wcslen: {const int32_t *p=(void *)a,*q=p;while(*q)q++;return q-p;}
  case EOM_LC_wcsnlen: {const int32_t *p=(void *)a;size_t n=0;while(n<(size_t)b&&p[n])n++;return n;}
  case EOM_LC_wmemcmp: {const int32_t *p=(void *)a,*q=(void *)b;for(size_t i=0;i<(size_t)c;i++)if(p[i]!=q[i])return p[i]<q[i]?-1:1;return 0;}
  case EOM_LC_wmemcpy: {if((size_t)c>SIZE_MAX/4)stub_abort(__LINE__);return (long)memcpy((void *)a,(void *)b,(size_t)c*4);}
  case EOM_LC_wmemmove: {if((size_t)c>SIZE_MAX/4)stub_abort(__LINE__);return (long)memmove((void *)a,(void *)b,(size_t)c*4);}
  case EOM_LC_wmemset: {int32_t *p=(void *)a;for(size_t i=0;i<(size_t)c;i++)p[i]=(int32_t)b;return a;}
  case EOM_LC_wmemchr: {int32_t *p=(void *)a;for(size_t i=0;i<(size_t)c;i++)if(p[i]==(int32_t)b)return (long)(p+i);return 0;}
  case EOM_LC_wcscmp: {const int32_t *p=(void *)a,*q=(void *)b;while(*p&&*p==*q){p++;q++;}return *p==*q?0:*p<*q?-1:1;}
  case EOM_LC_wcsncmp: {const int32_t *p=(void *)a,*q=(void *)b;for(size_t i=0;i<(size_t)c;i++){if(p[i]!=q[i])return p[i]<q[i]?-1:1;if(!p[i])break;}return 0;}
  case EOM_LC_wcscpy: {int32_t *p=(void *)a;const int32_t *q=(void *)b;while((*p++=*q++)){}return a;}
  case EOM_LC_wcpcpy: {int32_t *p=(void *)a;const int32_t *q=(void *)b;while((*p=*q++))p++;return (long)p;}
  case EOM_LC_wcsncpy: {int32_t *p=(void *)a;const int32_t *q=(void *)b;size_t i=0;for(;i<(size_t)c&&q[i];i++)p[i]=q[i];for(;i<(size_t)c;i++)p[i]=0;return a;}
  case EOM_LC_wcschr: {const int32_t *p=(void *)a;do{if(*p==(int32_t)b)return (long)p;}while(*p++);return 0;}
  case EOM_LC_wcsrchr: {const int32_t *p=(void *)a,*last=NULL;do{if(*p==(int32_t)b)last=p;}while(*p++);return (long)last;}
  case EOM_LC_wcsdup: {size_t n=(size_t)dispatch(EOM_LC_wcslen,a,0,0,0,0,0);if(n>=SIZE_MAX/4){guest_errno=12;return 0;}void *p=eom_stub_malloc((n+1)*4);if(p)memcpy(p,(void *)a,(n+1)*4);return alloc_result(p,1);}
  case EOM_LC_towlower: return eom_ascii_lower((int)a);
  case EOM_LC_towupper: return eom_ascii_upper((int)a);
  case EOM_LC_btowc: return (unsigned long)a<128?a:UINT32_MAX;
  case EOM_LC_wctob: return (unsigned long)a<128?a:-1;
  case EOM_LC_iswalpha: return eom_ascii_alpha((int)a);
  case EOM_LC_iswdigit: return eom_ascii_digit((int)a);
  case EOM_LC_iswalnum: return eom_ascii_alpha((int)a)||eom_ascii_digit((int)a);
  case EOM_LC_iswspace: return eom_ascii_space((int)a);
  case EOM_LC_iswxdigit: return eom_ascii_xdigit((int)a);
  case EOM_LC_iswlower: return (unsigned long)a>='a'&&(unsigned long)a<='z';
  case EOM_LC_iswupper: return (unsigned long)a>='A'&&(unsigned long)a<='Z';
  case EOM_LC_iswprint: return (unsigned long)a>=32&&(unsigned long)a<=126;
  case EOM_LC_iswgraph: return (unsigned long)a>=33&&(unsigned long)a<=126;
  case EOM_LC_iswblank: return a==32||a==9;
  case EOM_LC_iswcntrl: return (unsigned long)a<32||a==127;
  case EOM_LC_iswpunct: return (unsigned long)a>=33&&(unsigned long)a<=126&&!eom_ascii_alpha((int)a)&&!eom_ascii_digit((int)a);
  case EOM_LC_mbrtowc: {if(!b){if(d)memset((void *)d,0,8);return 0;}if(!c)return -2;unsigned char ch=*(unsigned char *)b;if(ch>=128){guest_errno=84;return -1;}if(a)*(int32_t *)a=ch;return ch?1:0;}
  case EOM_LC_mbrlen: return dispatch(EOM_LC_mbrtowc,0,a,b,c,0,0);
  case EOM_LC_wcrtomb: {if(!a){if(c)memset((void *)c,0,8);return 1;}if((unsigned long)b>=128){guest_errno=84;return -1;}*(char *)a=(char)b;return 1;}
  case EOM_LC_mbsinit: {if(!a)return 1;uint32_t n;memcpy(&n,(void *)a,4);return n==0;}
  case EOM_LC_mblen: {long rc=dispatch(EOM_LC_mbrtowc,0,a,b,0,0,0);return rc==-2?-1:rc;}
  case EOM_LC_mbtowc: {long rc=dispatch(EOM_LC_mbrtowc,a,b,c,0,0,0);return rc==-2?-1:rc;}
  case EOM_LC_wctomb: return a?dispatch(EOM_LC_wcrtomb,a,b,0,0,0,0):0;
  case EOM_LC___wctomb_chk: return wctomb((char *)a, (wchar_t)b);
  case EOM_LC___ctype_get_mb_cur_max: return 1;
  case EOM_LC___wmemcpy_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return dispatch(EOM_LC_wmemcpy,a,b,c,0,0,0);
  case EOM_LC___wmemmove_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return dispatch(EOM_LC_wmemmove,a,b,c,0,0,0);
  case EOM_LC___wmemset_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return dispatch(EOM_LC_wmemset,a,b,c,0,0,0);
  case EOM_LC___wcscpy_chk: if((size_t)dispatch(EOM_LC_wcslen,b,0,0,0,0,0)>=(size_t)c)stub_abort(__LINE__);return dispatch(EOM_LC_wcscpy,a,b,0,0,0,0);
  case EOM_LC___wcsncpy_chk: if((size_t)c>(size_t)d)stub_abort(__LINE__);return dispatch(EOM_LC_wcsncpy,a,b,c,0,0,0);
  /* -- host/pure helpers ------------------------------------------------ */
  case EOM_LC_qsort:
    qsort((void *)(uintptr_t)a, (size_t)b, (size_t)c,
          (int (*)(const void *, const void *))(uintptr_t)d);
    return 0;
  case EOM_LC_bsearch:
    return (long)(uintptr_t)bsearch((const void *)(uintptr_t)a, (const void *)(uintptr_t)b,
                                   (size_t)c, (size_t)d,
                                   (int (*)(const void *, const void *))(uintptr_t)e);
  case EOM_LC_rand:
    guest_rand_seed = 6364136223846793005ULL * guest_rand_seed + 1;
    return (long)(guest_rand_seed >> 33);
  case EOM_LC_srand:
    guest_rand_seed = (uint64_t)(unsigned)a - 1;
    return 0;
  case EOM_LC_ctime: {
    static _Thread_local char buf[32];
    time_t t = (time_t)a;
    return ctime_r(&t, buf) ? (long)(uintptr_t)buf : 0;
  }
  case EOM_LC_gmtime: {
    static _Thread_local struct tm out;
    time_t t = (time_t)a;
    return gmtime_r(&t, &out) ? (long)(uintptr_t)&out : 0;
  }
  case EOM_LC_localtime: {
    static _Thread_local struct tm out;
    time_t t = (time_t)a;
    return localtime_r(&t, &out) ? (long)(uintptr_t)&out : 0;
  }
  case EOM_LC_mktime: return (long)mktime((struct tm *)(uintptr_t)a);
  case EOM_LC_timegm: return (long)timegm((struct tm *)(uintptr_t)a);
  case EOM_LC_tzset: tzset(); return 0;
  case EOM_LC_strftime:
    return (long)strftime((char *)(uintptr_t)a, (size_t)b, (const char *)(uintptr_t)c,
                          (const struct tm *)(uintptr_t)d);
  case EOM_LC_strptime:
    return (long)(uintptr_t)strptime((const char *)(uintptr_t)a, (const char *)(uintptr_t)b,
                                    (struct tm *)(uintptr_t)c);
  case EOM_LC_hstrerror: return (long)(uintptr_t)hstrerror((int)a);
  case EOM_LC_inet_aton:
    return inet_aton((const char *)(uintptr_t)a, (struct in_addr *)(uintptr_t)b);
  case EOM_LC_inet_ntoa: {
    struct in_addr in;
    uint32_t raw = (uint32_t)a;
    memcpy(&in, &raw, sizeof(in));
    return (long)(uintptr_t)inet_ntoa(in);
  }
  case EOM_LC_inet_pton:
    return inet_pton((int)a, (const char *)(uintptr_t)b, (void *)(uintptr_t)c);
  case EOM_LC_inet_network: {
    uint32_t address = (uint32_t)inet_addr((const char *)(uintptr_t)a);
    return address == 0xffffffff ? -1 : (long)__builtin_bswap32(address);
  }
  case EOM_LC_if_nametoindex: return (long)if_nametoindex((const char *)(uintptr_t)a);
  case EOM_LC___h_errno_location: {
    extern uint64_t eom_tls_symbol_offset(const char *);
    uint64_t off = eom_tls_symbol_offset("__h_errno");
    if (off)
      return (long)(uintptr_t)(guest_tls_base() + off);
    static _Thread_local int h_errno_guest;
    return (long)(uintptr_t)&h_errno_guest;
  }
  case EOM_LC___libc_current_sigrtmin: return 35;
  case EOM_LC___libc_current_sigrtmax: return 64;
  case EOM_LC___register_frame_info: return 0;
  case EOM_LC___deregister_frame_info: return 0;
  case EOM_LC___cxa_finalize: return 0;
  case EOM_LC_alarm: return (long)alarm((unsigned)a);
  case EOM_LC_pause: return (long)pause();
  case EOM_LC_getpriority: return hook_getpriority((int)a, (int)b);
  case EOM_LC_setpriority: return hook_setpriority((int)a, (int)b, (int)c);
  case EOM_LC_sched_getaffinity: {
    void *mask = (void *)(uintptr_t)c;
    size_t size = (size_t)b;
    if (!mask || !size) { guest_errno = 22; return -1; }
    memset(mask, 0, size);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    for (long i = 0; i < ncpu && (size_t)i < size * 8; i++)
      ((unsigned char *)mask)[i / 8] |= (unsigned char)(1u << (i % 8));
    return (long)((ncpu + 7) / 8);
  }
  case EOM_LC_personality: return 0;
  case EOM_LC_capget: {
    unsigned *hdr = (unsigned *)(uintptr_t)a;
    void *data = (void *)(uintptr_t)b;
    if (!hdr || !data) { guest_errno = 14; return -1; }
    memset(data, 0, (hdr[0] == 0x20080522u ? 2u : 1u) * 12u);
    return 0;
  }
  case EOM_LC_capset: return 0;
  case EOM_LC_klogctl: guest_errno = 1; return -1;
  case EOM_LC_inotify_init: return hook_inotify_init();
  case EOM_LC_inotify_add_watch:
    return hook_inotify_add_watch((int)a, (const char *)(uintptr_t)b, (unsigned)c);
  case EOM_LC_inotify_rm_watch: return hook_inotify_rm_watch((int)a, (int)b);
  case EOM_LC_syncfs: sync(); return 0;
  case EOM_LC_remove: {
    long r = hook_unlinkat(-100, (const char *)(uintptr_t)a, 0);
    if (r < 0 && guest_errno == 21) /* EISDIR: rmdir */
      r = hook_unlinkat(-100, (const char *)(uintptr_t)a, 0x200 /* AT_REMOVEDIR */);
    return result(r);
  }
  case EOM_LC_dirname: return (long)(uintptr_t)eom_dirname((char *)(uintptr_t)a);
  case EOM_LC_strverscmp:
    return eom_strverscmp((const char *)(uintptr_t)a, (const char *)(uintptr_t)b);
  case EOM_LC_clearenv:
    if (startup.env) startup.env[0] = NULL;
    return 0;
  case EOM_LC_ether_aton_r: {
    unsigned v[6];
    if (sscanf((const char *)(uintptr_t)a, "%x:%x:%x:%x:%x:%x",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
      return 0;
    unsigned char *out = (unsigned char *)(uintptr_t)b;
    for (int i = 0; i < 6; i++) out[i] = (unsigned char)v[i];
    return (long)(uintptr_t)b;
  }
  case EOM_LC_ether_hostton: return -1;
  case EOM_LC_chroot: return hook_chroot((const char *)(uintptr_t)a);
  case EOM_LC_execv: return dispatch(EOM_LC_execve, a, b, (long)(uintptr_t)startup.env, 0, 0, 0);
  case EOM_LC_execvp:
    return guest_exec_search((const char *)(uintptr_t)a, b,
                             (long)(uintptr_t)startup.env);
  case EOM_LC_execvpe:
    return guest_exec_search((const char *)(uintptr_t)a, b, c);
  case EOM_LC_prctl: return hook_prctl((int)a, (unsigned long)b, (unsigned long)c, (unsigned long)d, (unsigned long)e);
  case EOM_LC_mknod: return result(hook_mknodat(-100, (const char *)(uintptr_t)a, (int)b, (unsigned)c));
  case EOM_LC_utimensat: return result(hook_utimensat((int)a, (const char *)(uintptr_t)b, (const struct timespec *)(uintptr_t)c, (int)d));
  case EOM_LC_futimens: return result(hook_utimensat((int)a, NULL, (const struct timespec *)(uintptr_t)b, 0));
  case EOM_LC_utimes: {
    const struct timeval *tv = (const struct timeval *)(uintptr_t)b;
    struct timespec ts[2];
    if (tv) {
      ts[0].tv_sec = tv[0].tv_sec; ts[0].tv_nsec = tv[0].tv_usec * 1000;
      ts[1].tv_sec = tv[1].tv_sec; ts[1].tv_nsec = tv[1].tv_usec * 1000;
    }
    return result(hook_utimensat(-100, (const char *)(uintptr_t)a, tv ? ts : NULL, 0));
  }
  case EOM_LC_alphasort: {
    const unsigned char *x = *(const unsigned char *const *)(uintptr_t)a;
    const unsigned char *y = *(const unsigned char *const *)(uintptr_t)b;
    return strcoll((const char *)(x + 19), (const char *)(y + 19));
  }
  case EOM_LC_versionsort: {
    const unsigned char *x = *(const unsigned char *const *)(uintptr_t)a;
    const unsigned char *y = *(const unsigned char *const *)(uintptr_t)b;
    return eom_strverscmp((const char *)(x + 19), (const char *)(y + 19));
  }
  case EOM_LC_ftw: case EOM_LC_ftw64:
    return ftw_walk((const char *)(uintptr_t)a, (ftw_fn)(uintptr_t)b);
  case EOM_LC_nftw: case EOM_LC_nftw64:
    return nftw_walk((const char *)(uintptr_t)a, (nftw_fn)(uintptr_t)b, 0, (int)c);
  case EOM_LC_re_compile_pattern:
    return guest_re_compile_pattern((const char *)(uintptr_t)a, (size_t)b, (void *)c);
  case EOM_LC_re_search:
    return guest_re_search((void *)a, (const char *)(uintptr_t)b, (long)c, (long)d, (long)e,
                           (void *)f);
  case EOM_LC_re_match:
    return guest_re_match((void *)a, (const char *)(uintptr_t)b, (long)c, (long)d, (void *)e);
  case EOM_LC_gethostid: return (long)gethostid();
  case EOM_LC_seteuid: return seteuid((unsigned)a);
  case EOM_LC_setegid: return setegid((unsigned)a);
  case EOM_LC_setpgrp: return setpgrp();
  case EOM_LC_setitimer: return setitimer((int)a, (const struct itimerval *)(uintptr_t)b, (struct itimerval *)(uintptr_t)c);
  case EOM_LC_ppoll: return result(hook_ppoll((void *)(uintptr_t)a, (unsigned)b, (const struct timespec *)(uintptr_t)c, (const void *)(uintptr_t)d, (size_t)e));
  case EOM_LC_poll: case EOM_LC___poll_chk:
    return poll((struct pollfd *)(uintptr_t)a, (nfds_t)b, (int)c);
  case EOM_LC_recvmsg: return result(hook_recvmsg((int)a, (void *)(uintptr_t)b, (int)c));
  case EOM_LC_msgget: return result(hook_msgget((uint32_t)a, (int)b));
  case EOM_LC_msgctl: return result(hook_msgctl((int)a, (int)b, (void *)(uintptr_t)c));
  case EOM_LC_semget: return result(hook_semget((uint32_t)a, (int)b, (int)c));
  case EOM_LC_semop: return result(hook_semop((int)a, (const void *)(uintptr_t)b, (size_t)c));
  case EOM_LC_semtimedop: return result(hook_semop((int)a, (const void *)(uintptr_t)b, (size_t)c));
  case EOM_LC_sem_close: return 0;
  case EOM_LC_sem_unlink: return 0;
  case EOM_LC__pthread_cleanup_push:
    guest__pthread_cleanup_push((void *)(uintptr_t)a, (void (*)(void *))(uintptr_t)b,
                               (void *)(uintptr_t)c);
    return 0;
  case EOM_LC__pthread_cleanup_pop:
    guest__pthread_cleanup_pop((void *)(uintptr_t)a, (int)b);
    return 0;
  case EOM_LC_sem_open: {
    /* Named semaphores are backed by an anonymous semaphore; the name is
     * not shared between processes on this host. */
    void *s = eom_stub_calloc(1, 32);
    if (!s) return 0;
    if (dispatch(EOM_LC_sem_init, (long)(uintptr_t)s, 0, d, 0, 0, 0) != 0) {
      eom_stub_free(s);
      return 0;
    }
    return (long)(uintptr_t)s;
  }
  case EOM_LC_pthread_spin_destroy: return 0;
  case EOM_LC_pthread_spin_init: return 0;
  case EOM_LC_pthread_spin_lock: return 0;
  case EOM_LC_pthread_spin_unlock: return 0;
  case EOM_LC_pthread_spin_trylock: return 0;
  case EOM_LC_posix_spawn_file_actions_addfchdir_np:
    return posix_spawn_file_actions_addfchdir_np((posix_spawn_file_actions_t *)(uintptr_t)a,
                                                (int)b);
  case EOM_LC_semctl: return result(hook_semctl((int)a, (int)b, (int)c, (long)d));
  case EOM_LC_shmget: return result(hook_shmget((uint32_t)a, (size_t)b, (int)c));
  case EOM_LC_shmat: return result(hook_shmat((int)a, (void *)(uintptr_t)b, (int)c));
  case EOM_LC_shmdt: return result(hook_shmdt((void *)(uintptr_t)a));
  case EOM_LC_shmctl: return result(hook_shmctl((int)a, (int)b, (void *)(uintptr_t)c));
  case EOM_LC_openlog: openlog((const char *)(uintptr_t)a, (int)b, (int)c); return 0;
  case EOM_LC_syslog: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) return -1;
    char buf[1024];
    guest_vsnprintf_chk(buf, sizeof buf, 0, sizeof buf, (const char *)(uintptr_t)b, &ap);
    syslog((int)a, "%s", buf);
    return 0;
  }
  case EOM_LC_mbsrtowcs: {
    const char **srcp = (const char **)(uintptr_t)b;
    wchar_t *dst = (wchar_t *)(uintptr_t)a;
    size_t limit = (size_t)c;
    (void)d; /* C locale: mbstate is not needed */
    if (!srcp || !*srcp) { guest_errno = 22; return -1; }
    const char *src = *srcp;
    size_t k = 0;
    if (!dst) {
      while (src[k]) k++;
      return (long)k;
    }
    while (k < limit && src[k]) { dst[k] = (unsigned char)src[k]; k++; }
    if (k < limit && !src[k]) { dst[k] = 0; *srcp = NULL; }
    else *srcp = src + k;
    return (long)k;
  }
  case EOM_LC_select: {
    struct timeval *tv = (struct timeval *)(uintptr_t)e;
    struct timespec ts, *tsp = NULL;
    if (tv) {
      ts.tv_sec = tv->tv_sec;
      ts.tv_nsec = tv->tv_usec * 1000;
      tsp = &ts;
    }
    return result(hook_pselect6((int)a, (void *)(uintptr_t)b, (void *)(uintptr_t)c,
                                (void *)(uintptr_t)d, tsp, NULL));
  }
  case EOM_LC_wcsxfrm: {
    /* C locale: the transform is the identity. */
    const int *src = (const int *)(uintptr_t)b;
    int *dst = (int *)(uintptr_t)a;
    size_t n = (size_t)c, len = 0;
    while (src && src[len]) len++;
    if (dst)
      for (size_t k = 0; k < n && k <= len; k++) dst[k] = src[k];
    return (long)len;
  }
  case EOM_LC_dladdr: {
    /* No host symbol table is exposed: report failure with a zeroed info. */
    void *info = (void *)(uintptr_t)b;
    if (info)
      memset(info, 0, 32);
    return 0;
  }
  case EOM_LC_fegetround: {
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame)
      return 0;
    return (long)(frame[544 / 8] & 0xc00000); /* Linux FE_* == FPCR RMode bits */
  }
  case EOM_LC_recvmmsg:
    return result(hook_recvmmsg((int)a, (void *)(uintptr_t)b, (unsigned)c,
                                (int)d, (struct timespec *)(uintptr_t)e));
  case EOM_LC_wcsftime: {
    /* C locale: narrow the wide format (ASCII), format, widen the result. */
    const int *wfmt = (const int *)(uintptr_t)c;
    int *wdst = (int *)(uintptr_t)a;
    size_t wmax = (size_t)b;
    const struct tm *tmv = (const struct tm *)(uintptr_t)d;
    char fmt[256], out[512];
    size_t k = 0;
    while (wfmt && wfmt[k] && k < sizeof(fmt) - 1 && wfmt[k] < 128) {
      fmt[k] = (char)wfmt[k];
      k++;
    }
    fmt[k] = 0;
    size_t n = strftime(out, sizeof(out), fmt, tmv);
    if (!wdst)
      return (long)n;
    size_t w = n < wmax - 1 ? n : (wmax ? wmax - 1 : 0);
    for (size_t j = 0; j < w; j++) wdst[j] = (unsigned char)out[j];
    if (wmax) wdst[w] = 0;
    return (long)n;
  }
  case EOM_LC_mlock: return result(hook_mlock((const void *)(uintptr_t)a, (size_t)b));
  case EOM_LC_mlockall: return result(hook_mlockall((int)a));
  case EOM_LC_munlockall: return result(hook_munlockall());
  case EOM_LC_munlock: return result(hook_munlock((const void *)(uintptr_t)a, (size_t)b));
  case EOM_LC_lockf: case EOM_LC_lockf64: return result(lockf((int)a, (int)b, (off_t)c));
  case EOM_LC___libc_res_queriesmatch: return 0;
  case EOM_LC___libc_res_nameinquery: return 0;
  case EOM_LC_rand_r: {
    unsigned *seed = (unsigned *)(uintptr_t)a;
    if (!seed) return 0;
    *seed = *seed * 1103515245u + 12345u;
    return (int)((*seed >> 16) & 0x7fff);
  }
  case EOM_LC_wcscspn:
    return (long)wcscspn((const wchar_t *)(uintptr_t)a, (const wchar_t *)(uintptr_t)b);
  case EOM_LC_wcsstr:
    return (long)(uintptr_t)wcsstr((const wchar_t *)(uintptr_t)a,
                                  (const wchar_t *)(uintptr_t)b);
  case EOM_LC_getnetbyaddr:
    return (long)(uintptr_t)getnetbyaddr((uint32_t)a, (int)b);
  case EOM_LC_getnetbyname:
    return (long)(uintptr_t)getnetbyname((const char *)(uintptr_t)a);
  case EOM_LC___sysconf: return sysconf((int)a);
  case EOM_LC_glob_pattern_p: {
    const char *pattern = (const char *)(uintptr_t)a;
    int quote = (int)b, open = 0;
    if (!pattern) return 0;
    for (const char *p = pattern; *p; p++) {
      if (quote && *p == '\\') { if (!*++p) break; continue; }
      if (*p == '?' || *p == '*') return 1;
      if (*p == '[') open = 1;
      else if (*p == ']' && open) return 1;
    }
    return 0;
  }
  case EOM_LC_wcscoll: {
    const int *x = (const int *)(uintptr_t)a, *y = (const int *)(uintptr_t)b;
    while (x && y && *x && *x == *y) { x++; y++; }
    if (!x || !y) return 0;
    return (long)(*x - *y);
  }
  case EOM_LC_ungetwc:
    /* C locale: one byte per wide character. */
    return dispatch(EOM_LC_ungetc, (long)(unsigned char)(int)a, b, 0, 0, 0, 0);
  case EOM_LC_mbrtoc32: {
    /* C locale: one byte per char32_t, stateless. */
    int *pc32 = (int *)(uintptr_t)a;
    const unsigned char *src = (const unsigned char *)(uintptr_t)b;
    if (!src)
      return 0;
    if (!c)
      return -2;
    if (!*src) {
      if (pc32) *pc32 = 0;
      return 0;
    }
    if (pc32) *pc32 = *src;
    return 1;
  }
  case EOM_LC___fseterr: {
    guest_FILE *f = guest_file_get((void *)(uintptr_t)a);
    if (f) f->error = 1;
    return 0;
  }
  case EOM_LC_getservbyport_r: {
    static char *no_aliases[1] = {0};
    struct servent *rbuf = (struct servent *)(uintptr_t)c;
    char *buf = (char *)(uintptr_t)d;
    size_t buflen = (size_t)e;
    struct servent **res = (struct servent **)(uintptr_t)f;
    if (res) *res = NULL;
    if (!rbuf || !buf || !res) return 22;
    struct servent *sv = getservbyport((int)a, (const char *)(uintptr_t)b);
    if (!sv) return 0;
    size_t need = strlen(sv->s_name) + 1 + strlen(sv->s_proto) + 1;
    if (need > buflen) return 34; /* ERANGE */
    char *p = buf;
    memcpy(p, sv->s_name, strlen(sv->s_name) + 1); rbuf->s_name = p; p += strlen(p) + 1;
    memcpy(p, sv->s_proto, strlen(sv->s_proto) + 1); rbuf->s_proto = p;
    rbuf->s_port = sv->s_port;
    rbuf->s_aliases = no_aliases;
    *res = rbuf;
    return 0;
  }
  case EOM_LC_epoll_create: return result(hook_epoll_create1(0));
  case EOM_LC_epoll_create1: return result(hook_epoll_create1((int)a));
  case EOM_LC_pcre2_set_character_tables_8: return 0;
  case EOM_LC_div: {
    div_t qr = div((int)a, (int)b);
    return (long)((uint64_t)(uint32_t)qr.quot |
                  ((uint64_t)(uint32_t)qr.rem << 32));
  }
  case EOM_LC_ldiv: {
    ldiv_t qr = ldiv((long)a, (long)b);
    extern void *eom_cur_frame(void);
    uint64_t *fr = eom_cur_frame();
    if (fr) fr[1] = (uint64_t)qr.rem; /* second word of the struct return */
    return (long)qr.quot;
  }
  case EOM_LC_lldiv: {
    lldiv_t qr = lldiv((long long)a, (long long)b);
    extern void *eom_cur_frame(void);
    uint64_t *fr = eom_cur_frame();
    if (fr) fr[1] = (uint64_t)qr.rem;
    return (long)qr.quot;
  }
  case EOM_LC_backtrace_symbols: {
    void *const *frames = (void *const *)(uintptr_t)a;
    int n = (int)b;
    if (n < 0) return 0;
    char **out = eom_stub_malloc(((size_t)n + 1) * sizeof(*out));
    if (!out) return 0;
    for (int i = 0; i < n; i++) {
      char buf[64];
      int len = snprintf(buf, sizeof(buf), "[%p]", frames ? frames[i] : NULL) + 1;
      out[i] = eom_stub_malloc((size_t)len);
      if (out[i]) memcpy(out[i], buf, (size_t)len);
    }
    out[n] = NULL;
    return (long)out;
  }
  case EOM_LC_backtrace_symbols_fd: {
    void *const *frames = (void *const *)(uintptr_t)a;
    int n = (int)b, fd = (int)c;
    for (int i = 0; i < n; i++) {
      char buf[64];
      int len = snprintf(buf, sizeof(buf), "[%p]\n", frames ? frames[i] : NULL);
      (void)hook_write_g(fd, buf, (size_t)len);
    }
    return 0;
  }
  case EOM_LC_bsd_signal:
    return (long)guest_signal((int)a, (void *)(uintptr_t)b);
  case EOM_LC___sysv_signal:
    return (long)guest_signal((int)a, (void *)(uintptr_t)b);
  case EOM_LC_vsscanf:
    return guest_vsscanf((const char *)a, (const char *)b,
                         (guest_va_list *)(uintptr_t)c);
  case EOM_LC_getprotobynumber: return (long)getprotobynumber((int)a);
  case EOM_LC_getservbyport:
    return (long)getservbyport((int)a, (const char *)(uintptr_t)b);
  case EOM_LC___freadahead: return 0;
  case EOM_LC_tee: return -1; /* Darwin has no pipe tee */
  case EOM_LC_crypt_r: return 0;
  case EOM_LC___res_state: {
    static char state[1024];
    return (long)(uintptr_t)state;
  }
  case EOM_LC_sched_setaffinity: return 0; /* single scheduler on the host */
  case EOM_LC_c32rtomb: {
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    return (long)wcrtomb((char *)(uintptr_t)a, (wchar_t)(uint32_t)b, &st);
  }
  case EOM_LC_futimes:
    return result(futimes((int)a, (const struct timeval *)(uintptr_t)b));
  case EOM_LC_wcscat:
    return (long)(uintptr_t)wcscat((wchar_t *)(uintptr_t)a,
                                  (const wchar_t *)(uintptr_t)b);
  case EOM_LC_getprotobyname:
    return (long)getprotobyname((const char *)(uintptr_t)a);
  case EOM_LC_getservbyname:
    return (long)getservbyname((const char *)(uintptr_t)a,
                               (const char *)(uintptr_t)b);
  case EOM_LC_res_query: return -1;
  case EOM_LC_epoll_pwait:
    return result(hook_epoll_pwait((int)a, (void *)(uintptr_t)b, (int)c,
                                  (int)d, NULL, 0));
  case EOM_LC___stpcpy:
    return (long)(uintptr_t)stpcpy((char *)(uintptr_t)a,
                                  (const char *)(uintptr_t)b);
  case EOM_LC___getpagesize: return getpagesize();
  /* glibc: __getclktck(), the profiling clock (100 on Linux/arm64). */
  case EOM_LC___profile_frequency: return sysconf(_SC_CLK_TCK);
  case EOM_LC_sigwait: {
    const uint64_t *set = (const uint64_t *)(uintptr_t)a;
    int *out = (int *)(uintptr_t)b;
    if (!set || !out) { guest_errno = 22; return -1; }
    sigset_t host;
    sigemptyset(&host);
    for (int s = 1; s < 32; s++)
      if (set[(s - 1) / 64] & (UINT64_C(1) << ((s - 1) % 64)))
        sigaddset(&host, s);
    return result(sigwait(&host, out));
  }
  case EOM_LC_sigset:
    return (long)guest_signal((int)a, (void *)(uintptr_t)b);
  case EOM_LC_setlogmask: return setlogmask((int)a);
  case EOM_LC_ether_ntoa:
    return (long)(uintptr_t)ether_ntoa((const struct ether_addr *)(uintptr_t)a);
  case EOM_LC_ether_aton:
    return (long)(uintptr_t)ether_aton((const char *)(uintptr_t)a);
  case EOM_LC___gconv_destroy_spec: return 0;
  case EOM_LC_ntp_gettimex: {
    struct timeval tv;
    if (!gettimeofday(&tv, NULL)) {
      memcpy((void *)(uintptr_t)a, &tv, sizeof(tv));
      memset((char *)(uintptr_t)a + sizeof(tv), 0, 32);
    }
    return 0;
  }
  case EOM_LC_avc_context_to_sid: return -1;
  case EOM_LC_getpidcon:
    if (b) *(char **)(uintptr_t)b = NULL;
    return -1;
  case EOM_LC_setexeccon: return 0;
  case EOM_LC_selinux_trans_to_raw_context:
  case EOM_LC_selinux_raw_to_trans_context:
    if (b) *(char **)(uintptr_t)b = NULL;
    return -1;
  case EOM_LC_gethostbyname2:
    return (long)gethostbyname2((const char *)(uintptr_t)a, (int)b);
  case EOM_LC_res_init: case EOM_LC___res_init: return -1;
  case EOM_LC_endusershell: endusershell(); return 0;
  case EOM_LC_ether_ntohost:
    return ether_ntohost((char *)(uintptr_t)a,
                         (const struct ether_addr *)(uintptr_t)b);
  case EOM_LC_ptrace: guest_errno = 38; return -1;
  case EOM_LC_forkpty: guest_errno = 38; return -1;
  case EOM_LC_vsyslog: {
    char msg[2048];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, sizeof(msg),
                        (const char *)(uintptr_t)b,
                        (guest_va_list *)(uintptr_t)c);
    syslog((int)a, "%s", msg);
    return 0;
  }
  case EOM_LC_epoll_ctl:
    return result(hook_epoll_ctl((int)a, (int)b, (int)c, (void *)(uintptr_t)d));
  case EOM_LC_epoll_wait:
    return result(hook_epoll_pwait((int)a, (void *)(uintptr_t)b, (int)c, (int)d, NULL, 0));
  case EOM_LC_getservbyname_r: {
    static char *no_aliases[1] = {0};
    struct servent *rbuf = (struct servent *)(uintptr_t)c;
    char *buf = (char *)(uintptr_t)d;
    size_t buflen = (size_t)e;
    struct servent **res = (struct servent **)(uintptr_t)f;
    if (res) *res = NULL;
    if (!rbuf || !buf || !res) return 22;
    struct servent *sv = getservbyname((const char *)(uintptr_t)a,
                                       (const char *)(uintptr_t)b);
    if (!sv) return 0;
    size_t need = strlen(sv->s_name) + 1 + strlen(sv->s_proto) + 1;
    if (need > buflen) return 34;
    char *p = buf;
    memcpy(p, sv->s_name, strlen(sv->s_name) + 1); rbuf->s_name = p; p += strlen(p) + 1;
    memcpy(p, sv->s_proto, strlen(sv->s_proto) + 1); rbuf->s_proto = p;
    rbuf->s_port = sv->s_port;
    rbuf->s_aliases = no_aliases;
    *res = rbuf;
    return 0;
  }
  case EOM_LC_inotify_init1: return hook_inotify_init1((int)a);
  case EOM_LC_accept4:
    return result(hook_accept4((int)a, (void *)(uintptr_t)b, (int *)(uintptr_t)c, (int)d));
  case EOM_LC_tsearch:
    return (long)(uintptr_t)guest_tsearch((const void *)(uintptr_t)a, (void **)(uintptr_t)b,
                                         (int (*)(const void *, const void *))(uintptr_t)c);
  case EOM_LC_tfind:
    return (long)(uintptr_t)guest_tfind((const void *)(uintptr_t)a, (void *const *)(uintptr_t)b,
                                       (int (*)(const void *, const void *))(uintptr_t)c);
  case EOM_LC_tdelete:
    return (long)(uintptr_t)guest_tdelete((const void *)(uintptr_t)a, (void **)(uintptr_t)b,
                                         (int (*)(const void *, const void *))(uintptr_t)c);
    case EOM_LC_tdestroy:
    guest_tdestroy((guest_tnode *)(uintptr_t)a, (void (*)(void *))(uintptr_t)b);
    return 0;
  case EOM_LC_lfind:
    return (long)(uintptr_t)guest_lfind((const void *)(uintptr_t)a, (const void *)(uintptr_t)b,
                                       (size_t *)(uintptr_t)c, (size_t)d,
                                       (int (*)(const void *, const void *))(uintptr_t)e);
  case EOM_LC_vswprintf: {
    guest_va_list ap;
    if (!d) { guest_errno = 22; return -1; }
    memcpy(&ap, (void *)(uintptr_t)d, sizeof(ap));
    int *wdst = (int *)(uintptr_t)a;
    size_t wmax = (size_t)b;
    const int *wfmt = (const int *)(uintptr_t)c;
    char fmt[256], out[1024];
    size_t k = 0;
    while (wfmt && wfmt[k] && k < sizeof(fmt) - 1 && wfmt[k] < 128) {
      fmt[k] = (char)wfmt[k];
      k++;
    }
    fmt[k] = 0;
    int produced = guest_vsnprintf_chk(out, sizeof out, 0, sizeof out, fmt, &ap);
    if (produced < 0) return -1;
    size_t w = (size_t)produced < wmax - 1 ? (size_t)produced : (wmax ? wmax - 1 : 0);
    for (size_t j = 0; j < w; j++) wdst[j] = (unsigned char)out[j];
    if (wmax) wdst[w] = 0;
    return produced;
  }
  case EOM_LC_lsearch:
    return (long)(uintptr_t)guest_lsearch((const void *)(uintptr_t)a, (void *)(uintptr_t)b,
                                         (size_t *)(uintptr_t)c, (size_t)d,
                                         (int (*)(const void *, const void *))(uintptr_t)e);
  case EOM_LC_swprintf: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) { guest_errno = 38; return -1; }
    int *wdst = (int *)(uintptr_t)a;
    size_t wmax = (size_t)b;
    const int *wfmt = (const int *)(uintptr_t)c;
    char fmt[256], out[1024];
    size_t k = 0;
    while (wfmt && wfmt[k] && k < sizeof(fmt) - 1 && wfmt[k] < 128) {
      fmt[k] = (char)wfmt[k];
      k++;
    }
    fmt[k] = 0;
    int produced = guest_vsnprintf_chk(out, sizeof out, 0, sizeof out, fmt, &ap);
    if (produced < 0) return -1;
    size_t w = (size_t)produced < wmax - 1 ? (size_t)produced : (wmax ? wmax - 1 : 0);
    for (size_t j = 0; j < w; j++) wdst[j] = (unsigned char)out[j];
    if (wmax) wdst[w] = 0;
    return produced;
  }
  case EOM_LC_clock: return (long)clock();
  case EOM_LC_mremap:
    return result(hook_mremap((void *)(uintptr_t)a, (size_t)b, (size_t)c, (int)d, (void *)(uintptr_t)e));
  case EOM_LC_qsort_r:
    guest_qsort_r((void *)(uintptr_t)a, (size_t)b, (size_t)c,
                  (int (*)(const void *, const void *, void *))(uintptr_t)d,
                  (void *)(uintptr_t)e);
    return 0;
  case EOM_LC___sched_cpucount: {
    const unsigned char *set = (const unsigned char *)(uintptr_t)b;
    long count = 0;
    for (size_t i = 0; set && i < (size_t)a; i++)
      count += __builtin_popcount(set[i]);
    return count;
  }
  case EOM_LC_pthread_condattr_setclock:
    if (!a) return 22;
    *(int *)(uintptr_t)a = (int)b; /* CLOCK_REALTIME=0, CLOCK_MONOTONIC=1 */
    return 0;
  case EOM_LC_pthread_condattr_getclock:
    if (!a || !b) return 22;
    *(int *)(uintptr_t)b = *(const int *)(uintptr_t)a;
    return 0;
  case EOM_LC_issetugid: return issetugid();
  case EOM_LC_memccpy: return (long)(uintptr_t)memccpy((void *)(uintptr_t)a,(const void *)(uintptr_t)b,(int)c,(size_t)d);
  case EOM_LC_pthread_atfork:
    return guest_pthread_atfork((void (*)(void))(uintptr_t)a, (void (*)(void))(uintptr_t)b, (void (*)(void))(uintptr_t)c);
  case EOM_LC_posix_madvise: {
    /* POSIX variant returns an error number instead of -1/errno. */
    if (madvise((void *)(uintptr_t)a, (size_t)b, (int)c))
      return errno;
    return 0;
  }
  case EOM_LC_fetestexcept:
  case EOM_LC_feclearexcept: {
    /* Linux FE_* flag bits vs FPSR IOC|DZC|OFC|UFC|IXC (bit1..bit4 shifted). */
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    uint64_t fpsr = frame[552 / 8];
    uint64_t linux = (fpsr & 1) | ((fpsr & 0x1e) << 1);
    if (id == EOM_LC_fetestexcept)
      return (long)(linux & (uint64_t)a);
    uint64_t want = ((uint64_t)a & 0x1e) >> 1;
    frame[552 / 8] = fpsr & ~want;
    return 0;
  }
  case EOM_LC_shm_open: {
    const char *name = (const char *)(uintptr_t)a;
    if (!name) { guest_errno = 22; return -1; }
    char path[4096];
    snprintf(path, sizeof path, "/dev/shm/%s", name[0] == '/' ? name + 1 : name);
    return result(hook_openat(-100, path, (int)b, (int)c));
  }
  case EOM_LC_shm_unlink: {
    const char *name = (const char *)(uintptr_t)a;
    if (!name) { guest_errno = 22; return -1; }
    char path[4096];
    snprintf(path, sizeof path, "/dev/shm/%s", name[0] == '/' ? name + 1 : name);
    return result(hook_unlinkat(-100, path, 0));
  }
  case EOM_LC_pthread_setschedparam: return 0;
  case EOM_LC_pthread_getschedparam:
    if (c) *(int *)(uintptr_t)c = 0;      /* SCHED_OTHER */
    if (d) memset((void *)(uintptr_t)d, 0, 8); /* sched_param */
    return 0;
  case EOM_LC_asprintf: {
    guest_variadic_regs regs;
    guest_va_list ap;
    char **out = (char **)(uintptr_t)a;
    const char *fmt = (const char *)(uintptr_t)b;
    if (!out || !fmt || guest_variadic_ap(2, &ap, &regs)) { guest_errno = 22; return -1; }
    *out = NULL;
    int required = guest_vsnprintf_chk(NULL, 0, 0, SIZE_MAX, fmt, &ap);
    if (required < 0) return -1;
    char *buffer = eom_stub_malloc((size_t)required + 1);
    if (!buffer) { guest_errno = 12; return -1; }
    if (guest_variadic_ap(2, &ap, &regs)) { eom_stub_free(buffer); return -1; }
    int written = guest_vsnprintf_chk(buffer, (size_t)required + 1, 0,
                                      (size_t)required + 1, fmt, &ap);
    if (written < 0) { eom_stub_free(buffer); return -1; }
    *out = buffer;
    return written;
  }
  case EOM_LC_pthread_setname_np: {
    const char *name = (const char *)(uintptr_t)b;
    if (!a || !name) return 22;
    char buf[16];
    size_t k = 0;
    while (name[k] && k < sizeof(buf) - 1) { buf[k] = name[k]; k++; }
    buf[k] = 0;
    return pthread_setname_np(buf);
  }
  case EOM_LC_pthread_getname_np: {
    guest_thread *t = (guest_thread *)(uintptr_t)a;
    if (!t || !b) return 22;
    return pthread_getname_np(t->host ? t->host : pthread_self(),
                              (char *)(uintptr_t)b, (size_t)c);
  }
  case EOM_LC_pthread_attr_setguardsize:
    return 0; /* guest stacks are not host thread stacks */
  case EOM_LC_pthread_kill:
    return result(hook_kill((int)hook_getpid(), (int)b));
  case EOM_LC_pthread_mutex_timedlock:
    return a ? guest_mutex_lock((int *)(uintptr_t)a) : 22;
  case EOM_LC_pthread_mutex_consistent: return 0;
  case EOM_LC_ftok: return ftok((const char *)(uintptr_t)a, (int)b);
  case EOM_LC_pthread_rwlockattr_setpshared:
    return 0;
  case EOM_LC_pthread_getconcurrency: return 0;
  case EOM_LC_pthread_tryjoin_np: {
    guest_thread *t = (guest_thread *)(uintptr_t)a;
    if (!t || t->is_main || t->joined || t->detached) return 22;
    if (!pthread_kill(t->host, 0)) return 16; /* EBUSY: still running */
    void *r = NULL;
    int rc = pthread_join(t->host, &r);
    if (rc) return rc;
    t->joined = 1;
    if (b) *(void **)(uintptr_t)b = t->retval ? t->retval : r;
    return 0;
  }
  case EOM_LC_inet_addr: return (long)inet_addr((const char *)(uintptr_t)a);
  case EOM_LC_inet_makeaddr: {
    /* Classful network number to address; same layout as glibc and musl. */
    uint32_t net = (uint32_t)a, host = (uint32_t)b, address;
    if (net <= 0x7f)
      address = (net << 24) | (host & 0xffffff);
    else if (net <= 0xffff)
      address = (net << 16) | (host & 0xffff);
    else if (net <= 0xffffff)
      address = (net << 8) | (host & 0xff);
    else
      address = net | host;
    return (long)__builtin_bswap32(address);
  }
  case EOM_LC_backtrace: return backtrace((void **)(uintptr_t)a, (int)b);
  case EOM_LC_clock_nanosleep:
    return result(hook_clock_nanosleep((int)a, (int)b,
                                       (const struct timespec *)(uintptr_t)c,
                                       (struct timespec *)(uintptr_t)d));
  case EOM_LC_sched_setscheduler: {
    /* No real-time scheduling on the host: SCHED_OTHER is accepted as-is. */
    int policy = (int)b;
    if (policy != 0) { guest_errno = 22; return -1; }
    const int *param = (const int *)(uintptr_t)c;
    if (param) setpriority(PRIO_PROCESS, (int)a, param[0]);
    return 0;
  }
  case EOM_LC_sched_getscheduler:
    if (c) *(int *)(uintptr_t)c = 0;
    return 0;
  case EOM_LC_eventfd_read: {
    uint64_t v = 0;
    if (hook_read_g((int)a, &v, 8) != 8) return -1;
    if (b) *(uint64_t *)(uintptr_t)b = v;
    return 0;
  }
  case EOM_LC_eventfd_write: {
    uint64_t v = (uint64_t)b;
    return hook_write_g((int)a, &v, 8) == 8 ? 0 : -1;
  }
  case EOM_LC_utime: {
    const long *times = (const long *)(uintptr_t)b;
    struct timespec ts[2];
    if (times) {
      ts[0].tv_sec = times[0]; ts[0].tv_nsec = 0;
      ts[1].tv_sec = times[1]; ts[1].tv_nsec = 0;
    }
    return result(hook_utimensat(-100, (const char *)(uintptr_t)a, times ? ts : NULL, 0));
  }
  case EOM_LC_timerfd_create:
    return result(hook_timerfd_create((int)a, (int)b));
  case EOM_LC_timerfd_settime:
    return result(hook_timerfd_settime((int)a, (int)b, (const void *)(uintptr_t)c,
                                       (void *)(uintptr_t)d));
  case EOM_LC_timerfd_gettime:
    return result(hook_timerfd_gettime((int)a, (void *)(uintptr_t)b));
  case EOM_LC_pthread_barrier_init:
    if (!a) return 22;
    ((int *)(uintptr_t)a)[0] = (int)c; /* threshold */
    ((int *)(uintptr_t)a)[1] = 0;      /* waiting */
    ((int *)(uintptr_t)a)[2] = 0;      /* generation */
    return 0;
  case EOM_LC_pthread_barrier_destroy:
    return a ? 0 : 22;
  case EOM_LC_pthread_barrier_wait: {
    int *b = (int *)(uintptr_t)a;
    if (!b || b[0] <= 0) return 22;
    int gen = __atomic_load_n(&b[2], __ATOMIC_ACQUIRE);
    if (__atomic_add_fetch(&b[1], 1, __ATOMIC_ACQ_REL) == b[0]) {
      __atomic_store_n(&b[1], 0, __ATOMIC_RELEASE);
      __atomic_add_fetch(&b[2], 1, __ATOMIC_RELEASE);
      __ulock_wake(EOM_UL_COMPARE_AND_WAIT, &b[2], EOM_ULF_WAKE_ALL);
      return -1; /* PTHREAD_BARRIER_SERIAL_THREAD */
    }
    while (__atomic_load_n(&b[2], __ATOMIC_ACQUIRE) == gen)
      __ulock_wait(EOM_UL_COMPARE_AND_WAIT, &b[2], (uint64_t)(unsigned)gen, 0);
    return 0;
  }
  case EOM_LC_pthread_getaffinity_np: {
    void *mask = (void *)(uintptr_t)c;
    size_t size = (size_t)b;
    if (!mask || !size) return 22;
    memset(mask, 0, size);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    for (long i = 0; i < ncpu && (size_t)i < size * 8; i++)
      ((unsigned char *)mask)[i / 8] |= (unsigned char)(1u << (i % 8));
    if (getenv("GLPROCDBG")) fprintf(stderr, "[ENV] getaffinity np cpu=%ld size=%zu\n", ncpu, size);
    return 0;
  }
  case EOM_LC_pthread_setaffinity_np: return 0;
  case EOM_LC_sched_getcpu: return 0;
  case EOM_LC_pthread_getcpuclockid:
    if (!b) return 22;
    *(int *)(uintptr_t)b = 3; /* CLOCK_THREAD_CPUTIME_ID */
    return 0;
  case EOM_LC_initstate:
    return (long)(uintptr_t)initstate((unsigned)a, (char *)(uintptr_t)b, (size_t)c);
  case EOM_LC_setstate: return (long)(uintptr_t)setstate((char *)(uintptr_t)a);
  case EOM_LC_fgetwc: {
    int ch = guest_fgetc((void *)(uintptr_t)a);
    return ch < 0 ? (long)0xffffffffu : (long)ch; /* WEOF */
  }
  case EOM_LC_getutline: {
    short type = 0;
    char line[32];
    memcpy(&type, (const void *)(uintptr_t)a, sizeof(type));
    memcpy(line, (const void *)((uintptr_t)a + 8), sizeof(line));
    unsigned char *e;
    while ((e = guest_utmp_next())) {
      short et = 0;
      memcpy(&et, e, sizeof(et));
      if (et == type && !memcmp(e + 8, line, sizeof(line)))
        return (long)(uintptr_t)e;
    }
    return 0;
  }
  case EOM_LC_getutent: return (long)(uintptr_t)guest_utmp_next();
  case EOM_LC_getutxid: {
    short type = 0;
    char id[4];
    memcpy(&type, (const void *)(uintptr_t)a, sizeof(type));
    memcpy(id, (const void *)((uintptr_t)a + 40), sizeof(id));
    unsigned char *e;
    while ((e = guest_utmp_next())) {
      short et = 0;
      memcpy(&et, e, sizeof(et));
      if (et == type && !memcmp(e + 40, id, sizeof(id)))
        return (long)(uintptr_t)e;
    }
    return 0;
  }
  case EOM_LC_getutxline: {
    short type = 0;
    char line[32];
    memcpy(&type, (const void *)(uintptr_t)a, sizeof(type));
    memcpy(line, (const void *)((uintptr_t)a + 8), sizeof(line));
    unsigned char *e;
    while ((e = guest_utmp_next())) {
      short et = 0;
      memcpy(&et, e, sizeof(et));
      if (et == type && !memcmp(e + 8, line, sizeof(line)))
        return (long)(uintptr_t)e;
    }
    return 0;
  }
  case EOM_LC_getutid: {
    short type = 0;
    char id[4];
    memcpy(&type, (const void *)(uintptr_t)a, sizeof(type));
    memcpy(id, (const void *)((uintptr_t)a + 40), sizeof(id));
    unsigned char *e;
    while ((e = guest_utmp_next())) {
      short et = 0;
      memcpy(&et, e, sizeof(et));
      if (et == type && !memcmp(e + 40, id, sizeof(id)))
        return (long)(uintptr_t)e;
    }
    return 0;
  }
  case EOM_LC_pututline: return 0;
  case EOM_LC_setutent: guest_utmp_rewind(); return 0;
  case EOM_LC_endutent: guest_utmp_close(); return 0;
  case EOM_LC_utmpname:
    guest_utmp_close();
    snprintf(guest_utmp_path, sizeof(guest_utmp_path), "%s",
             a ? (const char *)(uintptr_t)a : "/var/run/utmp");
    return 0;
  case EOM_LC_fgetws: {
    wchar_t *ws = (wchar_t *)(uintptr_t)a;
    int n = (int)b;
    if (!ws || n <= 0) { guest_errno = 22; return 0; }
    int i = 0;
    while (i < n - 1) {
      int ch = guest_fgetc((void *)(uintptr_t)c);
      if (ch < 0) break;
      ws[i++] = (wchar_t)ch;
      if (ch == '\n') break;
    }
    if (!i) return 0;
    ws[i] = 0;
    return (long)(uintptr_t)ws;
  }
  case EOM_LC_fopencookie: {
    /* Callback-backed streams are not bridged: report failure instead of
     * handing a Darwin FILE to the guest. */
    guest_errno = 38;
    return 0;
  }
  case EOM_LC___fpurge: return 0;
  case EOM_LC_vfscanf: {
    guest_FILE *file = guest_file_get((void *)(uintptr_t)a);
    if (!file || !c) { guest_errno = 22; return -1; }
    guest_va_list ap;
    memcpy(&ap, (void *)(uintptr_t)c, sizeof ap);
    char line[4096];
    if (!guest_fgets(line, sizeof line, file)) return -1;
    return guest_vsscanf(line, (const char *)(uintptr_t)b, &ap);
  }
  case EOM_LC_tss_create:
    return guest_pthread_key_create((unsigned *)(uintptr_t)a,
                                    (void (*)(void *))(uintptr_t)b);
  case EOM_LC_tss_set:
    return guest_pthread_setspecific((unsigned)a, (const void *)(uintptr_t)b);
  case EOM_LC_tss_get:
    return (long)(uintptr_t)guest_pthread_getspecific((unsigned)a);
  case EOM_LC_tss_delete:
    return guest_pthread_key_delete((unsigned)a);
  case EOM_LC_wcstol: case EOM_LC_wcstoul: case EOM_LC_wcstoll: case EOM_LC_wcstoull: {
    const int *ws = (const int *)(uintptr_t)a;
    char buf[512];
    size_t k = 0;
    while (ws && ws[k] && k < sizeof(buf) - 1) { buf[k] = (char)ws[k]; k++; }
    buf[k] = 0;
    char *end = 0;
    long long v = 0;
    if (id == EOM_LC_wcstol) v = strtol(buf, &end, (int)c);
    else if (id == EOM_LC_wcstoul) v = (long long)strtoul(buf, &end, (int)c);
    else if (id == EOM_LC_wcstoll) v = strtoll(buf, &end, (int)c);
    else v = (long long)strtoull(buf, &end, (int)c);
    if (b) *(int **)(uintptr_t)b = (int *)(uintptr_t)(ws + (end ? (size_t)(end - buf) : 0));
    return (long)v;
  }
  case EOM_LC_sem_init:
    if (!a) { guest_errno = 22; return -1; }
    *(int *)(uintptr_t)a = (int)c;
    return 0;
  case EOM_LC_sem_destroy: return a ? 0 : -1;
  case EOM_LC_sem_post:
    if (!a) { guest_errno = 22; return -1; }
    __atomic_add_fetch((int *)(uintptr_t)a, 1, __ATOMIC_RELEASE);
    __ulock_wake(EOM_UL_COMPARE_AND_WAIT, (void *)(uintptr_t)a, 1);
    return 0;
  case EOM_LC_sem_wait: {
    if (!a) { guest_errno = 22; return -1; }
    int *v = (int *)(uintptr_t)a;
    for (;;) {
      int cur = __atomic_load_n(v, __ATOMIC_ACQUIRE);
      if (cur > 0 && __atomic_compare_exchange_n(v, &cur, cur - 1, 0,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
      __ulock_wait(EOM_UL_COMPARE_AND_WAIT, v, 0, 0);
    }
  }
  case EOM_LC_sem_trywait: {
    if (!a) { guest_errno = 22; return -1; }
    int *v = (int *)(uintptr_t)a;
    int cur = __atomic_load_n(v, __ATOMIC_ACQUIRE);
    while (cur > 0 && !__atomic_compare_exchange_n(v, &cur, cur - 1, 0,
                                                   __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
      ;
    if (cur > 0) return 0;
    guest_errno = 11; /* EAGAIN */
    return -1;
  }
  case EOM_LC_sem_getvalue:
    if (!a || !b) { guest_errno = 22; return -1; }
    *(int *)(uintptr_t)b = __atomic_load_n((int *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    return 0;
  case EOM_LC_sem_timedwait: {
    int *v = (int *)(uintptr_t)a;
    const struct timespec *ts = (const struct timespec *)(uintptr_t)b;
    if (!v) { guest_errno = 22; return -1; }
    for (;;) {
      int cur = __atomic_load_n(v, __ATOMIC_ACQUIRE);
      if (cur > 0 && __atomic_compare_exchange_n(v, &cur, cur - 1, 0,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
      struct timespec now;
      clock_gettime(CLOCK_REALTIME, &now);
      long long us = ts ? ((long long)ts->tv_sec - now.tv_sec) * 1000000LL +
                         ((long long)ts->tv_nsec - now.tv_nsec) / 1000
                        : -1;
      if (ts && us <= 0) { guest_errno = 110; return -1; } /* ETIMEDOUT */
      __ulock_wait(EOM_UL_COMPARE_AND_WAIT, v, 0,
                   ts ? (uint32_t)(us > 0x7fffffff ? 0x7fffffff : us) : 0);
    }
  }
  case EOM_LC_pthread_cancel: return 0; /* no asynchronous cancellation */
  case EOM_LC_pthread_testcancel: return 0;
  case EOM_LC_pthread_setcancelstate:
    if (b) *(int *)(uintptr_t)b = 0; /* old: PTHREAD_CANCEL_ENABLE */
    return 0;
  case EOM_LC_pthread_setcanceltype:
    if (b) *(int *)(uintptr_t)b = 0; /* old: PTHREAD_CANCEL_DEFERRED */
    return 0;
  case EOM_LC_sendmmsg: return result(hook_sendmmsg((int)a, (void *)(uintptr_t)b, (unsigned)c, (int)d));
  case EOM_LC_nl_langinfo_l: {
    extern char *guest_nl_langinfo(int item);
    (void)b; /* C locale: the locale object does not change the answer */
    return (long)(uintptr_t)guest_nl_langinfo((int)a);
  }
  case EOM_LC_ntohs: case EOM_LC_htons: return (long)(uint16_t)__builtin_bswap16((uint16_t)a);
  case EOM_LC_ntohl: case EOM_LC_htonl: return (long)(uint32_t)__builtin_bswap32((uint32_t)a);
  case EOM_LC_frexp: {
    /* FP-aware dispatcher: x in d0 (frame q0), exponent pointer in x0. */
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    double x;
    memcpy(&x, &frame[0], sizeof(x));
    int e = 0;
    double m = frexp(x, &e);
    if (a) *(int *)(uintptr_t)a = e;
    memcpy(&frame[0], &m, sizeof(m));
    return 0;
  }
  case EOM_LC_gcvt: {
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    double x;
    memcpy(&x, frame, sizeof(x));
    return (long)(uintptr_t)gcvt(x, (int)a, (char *)(uintptr_t)b);
  }
  case EOM_LC_floorl: {    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    unsigned __int128 bits;
    memcpy(&bits, frame, sizeof(bits));
    bits = guest_floor_binary128(bits);
    memcpy(frame, &bits, sizeof(bits));
    return 0;
  }
  case EOM_LC_nearbyintl: {
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    unsigned __int128 bits;
    memcpy(&bits, frame, sizeof(bits));
    bits = guest_rint_binary128(bits);
    memcpy(frame, &bits, sizeof(bits));
    return 0;
  }
  case EOM_LC_frexpl: {
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame) return 0;
    uint64_t lo = frame[0], hi = frame[1];
    int e = 0;    unsigned exp = (unsigned)((hi >> 48) & 0x7fff);
    if (exp != 0x7fff) {
      if (exp == 0) {
        if ((hi & 0x7fffffffffffULL) || lo) {
          exp = 1;
          while (!(hi & (1ULL << 48)) && ((hi & 0xffffffffffffULL) || lo)) {
            hi = (hi << 1) | (lo >> 63);
            lo <<= 1;
            exp--;
          }
          e = (int)exp - 16382;
          hi = (hi & 0x8000ffffffffffffULL) | (0x3ffeULL << 48);
        }
      } else {
        e = (int)exp - 16382;
        hi = (hi & 0x8000ffffffffffffULL) | (0x3ffeULL << 48);
      }
      frame[0] = lo;
      frame[1] = hi;
    }
    if (a) *(int *)(uintptr_t)a = e;
    return 0;
  }
  case EOM_LC_fesetround: {
    /* The trampoline restores FPCR after the handler: patch the saved value
     * (offset 544 in the save frame) so the rounding mode sticks. Linux
     * FE_* values already are the FPCR RMode bits. */
    extern void *eom_cur_frame(void);
    uint64_t *frame = eom_cur_frame();
    if (!frame || ((uint64_t)a & ~(uint64_t)0xc00000))
      return -1;
    frame[544 / 8] = (frame[544 / 8] & ~(uint64_t)0xc00000) | ((uint64_t)a & 0xc00000);
    return 0;
  }
  case EOM_LC_adjtimex: guest_errno = 38; return -1;
  case EOM_LC_mkstemp: case EOM_LC_mkstemp64: {
    char *tmpl = (char *)(uintptr_t)a;
    size_t n = 0;
    if (eom_temp_suffix(tmpl, &n)) { guest_errno = 22; return -1; }
    static unsigned counter;
    for (int tries = 0; tries < 100; tries++) {
      eom_temp_name(tmpl, n, counter++);
      long fd = hook_openat(-100, tmpl, 2 | 0100 | 0200 /* RDWR|CREAT|EXCL */, 0600);
      if (fd >= 0) return result(fd);
      if (guest_errno != 17) return -1; /* EEXIST */
    }
    guest_errno = 17; return -1;
  }
  case EOM_LC_mkdtemp: {
    char *tmpl = (char *)(uintptr_t)a;
    size_t n = 0;
    if (eom_temp_suffix(tmpl, &n)) { guest_errno = 22; return 0; }
    static unsigned counter;
    for (int tries = 0; tries < 100; tries++) {
      eom_temp_name(tmpl, n, counter++);
      if (hook_mkdirat(-100, tmpl, 0700) == 0) return (long)(uintptr_t)tmpl;
      if (guest_errno != 17) return 0;
    }
    guest_errno = 17; return 0;
  }
  case EOM_LC_mktemp: {
    char *tmpl = (char *)(uintptr_t)a;
    size_t n = 0;
    if (eom_temp_suffix(tmpl, &n)) { guest_errno = 22; if (tmpl) tmpl[0] = 0; return (long)(uintptr_t)tmpl; }
    static unsigned counter;
    for (int tries = 0; tries < 100; tries++) {
      eom_temp_name(tmpl, n, counter++);
      if (hook_faccessat(-100, tmpl, 0, 0) != 0 && guest_errno == 2)
        return (long)(uintptr_t)tmpl;
    }
    if (tmpl) tmpl[0] = 0;
    return (long)(uintptr_t)tmpl;
  }
  case EOM_LC_cfgetispeed: return ((const guest_termios *)(uintptr_t)a)->ispeed;
  case EOM_LC_cfgetospeed: return ((const guest_termios *)(uintptr_t)a)->ospeed;
  case EOM_LC_cfsetispeed: if (!a) { guest_errno = 22; return -1; } ((guest_termios *)(uintptr_t)a)->ispeed = (uint32_t)b; return 0;
  case EOM_LC_cfsetospeed: if (!a) { guest_errno = 22; return -1; } ((guest_termios *)(uintptr_t)a)->ospeed = (uint32_t)b; return 0;
  case EOM_LC_cfsetspeed: if (!a) { guest_errno = 22; return -1; } ((guest_termios *)(uintptr_t)a)->ispeed = ((guest_termios *)(uintptr_t)a)->ospeed = (uint32_t)b; return 0;
  case EOM_LC_cfmakeraw: {
    guest_termios *t = (guest_termios *)(uintptr_t)a;
    if (!t) return 0;
    /* Linux flag values: the guest struct uses the Linux ABI. */
    t->iflag &= ~(0x1u | 0x2u | 0x8u | 0x20u | 0x40u | 0x80u | 0x100u | 0x400u);
    t->oflag &= ~0x1u;
    t->lflag &= ~(0x8u | 0x40u | 0x2u | 0x1u | 0x8000u);
    t->cflag &= ~(0x30u | 0x100u);
    t->cflag |= 0x30u; /* CS8 */
    t->cc[6] = 1;      /* VMIN */
    t->cc[5] = 0;      /* VTIME */
    return 0;
  }
  case EOM_LC_tcdrain: return tcdrain((int)a);
  case EOM_LC_tcflush: {
    int q = (int)b;
    int hq = q == 0 ? TCIFLUSH : q == 1 ? TCOFLUSH : TCIOFLUSH;
    return tcflush((int)a, hq);
  }
  case EOM_LC_tcgetsid: return (long)getsid(0);
  case EOM_LC_tcsendbreak: return 0;
  case EOM_LC_regcomp: return regcomp((regex_t *)(uintptr_t)a, (const char *)(uintptr_t)b, (int)c);
  case EOM_LC_regexec: return regexec((const regex_t *)(uintptr_t)a, (const char *)(uintptr_t)b, (size_t)c, (regmatch_t *)(uintptr_t)d, (int)e);
  case EOM_LC_regerror: return (long)regerror((int)a, (const regex_t *)(uintptr_t)b, (char *)(uintptr_t)c, (size_t)d);
  case EOM_LC_regfree: regfree((regex_t *)(uintptr_t)a); return 0;
  case EOM_LC_popen: {
    const char *cmd = (const char *)(uintptr_t)a;
    const char *mode = (const char *)(uintptr_t)b;
    if (!cmd || !mode || (mode[0] != 'r' && mode[0] != 'w')) { guest_errno = 22; return 0; }
    int fds[2];
    if (pipe(fds)) return 0;
    int reading = mode[0] == 'r';
    int pid = guest_fork();
    if (pid < 0) { hook_close_fd(fds[0]); hook_close_fd(fds[1]); return 0; }
    if (pid == 0) {
      hook_dup2(fds[reading ? 1 : 0], reading ? 1 : 0);
      hook_close_fd(fds[0]);
      hook_close_fd(fds[1]);
      const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
      dispatch(EOM_LC_execve, (long)(uintptr_t)"/bin/sh", (long)(uintptr_t)argv,
               (long)(uintptr_t)startup.env, 0, 0, 0);
      hook_exit_group(127);
    }
    hook_close_fd(fds[reading ? 1 : 0]);
    guest_FILE *file = guest_file_new(fds[reading ? 0 : 1]);
    if (!file) { hook_close_fd(fds[reading ? 0 : 1]); return 0; }
    popen_remember(file, pid);
    return (long)(uintptr_t)file;
  }
  case EOM_LC_pclose: {
    void *stream = (void *)(uintptr_t)a;
    guest_FILE *file = guest_file_get(stream);
    int pid = popen_take(stream);
    if (file)
      guest_fclose(file);
    if (pid <= 0) { guest_errno = 10; return -1; }
    int status = 0;
    if (guest_waitpid(pid, &status, 0) < 0) return -1;
    return status;
  }
  case EOM_LC_system: {
    if (!a) return 1;
    int pid = guest_fork();
    if (pid < 0) return -1;
    if (pid == 0) {
      const char *argv[] = {"/bin/sh", "-c", (const char *)(uintptr_t)a, NULL};
      dispatch(EOM_LC_execve, (long)(uintptr_t)"/bin/sh", (long)(uintptr_t)argv,
               (long)(uintptr_t)startup.env, 0, 0, 0);
      hook_exit_group(127);
    }
    int status = 0;
    if (guest_waitpid(pid, &status, 0) < 0) return -1;
    return status;
  }
  case EOM_LC_daemon: {
    int no_chdir = (int)a, no_close = (int)b;
    int pid = guest_fork();
    if (pid < 0) return -1;
    if (pid > 0) hook_exit_group(0);
    if (hook_setsid() < 0) return -1;
    if (!no_chdir)
      hook_chdir("/");
    if (!no_close) {
      int fd = hook_openat(-100, "/dev/null", 2, 0);
      if (fd >= 0) {
        hook_dup2(fd, 0); hook_dup2(fd, 1); hook_dup2(fd, 2);
        if (fd > 2) hook_close_fd(fd);
      }
    }
    return 0;
  }
  case EOM_LC_execlp: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(1, &ap, &regs)) { guest_errno = 38; return -1; }
    char *argv[128];
    int n = 0;
    argv[n++] = (char *)(uintptr_t)a;
    while (n < 127) {
      uint64_t v = guest_va_gp(&ap);
      if (!v) break;
      argv[n++] = (char *)(uintptr_t)v;
    }
    argv[n] = 0;
    return dispatch(EOM_LC_execvp, a, (long)(uintptr_t)argv, 0, 0, 0, 0);
  }
  case EOM_LC_execle: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(1, &ap, &regs)) { guest_errno = 38; return -1; }
    char *argv[128];
    int n = 0;
    while (n < 127) {
      uint64_t v = guest_va_gp(&ap);
      if (!v) break;
      argv[n++] = (char *)(uintptr_t)v;
    }
    argv[n] = 0;
    uint64_t envp = guest_va_gp(&ap);
    return dispatch(EOM_LC_execve, a, (long)(uintptr_t)argv, (long)(uintptr_t)envp, 0, 0, 0);
  }
  case EOM_LC_crypt: guest_errno = 38; return 0;
  case EOM_LC___asprintf_chk: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(3, &ap, &regs)) { guest_errno = 38; return -1; }
    return dispatch(EOM_LC___vasprintf_chk, a, b, c, (long)(uintptr_t)&ap, 0, 0);
  }
  case EOM_LC_err: case EOM_LC_errx: {
    guest_variadic_regs regs;
    guest_va_list ap;
    int fixed = id == EOM_LC_err ? 3 : 2;
    if (guest_variadic_ap(fixed, &ap, &regs)) { guest_errno = 38; return -1; }
    const char *fmt = (const char *)(uintptr_t)(fixed == 3 ? c : b);
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, fmt, &ap);
    if (id == EOM_LC_err)
      fprintf(stderr, "%s: %s\n", msg, strerror((int)b));
    else
      fprintf(stderr, "%s\n", msg);
    dispatch(EOM_LC_exit, a, 0, 0, 0, 0, 0);
    return 0;
  }
  case EOM_LC_setdomainname: return 0;
  case EOM_LC_getdtablesize: return getdtablesize();
  case EOM_LC_renameat2:
    return result(hook_renameat2((int)a, (const char *)b, (int)c, (const char *)d, (int)e));
  case EOM_LC_strerror_r: return strerror_r((int)a, (char *)b, (size_t)c);
  case EOM_LC_iconv_open: return (long)guest_iconv_open((const char *)a, (const char *)b);
  case EOM_LC_iconv:
    return guest_iconv((void *)a, (char **)b, (size_t *)c, (char **)d, (size_t *)e);
  case EOM_LC_iconv_close: return guest_iconv_close((void *)a);
  case EOM_LC_random: return random();
  case EOM_LC_getwchar: return getwchar();
  case EOM_LC_mkfifoat: {
    char m[4096]; const char *p = map_guest_path_at((int)a, (const char *)b, 0, m, sizeof(m));
    return p ? result(mkfifo(p, (mode_t)c)) : -1;
  }
  case EOM_LC_mknodat:
    return result(hook_mknodat((int)a, (const char *)b, (int)c, (unsigned)d));
  case EOM_LC_flockfile: case EOM_LC_funlockfile: return 0;
  case EOM_LC_ftrylockfile: return 0;
  case EOM_LC_sigaltstack: {
    struct linux_stack { void *sp; int flags; int pad; unsigned long size; };
    struct linux_stack *lin = (void *)a, *lold = (void *)b, tmp;
    stack_t st, old;
    if (lin) {
      st.ss_sp = lin->sp;
      st.ss_size = lin->size;
      st.ss_flags = (lin->flags & 2) ? SS_DISABLE : (lin->flags & 1) ? SS_ONSTACK : 0;
    }
    int r = sigaltstack(lin ? &st : NULL, lold ? &old : NULL);
    if (r == 0 && lold) {
      tmp.sp = old.ss_sp;
      tmp.size = old.ss_size;
      tmp.flags = (old.ss_flags & SS_DISABLE) ? 2 : (old.ss_flags & SS_ONSTACK) ? 1 : 0;
      tmp.pad = 0;
      *lold = tmp;
    }
    return result(r);
  }
  case EOM_LC_warn: case EOM_LC_warnx: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(1, &ap, &regs)) { guest_errno = 38; return -1; }
    char msg[1024];
    guest_vsnprintf_chk(msg, sizeof(msg), 0, SIZE_MAX, (const char *)(uintptr_t)a, &ap);
    if (id == EOM_LC_warn)
      fprintf(stderr, "%s: %s\n", msg, strerror(guest_errno));
    else
      fprintf(stderr, "%s\n", msg);
    return 0;
  }
  case EOM_LC_execl: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(1, &ap, &regs)) { guest_errno = 38; return -1; }
    /* execl(path, arg0, arg1, ..., NULL): argv[0] is the first vararg,
     * not the path. */
    char *argv[128];
    int n = 0;
    while (n < 127) {
      uint64_t v = guest_va_gp(&ap);
      if (!v) break;
      argv[n++] = (char *)(uintptr_t)v;
    }
    argv[n] = 0;
    return dispatch(EOM_LC_execve, a, (long)(uintptr_t)argv,
                    (long)(uintptr_t)startup.env, 0, 0, 0);
  }
  case EOM_LC_sigdescr_np: return (long)strsignal((int)a);
  case EOM_LC_openpty:
    return openpty((int *)a, (int *)b, (char *)c, NULL, NULL);
  case EOM_LC_argp_parse: {
    int argc = (int)b;
    char **argv = (char **)(uintptr_t)c;
    if (e) *(int *)(uintptr_t)e = argc;
    for (int i = 1; argv && i < argc; i++)
      if (argv[i] && (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-?"))) {
        const char *name = argv[0] ? argv[0] : "?";
        const char *slash = strrchr(name, '/');
        char msg[1024];
        snprintf(msg, sizeof(msg), "Usage: %s [OPTION...]\n", slash ? slash + 1 : name);
        guest_fputs(msg, guest_stdout);
        break;
      }
    return 0;
  }
  case EOM_LC_mkostemp: case EOM_LC_mkostemp64: {
    int fd = mkstemp((char *)a);
    if (fd < 0) return -1;
    int flags = (int)b;
    if (flags & 0x80000) fcntl(fd, F_SETFD, FD_CLOEXEC);
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0 && (flags & (0x800 | 0x400)))
      fcntl(fd, F_SETFL, fl | (flags & 0x800 ? O_NONBLOCK : 0) | (flags & 0x400 ? O_APPEND : 0));
    return fd;
  }
  case EOM_LC_ctime_r: return (long)ctime_r((const time_t *)a, (char *)b);
  case EOM_LC_eaccess: {
    char m[4096]; const char *p = map_guest_path((const char *)a, m, sizeof(m));
    return p ? result(faccessat(AT_FDCWD, p, (int)b, AT_EACCESS)) : -1;
  }
  case EOM_LC_fpathconf: return result(fpathconf((int)a, (int)b));
  case EOM_LC_getdomainname: return result(getdomainname((char *)a, (int)b));
    case EOM_LC_getwc: return guest_fgetwc((void *)(uintptr_t)a);
  case EOM_LC_fscanf: case EOM_LC___isoc99_fscanf: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(2, &ap, &regs)) { guest_errno = 38; return -1; }
    guest_FILE *file = guest_file_get((void *)(uintptr_t)a);
    if (!file) return -1;
    char line[4096];
    if (!guest_fgets(line, sizeof line, file)) return -1;
    return guest_vsscanf(line, (const char *)(uintptr_t)b, &ap);
  }
  case EOM_LC___isoc99_vfscanf: {
    guest_FILE *file = guest_file_get((void *)(uintptr_t)a);
    if (!file) return -1;
    char line[4096];
    if (!guest_fgets(line, sizeof(line), file)) return -1;
    return guest_vsscanf(line, (const char *)(uintptr_t)b,
                         (guest_va_list *)(uintptr_t)c);
  }
  case EOM_LC_scanf: {
    guest_variadic_regs regs;
    guest_va_list ap;
    if (guest_variadic_ap(1, &ap, &regs)) { guest_errno = 38; return -1; }
    char line[4096];
    if (!guest_fgets(line, sizeof line, guest_stdin)) return -1;
    return guest_vsscanf(line, (const char *)(uintptr_t)a, &ap);
  }
  case EOM_LC_gethostbyaddr: return (long)(uintptr_t)gethostbyaddr((const void *)(uintptr_t)a, (socklen_t)b, (int)c);
  case EOM_LC_gethostbyname: return (long)(uintptr_t)gethostbyname((const char *)(uintptr_t)a);
  case EOM_LC_getlogin_r: return getlogin_r((char *)(uintptr_t)a, (size_t)b);
  case EOM_LC_getmntent_r: {
    guest_FILE *file = guest_file_get((void *)(uintptr_t)a);
    guest_mntent *mnt = (guest_mntent *)(uintptr_t)b;
    char *buf = (char *)(uintptr_t)c;
    int buflen = (int)d;
    if (!file || !mnt || !buf) return 0;
    guest_mntent *src = guest_getmntent(file);
    if (!src) return 0;
    const char *strs[4] = {src->name, src->directory, src->type, src->options};
    char **dst[4] = {&mnt->name, &mnt->directory, &mnt->type, &mnt->options};
    size_t used = 0;
    for (int i = 0; i < 4; i++) {
      const char *v = strs[i] ? strs[i] : "";
      size_t n = strlen(v) + 1;
      if (used + n > (size_t)buflen) return 0;
      memcpy(buf + used, v, n);
      *dst[i] = buf + used;
      used += n;
    }
    mnt->frequency = src->frequency;
    mnt->passno = src->passno;
    return (long)(uintptr_t)mnt;
  }
  case EOM_LC_getnameinfo: {
    /* Linux and Darwin NI_* bits differ: translate both ways. */
    int flags = (int)d, host_flags = 0;
    if (flags & 1) host_flags |= 0x2;   /* NUMERICHOST */
    if (flags & 2) host_flags |= 0x8;   /* NUMERICSERV */
    if (flags & 4) host_flags |= 0x1;   /* NOFQDN */
    if (flags & 8) host_flags |= 0x4;   /* NAMEREQD */
    if (flags & 16) host_flags |= 0x10; /* NUMERICSCOPE */
    if (flags & 32) host_flags |= 0x20; /* DGRAM */
    int r = getnameinfo((const struct sockaddr *)(uintptr_t)a, (socklen_t)b,
                        (char *)(uintptr_t)c, (socklen_t)(e & 0xffffffff),
                        (char *)(uintptr_t)((uint64_t)e >> 32), (socklen_t)((uint64_t)f & 0xffffffff),
                        host_flags);
    switch (r) {
    case 8: return -2;   /* EAI_NONAME */
    case 2: return -3;   /* EAI_AGAIN */
    case 3: return -4;   /* EAI_FAIL */
    case 5: return -6;   /* EAI_FAMILY */
    case 7: return -7;   /* EAI_SOCKTYPE */
    case 9: return -8;   /* EAI_SERVICE */
    case 6: return -10;  /* EAI_MEMORY */
    case -3: return -12; /* EAI_OVERFLOW */
    default: return r;
    }
  }
  case EOM_LC_getopt_long_only: return guest_getopt_long((int)a, (char *const *)(uintptr_t)b, (const char *)(uintptr_t)c, (const void *)(uintptr_t)d, (int *)(uintptr_t)e);
  case EOM_LC_getpwent: return (long)guest_getpwent();
  case EOM_LC_getspnam_r: if (d) *(void **)(uintptr_t)d = NULL; return 0;
  case EOM_LC_getusershell: return 0;
  case EOM_LC_initgroups: return 0;
  case EOM_LC_mount: guest_errno = 1; return -1;
  case EOM_LC_umount: guest_errno = 1; return -1;
  case EOM_LC_getcontext: case EOM_LC_setcontext: case EOM_LC_swapcontext:
    guest_errno = 38; return -1;
  case EOM_LC_makecontext: return 0;
  case EOM_LC_init_module: case EOM_LC_finit_module:
  case EOM_LC_delete_module: case EOM_LC_kexec_load:
    guest_errno = 1; return -1;
  case EOM_LC_fmemopen: guest_errno = 38; return 0;
  case EOM_LC_context_range_get: case EOM_LC_context_type_get:
  case EOM_LC_context_user_get: case EOM_LC_context_role_get:
    if (a) *(char **)(uintptr_t)a = NULL;
    return -1;
  case EOM_LC_security_compute_create_raw:
    if (d) *(char **)(uintptr_t)d = NULL;
    return -1;
  case EOM_LC_security_sid_to_context_raw:
    if (b) *(char **)(uintptr_t)b = NULL;
    if (c) *(uint32_t *)(uintptr_t)c = 0;
    return -1;
  case EOM_LC_security_context_to_sid_raw:
    if (c) *(uint32_t *)(uintptr_t)c = 0;
    return -1;
  case EOM_LC_security_getenforce: return 0;
  case EOM_LC_setsockcreatecon_raw: case EOM_LC_setfscreatecon_raw:
  case EOM_LC_setkeycreatecon_raw: case EOM_LC_setsockcreatecon:
  case EOM_LC_setfscreatecon: case EOM_LC_setkeycreatecon:
    return 0;
  case EOM_LC_getsockcreatecon_raw: case EOM_LC_getfscreatecon_raw:
  case EOM_LC_getkeycreatecon_raw: case EOM_LC_getsockcreatecon:
  case EOM_LC_getfscreatecon: case EOM_LC_getkeycreatecon:
    if (a) *(char **)(uintptr_t)a = NULL;
    return 0;
  case EOM_LC_quotactl: guest_errno = 1; return -1;
  case EOM_LC_mq_open: case EOM_LC_mq_close: case EOM_LC_mq_unlink:
  case EOM_LC_mq_send: case EOM_LC_mq_receive: case EOM_LC_mq_timedsend:
  case EOM_LC_mq_timedreceive: case EOM_LC_mq_notify:
    guest_errno = 38; return -1;
  case EOM_LC_move_mount: case EOM_LC_open_tree: case EOM_LC_fsopen:
  case EOM_LC_fsconfig: case EOM_LC_fsmount: case EOM_LC_mount_setattr:
    guest_errno = 1; return -1;
  case EOM_LC_fgetsgent: case EOM_LC_sgetsgent: case EOM_LC_getsgent:
    return 0;
  case EOM_LC_setsgent: case EOM_LC_endsgent: return 0;
  case EOM_LC_putsgent: return -1;
  case EOM_LC_getsgnam_r:
    if (e) *(void **)(uintptr_t)e = NULL;
    return 2; /* ENOENT */
  case EOM_LC_getsgent_r:
    if (d) *(void **)(uintptr_t)d = NULL;
    return 2; /* ENOENT */
  case EOM_LC_ns_get16: return (long)(((const unsigned char *)(uintptr_t)a)[0] << 8 | ((const unsigned char *)(uintptr_t)a)[1]);
  case EOM_LC_ns_get32: {
    const unsigned char *p = (const unsigned char *)(uintptr_t)a;
    return (long)((unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]);
  }
  case EOM_LC_ns_initparse: return -1;
  case EOM_LC_ns_name_uncompress: return -1;
  case EOM_LC_ns_parserr: return -1;
  case EOM_LC_pivot_root: guest_errno = 1; return -1;
  case EOM_LC_reboot: return result(hook_reboot((int)a, (int)b, (int)c, (void *)(uintptr_t)d));
  case EOM_LC_res_mkquery: return -1;
  case EOM_LC_sethostname: return result(hook_sethostname((const char *)(uintptr_t)a, (size_t)b));
  case EOM_LC_setns: guest_errno = 38; return -1;
  case EOM_LC_sigtimedwait: guest_errno = 38; return -1;
  case EOM_LC_swapoff: guest_errno = 1; return -1;
  case EOM_LC_swapon: guest_errno = 1; return -1;
  case EOM_LC_ttyname_r: {
    char *name = guest_ttyname((int)a);
    if (!name) return guest_errno ? guest_errno : 22;
    size_t n = strlen(name);
    if (n >= (size_t)c) return 34; /* ERANGE */
    memcpy((void *)(uintptr_t)b, name, n + 1);
    return 0;
  }
  case EOM_LC_umount2: guest_errno = 1; return -1;
  case EOM_LC_unshare: return result(hook_unshare((int)a));
  case EOM_LC_scandir: case EOM_LC_scandir64: {
    guest_DIR *stream = guest_opendir((const char *)(uintptr_t)a);
    if (!stream) return -1;
    return guest_scandir_stream(
        stream, (void ***)(uintptr_t)b, (int (*)(const void *))(uintptr_t)c,
        (int (*)(const void *, const void *))(uintptr_t)d);
  }
  case EOM_LC_scandirat: {
    long fd = hook_openat((int)a, (const char *)(uintptr_t)b, 0, 0);
    if (fd < 0) return fd;
    guest_DIR *stream = guest_fdopendir((int)fd);
    if (!stream) { hook_close_fd((int)fd); return -1; }
    return guest_scandir_stream(
        stream, (void ***)(uintptr_t)c, (int (*)(const void *))(uintptr_t)d,
        (int (*)(const void *, const void *))(uintptr_t)e);
  }
  case EOM_LC_posix_spawnattr_setschedpolicy:
    return guest_spawnattr_setschedpolicy((void *)(uintptr_t)a, (int)b);
  case EOM_LC_posix_spawnattr_setschedparam:
    return guest_spawnattr_setschedparam((void *)(uintptr_t)a,
                                         (const void *)(uintptr_t)b);
  case EOM_LC_fexecve:
    return guest_fexecve((int)a, (char *const *)b, (char *const *)c);
  case EOM_LC_preadv2:
    return result(hook_preadv2((int)a, (const struct iovec *)b, (int)c, d, e,
                               (int)f));
  case EOM_LC_pwritev2:
    return result(hook_pwritev2((int)a, (const struct iovec *)b, (int)c, d, e,
                                (int)f));
  case EOM_LC_sigwaitinfo:
    return guest_sigwaitinfo((const void *)(uintptr_t)a, (void *)(uintptr_t)b);
  case EOM_LC_getitimer:
    return getitimer((int)a, (struct itimerval *)(uintptr_t)b);
  case EOM_LC_login_tty:
    return guest_login_tty((int)a);
  case EOM_LC_sched_setparam:
    return guest_sched_setparam((int)a, (const void *)(uintptr_t)b);
  case EOM_LC_sched_rr_get_interval:
    return guest_sched_rr_get_interval((int)a, (struct timespec *)(uintptr_t)b);
  case EOM_LC_pthread_attr_setscope:
    return guest_pthread_attr_setscope((void *)(uintptr_t)a, (int)b);
  case EOM_LC_pthread_jit_write_protect_np:
    return guest_pthread_jit_write_protect_np((int)a);
  case EOM_LC_pthread_jit_write_protect_supported_np:
    return guest_pthread_jit_write_protect_supported_np();
  case EOM_LC___flt_rounds:
    return guest_flt_rounds();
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
static int math_symbol(unsigned id) {
  switch (id) {
  case EOM_LC_sin: case EOM_LC_cos: case EOM_LC_exp: case EOM_LC_log:
  case EOM_LC_log10: case EOM_LC_modf:
  case EOM_LC_pow: case EOM_LC_atan2: case EOM_LC_atof: case EOM_LC_frexpf: case EOM_LC_cabsf: case EOM_LC_modff: case EOM_LC_nextafterf:
  case EOM_LC_cexp:
  case EOM_LC_cabs:
    return 1;
  default:
    return 0;
  }
}
int eom_libc_stub_active(void) { return stub_code != NULL; }
eom_libc_fn eom_libc_hook(long nr) {
  if (stub_code && nr >= EOM_LIBC_NR_BASE && nr < EOM_LIBC_NR_BASE + EOM_LC_COUNT &&
      math_symbol((unsigned)(nr - EOM_LIBC_NR_BASE))) {
    g_math_op = (unsigned)(nr - EOM_LIBC_NR_BASE);
    g_math_float = 0;
    switch (g_math_op) {
    case EOM_LC_acosf: case EOM_LC_asinf: case EOM_LC_atanf: case EOM_LC_tanf: case EOM_LC_sinhf: case EOM_LC_coshf: case EOM_LC_tanhf: case EOM_LC_floorf: case EOM_LC_ceilf: case EOM_LC_roundf: case EOM_LC_truncf: case EOM_LC_log10f: case EOM_LC_log2f: case EOM_LC_cbrtf: case EOM_LC_exp2f: case EOM_LC_expm1f: case EOM_LC_log1pf: case EOM_LC_acoshf: case EOM_LC_asinhf: case EOM_LC_atanhf: case EOM_LC_fmodf: case EOM_LC_hypotf: case EOM_LC_copysignf: case EOM_LC_powf: case EOM_LC_sincosf: case EOM_LC_atan2f:
  case EOM_LC_ldexpf:
  case EOM_LC_logf: case EOM_LC_expf: case EOM_LC_sinf: case EOM_LC_cosf: case EOM_LC_sqrtf:
  case EOM_LC_nanf: case EOM_LC_erff: case EOM_LC_erfcf: case EOM_LC_nearbyintf:
      g_math_float = 1; break;
    default: break;
    }
    return (eom_libc_fn)(void *)math_dispatch;
  }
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
  startup.debug = stub_entry_debug;
  init_ctype_tables();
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
  arch_patch_module(code,(uintptr_t)code,used,1);
  if (mprotect(code,size,PROT_READ|PROT_EXEC)) return -1;
  __builtin___clear_cache((char *)code,(char *)code+used);
  arc4random_buf(&stack_guard,sizeof(stack_guard));
  stack_guard &= ~(uintptr_t)0xff;
  stub_code=code;
  /* Guest runtime libraries loaded through the VFS bind stub symbols. */
  elf_dyn_extra_resolve = eom_libc_resolve;
  return 0;
}
extern void eom_guest_longjmp(void *, int) __attribute__((noreturn));
static void guest_siglongjmp(void *j, int v) { eom_guest_longjmp(j, v); }
/* General-dynamic TLS: the DTV is implicit -- the module offset assigned by
 * the stub linker plus the per-thread TLS base. */
typedef struct { unsigned long ti_module; unsigned long ti_offset; } guest_tls_index;
extern uintptr_t eom_tls_address(uintptr_t tp,unsigned module,uint64_t displacement);
extern uintptr_t g_guest_tp;
static void *guest_tls_get_addr(guest_tls_index *ti) {
  if(!ti||ti->ti_module>UINT_MAX)return NULL;
  return (void *)eom_tls_address(guest_tls_base(),(unsigned)ti->ti_module,ti->ti_offset);
}
/* dlsym(RTLD_NEXT, "secure_getenv") must find the stub entry point: glibc
 * exports it and Firefox aborts when the lookup fails. */
static char *guest_secure_getenv(const char *name) {
  return (char *)(uintptr_t)dispatch(EOM_LC_secure_getenv,
                                    (long)(uintptr_t)name, 0, 0, 0, 0, 0);
}
uint64_t eom_libc_resolve(const char *name) {
  extern int eom_guest_setjmp(void *);
  extern void eom_guest_longjmp(void *, int) __attribute__((noreturn));
  if (!stub_code || !name) return 0;
  uintptr_t openal = eom_openal_resolve(name);
  if (openal) return openal;
  if (!strcmp(name,"secure_getenv")) return (uintptr_t)&guest_secure_getenv;
  if (!strcmp(name,"dlopen")) return (uintptr_t)&guest_dlopen;
  if (!strcmp(name,"dlsym")) return (uintptr_t)&guest_dlsym;
  if (!strcmp(name,"dlvsym")) return (uintptr_t)&guest_dlvsym;
  if (!strcmp(name,"dlclose")) return (uintptr_t)&guest_dlclose;
  if (!strcmp(name,"dlerror")) return (uintptr_t)&guest_dlerror;
  if (!strcmp(name,"getaddrinfo")) return (uintptr_t)&guest_getaddrinfo;
  if (!strcmp(name,"freeaddrinfo")) return (uintptr_t)&guest_freeaddrinfo;
  if (!strcmp(name,"setlocale")) return (uintptr_t)&guest_setlocale;
  if (!strcmp(name,"__vfprintf_chk")) return (uintptr_t)&guest_vfprintf_chk;
  if (!strcmp(name,"inet_ntop")) return (uintptr_t)&inet_ntop;
  if (!strcmp(name,"__xpg_basename")) return (uintptr_t)&guest_xpg_basename;
  if (!strcmp(name,"getifaddrs")) return (uintptr_t)&guest_getifaddrs;
  if (!strcmp(name,"freeifaddrs")) return (uintptr_t)&guest_freeifaddrs;
  if (!strcmp(name,"kill")) return (uintptr_t)&guest_kill;
  if (!strcmp(name,"raise")) return (uintptr_t)&guest_raise;
  if (!strcmp(name,"getppid")) return (uintptr_t)&guest_getppid;
  if (!strcmp(name,"nanosleep")) return (uintptr_t)&guest_nanosleep;
  if (!strcmp(name,"pthread_self")) return (uintptr_t)&guest_pthread_self;
  if (!strcmp(name,"pthread_equal")) return (uintptr_t)&guest_pthread_equal;
  if (!strcmp(name,"pthread_detach")) return (uintptr_t)&guest_pthread_detach;
  if (!strcmp(name,"pthread_exit")) return (uintptr_t)&guest_pthread_exit;
  if (!strcmp(name,"pthread_mutex_init")) return (uintptr_t)&guest_pthread_mutex_init;
  if (!strcmp(name,"pthread_mutex_destroy")) return (uintptr_t)&guest_pthread_mutex_destroy;
  if (!strcmp(name,"pthread_mutex_lock")) return (uintptr_t)&guest_pthread_mutex_lock;
  if (!strcmp(name,"pthread_mutex_trylock")) return (uintptr_t)&guest_pthread_mutex_trylock;
  if (!strcmp(name,"pthread_mutex_unlock")) return (uintptr_t)&guest_pthread_mutex_unlock;
  if (!strcmp(name,"pthread_mutexattr_init")) return (uintptr_t)&guest_pthread_mutexattr_init;
  if (!strcmp(name,"pthread_mutexattr_destroy")) return (uintptr_t)&guest_pthread_mutexattr_destroy;
  if (!strcmp(name,"pthread_mutexattr_settype")) return (uintptr_t)&guest_pthread_mutexattr_settype;
  if (!strcmp(name,"pthread_mutexattr_gettype")) return (uintptr_t)&guest_pthread_mutexattr_gettype;
  if (!strcmp(name,"pthread_mutexattr_setpshared")) return (uintptr_t)&guest_pthread_mutexattr_setpshared;
  if (!strcmp(name,"pthread_mutexattr_getpshared")) return (uintptr_t)&guest_pthread_mutexattr_getpshared;
  if (!strcmp(name,"pthread_cond_init")) return (uintptr_t)&guest_pthread_cond_init;
  if (!strcmp(name,"pthread_cond_destroy")) return (uintptr_t)&guest_pthread_cond_destroy;
  if (!strcmp(name,"pthread_cond_wait")) return (uintptr_t)&guest_pthread_cond_wait;
  if (!strcmp(name,"pthread_cond_timedwait")) return (uintptr_t)&guest_pthread_cond_timedwait;
  if (!strcmp(name,"pthread_cond_signal")) return (uintptr_t)&guest_pthread_cond_signal;
  if (!strcmp(name,"pthread_cond_broadcast")) return (uintptr_t)&guest_pthread_cond_broadcast;
  if (!strcmp(name,"pthread_condattr_init")) return (uintptr_t)&guest_pthread_condattr_init;
  if (!strcmp(name,"pthread_condattr_destroy")) return (uintptr_t)&guest_pthread_condattr_destroy;
  if (!strcmp(name,"pthread_condattr_setpshared")) return (uintptr_t)&guest_pthread_condattr_setpshared;
  if (!strcmp(name,"pthread_condattr_getpshared")) return (uintptr_t)&guest_pthread_condattr_getpshared;
  if (!strcmp(name,"pthread_attr_setinheritsched")) return (uintptr_t)&guest_pthread_attr_setinheritsched;
  if (!strcmp(name,"pthread_rwlock_init")) return (uintptr_t)&guest_pthread_rwlock_init;
  if (!strcmp(name,"pthread_rwlock_destroy")) return (uintptr_t)&guest_pthread_rwlock_destroy;
  if (!strcmp(name,"pthread_rwlock_rdlock")) return (uintptr_t)&guest_pthread_rwlock_rdlock;
  if (!strcmp(name,"pthread_rwlock_wrlock")) return (uintptr_t)&guest_pthread_rwlock_wrlock;
  if (!strcmp(name,"pthread_rwlock_tryrdlock")) return (uintptr_t)&guest_pthread_rwlock_tryrdlock;
  if (!strcmp(name,"pthread_rwlock_trywrlock")) return (uintptr_t)&guest_pthread_rwlock_trywrlock;
  if (!strcmp(name,"pthread_rwlock_timedrdlock")) return (uintptr_t)&guest_pthread_rwlock_timedrdlock;
  if (!strcmp(name,"pthread_rwlock_timedwrlock")) return (uintptr_t)&guest_pthread_rwlock_timedwrlock;
  if (!strcmp(name,"pthread_rwlock_unlock")) return (uintptr_t)&guest_pthread_rwlock_unlock;
  if (!strcmp(name,"pthread_key_create")) return (uintptr_t)&guest_pthread_key_create;
  if (!strcmp(name,"pthread_key_delete")) return (uintptr_t)&guest_pthread_key_delete;
  if (!strcmp(name,"pthread_setspecific")) return (uintptr_t)&guest_pthread_setspecific;
  if (!strcmp(name,"pthread_getspecific")) return (uintptr_t)&guest_pthread_getspecific;
  if (!strcmp(name,"pthread_once")) return (uintptr_t)&guest_pthread_once;
  if (!strcmp(name,"pthread_attr_init")) return (uintptr_t)&guest_pthread_attr_init;
  if (!strcmp(name,"pthread_attr_destroy")) return (uintptr_t)&guest_pthread_attr_destroy;
  if (!strcmp(name,"pthread_attr_setstacksize")) return (uintptr_t)&guest_pthread_attr_setstacksize;
  if (!strcmp(name,"pthread_attr_getstacksize")) return (uintptr_t)&guest_pthread_attr_getstacksize;
  if (!strcmp(name,"pthread_attr_getstack")) return (uintptr_t)&guest_pthread_attr_getstack;
  if (!strcmp(name,"pthread_attr_getguardsize")) return (uintptr_t)&guest_pthread_attr_getguardsize;
  if (!strcmp(name,"pthread_getattr_np")) return (uintptr_t)&guest_pthread_getattr_np;
  if (!strcmp(name,"pthread_attr_setdetachstate")) return (uintptr_t)&guest_pthread_attr_setdetachstate;
  if (!strcmp(name,"pthread_attr_getdetachstate")) return (uintptr_t)&guest_pthread_attr_getdetachstate;
  if (!strcmp(name,"pthread_join"))
    return (uintptr_t)&guest_pthread_join;
  if (!strcmp(name,"pthread_create"))
    return (uintptr_t)&guest_pthread_create;
  if (!strcmp(name,"openat64")) return (uintptr_t)&guest_openat64;
  /* Same C ABI and semantics for these pointer/size-only string routines. */
  if (!strcmp(name,"strcspn")) return (uintptr_t)&strcspn;
  if (!strcmp(name,"strncasecmp")) return (uintptr_t)&strncasecmp;
  if (!strcmp(name,"strcasecmp")) return (uintptr_t)&strcasecmp;
  if (!strcmp(name,"__realpath_chk"))
    return (uintptr_t)&guest_realpath_chk;
  if (!strcmp(name,"realpath")) return (uintptr_t)&guest_realpath;
  if (!strcmp(name,"__vsnprintf_chk"))
    return (uintptr_t)&guest_vsnprintf_chk;
  if (!strcmp(name,"__isoc99_vsscanf")) return (uintptr_t)&guest_vsscanf;
  if (!strcmp(name,"if_indextoname")) return (uintptr_t)&if_indextoname;
  if (!strcmp(name,"if_nameindex")) return (uintptr_t)&guest_if_nameindex_get;
  if (!strcmp(name,"if_freenameindex"))
    return (uintptr_t)&guest_if_freenameindex;
  /* Use the checked clock_gettime dispatcher (Linux clock IDs). */
  if (!strcmp(name,"recvfrom")) return (uintptr_t)&guest_recvfrom;
  if (!strcmp(name,"recv")) return (uintptr_t)&guest_recv;
  if (!strcmp(name,"send")) return (uintptr_t)&guest_send;
  /* Darwin and Linux AArch64 share the public struct tm layout. Every host
   * call goes through a guarded wrapper: these routines lazily initialize
   * libc state through Darwin TLS and malloc. */
  if (!strcmp(name,"localtime")) return (uintptr_t)&guest_host_localtime;
  if (!strcmp(name,"localtime_r")) return (uintptr_t)&guest_host_localtime_r;
  if (!strcmp(name,"mktime")) return (uintptr_t)&guest_host_mktime;
  if (!strcmp(name,"strftime")) return (uintptr_t)&guest_host_strftime;
  if (!strcmp(name,"imaxdiv")) return (uintptr_t)&guest_imaxdiv;
  if (!strcmp(name,"lroundf")) return (uintptr_t)&guest_lroundf;
  if (!strcmp(name,"lrintf")) return (uintptr_t)&guest_lrintf;
  if (!strcmp(name,"llroundf")) return (uintptr_t)&guest_llroundf;
  if (!strcmp(name,"erff")) return (uintptr_t)&guest_erff;
  if (!strcmp(name,"drand48")) return (uintptr_t)&guest_drand48;
  if (!strcmp(name,"strtod")) return (uintptr_t)&guest_strtod;
  if (!strcmp(name,"strtof_l") || !strcmp(name,"__strtof_l"))
    return (uintptr_t)&guest_strtof_l;
  if (!strcmp(name,"strtod_l") || !strcmp(name,"__strtod_l")) {
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[RESOLVE] pid=%d strtod_l -> stub\n", getpid());
    return (uintptr_t)&guest_strtod_l;
  }
#if defined(__aarch64__) || defined(__arm64__)
  if (!strcmp(name,"strtold") || !strcmp(name,"strtold_l")) return (uintptr_t)&guest_strtold;
#endif
  if (!strcmp(name,"qsort")) return (uintptr_t)&guest_host_qsort;
  if (!strcmp(name,"strcasestr")) return (uintptr_t)&guest_host_strcasestr;
  if (!strcmp(name,"memmem")) return (uintptr_t)&guest_host_memmem;
  if (!strcmp(name,"memchr")) return (uintptr_t)&guest_host_memchr;
  if (!strcmp(name,"strstr")) return (uintptr_t)&guest_host_strstr;
  if (!strcmp(name,"strpbrk")) return (uintptr_t)&strpbrk;
  if (!strcmp(name,"isspace")) return (uintptr_t)&isspace;
  if (!strcmp(name,"fnmatch")) return (uintptr_t)&fnmatch;
  if (!strcmp(name,"readlink")) return (uintptr_t)&guest_readlink;
  if (!strcmp(name,"readlinkat")) return (uintptr_t)&guest_readlinkat;
  if (!strcmp(name,"socket")) return (uintptr_t)&guest_socket;
  if (!strcmp(name,"bind")) return (uintptr_t)&guest_bind;
  if (!strcmp(name,"connect")) return (uintptr_t)&guest_connect;
  if (!strcmp(name,"getsockopt")) return (uintptr_t)&guest_getsockopt;
  if (!strcmp(name,"getsockname")) return (uintptr_t)&guest_getsockname;
  if (!strcmp(name,"setsockopt")) return (uintptr_t)&guest_setsockopt;
  if (!strcmp(name,"sendmsg")) return (uintptr_t)&guest_sendmsg;
  if (!strcmp(name,"poll")) return (uintptr_t)&guest_poll;
  if (!strcmp(name,"getpwuid")) return (uintptr_t)&guest_getpwuid;
  if (!strcmp(name,"getpwnam")) return (uintptr_t)&guest_getpwnam;
  if (!strcmp(name,"getgrnam")) return (uintptr_t)&guest_getgrnam;
  if (!strcmp(name,"getgrgid")) return (uintptr_t)&guest_getgrgid;
  if (!strcmp(name,"__open_2")) return (uintptr_t)&guest_open_2;
  if (!strcmp(name,"__open64_2")) return (uintptr_t)&guest_open_2;
  if (!strcmp(name,"__libc_single_threaded")) return (uintptr_t)&guest_single_threaded;
  if (!strcmp(name,"_libc_intl_domainname")) return (uintptr_t)&guest_intl_domainname;
  if (!strcmp(name,"optreset")) return (uintptr_t)&guest_optreset;
  if (!strcmp(name,"in6addr_any")) return (uintptr_t)&guest_in6addr_any;
  if (!strcmp(name,"in6addr_loopback")) {
    guest_in6addr_loopback.s6_addr[15] = 1;
    return (uintptr_t)&guest_in6addr_loopback;
  }
  if (!strcmp(name,"timezone") || !strcmp(name,"__timezone"))
    return (uintptr_t)&guest_timezone;
  if (!strcmp(name,"daylight") || !strcmp(name,"__daylight"))
    return (uintptr_t)&guest_daylight;
  if (!strcmp(name,"tzname") || !strcmp(name,"__tzname"))
    return (uintptr_t)&guest_tzname;
  if (!strcmp(name,"_nl_msg_cat_cntr"))
    return (uintptr_t)&guest_nl_msg_cat_cntr;
  if (!strcmp(name,"__h_errno") || !strcmp(name,"h_errno"))
    return (uintptr_t)&guest_h_errno;
  if (!strcmp(name,"error_message_count")) return (uintptr_t)&guest_error_message_count;
  if (!strcmp(name,"error_print_progname")) return (uintptr_t)&guest_error_print_progname;
  if (!strcmp(name,"argp_err_exit_status")) return (uintptr_t)&guest_argp_err_exit_status;
  if (!strcmp(name,"__dcgettext")) return (uintptr_t)&guest_dcgettext;
  if (!strcmp(name,"optind")) return (uintptr_t)&guest_optind_value;
  if (!strcmp(name,"opterr")) return (uintptr_t)&guest_opterr_value;
  if (!strcmp(name,"optopt")) return (uintptr_t)&guest_optopt_value;
  if (!strcmp(name,"optarg")) return (uintptr_t)&guest_optarg_value;
  if (!strcmp(name,"getopt")) return (uintptr_t)&guest_getopt_short;
  if (!strcmp(name,"getopt_long")) return (uintptr_t)&guest_getopt_long;
  if (!strcmp(name,"fileno")) return (uintptr_t)&guest_fileno;
  if (!strcmp(name,"fseeko")) return (uintptr_t)&guest_fseeko;
  if (!strcmp(name,"fstat")) return (uintptr_t)&guest_fstat64;
  if (!strcmp(name,"fputc_unlocked")) return (uintptr_t)&guest_fputc_unlocked;
  if (!strcmp(name,"fputs_unlocked")) return (uintptr_t)&guest_fputs_unlocked;
  if (!strcmp(name,"__overflow")) return (uintptr_t)&guest_overflow;
  if (!strcmp(name,"__fpending")) return (uintptr_t)&guest_fpending;
  if (!strcmp(name,"__freading")) return (uintptr_t)&guest_freading;
  if (!strcmp(name,"aligned_alloc")) return (uintptr_t)&guest_aligned_alloc;
  if (!strcmp(name,"getpagesize")) return (uintptr_t)&guest_getpagesize;
  if (!strcmp(name,"__ctype_get_mb_cur_max")) return (uintptr_t)&guest_mb_cur_max;
  if (!strcmp(name,"mbsinit")) return (uintptr_t)&guest_mbsinit;
  if (!strcmp(name,"btowc")) return (uintptr_t)&guest_btowc;
  if (!strcmp(name,"mbrtowc")) return (uintptr_t)&guest_mbrtowc;
  if (!strcmp(name,"mbstowcs")) return (uintptr_t)&guest_mbstowcs;
  if (!strcmp(name,"wcstombs")) return (uintptr_t)&guest_wcstombs;
  if (!strcmp(name,"iswprint")) return (uintptr_t)&guest_iswprint;
  if (!strcmp(name,"iswcntrl")) return (uintptr_t)&guest_iswcntrl;
  if (!strcmp(name,"iswspace")) return (uintptr_t)&guest_iswspace;
  if (!strcmp(name,"iswupper")) return (uintptr_t)&guest_iswupper;
  if (!strcmp(name,"iswlower")) return (uintptr_t)&guest_iswlower;
  if (!strcmp(name,"iswalpha")) return (uintptr_t)&guest_iswalpha;
  if (!strcmp(name,"iswdigit")) return (uintptr_t)&guest_iswdigit;
  if (!strcmp(name,"iswxdigit")) return (uintptr_t)&guest_iswxdigit;
  if (!strcmp(name,"iswblank")) return (uintptr_t)&guest_iswblank;
  if (!strcmp(name,"iswgraph")) return (uintptr_t)&guest_iswgraph;
  if (!strcmp(name,"iswpunct")) return (uintptr_t)&guest_iswpunct;
  if (!strcmp(name,"towupper")) return (uintptr_t)&guest_towupper;
  if (!strcmp(name,"towlower")) return (uintptr_t)&guest_towlower;
  if (!strcmp(name,"rpmatch")) return (uintptr_t)&guest_rpmatch;
  if (!strcmp(name,"is_selinux_enabled")) return (uintptr_t)&guest_selinux_enabled;
  if (!strcmp(name,"getfilecon") || !strcmp(name,"getfilecon_raw") ||
      !strcmp(name,"lgetfilecon") || !strcmp(name,"lgetfilecon_raw"))
    return (uintptr_t)&guest_selinux_getfilecon;
  if (!strcmp(name,"fgetfilecon") || !strcmp(name,"fgetfilecon_raw"))
    return (uintptr_t)&guest_selinux_fgetfilecon;
  if (!strcmp(name,"getfscreatecon") || !strcmp(name,"getfscreatecon_raw"))
    return (uintptr_t)&guest_selinux_getcon_one;
  if (!strcmp(name,"freecon")) return (uintptr_t)&guest_selinux_freecon;
  if (!strcmp(name,"freeconary")) return (uintptr_t)&guest_selinux_freecon;
  if (!strcmp(name,"setfilecon") || !strcmp(name,"setfilecon_raw") ||
      !strcmp(name,"lsetfilecon") || !strcmp(name,"lsetfilecon_raw"))
    return (uintptr_t)&guest_selinux_setfilecon;
  if (!strcmp(name,"setfscreatecon") || !strcmp(name,"setfscreatecon_raw"))
    return (uintptr_t)&guest_selinux_setcon_one;
  if (!strcmp(name,"selinux_set_callback")) return (uintptr_t)&guest_selinux_set_callback;
  if (!strcmp(name,"security_check_context")) return (uintptr_t)&guest_security_check_context;
  if (!strcmp(name,"security_compute_av")) return (uintptr_t)&guest_security_compute_av;
  if (!strcmp(name,"security_compute_create")) return (uintptr_t)&guest_security_compute_create;
  if (!strcmp(name,"security_deny_unknown")) return (uintptr_t)&guest_security_deny_unknown;
  if (!strcmp(name,"security_get_initial_context")) return (uintptr_t)&guest_security_get_initial_context;
  if (!strcmp(name,"security_getenforce")) return (uintptr_t)&guest_security_getenforce;
  if (!strcmp(name,"selinux_check_access")) return (uintptr_t)&guest_selinux_check_access;
  if (!strcmp(name,"selinux_file_context_cmp")) return (uintptr_t)&guest_selinux_file_context_cmp;
  if (!strcmp(name,"selinux_status_open")) return (uintptr_t)&guest_selinux_status_open;
  if (!strcmp(name,"selinux_status_getenforce")) return (uintptr_t)&guest_selinux_status_getenforce;
  if (!strcmp(name,"selinux_status_policyload")) return (uintptr_t)&guest_selinux_status_policyload;
  if (!strcmp(name,"selinux_status_updated")) return (uintptr_t)&guest_selinux_status_updated;
  if (!strcmp(name,"selinux_status_close")) return (uintptr_t)&guest_selinux_status_close;
  if (!strcmp(name,"context_new")) return (uintptr_t)&guest_selinux_context_new;
  if (!strcmp(name,"context_str")) return (uintptr_t)&guest_selinux_context_str;
  if (!strcmp(name,"context_free")) return (uintptr_t)&guest_selinux_context_free;
  if (!strcmp(name,"context_type_get")) return (uintptr_t)&guest_selinux_context_type_get;
  if (!strcmp(name,"context_type_set")) return (uintptr_t)&guest_selinux_context_type_set;
  if (!strcmp(name,"mode_to_security_class")) return (uintptr_t)&guest_selinux_mode_to_class;
  if (!strcmp(name,"selabel_open")) return (uintptr_t)&guest_selinux_label_open;
  if (!strcmp(name,"selabel_lookup")) return (uintptr_t)&guest_selinux_label_lookup;
  if (!strcmp(name,"getcon") || !strcmp(name,"getcon_raw"))
    return (uintptr_t)&guest_selinux_getcon_one;
  if (!strcmp(name,"setcon") || !strcmp(name,"setcon_raw"))
    return (uintptr_t)&guest_selinux_setcon_one;
  if (!strcmp(name,"selinux_init_load_policy"))
    return (uintptr_t)&guest_selinux_init_load_policy;
  if (!strcmp(name,"selinux_path"))
    return (uintptr_t)&guest_selinux_path;
  if (!strcmp(name,"selinux_policy_root"))
    return (uintptr_t)&guest_selinux_policy_root;
  if (!strcmp(name,"selinux_set_policy_root"))
    return (uintptr_t)&guest_selinux_set_policy_root;
  if (!strcmp(name,"selinux_usersconf_path"))
    return (uintptr_t)&guest_selinux_file_context_path;
  if (!strcmp(name,"selinux_binary_policy_path"))
    return (uintptr_t)&guest_selinux_binary_policy_path;
  if (!strcmp(name,"selinux_file_context_path"))
    return (uintptr_t)&guest_selinux_file_context_path;
  if (!strcmp(name,"selinux_file_context_homedir_path") ||
      !strcmp(name,"selinux_file_context_local_path") ||
      !strcmp(name,"selinux_file_context_subs_path") ||
      !strcmp(name,"selinux_contexts_path") ||
      !strcmp(name,"selinux_booleans_path"))
    return (uintptr_t)&guest_selinux_file_context_path;
  if (!strcmp(name,"matchpathcon"))
    return (uintptr_t)&guest_selinux_matchpathcon;
  if (!strcmp(name,"selinux_netfilter_context_path"))
    return (uintptr_t)&guest_selinux_netfilter_context_path;
  if (!strcmp(name,"__resolv_context_get"))
    return (uintptr_t)&guest_resolv_context_get;
  if (!strcmp(name,"__resolv_context_get_override"))
    return (uintptr_t)&guest_resolv_context_get;
  if (!strcmp(name,"__resolv_context_put"))
    return (uintptr_t)&guest_resolv_context_put;
  if (!strcmp(name,"security_get_boolean_active"))
    return (uintptr_t)&guest_selinux_boolean_active;
  if (!strcmp(name,"security_get_boolean_names"))
    return (uintptr_t)&guest_selinux_boolean_names;
  if (!strcmp(name,"selinux_boolean_sub"))
    return (uintptr_t)&guest_selinux_boolean_sub;
  if (!strcmp(name,"res_dnok"))
    return (uintptr_t)&guest_res_dnok;
  if (!strcmp(name,"res_hnok"))
    return (uintptr_t)&guest_res_hnok;
  if (!strcmp(name,"__res_iclose"))
    return (uintptr_t)&guest_res_iclose;
  if (!strcmp(name,"__res_get_nsaddr"))
    return (uintptr_t)&guest_res_get_nsaddr;
  if (!strcmp(name,"__res_context_query") ||
      !strcmp(name,"__res_context_send") ||
      !strcmp(name,"__res_context_querydomain") ||
      !strcmp(name,"__res_context_mkquery") ||
      !strcmp(name,"__libc_ns_makecanon") ||
      !strcmp(name,"__libc_ns_samename") ||
      !strcmp(name,"res_nsearch") || !strcmp(name,"res_nquery") ||
      !strcmp(name,"res_nsend") || !strcmp(name,"res_nmkquery") ||
      !strcmp(name,"res_nquerydomain"))
    return (uintptr_t)&guest_res_context_fail;
  if (!strcmp(name,"__res_context_hostalias"))
    return (uintptr_t)&guest_res_context_hostalias;
  if (!strcmp(name,"__rawmemchr")) return (uintptr_t)&guest_rawmemchr;
  if (!strcmp(name,"security_set_boolean_list"))
    return (uintptr_t)&guest_selinux_set_boolean_list;
  if (!strcmp(name,"fsetfilecon") || !strcmp(name,"fsetfilecon_raw"))
    return (uintptr_t)&guest_selinux_setcon_one;
  if (!strcmp(name,"gmtime_r") || !strcmp(name,"__gmtime_r")) return (uintptr_t)&guest_host_gmtime_r;
  if (!strcmp(name,"tzset")) return (uintptr_t)&guest_tzset;
  if (!strcmp(name,"clock_settime")) return (uintptr_t)&guest_clock_settime;
  if (!strcmp(name,"settimeofday")) return (uintptr_t)&guest_settimeofday;
  if (!strcmp(name,"gethostname")) return (uintptr_t)&guest_gethostname;
  if (!strcmp(name,"strcoll")) return (uintptr_t)&guest_strcoll;
  if (!strcmp(name,"strxfrm")) return (uintptr_t)&guest_strxfrm;
  if (!strcmp(name,"setenv")) return (uintptr_t)&guest_setenv;
  if (!strcmp(name,"unsetenv")) return (uintptr_t)&guest_unsetenv;
  if (!strcmp(name,"putenv")) return (uintptr_t)&guest_putenv;
  if (!strcmp(name,"chown")) return (uintptr_t)&guest_chown;
  if (!strcmp(name,"lchown")) return (uintptr_t)&guest_lchown;
  if (!strcmp(name,"fchown")) return (uintptr_t)&guest_fchown;
  if (!strcmp(name,"wcwidth")) return (uintptr_t)&guest_wcwidth;
  if (!strcmp(name,"wcswidth")) return (uintptr_t)&guest_wcswidth;
  if (!strcmp(name,"fstatfs")) return (uintptr_t)&guest_fstatfs_fn;
  if (!strcmp(name,"statfs")) return (uintptr_t)&guest_statfs_fn;
  if (!strcmp(name,"statx")) return (uintptr_t)&hook_statx;
  if (!strcmp(name,"fwrite_unlocked")) return (uintptr_t)&guest_fwrite;
  if (!strcmp(name,"nl_langinfo")) return (uintptr_t)&guest_nl_langinfo;
  if (!strcmp(name,"__nl_langinfo_l")) return (uintptr_t)&guest_nl_langinfo_l;
  if (!strcmp(name,"localeconv")) return (uintptr_t)&guest_localeconv;
  if (!strcmp(name,"bindtextdomain")) return (uintptr_t)&guest_bindtextdomain;
  if (!strcmp(name,"textdomain")) return (uintptr_t)&guest_textdomain;
  if (!strcmp(name,"dcgettext")) return (uintptr_t)&guest_dcgettext;
  if (!strcmp(name,"dcngettext")) return (uintptr_t)&guest_dcngettext;
  if (!strcmp(name,"gettext")) return (uintptr_t)&guest_gettext;
  if (!strcmp(name,"dgettext")) return (uintptr_t)&guest_dgettext;
  if (!strcmp(name,"ngettext")) return (uintptr_t)&guest_ngettext;
  if (!strcmp(name,"__assert_fail")) return (uintptr_t)&guest_assert_fail;
  if (!strcmp(name,"posix_fadvise") || !strcmp(name,"posix_fadvise64"))
    return (uintptr_t)&guest_posix_fadvise;
  if (!strcmp(name,"copy_file_range")) return (uintptr_t)&guest_copy_file_range;
  if (!strcmp(name,"__progname")) return (uintptr_t)&program_invocation_short_name;
  if (!strcmp(name,"__progname_full")) return (uintptr_t)&program_invocation_name;
  if (!strcmp(name,"strerror")) return (uintptr_t)&guest_strerror;
  if (!strcmp(name,"strsignal")) return (uintptr_t)&guest_strsignal;
  if (!strcmp(name,"imaxdiv")) return (uintptr_t)&guest_imaxdiv;
  if (!strcmp(name,"lroundf")) return (uintptr_t)&guest_lroundf;
  if (!strcmp(name,"lrintf")) return (uintptr_t)&guest_lrintf;
  if (!strcmp(name,"llroundf")) return (uintptr_t)&guest_llroundf;
  if (!strcmp(name,"erff")) return (uintptr_t)&guest_erff;
  if (!strcmp(name,"drand48")) return (uintptr_t)&guest_drand48;
  if (!strcmp(name,"strtod")) return (uintptr_t)&guest_strtod;
  if (!strcmp(name,"strtof_l") || !strcmp(name,"__strtof_l"))
    return (uintptr_t)&guest_strtof_l;
  if (!strcmp(name,"strtod_l") || !strcmp(name,"__strtod_l")) {
    if (getenv("GLPROCDBG"))
      fprintf(stderr, "[RESOLVE] pid=%d strtod_l -> stub\n", getpid());
    return (uintptr_t)&guest_strtod_l;
  }
#if defined(__aarch64__) || defined(__arm64__)
  if (!strcmp(name,"strtold") || !strcmp(name,"strtold_l")) return (uintptr_t)&guest_strtold;
#endif
  if (!strcmp(name,"fork")) return (uintptr_t)&guest_fork;
  if (!strcmp(name,"vfork")) return (uintptr_t)&guest_vfork;
  if (!strcmp(name,"wait3")) return (uintptr_t)&guest_wait3;
  if (!strcmp(name,"times")) return (uintptr_t)&guest_times;
  if (!strcmp(name,"killpg")) return (uintptr_t)&guest_killpg;
  if (!strcmp(name,"signal")) return (uintptr_t)&guest_signal;
  if (!strcmp(name,"sigfillset")) return (uintptr_t)&guest_sigfillset;
  if (!strcmp(name,"sigsuspend")) return (uintptr_t)&guest_sigsuspend;
  if (!strcmp(name,"sigsetmask")) return (uintptr_t)&guest_sigsetmask;
  if (!strcmp(name,"setmntent")) return (uintptr_t)&guest_setmntent;
  if (!strcmp(name,"getmntent")) return (uintptr_t)&guest_getmntent;
  if (!strcmp(name,"endmntent")) return (uintptr_t)&guest_endmntent;
  if (!strcmp(name,"setutxent")) return (uintptr_t)&guest_setutxent;
  if (!strcmp(name,"endutxent")) return (uintptr_t)&guest_endutxent;
  if (!strcmp(name,"getutxent")) return (uintptr_t)&guest_getutxent;
  if (!strcmp(name,"sigaction")) return (uintptr_t)&guest_sigaction;
  if (!strcmp(name,"__ctype_b_loc")) return (uintptr_t)&guest_ctype_b_loc;
  if (!strcmp(name,"__ctype_tolower_loc"))
    return (uintptr_t)&guest_ctype_tolower_loc;
  if (!strcmp(name,"__ctype_toupper_loc"))
    return (uintptr_t)&guest_ctype_toupper_loc;
  if (!strcmp(name,"fdopendir")) return (uintptr_t)&guest_fdopendir;
  if (!strcmp(name,"opendir")) return (uintptr_t)&guest_opendir;
  if (!strcmp(name,"readdir64")) return (uintptr_t)&guest_readdir64;
  if (!strcmp(name,"readdir")) return (uintptr_t)&guest_readdir64;
  if (!strcmp(name,"fgetc")) return (uintptr_t)&guest_fgetc;
  if (!strcmp(name,"getc")) return (uintptr_t)&guest_fgetc;
  if (!strcmp(name,"fgetc_unlocked")) return (uintptr_t)&guest_fgetc;
  if (!strcmp(name,"getc_unlocked")) return (uintptr_t)&guest_fgetc;
  if (!strcmp(name,"closedir")) return (uintptr_t)&guest_closedir;
  if (!strcmp(name,"dirfd")) return (uintptr_t)&guest_dirfd;
  if (!strcmp(name,"fread")) return (uintptr_t)&guest_fread;
  if (!strcmp(name,"fputc")) return (uintptr_t)&guest_fputc;
  if (!strcmp(name,"putc")) return (uintptr_t)&guest_putc;
  if (!strcmp(name,"fputs")) return (uintptr_t)&guest_fputs;
  if (!strcmp(name,"fopen64")||!strcmp(name,"fopen"))
    return (uintptr_t)&guest_fopen;
  if (!strcmp(name,"__getdelim")) return (uintptr_t)&guest_getdelim;
  if (!strcmp(name,"fwrite")) return (uintptr_t)&guest_fwrite;
  if (!strcmp(name,"ferror")) return (uintptr_t)&guest_ferror;
  if (!strcmp(name,"feof")) return (uintptr_t)&guest_feof;
  if (!strcmp(name,"fflush")) return (uintptr_t)&guest_fflush;
  if (!strcmp(name,"fflush_unlocked")) return (uintptr_t)&guest_fflush;
  if (!strcmp(name,"fclose")) return (uintptr_t)&guest_fclose;
  if (!strcmp(name,"fseek")) return (uintptr_t)&guest_fseek;
  if (!strcmp(name,"ftell")) return (uintptr_t)&guest_ftell;
  if (!strcmp(name,"setvbuf")) return (uintptr_t)&guest_setvbuf;
  if (!strcmp(name,"munmap")) return (uintptr_t)&guest_munmap;
  if (!strcmp(name,"dup2")) return (uintptr_t)&guest_dup2;
  if (!strcmp(name,"dup")) return (uintptr_t)&guest_dup;
  if (!strcmp(name,"pipe2")) return (uintptr_t)&guest_pipe2;
  if (!strcmp(name,"waitpid")) return (uintptr_t)&guest_waitpid;
  if (!strcmp(name,"isatty")) return (uintptr_t)&guest_isatty;
  if (!strcmp(name,"ttyname")) return (uintptr_t)&guest_ttyname;
  if (!strcmp(name,"ioctl")) return (uintptr_t)&guest_ioctl;
  if (!strcmp(name,"tcgetattr")) return (uintptr_t)&guest_tcgetattr;
  if (!strcmp(name,"tcsetattr")) return (uintptr_t)&guest_tcsetattr;
  if (!strcmp(name,"tcgetpgrp")) return (uintptr_t)&guest_tcgetpgrp;
  if (!strcmp(name,"tcsetpgrp")) return (uintptr_t)&guest_tcsetpgrp;
  if (!strcmp(name,"__memcpy_chk")) return (uintptr_t)&guest_memcpy_chk;
  if (!strcmp(name,"__strcpy_chk")) return (uintptr_t)&guest_strcpy_chk;
  if (!strcmp(name,"memrchr")) return (uintptr_t)&guest_memrchr;
  if (!strcmp(name,"rawmemchr")) return (uintptr_t)&guest_rawmemchr;
  /* faccessat is handled by the four-argument Linux syscall stub. */
  if (!strcmp(name,"__cxa_atexit")||!strcmp(name,"atexit"))
    return (uintptr_t)&guest_cxa_atexit;
  if (!strcmp(name,"shutdown")) return (uintptr_t)&guest_shutdown;
  if (!strcmp(name,"stat64")) return (uintptr_t)&guest_stat64;
  if (!strcmp(name,"stat")) return (uintptr_t)&guest_stat64;
  if (!strcmp(name,"lstat64")) return (uintptr_t)&guest_lstat64;
  if (!strcmp(name,"lstat")) return (uintptr_t)&guest_lstat64;
  if (!strcmp(name,"lchmod")) return (uintptr_t)&guest_lchmod;
  if (!strcmp(name,"getdelim")) return (uintptr_t)&guest_getdelim;
  if (!strcmp(name,"getline")) return (uintptr_t)&guest_getline;
  if (!strcmp(name,"fstat64")) return (uintptr_t)&guest_fstat64;
  if (!strcmp(name,"fstatat64")) return (uintptr_t)&guest_fstatat64;
  if (!strcmp(name,"fstatat")) return (uintptr_t)&guest_fstatat64;
  if (!strcmp(name,"statvfs64")||!strcmp(name,"statvfs"))
    return (uintptr_t)&guest_statvfs64_fn;
  if (!strcmp(name,"fstatvfs64")||!strcmp(name,"fstatvfs"))
    return (uintptr_t)&guest_fstatvfs64_fn;
  if (!strcmp(name,"sigemptyset")) return (uintptr_t)&guest_sigemptyset;
  if (!strcmp(name,"sigaddset")) return (uintptr_t)&guest_sigaddset;
  if (!strcmp(name,"sigdelset")) return (uintptr_t)&guest_sigdelset;
  if (!strcmp(name,"sigismember")) return (uintptr_t)&guest_sigismember;
  if (!strcmp(name,"sigprocmask")||!strcmp(name,"pthread_sigmask"))
    return (uintptr_t)&guest_sigprocmask;
  if (!strcmp(name,"c16rtomb")) return (uintptr_t)&guest_c16rtomb;
  if (!strcmp(name,"get_nprocs")) return (uintptr_t)&guest_get_nprocs;
  if (!strcmp(name,"get_nprocs_conf"))
    return (uintptr_t)&guest_get_nprocs_conf;
  if (!strcmp(name,"sysconf")) return (uintptr_t)&guest_sysconf;
  if (!strcmp(name,"sysinfo")) return (uintptr_t)&guest_sysinfo_fn;
  if (!strcmp(name,"wordexp")) return (uintptr_t)&guest_wordexp;
  if (!strcmp(name,"wordfree")) return (uintptr_t)&guest_wordfree;
  if (!strcmp(name,"hasmntopt"))
    return (uintptr_t)&guest_hasmntopt;
  if (!strcmp(name,"pread64")) return (uintptr_t)&guest_pread64;
  if (!strcmp(name,"sendfile64")) return (uintptr_t)&guest_sendfile64;
  if (!strcmp(name,"sendto")) return (uintptr_t)&guest_sendto;
  if (!strcmp(name,"posix_spawn_file_actions_init"))
    return (uintptr_t)&guest_spawn_actions_init;
  if (!strcmp(name,"posix_spawn_file_actions_destroy"))
    return (uintptr_t)&guest_spawn_actions_destroy;
  if (!strcmp(name,"posix_spawn_file_actions_adddup2"))
    return (uintptr_t)&guest_spawn_actions_adddup2;
  if (!strcmp(name,"posix_spawn_file_actions_addopen"))
    return (uintptr_t)&guest_spawn_actions_addopen;
  if (!strcmp(name,"posix_spawn_file_actions_addclose"))
    return (uintptr_t)&guest_spawn_actions_addclose;
  if (!strcmp(name,"posix_spawn_file_actions_addchdir_np"))
    return (uintptr_t)&guest_spawn_actions_addchdir;
  if (!strcmp(name,"posix_spawnattr_init")) return (uintptr_t)&guest_spawnattr_init;
  if (!strcmp(name,"posix_spawnattr_destroy")) return (uintptr_t)&guest_spawnattr_destroy;
  if (!strcmp(name,"posix_spawnattr_setflags")) return (uintptr_t)&guest_spawnattr_setflags;
  if (!strcmp(name,"posix_spawnattr_getflags")) return (uintptr_t)&guest_spawnattr_getflags;
  if (!strcmp(name,"posix_spawnattr_setpgroup")) return (uintptr_t)&guest_spawnattr_setpgroup;
  if (!strcmp(name,"posix_spawnattr_getpgroup")) return (uintptr_t)&guest_spawnattr_getpgroup;
  if (!strcmp(name,"posix_spawnattr_setsigmask")) return (uintptr_t)&guest_spawnattr_setsigmask;
  if (!strcmp(name,"posix_spawnattr_getsigmask")) return (uintptr_t)&guest_spawnattr_getsigmask;
  if (!strcmp(name,"posix_spawnattr_setsigdefault"))
    return (uintptr_t)&guest_spawnattr_setsigdefault;
  if (!strcmp(name,"posix_spawnattr_getsigdefault"))
    return (uintptr_t)&guest_spawnattr_getsigdefault;
  if (!strcmp(name,"posix_spawnp")||!strcmp(name,"posix_spawn"))
    return (uintptr_t)&guest_posix_spawnp;
  if (!strcmp(name,"__tls_get_addr")) return (uintptr_t)&guest_tls_get_addr;
  if (!strcmp(name,"sigsetjmp") || !strcmp(name,"__sigsetjmp"))
    return (uintptr_t)&eom_guest_setjmp;
  if (!strcmp(name,"siglongjmp")) return (uintptr_t)&guest_siglongjmp;
  if (!strcmp(name,"_setjmp") || !strcmp(name,"setjmp"))
    return (uintptr_t)&eom_guest_setjmp;
  if (!strcmp(name,"longjmp") || !strcmp(name,"_longjmp") ||
      !strcmp(name,"__longjmp_chk"))
    return (uintptr_t)&eom_guest_longjmp;
  /* FILE is opaque at the ABI boundary here: these are guest tokens, not
   * Darwin FILE objects. Stream operations must use the translated hooks. */
  if (!strcmp(name,"stdin")) return (uintptr_t)&guest_stdin;
  if (!strcmp(name,"stdout")) return (uintptr_t)&guest_stdout;
  if (!strcmp(name,"stderr")) return (uintptr_t)&guest_stderr;
  /* These scalar math entry points have the same AArch64 C ABI on Darwin and
   * Linux; bind only this explicit allowlist, never arbitrary dlsym results. */
  if (!strcmp(name,"sqrt")) return (uintptr_t)&sqrt;
  if (!strcmp(name,"fmodf")) return (uintptr_t)&fmodf;
  if (!strcmp(name,"sincosf")) return (uintptr_t)&host_sincosf;
  if (!strcmp(name,"__libc_start_main")) return (uintptr_t)(stub_code+START_OFFSET);
  if (!strcmp(name,"environ") || !strcmp(name,"__environ") || !strcmp(name,"_environ"))
    return (uintptr_t)&startup.env;
  if (!strcmp(name,"___environ")) return (uintptr_t)&startup.env;
  if (!strcmp(name,"_ITM_deregisterTMCloneTable") ||
      !strcmp(name,"_ITM_registerTMCloneTable")) {
    static void *itm_slot;
    return (uintptr_t)&itm_slot;
  }
  if (!strcmp(name,"program_invocation_name"))
    return (uintptr_t)&program_invocation_name;
  if (!strcmp(name,"program_invocation_short_name"))
    return (uintptr_t)&program_invocation_short_name;
  if (!strcmp(name,"__stack_chk_guard")) return (uintptr_t)&stack_guard;
  for(unsigned i=0;i<EOM_LC_COUNT;i++)
    if(!strcmp(name,names[i])) return (uintptr_t)(stub_code+i*SLOT);
  return 0;
}
void eom_libc_set_startup(uint64_t init,uint64_t ia,uint64_t ic,
                          uint64_t fini,uint64_t fa,uint64_t fc,char **env) {
  startup.init=init; startup.init_array=ia; startup.init_count=ic;
  startup.fini=fini; startup.fini_array=fa; startup.fini_count=fc;
  startup.env=env;
}
void eom_libc_set_env(char **env) {
  startup.env=env;
}
void eom_libc_set_invocation(char *name) {
  program_invocation_name=name;
  const char *slash=name?strrchr(name,'/'):NULL;
  program_invocation_short_name=slash?(char *)(slash+1):name;
}
