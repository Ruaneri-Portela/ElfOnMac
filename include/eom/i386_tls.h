#ifndef EOM_I386_TLS_H
#define EOM_I386_TLS_H
#include <stdint.h>
/* Linux i386 user_desc: entry, base, 20-bit limit, packed flags.
 * This executor supports ordinary 32-bit data TLS descriptors only. */
static inline int eom_i386_tls_descriptor(uint32_t base,uint32_t limit,uint32_t flags,uint64_t *value){
    if(!value||limit>0xfffffu||(flags&~0x7fu)||(flags&6u))return -1;
    if(!base&&!limit&&(flags==0x28u||flags==0)){*value=0;return 0;}
    if(!(flags&1u)||(flags&0x20u))return -1;
    unsigned access=0xf1u|((flags&8u)?0:2u);
    unsigned attrs=4u|((flags&0x10u)?8u:0)|((flags&0x40u)?1u:0);
    *value=(limit&0xffffu)|((uint64_t)(base&0xffffffu)<<16)|((uint64_t)access<<40)|
           ((uint64_t)(limit>>16)<<48)|((uint64_t)attrs<<52)|((uint64_t)(base>>24)<<56);
    return 0;
}
#endif
