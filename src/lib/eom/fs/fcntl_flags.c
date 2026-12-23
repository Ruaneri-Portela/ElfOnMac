#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_fcntl.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
_Static_assert(sizeof(eom_flock)==32,"Linux flock size");
_Static_assert(offsetof(eom_flock,start)==8,"Linux flock offset");
static int fail(int e){errno=e;return -1;}
static int host_type(int t){
  switch(t){case 0:return F_RDLCK;case 1:return F_WRLCK;case 2:return F_UNLCK;default:return -1;}
}
static int guest_type(int t){
  if(t==F_RDLCK)return 0;
  if(t==F_WRLCK)return 1;
  if(t==F_UNLCK)return 2;
  return -1;
}
static int to_host_status(int f){
  int out=0;
  if(f&0x400)out|=O_APPEND;
  if(f&0x800)out|=O_NONBLOCK;
  if(f&0x2000)out|=O_ASYNC;
  return out;
}
static int to_guest_status(int f){
  int out=f&O_ACCMODE;
  if(f&O_APPEND)out|=0x400;
  if(f&O_NONBLOCK)out|=0x800;
  if(f&O_ASYNC)out|=0x2000;
  if((f&O_SYNC)==O_SYNC)out|=0x101000;
#ifdef O_DSYNC
  else if(f&O_DSYNC)out|=0x1000;
#endif
#if defined(__aarch64__) || defined(__arm64__)
  /* Linux AArch64 overrides asm-generic open flag numbers. */
  if(f&O_DIRECTORY)out|=0x4000;
  if(f&O_NOFOLLOW)out|=0x8000;
#else
  if(f&O_DIRECTORY)out|=0x10000;
  if(f&O_NOFOLLOW)out|=0x20000;
#endif
  return out;
}
long eom_fcntl(int fd,int cmd,long arg){
  switch(cmd){
  case 0:return fcntl(fd,F_DUPFD,arg);
  case 1:return fcntl(fd,F_GETFD);
  case 2:return fcntl(fd,F_SETFD,arg&1?FD_CLOEXEC:0);
  case 3:{int r=fcntl(fd,F_GETFL);return r<0?-1:to_guest_status(r);}
  case 4:{
    int old=fcntl(fd,F_GETFL);
    if(old<0)return -1;
    int mask=O_APPEND|O_NONBLOCK|O_ASYNC;
    return fcntl(fd,F_SETFL,(old&~mask)|to_host_status((int)arg));
  }
  case 5:case 6:case 7:{
    eom_flock *g=(eom_flock *)(uintptr_t)arg;
    if(!g)return fail(EFAULT);
    int type=host_type(g->type);
    if(type<0||g->whence<0||g->whence>2)return fail(EINVAL);
    struct flock h;
    memset(&h,0,sizeof(h));
    h.l_type=type;h.l_whence=g->whence;h.l_start=g->start;h.l_len=g->len;
    int r=fcntl(fd,cmd==5?F_GETLK:cmd==6?F_SETLK:F_SETLKW,&h);
    if(!r&&cmd==5){
      type=guest_type(h.l_type);
      if(type<0)return fail(EINVAL);
      g->type=type;
      if(type!=2){g->whence=h.l_whence;g->start=h.l_start;g->len=h.l_len;g->pid=h.l_pid;}
    }
    return r;
  }
  case 8:return fcntl(fd,F_SETOWN,arg);
  case 9:return fcntl(fd,F_GETOWN);
  case 1030:return fcntl(fd,F_DUPFD_CLOEXEC,arg);
  default:return fail(EINVAL); /* Never pass a Linux command number to Darwin. */
  }
}
