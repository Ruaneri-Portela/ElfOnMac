#ifndef EOM_LFS_CURSOR_H
#define EOM_LFS_CURSOR_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
static inline int eom_lfs_namespace(const char *p){
  return p&&((!strncmp(p,"/proc",5)&&(p[5]==0||p[5]=='/'))||
             (!strncmp(p,"/sys",4)&&(p[4]==0||p[4]=='/'))||
             (!strncmp(p,"/dev/x11",8)&&(p[8]==0||p[8]=='/'))||
             (!strncmp(p,"/dev/pulseaudio",15)&&(p[15]==0||p[15]=='/'))||
             (getenv("EOM_GAMEPAD_ENABLED")&&
              !strncmp(p,"/dev/input",10)&&(p[10]==0||p[10]=='/'))||
             (!strncmp(p,"/dev/bus/usb",12)&&(p[12]==0||p[12]=='/')));
}
static inline int eom_lfs_seek(size_t *pos,size_t len,int64_t off,int whence){
  if(!pos||whence<0||whence>2){errno=EINVAL;return -1;}
  uint64_t base=whence==0?0:whence==1?*pos:len;
  if(base>INT64_MAX){errno=EOVERFLOW;return -1;}
  if(off<0){
    uint64_t magnitude=(uint64_t)(-(off+1))+1;
    if(magnitude>base){errno=EINVAL;return -1;}
    base-=magnitude;
  }else{
    if((uint64_t)off>INT64_MAX-base){errno=EOVERFLOW;return -1;}
    base+=(uint64_t)off;
  }
  if(base>SIZE_MAX){errno=EOVERFLOW;return -1;}
  *pos=(size_t)base;return 0;
}
/* Encode one Linux dirent64; return 0 only at EOF, -1 on insufficient space. */
static inline long eom_lfs_dirent(const char *data,size_t len,size_t *pos,
                                 void *out,size_t cap,unsigned char type){
  if(*pos>=len)return 0;
  if(!out){errno=EFAULT;return -1;}
  const char *p=data+*pos,*e=memchr(p,'\n',len-*pos);
  size_t n=e?(size_t)(e-p):len-*pos;
  if(n>255||!n||memchr(p,0,n)){errno=EIO;return -1;}
  size_t rec=(19+n+1+7)&~(size_t)7;
  if(rec>cap){errno=EINVAL;return -1;}
  uint64_t ino=*pos+1,next=*pos+n+(e!=NULL);
  uint16_t size=(uint16_t)rec;
  unsigned char *b=out;memset(b,0,rec);
  memcpy(b,&ino,8);memcpy(b+8,&next,8);memcpy(b+16,&size,2);
  b[18]=type;memcpy(b+19,p,n);*pos=(size_t)next;return (long)rec;
}
#endif
