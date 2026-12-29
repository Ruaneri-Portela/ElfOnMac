#include "eom/translated_elf.h"
#include <assert.h>
#include <stdio.h>
static void put(uint8_t *p,uint64_t v,unsigned n,int be){for(unsigned i=0;i<n;i++)p[be?n-i-1:i]=(uint8_t)(v>>(8*i));}
static void fixture(uint8_t *d,int w,int be,int pie,int interp){
    memset(d,0,4096);memcpy(d,"\177ELF",4);d[4]=w?2:1;d[5]=be?2:1;d[6]=1;
    uint64_t base=pie?0:w?UINT64_C(0x100001000):0x10000;
    unsigned eh=w?64:52,ph=w?56:32;
    put(d+16,pie?3:2,2,be);put(d+18,w?21:be?20:3,2,be);put(d+20,1,4,be);
    put(d+24,base+0x200,w?8:4,be);put(d+(w?32:28),eh,w?8:4,be);
    if(w)put(d+48,2,4,be);
    put(d+(w?52:40),eh,2,be);put(d+(w?54:42),ph,2,be);put(d+(w?56:44),interp?2:1,2,be);
    uint8_t *p=d+eh;put(p,1,4,be);put(p+(w?4:24),5,4,be);
    put(p+(w?16:8),base,w?8:4,be);put(p+(w?32:16),4096,w?8:4,be);put(p+(w?40:20),4096,w?8:4,be);put(p+(w?48:28),4096,w?8:4,be);
    if(interp){p+=ph;put(p,3,4,be);put(p+(w?8:4),0x300,w?8:4,be);put(p+(w?32:16),8,w?8:4,be);memcpy(d+0x300,"/lib/ld",8);}
}
int main(void){
    uint8_t d[4096];eom_telf e;
    for(int isa=0;isa<3;isa++)for(int pie=0;pie<2;pie++)for(int interp=0;interp<2;interp++){
        int w=isa==2,be=isa!=0;fixture(d,w,be,pie,interp);
        assert(!eom_telf_parse(d,sizeof(d),&e));assert(e.pie==pie&&e.wide==w&&e.big==be&&e.count==1);
        assert(e.entry==e.lo+0x200&&e.hi-e.lo==4096&&e.phdr==e.lo+(w?64:52));
        assert(!!e.interp[0]==interp);
        if(interp){d[0x307]='x';assert(eom_telf_parse(d,sizeof(d),&e));d[0x307]=0;}
        assert(eom_telf_parse(d,51,&e));
        uint8_t *p=d+(w?64:52);put(p+(w?40:20),1,w?8:4,be);assert(eom_telf_parse(d,sizeof(d),&e));
        fixture(d,w,be,pie,interp);p=d+(w?64:52);put(p+(w?4:24),4,4,be);assert(eom_telf_parse(d,sizeof(d),&e));
    }
    fixture(d,1,1,0,0);put(d+48,1,4,1);assert(!eom_telf_parse(d,sizeof(d),&e));
    puts("translated_elf: 12 valid combinations and malformed cases passed");
}
