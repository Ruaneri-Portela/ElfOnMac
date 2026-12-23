#ifndef EOM_LIBC_STAT_ABI_H
#define EOM_LIBC_STAT_ABI_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* Canonical output of the common syscall hooks (Linux AArch64 layout). */
struct linux_stat {
  uint64_t st_dev,st_ino;
  uint32_t st_mode,st_nlink,st_uid,st_gid;
  uint64_t st_rdev,pad;
  int64_t st_size;
  int32_t st_blksize,pad2;
  int64_t st_blocks,atime;
  uint64_t atime_nsec;
  int64_t mtime;
  uint64_t mtime_nsec;
  int64_t ctime;
  uint64_t ctime_nsec;
  uint32_t reserved[2];
};
typedef struct {
  uint64_t dev,ino,nlink;
  uint32_t mode,uid,gid,pad;
  uint64_t rdev;
  int64_t size,blksize,blocks,atime,atime_nsec,mtime,mtime_nsec,ctime,ctime_nsec;
  int64_t reserved[3];
} eom_stat_x86_64;
_Static_assert(sizeof(struct linux_stat)==128,"AArch64 stat");
_Static_assert(offsetof(struct linux_stat,st_size)==48,"AArch64 size");
_Static_assert(sizeof(eom_stat_x86_64)==144,"x86-64 stat");
_Static_assert(offsetof(eom_stat_x86_64,mode)==24,"x86-64 mode");
_Static_assert(offsetof(eom_stat_x86_64,size)==48,"x86-64 size");
static inline void eom_stat_copy(void *out,const struct linux_stat *in,int intel){
  if(!intel){memcpy(out,in,sizeof(*in));return;}
  eom_stat_x86_64 v={0};
  v.dev=in->st_dev;v.ino=in->st_ino;v.nlink=in->st_nlink;
  v.mode=in->st_mode;v.uid=in->st_uid;v.gid=in->st_gid;v.rdev=in->st_rdev;
  v.size=in->st_size;v.blksize=in->st_blksize;v.blocks=in->st_blocks;
  v.atime=in->atime;v.atime_nsec=(int64_t)in->atime_nsec;
  v.mtime=in->mtime;v.mtime_nsec=(int64_t)in->mtime_nsec;
  v.ctime=in->ctime;v.ctime_nsec=(int64_t)in->ctime_nsec;
  memcpy(out,&v,sizeof(v));
}
/* Inverse of eom_stat_copy: rebuild the canonical layout from whatever
 * native layout the common stat hooks wrote. */
static inline void eom_stat_from_native(struct linux_stat *out,const void *in,int intel){
  if(!intel){memcpy(out,in,sizeof(*out));return;}
  const eom_stat_x86_64 *v=in;
  struct linux_stat l={0};
  l.st_dev=v->dev;l.st_ino=v->ino;l.st_nlink=v->nlink;
  l.st_mode=v->mode;l.st_uid=v->uid;l.st_gid=v->gid;l.st_rdev=v->rdev;
  l.st_size=v->size;l.st_blksize=v->blksize;l.st_blocks=v->blocks;
  l.atime=v->atime;l.atime_nsec=(uint64_t)v->atime_nsec;
  l.mtime=v->mtime;l.mtime_nsec=(uint64_t)v->mtime_nsec;
  l.ctime=v->ctime;l.ctime_nsec=(uint64_t)v->ctime_nsec;
  *out=l;
}
#endif
