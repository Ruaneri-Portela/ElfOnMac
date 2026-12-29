#ifndef EOM_TRANSLATED_STAT_H
#define EOM_TRANSLATED_STAT_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
/* Host-independent wire fields; no Darwin struct is copied into a guest. */
typedef struct {
    uint64_t ino,size,blocks;
    uint32_t dev_major,dev_minor,rdev_major,rdev_minor,mode,nlink,uid,gid,blksize;
    int64_t sec[3]; /* access, modification, status change */
    uint32_t nsec[3];
} eom_tstat;
enum { EOM_TSTAT_I386, EOM_TSTAT_PPC32, EOM_TSTAT_PPC64 };
static inline void eom_tstat_put(uint8_t *p,uint64_t v,unsigned w,int be){for(unsigned i=0;i<w;i++)p[be?w-1-i:i]=(uint8_t)(v>>(i*8));}
static inline uint64_t eom_tstat_dev(uint32_t ma,uint32_t mi){return ((uint64_t)(mi&255))|((uint64_t)ma<<8)|((uint64_t)(mi&~255u)<<12);}
/* kind: 0 = stat, 1 = stat64, 2 = statx. 0 result means overflow/unsupported. */
static inline size_t eom_tstat_encode(uint8_t out[256],const eom_tstat *s,int isa,int kind){
    if(!out||!s||isa<0||isa>2||kind<0||kind>2)return 0;
    int be=isa!=EOM_TSTAT_I386;memset(out,0,256);
    uint64_t dev=eom_tstat_dev(s->dev_major,s->dev_minor),rdev=eom_tstat_dev(s->rdev_major,s->rdev_minor);
#define P(o,v,w) eom_tstat_put(out+(o),(uint64_t)(v),(w),be)
    if(kind==2){
        P(0,0x7ff,4);P(4,s->blksize,4);P(16,s->nlink,4);P(20,s->uid,4);P(24,s->gid,4);P(28,s->mode,2);
        P(32,s->ino,8);P(40,s->size,8);P(48,s->blocks,8);
        P(64,s->sec[0],8);P(72,s->nsec[0],4);P(96,s->sec[2],8);P(104,s->nsec[2],4);P(112,s->sec[1],8);P(120,s->nsec[1],4);
        P(128,s->rdev_major,4);P(132,s->rdev_minor,4);P(136,s->dev_major,4);P(140,s->dev_minor,4);return 256;
    }
    if(isa==EOM_TSTAT_PPC64){
        P(0,dev,8);P(8,s->ino,8);P(16,s->nlink,8);P(24,s->mode,4);P(28,s->uid,4);P(32,s->gid,4);
        P(40,rdev,8);P(48,s->size,8);P(56,s->blksize,8);P(64,s->blocks,8);
        for(unsigned i=0;i<3;i++){P(72+16*i,s->sec[i],8);P(80+16*i,s->nsec[i],8);}return 144;
    }
    for(unsigned i=0;i<3;i++)if(s->sec[i]<INT32_MIN||s->sec[i]>INT32_MAX)return 0;
    if(kind==1){
        if(isa==EOM_TSTAT_I386){
            P(0,dev,8);P(12,s->ino,4);P(16,s->mode,4);P(20,s->nlink,4);P(24,s->uid,4);P(28,s->gid,4);
            P(32,rdev,8);P(44,s->size,8);P(52,s->blksize,4);P(56,s->blocks,8);
            for(unsigned i=0;i<3;i++){P(64+8*i,s->sec[i],4);P(68+8*i,s->nsec[i],4);}P(88,s->ino,8);return 96;
        }
        P(0,dev,8);P(8,s->ino,8);P(16,s->mode,4);P(20,s->nlink,4);P(24,s->uid,4);P(28,s->gid,4);
        P(32,rdev,8);P(48,s->size,8);P(56,s->blksize,4);P(64,s->blocks,8);
        for(unsigned i=0;i<3;i++){P(72+8*i,s->sec[i],4);P(76+8*i,s->nsec[i],4);}return 104;
    }
    if(dev>UINT32_MAX||rdev>UINT32_MAX||s->ino>UINT32_MAX||s->size>INT32_MAX||s->blocks>INT32_MAX||s->nlink>UINT16_MAX)return 0;
    P(0,dev,4);P(4,s->ino,4);
    if(isa==EOM_TSTAT_I386){
        P(8,s->mode,2);P(10,s->nlink,2);P(12,s->uid>65535?65534:s->uid,2);P(14,s->gid>65535?65534:s->gid,2);
        P(16,rdev,4);P(20,s->size,4);P(24,s->blksize,4);P(28,s->blocks,4);
        for(unsigned i=0;i<3;i++){P(32+8*i,s->sec[i],4);P(36+8*i,s->nsec[i],4);}return 64;
    }
    P(8,s->mode,4);P(12,s->nlink,2);P(16,s->uid,4);P(20,s->gid,4);P(24,rdev,4);P(28,s->size,4);P(32,s->blksize,4);P(36,s->blocks,4);
    for(unsigned i=0;i<3;i++){P(40+8*i,s->sec[i],4);P(44+8*i,s->nsec[i],4);}return 72;
#undef P
}
#endif
