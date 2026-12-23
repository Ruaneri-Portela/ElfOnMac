#include "eom/guest_stack.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
int main(void){
  _Alignas(16) unsigned char mem[65536],rnd[16];
  memset(rnd,0x91,sizeof(rnd));
  const char *av[300],*env[]={"PATH=/bin","VAR=guest"};
  for(int i=0;i<300;i++)av[i]="arg";
  uint64_t aux[]={6,4096,11,501,9,0x12345678};
  uintptr_t sp;
  assert(!eom_stack_build(mem,sizeof(mem),300,av,env,2,aux,3,rnd,"/bin/test",&sp));
  assert(!(sp&15));uint64_t *v=(uint64_t *)sp;
  assert(*v++==300);
  for(int i=0;i<300;i++)assert(!strcmp((char *)(uintptr_t)*v++,"arg"));
  assert(!*v++);
  assert(!strcmp((char *)(uintptr_t)*v++,env[0]));
  assert(!strcmp((char *)(uintptr_t)*v++,env[1]));assert(!*v++);
  for(int i=0;i<6;i++)assert(*v++==aux[i]);
  assert(*v++==25&&!memcmp((void *)(uintptr_t)*v++,rnd,16));
  assert(*v++==31&&!strcmp((char *)(uintptr_t)*v++,"/bin/test"));
  assert(!v[0]&&!v[1]);
  assert(eom_stack_build(mem,64,300,av,env,2,aux,3,rnd,"x",&sp)==-1&&errno==E2BIG);
  assert(eom_stack_build(mem,sizeof(mem),0,NULL,NULL,0,aux,3,rnd,"x",&sp)==0);
  v=(uint64_t *)sp;assert(v[0]==0&&v[1]==0&&v[2]==0);
  uint64_t guest_sp;
  const uint64_t guest_base=0x200000;
  assert(!eom_stack_build_at(mem,sizeof(mem),guest_base,300,av,env,2,aux,3,rnd,
                             "/bin/test",&guest_sp));
  assert(!(guest_sp&15)&&guest_sp>=guest_base&&guest_sp<guest_base+sizeof(mem));
  v=(uint64_t *)(mem+(guest_sp-guest_base));
  assert(*v++==300);
  for(int i=0;i<300;i++){assert(*v>=guest_base&&*v<guest_base+sizeof(mem));
    assert(!strcmp((char *)(mem+(*v++-guest_base)),"arg"));}
  assert(!*v++);
  assert(!strcmp((char *)(mem+(*v++-guest_base)),env[0]));
  assert(!strcmp((char *)(mem+(*v++-guest_base)),env[1]));assert(!*v++);
  for(int i=0;i<6;i++)assert(*v++==aux[i]);
  assert(*v++==25&&!memcmp(mem+(*v++-guest_base),rnd,16));
  assert(*v++==31&&!strcmp((char *)(mem+(*v++-guest_base)),"/bin/test"));
  assert(!v[0]&&!v[1]);
  assert(eom_stack_build_at(mem,sizeof(mem),UINT64_MAX-15,0,NULL,NULL,0,
                            aux,3,rnd,"x",&guest_sp)==-1&&errno==EINVAL);
  assert(eom_stack_build_at(mem,sizeof(mem),guest_base+8,0,NULL,NULL,0,
                            aux,3,rnd,"x",&guest_sp)==-1&&errno==EINVAL);
  puts("guest ELF64 stack layout passed");
}
