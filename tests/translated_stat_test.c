#include "eom/translated_stat.h"
#include <assert.h>
#include <stdio.h>
static uint64_t get(const uint8_t *p,unsigned w,int be){uint64_t v=0;for(unsigned i=0;i<w;i++)v=(v<<8)|p[be?i:w-1-i];return v;}
int main(void){
    eom_tstat s={.ino=UINT64_C(0x1122334455667788),.size=4097,.blocks=9,.dev_major=8,.dev_minor=257,.mode=0100644,.nlink=2,.uid=501,.gid=20,.blksize=4096,.sec={123,456,789},.nsec={1,2,3}};
    uint8_t b[256];
    assert(eom_tstat_encode(b,&s,EOM_TSTAT_I386,1)==96&&get(b+88,8,0)==s.ino&&get(b+44,8,0)==4097&&get(b+72,4,0)==456);
    assert(eom_tstat_encode(b,&s,EOM_TSTAT_PPC32,1)==104&&get(b+8,8,1)==s.ino&&get(b+48,8,1)==4097&&get(b+80,4,1)==456);
    assert(eom_tstat_encode(b,&s,EOM_TSTAT_PPC64,0)==144&&get(b+8,8,1)==s.ino&&get(b+48,8,1)==4097&&get(b+88,8,1)==456);
    assert(!eom_tstat_encode(b,&s,EOM_TSTAT_I386,0));assert(!eom_tstat_encode(b,&s,EOM_TSTAT_PPC32,0));
    s.ino=42;
    assert(eom_tstat_encode(b,&s,EOM_TSTAT_I386,0)==64&&get(b+4,4,0)==42&&get(b+20,4,0)==4097);
    assert(eom_tstat_encode(b,&s,EOM_TSTAT_PPC32,0)==72&&get(b+4,4,1)==42&&get(b+28,4,1)==4097);
    for(int isa=0;isa<3;isa++){assert(eom_tstat_encode(b,&s,isa,2)==256);int be=isa!=0;assert(get(b,4,be)==0x7ff&&get(b+112,8,be)==456&&get(b+140,4,be)==257);}
    s.sec[0]=INT64_C(2147483648);assert(!eom_tstat_encode(b,&s,EOM_TSTAT_PPC32,1));assert(eom_tstat_encode(b,&s,EOM_TSTAT_PPC64,0)==144);
    puts("translated_stat: stat/stat64/statx ABI and overflow checks passed");
}
