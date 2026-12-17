#include "guest_x86_emit.h"
#include <string.h>
/* No writable shared slots: each invocation saves state below the Linux
 * red zone. FXSAVE64 preserves x87/MMX/SSE; AVX upper halves need XSAVE. */
typedef struct { uint8_t *p; } emit;
static void b(emit *e,uint8_t v){*e->p++=v;}
static void d(emit *e,uint32_t v){memcpy(e->p,&v,4);e->p+=4;}
static void q(emit *e,uint64_t v){memcpy(e->p,&v,8);e->p+=8;}
static void movabs(emit *e,unsigned reg,uint64_t v){b(e,0x48|(reg>>3));b(e,0xb8+(reg&7));q(e,v);}
static void frame(emit *e,int load,unsigned reg,unsigned off){
  b(e,0x48|((reg>>3)<<2));b(e,load?0x8b:0x89);
  b(e,0x84|((reg&7)<<3));b(e,0x24);d(e,off);
}
static void lea_sp(emit *e,int32_t off){b(e,0x48);b(e,0x8d);b(e,0xa4);b(e,0x24);d(e,(uint32_t)off);}
static void call_rax(emit *e){b(e,0xff);b(e,0xd0);}
size_t eom_x86_emit(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                    uint64_t context,unsigned result_slot,uintptr_t ret,
                    const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc){
  if(!dst||cap<EOM_X86_TRAMP_CAP||!getter||!dispatch||!ret||
     result_slot>=16||result_slot==7||tail_len>16||(!tail&&tail_len))return 0;
  static const unsigned regs[16]={0,3,1,2,6,7,5,4,8,9,10,11,12,13,14,15};
  emit e={dst};
  lea_sp(&e,-272); /* 128-byte red zone + 144-byte register frame */
  for(unsigned i=0;i<16;i++)if(i!=7)frame(&e,0,regs[i],i*8);
  b(&e,0x48);b(&e,0x8d);b(&e,0x84);b(&e,0x24);d(&e,272);
  frame(&e,0,0,56); /* original rsp */
  b(&e,0x9c);b(&e,0x58);frame(&e,0,0,128); /* original flags */
  b(&e,0x48);b(&e,0xb8);uint8_t *resume=e.p;q(&e,0);
  frame(&e,0,0,136);
  b(&e,0x49);b(&e,0x89);b(&e,0xe4); /* r12 = frame (callee saved) */
  lea_sp(&e,-576);
  b(&e,0x48);b(&e,0x83);b(&e,0xe4);b(&e,0xc0); /* align 64 */
  b(&e,0x49);b(&e,0x89);b(&e,0xe5); /* r13 = FP save */
  b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x45);b(&e,0); /* fxsave64 [r13] */
  b(&e,0xfc); /* host ABI requires DF clear */
  movabs(&e,0,getter);call_rax(&e);
  b(&e,0x48);b(&e,0x89);b(&e,0xc4); /* rsp = private hook stack */
  b(&e,0x48);b(&e,0x83);b(&e,0xe4);b(&e,0xf0);
  b(&e,0x4c);b(&e,0x89);b(&e,0xe7); /* rdi = frame */
  movabs(&e,6,context);movabs(&e,0,dispatch);call_rax(&e);
  b(&e,0x49);b(&e,0x89);b(&e,0x84);b(&e,0x24);d(&e,result_slot*8);
  b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x4d);b(&e,0); /* fxrstor64 [r13] */
  b(&e,0x4c);b(&e,0x89);b(&e,0xe4); /* rsp = frame */
  b(&e,0xff);b(&e,0xb4);b(&e,0x24);d(&e,128);b(&e,0x9d);
  for(unsigned i=0;i<16;i++)if(i!=7)frame(&e,1,regs[i],i*8);
  lea_sp(&e,272);
  uint64_t pc=(uintptr_t)e.p;memcpy(resume,&pc,8);
  if(tail_pc)*tail_pc=(uintptr_t)e.p;
  if(tail_len){memcpy(e.p,tail,tail_len);e.p+=tail_len;}
  b(&e,0xff);b(&e,0x25);d(&e,0);q(&e,ret); /* no clobbered GPR */
  return (size_t)(e.p-dst);
}
