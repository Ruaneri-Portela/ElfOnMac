#ifndef EOM_GUEST_TLS_LAYOUT_H
#define EOM_GUEST_TLS_LAYOUT_H
#include <stddef.h>
#include <stdint.h>

#define EOM_TLS_SIDE (UINT64_C(1)<<19)
#define EOM_TLS_RESERVE (UINT64_C(1)<<16)

/* Variant I: TLS above TP, with a 16-byte TCB gap.
 * Variant II: TLS below TP; used is the magnitude of the reserved span.
 * The ELF first-byte congruence must hold for both layouts. */
static inline int eom_tls_place(int variant2,int main_module,uint64_t used,
                                 uint64_t first,size_t size,size_t align,
                                 uint64_t *offset,uint64_t *next) {
  if(!offset||!next||!size||size>EOM_TLS_SIDE||used>EOM_TLS_SIDE)
    return -1;
  if(!align)align=1;
  if(align>EOM_TLS_SIDE||(align&(align-1)))return -1;
  uint64_t mask=align-1,base,edge;
  first&=mask;
  base=main_module?(variant2?0:16):(used<EOM_TLS_RESERVE?EOM_TLS_RESERVE:used);
  if(variant2) {
    edge=base+size;
    edge+=(-first-edge)&mask;
    if(edge>(main_module?EOM_TLS_RESERVE:EOM_TLS_SIDE))return -1;
    *offset=UINT64_C(0)-edge;
  } else {
    base+=(first-base)&mask;
    edge=base+size;
    if(edge>(main_module?EOM_TLS_RESERVE:EOM_TLS_SIDE))return -1;
    *offset=base;
  }
  *next=edge>used?edge:used;
  return 0;
}

/* The DTP offset is module-relative. Only TP-relative relocations add
 * the module's static placement; signed addends are checked first. */
static inline int eom_tls_displacement(uint64_t value,uint64_t addend,
                                       uint64_t size,uint64_t *out) {
  if(!out||value>size)return -1;
  uint64_t off;
  if(addend>>63) {
    uint64_t magnitude=UINT64_C(0)-addend;
    if(magnitude>value)return -1;
    off=value-magnitude;
  } else {
    if(addend>size-value)return -1;
    off=value+addend;
  }
  *out=off;
  return 0;
}
#endif
