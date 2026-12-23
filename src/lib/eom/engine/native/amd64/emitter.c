#include "eom/guest_x86_emit.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <cpuid.h>
/* No writable shared slots: each invocation saves state below the Linux
 * red zone. Preserve x87/MMX/SSE and, when the host enables it, AVX YMM. */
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
static void push_reg(emit *e,unsigned reg){
  if(reg>=8)b(e,0x41);
  b(e,(uint8_t)(0x50+(reg&7)));
}

/* Located once at startup by syscall_hook.c: %gs-relative TSD slot offsets. */
int32_t eom_x86_hook_gs_hook = -1;
int32_t eom_x86_hook_gs_save = -1;

static void xmask(emit *e);

/* Hook-stack entry: two TSD-slot moves switch stacks before touching any
 * guest register, flag or red-zone byte; then the full amd64_regs_t frame is
 * pushed.  The slot holds the current top, each invocation publishes a lower
 * region for nested hooks and restores the top on exit. */
#define HOOK_CALL_RESERVE 32768
static size_t emit_hook_trampoline(uint8_t *dst,size_t cap,uintptr_t dispatch,
                                   uint64_t context,unsigned result_slot,uintptr_t ret,
                                   const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc,
                                   int avx,int no_fp){
  emit e={dst};
  const uint32_t hook=(uint32_t)eom_x86_hook_gs_hook;
  const uint32_t save=(uint32_t)eom_x86_hook_gs_save;
  b(&e,0x65);b(&e,0x48);b(&e,0x89);b(&e,0x24);b(&e,0x25);d(&e,save); /* mov %rsp,%gs:save */
  b(&e,0x65);b(&e,0x48);b(&e,0x8b);b(&e,0x24);b(&e,0x25);d(&e,hook); /* mov %gs:hook,%rsp */
  lea_sp(&e,-1024); /* room for the FP area above the frame */
  b(&e,0x6a);b(&e,0x00); /* rip placeholder */
  b(&e,0x9c);           /* rflags */
  push_reg(&e,15);push_reg(&e,14);push_reg(&e,13);push_reg(&e,12);
  push_reg(&e,11);push_reg(&e,10);push_reg(&e,9);push_reg(&e,8);
  b(&e,0x6a);b(&e,0x00); /* rsp placeholder */
  push_reg(&e,5);push_reg(&e,7);push_reg(&e,6);push_reg(&e,2);
  push_reg(&e,1);push_reg(&e,3);push_reg(&e,0);
  /* frame layout: rax rbx rcx rdx rsi rdi rbp rsp r8..r15 rflags rip */
  b(&e,0x65);b(&e,0x48);b(&e,0x8b);b(&e,0x04);b(&e,0x25);d(&e,save); /* mov %gs:save,%rax */
  b(&e,0x48);b(&e,0x89);b(&e,0x44);b(&e,0x24);b(&e,0x38);            /* mov %rax,56(%rsp) */
  movabs(&e,0,0);
  uint8_t *resume=e.p-8;
  b(&e,0x48);b(&e,0x89);b(&e,0x84);b(&e,0x24);d(&e,136);             /* mov %rax,136(%rsp) */
  b(&e,0x48);b(&e,0x8d);b(&e,0x84);b(&e,0x24);d(&e,(uint32_t)(1168-HOOK_CALL_RESERVE));
  b(&e,0x65);b(&e,0x48);b(&e,0x89);b(&e,0x04);b(&e,0x25);d(&e,hook); /* publish next region */
  b(&e,0x49);b(&e,0x89);b(&e,0xe4); /* r12 = frame */
  if(!no_fp){
    b(&e,0x4d);b(&e,0x8d);b(&e,0xac);b(&e,0x24);d(&e,144); /* lea 144(r12),r13 */
    b(&e,0x49);b(&e,0x83);b(&e,0xc5);b(&e,0x3f);           /* add $63,r13 */
    b(&e,0x49);b(&e,0x83);b(&e,0xe5);b(&e,0xc0);           /* align up to 64 */
    if(avx){
      b(&e,0x49);b(&e,0x8d);b(&e,0xbd);d(&e,512); /* lea rdi,[r13+512] */
      b(&e,0x31);b(&e,0xc0);b(&e,0xb9);d(&e,8);
      b(&e,0xf3);b(&e,0x48);b(&e,0xab); /* rep stosq */
      xmask(&e);
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x65);b(&e,0); /* xsave64 */
    }else{
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x45);b(&e,0); /* fxsave64 */
    }
  }
  b(&e,0xfc); /* host ABI requires DF clear */
  b(&e,0x4c);b(&e,0x89);b(&e,0xe7); /* rdi = frame */
  movabs(&e,6,context);movabs(&e,0,dispatch);call_rax(&e);
  b(&e,0x49);b(&e,0x89);b(&e,0x84);b(&e,0x24);d(&e,result_slot*8);
  if(!no_fp){
    if(avx){
      xmask(&e);
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x6d);b(&e,0); /* xrstor64 */
    }else{
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x4d);b(&e,0); /* fxrstor64 */
    }
  }
  b(&e,0x48);b(&e,0x8d);b(&e,0x84);b(&e,0x24);d(&e,1168); /* restore hook top */
  b(&e,0x65);b(&e,0x48);b(&e,0x89);b(&e,0x04);b(&e,0x25);d(&e,hook);
  b(&e,0x58);b(&e,0x5b);b(&e,0x59);b(&e,0x5a);b(&e,0x5e);b(&e,0x5f);b(&e,0x5d);
  b(&e,0x48);b(&e,0x83);b(&e,0xc4);b(&e,0x08); /* skip rsp slot */
  b(&e,0x41);b(&e,0x58);b(&e,0x41);b(&e,0x59);b(&e,0x41);b(&e,0x5a);b(&e,0x41);b(&e,0x5b);
  b(&e,0x41);b(&e,0x5c);b(&e,0x41);b(&e,0x5d);b(&e,0x41);b(&e,0x5e);b(&e,0x41);b(&e,0x5f);
  b(&e,0x9d);
  b(&e,0x48);b(&e,0x8b);b(&e,0xa4);b(&e,0x24);d(&e,(uint32_t)-80); /* mov -80(%rsp),%rsp */
  uint64_t pc=(uintptr_t)e.p;memcpy(resume,&pc,8);
  if(tail_pc)*tail_pc=(uintptr_t)e.p;
  if(tail_len){memcpy(e.p,tail,tail_len);e.p+=tail_len;}
  b(&e,0xff);b(&e,0x25);d(&e,0);q(&e,ret);
  return (size_t)(e.p-dst);
}

