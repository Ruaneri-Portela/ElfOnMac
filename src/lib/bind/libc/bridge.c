/* Explicit Linux ABI -> Darwin libc bridge. Never resolve arbitrary dlsym
 * names or pass Linux FILE/pthread/stat/va_list structures to Darwin. */
#define _DARWIN_C_SOURCE
#include "libc_stub.h"
#include "stub_alloc.h"
#include "libc_stub_pure.h"
#include "libc_stat_abi.h"
#include <sys/time.h>
#include "elfonmac.h"
#include "elf.h"
#include <errno.h>
#include <stdarg.h>
#include <limits.h>
#include <math.h>
#include <ctype.h>
#include <inttypes.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <net/if_dl.h>
#include <pwd.h>
#include <grp.h>
#include <fnmatch.h>
#include <netdb.h>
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
static _Thread_local int guest_errno;
static _Thread_local int guest_dl_error_pending;
static const char guest_dl_error[]=
    "ElfOnMac libc stub: dynamic host libraries are unavailable";
static const uintptr_t guest_self_handle_value=(uintptr_t)0x454f4d44u;
#define GUEST_SELF_HANDLE ((void *)&guest_self_handle_value)
typedef struct { uintptr_t guest_tp; } libc_host_tls_guard;
static void libc_host_tls_restore(libc_host_tls_guard *guard) {
  eom_host_tls_leave(guard->guest_tp);
}
#define LIBC_HOST_TLS_GUARD \
  libc_host_tls_guard _host_tls __attribute__((cleanup(libc_host_tls_restore))) = \
      {eom_host_tls_enter()}
