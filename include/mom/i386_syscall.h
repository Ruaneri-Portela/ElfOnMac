#ifndef MOM_I386_SYSCALL_H
#define MOM_I386_SYSCALL_H
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include "mrc/status.h"
/* Plain Darwin BSD int 0x80 uses arguments above the return address.
 * MOM's class-prefixed/private bridge traps keep their register ABI. */
typedef mrc_status_t (*mom_i386_read_fn)(void *,uint64_t,void *,size_t);
static inline int mom_i386_raw_bsd(uint32_t n) {return n<=0xffffu;}
static inline int mom_i386_stack_word(mom_i386_read_fn read,void *ctx,uint64_t a,uint32_t *out) {
    uint8_t b[4];
    if(!read||a>UINT32_MAX-3||read(ctx,a,b,4)!=MRC_OK)return EFAULT;
    *out=(uint32_t)b[0]|((uint32_t)b[1]<<8)|((uint32_t)b[2]<<16)|((uint32_t)b[3]<<24);
    return 0;
}
static inline int mom_i386_decode_bsd(mom_i386_read_fn read,void *ctx,uint32_t sp,uint32_t *number,uint64_t args[8]) {
    if(!number||!args||!mom_i386_raw_bsd(*number))return EINVAL;
    uint64_t at=(uint64_t)sp+4;
    for(unsigned i=0;i<8;i++)args[i]=0;
    if(!*number){int e=mom_i386_stack_word(read,ctx,at,number);if(e)return e;at+=4;}
    unsigned words;
    switch(*number){
    case 20:case 24:case 25:case 39:case 43:case 47:words=0;break;
    case 1:case 6:case 10:case 12:case 137:words=1;break;
    case 33:case 136:case 500:words=2;break;
    case 3:case 4:case 5:words=3;break;
    case 199:words=4;break; /* fd, 64-bit off_t, whence */
    default:return ENOSYS;
    }
    for(unsigned i=0;i<words;i++){uint32_t w;int e=mom_i386_stack_word(read,ctx,at+4*i,&w);if(e)return e;args[i]=w;}
    if(*number==199){args[1]|=args[2]<<32;args[2]=args[3];args[3]=0;}
    return 0;
}
#endif