int eom_x86_avx_enabled(void){
  unsigned a,b,c,d;
  if(!__get_cpuid(1,&a,&b,&c,&d)||
     (c&((1u<<26)|(1u<<27)|(1u<<28)))!=((1u<<26)|(1u<<27)|(1u<<28)))return 0;
  __asm__ volatile("xgetbv":"=a"(a),"=d"(d):"c"(0));
  return (a&7)==7;
}
/* Standard XSAVE layout for x87, SSE and AVX: 512 legacy + 64 header +
 * 256 YMM high halves. Do not request AVX-512/AMX state. */
static void xmask(emit *e){b(e,0xb8);d(e,7);b(e,0x31);b(e,0xd2);}

static size_t emit_trampoline(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                              uint64_t context,unsigned result_slot,uintptr_t ret,
                              const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc,
                              int leaf_getter,int no_fp){
  if(!dst||cap<EOM_X86_TRAMP_CAP||!dispatch||!ret||
     result_slot>=16||result_slot==7||tail_len>16||(!tail&&tail_len))return 0;
  const int avx=eom_x86_avx_enabled();
  if(eom_x86_hook_gs_hook>=0&&eom_x86_hook_gs_save>=0)
    return emit_hook_trampoline(dst,cap,dispatch,context,result_slot,ret,tail,tail_len,
                                tail_pc,avx,no_fp);
  if(!getter)return 0;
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
  if(leaf_getter){
    /* All GPRs/flags are already saved. The assembly-only lookup does
     * not modify FP/SIMD state, so pivot before allocating that save area. */
    movabs(&e,0,getter);call_rax(&e);
    b(&e,0x48);b(&e,0x89);b(&e,0xc4);
  }
  if(!no_fp){
    lea_sp(&e,avx?-896:-576);
    b(&e,0x48);b(&e,0x83);b(&e,0xe4);b(&e,0xc0); /* align 64 */
    b(&e,0x49);b(&e,0x89);b(&e,0xe5); /* r13 = FP save */
    b(&e,0xfc); /* host ABI requires DF clear; flags are already saved */
    if(avx){
      /* XSAVE does not initialize reserved header bytes; XRSTOR requires zero. */
      b(&e,0x49);b(&e,0x8d);b(&e,0xbd);d(&e,512); /* lea rdi,[r13+512] */
      b(&e,0x31);b(&e,0xc0);b(&e,0xb9);d(&e,8);
      b(&e,0xf3);b(&e,0x48);b(&e,0xab); /* rep stosq */
      xmask(&e);
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x65);b(&e,0); /* xsave64 */
    }else{
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x45);b(&e,0); /* fxsave64 */
    }
  }else{
    b(&e,0x48);b(&e,0x83);b(&e,0xe4);b(&e,0xf0); /* align 16 */
    b(&e,0xfc); /* host ABI requires DF clear; flags are already saved */
  }
  if(!leaf_getter){
    movabs(&e,0,getter);call_rax(&e);
    b(&e,0x48);b(&e,0x89);b(&e,0xc4); /* rsp = private hook stack */
    b(&e,0x48);b(&e,0x83);b(&e,0xe4);b(&e,0xf0);
  }
  b(&e,0x4c);b(&e,0x89);b(&e,0xe7); /* rdi = frame */
  movabs(&e,6,context);movabs(&e,0,dispatch);call_rax(&e);
  b(&e,0x49);b(&e,0x89);b(&e,0x84);b(&e,0x24);d(&e,result_slot*8);
  if(!no_fp){
    if(avx){
      xmask(&e);
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x6d);b(&e,0); /* xrstor64 */
    }else{
      b(&e,0x49);b(&e,0x0f);b(&e,0xae);b(&e,0x4d);b(&e,0); /* fxrstor64 */
    }
  }
  b(&e,0x4c);b(&e,0x89);b(&e,0xe4); /* rsp = frame */
  b(&e,0xff);b(&e,0xb4);b(&e,0x24);d(&e,128);b(&e,0x9d);
  for(unsigned i=0;i<16;i++)if(i!=7)frame(&e,1,regs[i],i*8);
  /* Restore rsp from the saved slot instead of assuming the frame sits
   * exactly 272 bytes below it: a clone hook can hand the child its own
   * stack (musl's __clone pops the child argument from it). */
  frame(&e,1,4,56);
  uint64_t pc=(uintptr_t)e.p;memcpy(resume,&pc,8);
  if(tail_pc)*tail_pc=(uintptr_t)e.p;
  if(tail_len){memcpy(e.p,tail,tail_len);e.p+=tail_len;}
  b(&e,0xff);b(&e,0x25);d(&e,0);q(&e,ret); /* no clobbered GPR */
  if (getenv("EOM_DEBUG_SITES"))
    fprintf(stderr, "[TRAMP] %p-%p ret=%#llx tail=%zu\n", (void *)dst,
            (void *)e.p, (unsigned long long)ret, tail_len);
  return (size_t)(e.p-dst);
}

size_t eom_x86_emit(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                    uint64_t context,unsigned result_slot,uintptr_t ret,
                    const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc){
  return emit_trampoline(dst,cap,getter,dispatch,context,result_slot,ret,tail,tail_len,tail_pc,0,0);
}
size_t eom_x86_emit_leaf(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                         uint64_t context,unsigned result_slot,uintptr_t ret,
                         const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc){
  return emit_trampoline(dst,cap,getter,dispatch,context,result_slot,ret,tail,tail_len,tail_pc,1,0);
}
size_t eom_x86_emit_leaf_int(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                             uint64_t context,unsigned result_slot,uintptr_t ret,
                             const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc){
  return emit_trampoline(dst,cap,getter,dispatch,context,result_slot,ret,tail,tail_len,tail_pc,1,1);
}
size_t eom_x86_emit_int(uint8_t *dst,size_t cap,uintptr_t getter,uintptr_t dispatch,
                        uint64_t context,unsigned result_slot,uintptr_t ret,
                        const uint8_t *tail,size_t tail_len,uintptr_t *tail_pc){
  return emit_trampoline(dst,cap,getter,dispatch,context,result_slot,ret,tail,tail_len,tail_pc,0,1);
}