static uint8_t *stub_code;
static struct { uint64_t init, init_array, init_count, fini, fini_array, fini_count;
                char **env; } startup;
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
  {UINT64_C(0x454f4d46494c4531),0,1,0,0,0},
  {UINT64_C(0x454f4d46494c4531),1,1,0,0,0},
  {UINT64_C(0x454f4d46494c4531),2,1,0,0,0}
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
  return value;
}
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
  return (int)result(hook_nanosleep(request,remaining));
}
static int guest_pthread_join_unsupported(uint64_t thread,void **retval) {
  (void)thread;
  if(retval)*retval=NULL;
  /* The stub has no Linux pthread_t/TLS implementation. POSIX thread
   * routines return an error number directly and must not accept Darwin
   * pthread handles as Linux thread identifiers. */
  return 38; /* ENOSYS */
}
static int guest_pthread_create_unsupported(uint64_t *thread,
                                            const void *attributes,
                                            void *(*start)(void *),
                                            void *argument) {
  (void)thread;(void)attributes;(void)start;(void)argument;
  /* Linux pthread attributes/TLS and Darwin pthread_t are not ABI-compatible.
   * Fail using the POSIX error-number convention rather than spawning a host
   * thread with a guest start routine or exposing a Darwin handle. */
  return 38; /* ENOSYS */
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
typedef struct {
  char *name,*password;
  uint32_t gid,padding;
  char **members;
} guest_group_aarch64;
static _Thread_local guest_group_aarch64 guest_group;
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
  return &guest_ctype_b_pointer;
}
static const int32_t **guest_ctype_tolower_loc(void) {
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
      guest_files[i]=(guest_FILE){UINT64_C(0x454f4d46494c4531),fd,1,1,0,0};
      return &guest_files[i];
    }
  guest_errno=24; /* EMFILE */
  return NULL;
}
static guest_FILE *guest_fopen(const char *path,const char *mode) {
  LIBC_HOST_TLS_GUARD;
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
  return done/size;
}
static int guest_ferror(void *stream) {
  guest_FILE *file=guest_file_get(stream);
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
  return stream&&!guest_file_get(stream)?-1:0;
}
static int guest_fclose(void *stream) {
  LIBC_HOST_TLS_GUARD;
  guest_FILE *file=guest_file_get(stream);
  if(!file)return -1;
  int fd=file->fd,owned=file->owned;
  file->in_use=0;file->fd=-1;
  return owned?(int)result(hook_close_fd(fd)):0;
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
static int guest_fork(void) {
  return (int)result(hook_fork_safe());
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
static char *guest_optarg_value;
/* COPY relocations give the guest its own storage for these globals. getopt
 * must update that storage, so record the guest addresses during linking. */
static int *guest_optind_ref=&guest_optind_value;
static int *guest_opterr_ref=&guest_opterr_value;
static int *guest_optopt_ref=&guest_optopt_value;
static char **guest_optarg_ref=&guest_optarg_value;
void eom_libc_note_copy(const char *name,void *dst) {
  if(!name||!dst)return;
  if(!strcmp(name,"optind"))guest_optind_ref=dst;
  else if(!strcmp(name,"opterr"))guest_opterr_ref=dst;
  else if(!strcmp(name,"optopt"))guest_optopt_ref=dst;
  else if(!strcmp(name,"optarg"))guest_optarg_ref=dst;
}
typedef struct { const char *name; int has_arg; int *flag; int val; } guest_option;
static char *guest_getopt_next;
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
    if(*guest_optind_ref>=argc)return -1;
    char *arg=args[*guest_optind_ref];
    if(!arg||arg[0]!='-'||!arg[1]){
      /* Permute non-options to the end unless POSIXLY_CORRECT or '+'
       * is requested, matching glibc's default behavior. */
      if(getenv("POSIXLY_CORRECT")||optstring[0]=='+')return -1;
      int next=*guest_optind_ref+1;
      while(next<argc&&(!args[next]||args[next][0]!='-'||!args[next][1]))
        next++;
      if(next>=argc)return -1;
      char *option=args[next];
      for(int k=next;k>*guest_optind_ref;k--)args[k]=args[k-1];
      args[*guest_optind_ref]=option;
      arg=option;
    }
    if(!strcmp(arg,"--")){
      (*guest_optind_ref)++;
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
static void guest_error(int status,int errnum,const char *format,...) {
  LIBC_HOST_TLS_GUARD;
  char buffer[1024];
  va_list ap;
  va_start(ap,format);
  vsnprintf(buffer,sizeof(buffer),format?format:"",ap);
  va_end(ap);
  if(errnum)
    fprintf(stderr,"%s: %s: %s\n",
            program_invocation_name?program_invocation_name:"?",buffer,
            guest_strerror(errnum));
  else
    fprintf(stderr,"%s: %s\n",
            program_invocation_name?program_invocation_name:"?",buffer);
  if(status)_exit(status);
}
static void guest_assert_fail(const char *assertion,const char *file,
                              unsigned line,const char *function) {
  LIBC_HOST_TLS_GUARD;
  fprintf(stderr,"%s: %s:%u: %s: Assertion `%s' failed.\n",
          program_invocation_short_name?program_invocation_short_name:"?",
          file?file:"?",line,function?function:"?",
          assertion?assertion:"?");
  _exit(134);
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
static int guest_cxa_atexit(void (*destructor)(void *),void *argument,
                            void *dso_handle) {
  (void)destructor;(void)argument;(void)dso_handle;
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
  (void)flags;
  if(!filename)return GUEST_SELF_HANDLE;
  guest_dl_error_pending=1;
  return NULL;
}
static void *guest_dlsym(void *handle,const char *symbol) {
  if(!symbol){guest_dl_error_pending=1;return NULL;}
  if(handle==GUEST_SELF_HANDLE||handle==NULL) {
    uint64_t address=eom_libc_resolve(symbol);
    if(address)return (void *)(uintptr_t)address;
  }
  guest_dl_error_pending=1;
  return NULL;
}
static int guest_dlclose(void *handle) {
  if(handle==GUEST_SELF_HANDLE)return 0;
  guest_dl_error_pending=1;
  return -1;
}
static char *guest_dlerror(void) {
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
static int guest_spawn_actions_init(void *actions) {
  return actions?0:22; /* EINVAL */
}
static int guest_spawn_actions_destroy(void *actions) {
  return actions?0:22;
}
static int guest_spawn_actions_adddup2(void *actions,int from,int to) {
  (void)from;(void)to;
  return actions?0:22;
}
static int guest_posix_spawnp(int *pid,const char *file,const void *actions,
                              const void *attributes,char *const argv[],
                              char *const envp[]) {
  (void)pid;(void)file;(void)actions;(void)attributes;(void)argv;(void)envp;
  return 38; /* ENOSYS, returned directly by posix_spawn APIs */
}
/* AArch64 SysV/Linux va_list is the five-field AAPCS64 cursor. Decode it
 * ourselves; Darwin's va_list representation is deliberately not involved. */
typedef struct {
  uint8_t *stack, *gr_top, *vr_top;
  int32_t gr_offs, vr_offs;
} guest_aarch64_va_list;
static uint64_t guest_va_gp(guest_aarch64_va_list *ap) {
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
static double guest_va_fp(guest_aarch64_va_list *ap) {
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
static int guest_vsscanf(const char *input,const char *format,
                         guest_aarch64_va_list *ap) {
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
static int guest_vsnprintf_chk(char *dst,size_t capacity,int flag,
                               size_t object_size,const char *format,
                               guest_aarch64_va_list *ap) {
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
                              const guest_aarch64_va_list *guest_ap) {
  LIBC_HOST_TLS_GUARD;
  guest_FILE *file=guest_file_get(stream);
  if(!file||!format||!guest_ap){guest_errno=22;return -1;}
  guest_aarch64_va_list ap;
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
                               guest_aarch64_va_list *ap);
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
static int guest_snprintf(char *dst,size_t capacity,const char *format,...) {
  /* Variadic arguments follow AAPCS64; read them from the JIT save frame
   * rather than exposing a host va_list to the guest. */
#if defined(__aarch64__) || defined(__arm64__)
  extern void *eom_cur_frame(void);
  uint8_t *frame=eom_cur_frame();
  if(!frame){guest_errno=38;return -1;}
  uint64_t gp[5],fp[8][2];
  for(unsigned i=0;i<5;i++)
    memcpy(&gp[i],frame+280+i*8,sizeof(gp[i])); /* x3..x7 */
  for(unsigned i=0;i<8;i++)memcpy(fp[i],frame+i*16,sizeof(fp[i]));
  uint64_t saved_sp=0;memcpy(&saved_sp,frame+480,sizeof(saved_sp));
  guest_aarch64_va_list ap={
    .stack=(uint8_t *)(uintptr_t)(saved_sp+16),
    .gr_top=(uint8_t *)(gp+5),.vr_top=(uint8_t *)(fp+8),
    .gr_offs=-40,.vr_offs=-128
  };
  return guest_vsnprintf_chk(dst,capacity,0,SIZE_MAX,format,&ap);
#else
  (void)dst;(void)capacity;(void)format;
  guest_errno=38;return -1;
#endif
}
static long dispatch(unsigned id, long a, long b, long c, long d, long e, long f) {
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
#if defined(__aarch64__) || defined(__arm64__)
    extern void *eom_cur_frame(void);
    uint64_t *frame=eom_cur_frame();
    if(!frame){guest_errno=38;return -1;}
    /* The ARM64 syscall trampoline stores guest x2-x7 at frame offsets
     * 272..312; x28 records the pushed guest SP (original SP is x28+8).
     * Build the Linux AAPCS64 va_list cursor here instead of forwarding
     * Darwin's variadic ABI. */
    uint64_t gp[6];
    for(unsigned i=0;i<6;i++)memcpy(&gp[i],(uint8_t *)frame+272+i*8,8);
    uint64_t saved_sp=0;
    memcpy(&saved_sp,(uint8_t *)frame+480,8);
    guest_aarch64_va_list ap={
      .stack=(uint8_t *)(uintptr_t)(saved_sp+16),
      .gr_top=(uint8_t *)(gp+6),.vr_top=NULL,
      .gr_offs=-48,.vr_offs=0
    };
    return guest_vsscanf((const char *)a,(const char *)b,&ap);
#else
    guest_errno=38;return -1;
#endif
  }
  case EOM_LC___fprintf_chk: {
#if defined(__aarch64__) || defined(__arm64__)
    extern void *eom_cur_frame(void);
    uint8_t *frame=eom_cur_frame();
    if(!frame){guest_errno=38;return -1;}
    guest_FILE *stream=guest_file_get((void *)(uintptr_t)a);
    if(!stream)return -1;
    uint64_t gp[5],fp[8][2];
    for(unsigned i=0;i<5;i++)
      memcpy(&gp[i],frame+280+i*8,sizeof(gp[i])); /* x3..x7 */
    for(unsigned i=0;i<8;i++)
      memcpy(fp[i],frame+i*16,sizeof(fp[i])); /* v0..v7 */
    uint64_t saved_sp=0;memcpy(&saved_sp,frame+480,sizeof(saved_sp));
    guest_aarch64_va_list ap={
      .stack=(uint8_t *)(uintptr_t)(saved_sp+16),
      .gr_top=(uint8_t *)(gp+5),.vr_top=(uint8_t *)(fp+8),
      .gr_offs=-40,.vr_offs=-128
    };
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
#if defined(__aarch64__) || defined(__arm64__)
    char **output_ptr=(char **)(uintptr_t)a;
    const guest_aarch64_va_list *guest_ap=
        (const guest_aarch64_va_list *)(uintptr_t)d;
    if(!output_ptr||!guest_ap){guest_errno=22;return -1;}
    *output_ptr=NULL;
    guest_aarch64_va_list ap;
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
#if defined(__aarch64__) || defined(__arm64__)
    extern void *eom_cur_frame(void);
    uint8_t *frame=eom_cur_frame();
    if(!frame||!a){guest_errno=22;return -1;}
    uint64_t gp[4],fp[8][2];
    for(unsigned i=0;i<4;i++)
      memcpy(&gp[i],frame+288+i*8,sizeof(gp[i])); /* x4..x7 */
    for(unsigned i=0;i<8;i++)memcpy(fp[i],frame+i*16,sizeof(fp[i]));
    uint64_t saved_sp=0;memcpy(&saved_sp,frame+480,sizeof(saved_sp));
    guest_aarch64_va_list ap={
      .stack=(uint8_t *)(uintptr_t)(saved_sp+16),
      .gr_top=(uint8_t *)(gp+4),.vr_top=(uint8_t *)(fp+8),
      .gr_offs=-32,.vr_offs=-128
    };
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
#if defined(__aarch64__) || defined(__arm64__)
    extern void *eom_cur_frame(void);
    uint8_t *frame=eom_cur_frame();
    if(!frame){guest_errno=38;return -1;}
    uint64_t gp[3],fp[8][2];
    for(unsigned i=0;i<3;i++)
      memcpy(&gp[i],frame+296+i*8,sizeof(gp[i])); /* x5..x7 */
    for(unsigned i=0;i<8;i++)memcpy(fp[i],frame+i*16,sizeof(fp[i]));
    uint64_t saved_sp=0;memcpy(&saved_sp,frame+480,sizeof(saved_sp));
    guest_aarch64_va_list ap={
      .stack=(uint8_t *)(uintptr_t)(saved_sp+16),
      .gr_top=(uint8_t *)(gp+3),.vr_top=(uint8_t *)(fp+8),
      .gr_offs=-24,.vr_offs=-128
    };
    return guest_vsnprintf_chk((char *)(uintptr_t)a,(size_t)b,(int)c,
                               (size_t)d,(const char *)e,&ap);
#else
    guest_errno=38;return -1;
#endif
  }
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
  case EOM_LC_strtoimax: { errno=0; intmax_t v=strtoimax((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
  case EOM_LC_strtoumax: { errno=0; uintmax_t v=strtoumax((const char *)a,(char **)b,(int)c); if(errno) guest_errno=to_linux_errno(errno); return (long)v; }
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
  case EOM_LC___strcat_chk: {size_t n=strnlen((const char *)a,(size_t)c);if(n==(size_t)c||strlen((const char *)b)>=(size_t)c-n)_exit(134);return (long)strcat((char *)a,(const char *)b);}
  case EOM_LC___strncat_chk: {size_t n=strnlen((const char *)a,(size_t)d),m=strnlen((const char *)b,(size_t)c);if(n==(size_t)d||m>=(size_t)d-n)_exit(134);return (long)strncat((char *)a,(const char *)b,(size_t)c);}
  case EOM_LC___mempcpy_chk: if((size_t)c>(size_t)d)_exit(134);return (long)((char *)memcpy((void *)a,(const void *)b,(size_t)c)+(size_t)c);
  case EOM_LC___open_2: if((b&0x40)||((b&0x410000)==0x410000))_exit(134);return result(hook_openat(-100,(const char *)a,(int)b,0));
  case EOM_LC___open64_2: return dispatch(EOM_LC___open_2,a,b,c,d,e,f);
  case EOM_LC___openat_2: if((c&0x40)||((c&0x410000)==0x410000))_exit(134);return result(hook_openat((int)a,(const char *)b,(int)c,0));
  case EOM_LC___openat64_2: return dispatch(EOM_LC___openat_2,a,b,c,d,e,f);
  case EOM_LC___readlink_chk: if((size_t)c>(size_t)d)_exit(134);return result(hook_readlinkat(-100,(const char *)a,(char *)b,(size_t)c));
  case EOM_LC___readlinkat_chk: if((size_t)d>(size_t)e)_exit(134);return result(hook_readlinkat((int)a,(const char *)b,(char *)c,(size_t)d));
  case EOM_LC___pread_chk: if((size_t)c>(size_t)e)_exit(134);return result(hook_pread64((int)a,(void *)b,(size_t)c,d));
  case EOM_LC___pread64_chk: return dispatch(EOM_LC___pread_chk,a,b,c,d,e,f);
  case EOM_LC___getcwd_chk: if((size_t)b>(size_t)c)_exit(134);return dispatch(EOM_LC_getcwd,a,b,c,d,e,f);
  case EOM_LC_getpagesize: {extern uint64_t g_guest_page_size;return (long)g_guest_page_size;}
  case EOM_LC_sendfile: return result(hook_sendfile((int)a,(int)b,(long *)c,(size_t)d));
  case EOM_LC_preadv: return result(hook_preadv((int)a,(const struct iovec *)b,(int)c,d));
  case EOM_LC_pwritev: return result(hook_pwritev((int)a,(const struct iovec *)b,(int)c,d));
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
  case EOM_LC___fgets_chk: if(b<0||(size_t)c>(size_t)b)_exit(134);return (long)guest_fgets((char *)a,(int)c,(void *)d);
  case EOM_LC___fread_chk: if(c&&((size_t)d>SIZE_MAX/(size_t)c||(size_t)c*(size_t)d>(size_t)b))_exit(134);return guest_fread((void *)a,(size_t)c,(size_t)d,(void *)e);
  case EOM_LC_readdir: return (long)guest_readdir64((guest_DIR *)a);
  case EOM_LC_rewinddir: {guest_DIR *dir=(guest_DIR *)a;if(!dir||dir->magic!=GUEST_DIR_MAGIC){guest_errno=9;return 0;}if(result(hook_lseek(dir->fd,0,0))>=0)dir->used=dir->pos=0;return 0;}
  case EOM_LC_sigfillset: if(!a){guest_errno=22;return -1;}memset((void *)a,0,128);*(uint64_t *)a=UINT64_MAX&~(UINT64_C(3)<<31);return 0;
  case EOM_LC_sigpending: {if(!a){guest_errno=14;return -1;}uint64_t bits=0;long rc=hook_rt_sigpending(&bits,8);if(rc<0)return result(rc);memset((void *)a,0,128);memcpy((void *)a,&bits,8);return 0;}
  case EOM_LC_sigsuspend: return result(hook_rt_sigsuspend((const uint64_t *)a,8));
  case EOM_LC_wcslen: {const int32_t *p=(void *)a,*q=p;while(*q)q++;return q-p;}
  case EOM_LC_wcsnlen: {const int32_t *p=(void *)a;size_t n=0;while(n<(size_t)b&&p[n])n++;return n;}
  case EOM_LC_wmemcmp: {const int32_t *p=(void *)a,*q=(void *)b;for(size_t i=0;i<(size_t)c;i++)if(p[i]!=q[i])return p[i]<q[i]?-1:1;return 0;}
  case EOM_LC_wmemcpy: {if((size_t)c>SIZE_MAX/4)_exit(134);return (long)memcpy((void *)a,(void *)b,(size_t)c*4);}
  case EOM_LC_wmemmove: {if((size_t)c>SIZE_MAX/4)_exit(134);return (long)memmove((void *)a,(void *)b,(size_t)c*4);}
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
  case EOM_LC___ctype_get_mb_cur_max: return 1;
  case EOM_LC___wmemcpy_chk: if((size_t)c>(size_t)d)_exit(134);return dispatch(EOM_LC_wmemcpy,a,b,c,0,0,0);
  case EOM_LC___wmemmove_chk: if((size_t)c>(size_t)d)_exit(134);return dispatch(EOM_LC_wmemmove,a,b,c,0,0,0);
  case EOM_LC___wmemset_chk: if((size_t)c>(size_t)d)_exit(134);return dispatch(EOM_LC_wmemset,a,b,c,0,0,0);
  case EOM_LC___wcscpy_chk: if((size_t)dispatch(EOM_LC_wcslen,b,0,0,0,0,0)>=(size_t)c)_exit(134);return dispatch(EOM_LC_wcscpy,a,b,0,0,0,0);
  case EOM_LC___wcsncpy_chk: if((size_t)c>(size_t)d)_exit(134);return dispatch(EOM_LC_wcsncpy,a,b,c,0,0,0);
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
  arch_patch_module(code,(uintptr_t)code,used);
  if (mprotect(code,size,PROT_READ|PROT_EXEC)) return -1;
  __builtin___clear_cache((char *)code,(char *)code+used);
  arc4random_buf(&stack_guard,sizeof(stack_guard));
  stack_guard &= ~(uintptr_t)0xff;
  stub_code=code;
  return 0;
}
uint64_t eom_libc_resolve(const char *name) {
  extern int eom_guest_setjmp(void *);
  extern void eom_guest_longjmp(void *, int) __attribute__((noreturn));
  if (!stub_code || !name) return 0;
  if (!strcmp(name,"dlopen")) return (uintptr_t)&guest_dlopen;
  if (!strcmp(name,"dlsym")) return (uintptr_t)&guest_dlsym;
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
  if (!strcmp(name,"pthread_join"))
    return (uintptr_t)&guest_pthread_join_unsupported;
  if (!strcmp(name,"pthread_create"))
    return (uintptr_t)&guest_pthread_create_unsupported;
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
  if (!strcmp(name,"strtod")) return (uintptr_t)&guest_strtod;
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
  if (!strcmp(name,"snprintf")) return (uintptr_t)&guest_snprintf;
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
  if (!strcmp(name,"fsetfilecon") || !strcmp(name,"fsetfilecon_raw"))
    return (uintptr_t)&guest_selinux_setcon_one;
  if (!strcmp(name,"gmtime_r")) return (uintptr_t)&guest_host_gmtime_r;
  if (!strcmp(name,"tzset")) return (uintptr_t)&guest_tzset;
  if (!strcmp(name,"clock_settime")) return (uintptr_t)&guest_clock_settime;
  if (!strcmp(name,"settimeofday")) return (uintptr_t)&guest_settimeofday;
  if (!strcmp(name,"gethostname")) return (uintptr_t)&guest_gethostname;
  if (!strcmp(name,"strcoll")) return (uintptr_t)&guest_strcoll;
  if (!strcmp(name,"strxfrm")) return (uintptr_t)&guest_strxfrm;
  if (!strcmp(name,"getxattr") || !strcmp(name,"lgetxattr") ||
      !strcmp(name,"fgetxattr") || !strcmp(name,"listxattr") ||
      !strcmp(name,"llistxattr") || !strcmp(name,"flistxattr") ||
      !strcmp(name,"setxattr") || !strcmp(name,"lsetxattr") ||
      !strcmp(name,"fsetxattr") || !strcmp(name,"removexattr") ||
      !strcmp(name,"lremovexattr") || !strcmp(name,"fremovexattr"))
    return (uintptr_t)&guest_xattr_unsupported;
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
  if (!strcmp(name,"localeconv")) return (uintptr_t)&guest_localeconv;
  if (!strcmp(name,"bindtextdomain")) return (uintptr_t)&guest_bindtextdomain;
  if (!strcmp(name,"textdomain")) return (uintptr_t)&guest_textdomain;
  if (!strcmp(name,"dcgettext")) return (uintptr_t)&guest_dcgettext;
  if (!strcmp(name,"dcngettext")) return (uintptr_t)&guest_dcngettext;
  if (!strcmp(name,"gettext")) return (uintptr_t)&guest_gettext;
  if (!strcmp(name,"dgettext")) return (uintptr_t)&guest_dgettext;
  if (!strcmp(name,"ngettext")) return (uintptr_t)&guest_ngettext;
  if (!strcmp(name,"error")) return (uintptr_t)&guest_error;
  if (!strcmp(name,"__assert_fail")) return (uintptr_t)&guest_assert_fail;
  if (!strcmp(name,"posix_fadvise")) return (uintptr_t)&guest_posix_fadvise;
  if (!strcmp(name,"copy_file_range")) return (uintptr_t)&guest_copy_file_range;
  if (!strcmp(name,"__progname")) return (uintptr_t)&program_invocation_short_name;
  if (!strcmp(name,"__progname_full")) return (uintptr_t)&program_invocation_name;
  if (!strcmp(name,"strerror")) return (uintptr_t)&guest_strerror;
  if (!strcmp(name,"strsignal")) return (uintptr_t)&guest_strsignal;
  if (!strcmp(name,"strtod")) return (uintptr_t)&guest_strtod;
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
  if (!strcmp(name,"__cxa_atexit")) return (uintptr_t)&guest_cxa_atexit;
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
  if (!strcmp(name,"sigprocmask")) return (uintptr_t)&guest_sigprocmask;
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
  if (!strcmp(name,"posix_spawnp")) return (uintptr_t)&guest_posix_spawnp;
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
