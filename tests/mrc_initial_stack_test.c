#include "mrc/initial_stack.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
typedef struct { uint64_t base; unsigned writes; unsigned char data[512]; } mem_t;
static int copy(void *p, uint64_t a, const void *v, size_t n) {
    mem_t *m = p;
    if (a < m->base || a-m->base > sizeof(m->data) || n > sizeof(m->data)-(a-m->base)) return -1;
    memcpy(m->data+a-m->base,v,n); ++m->writes; return 0;
}
static uint64_t get(mem_t *m,uint64_t a,unsigned w,int be) {
    uint64_t v=0; for(unsigned i=0;i<w;++i)v=(v<<8)|m->data[a-m->base+(be?i:w-1-i)]; return v;
}
int main(void) {
    const char *argv[]={"guest","arg"}, *envp[]={"A=B"};
    uint64_t tail[]={6,4096,0,0};
    for(unsigned w=4;w<=8;w+=4) for(unsigned be=0;be<=1;++be) {
        mem_t m={.base=w==4?0xfffffe00:UINT64_C(0x100002000)};
        mrc_initial_stack_t s={.low=m.base,.top=m.base+sizeof(m.data),.word_size=w,.big_endian=be,.argc=2,.envc=1,.tail_count=4,.argv=argv,.envp=envp,.tail=tail,.write=copy,.context=&m};
        uint64_t sp=0; assert(!mrc_initial_stack_build(&s,&sp)); assert(!(sp&15));
        assert(get(&m,sp,w,be)==2);
        assert(!strcmp((char*)m.data+(get(&m,sp+w,w,be)-m.base),"guest"));
        assert(!strcmp((char*)m.data+(get(&m,sp+2*w,w,be)-m.base),"arg"));
        assert(get(&m,sp+3*w,w,be)==0);
        assert(!strcmp((char*)m.data+(get(&m,sp+4*w,w,be)-m.base),"A=B"));
        assert(get(&m,sp+5*w,w,be)==0 && get(&m,sp+6*w,w,be)==6 && get(&m,sp+7*w,w,be)==4096);
        assert(get(&m,sp+8*w,w,be)==0 && get(&m,sp+9*w,w,be)==0);
        unsigned before=m.writes; s.low=s.top-8; assert(mrc_initial_stack_build(&s,&sp)); assert(m.writes==before);
        s.low=m.base; s.word_size=4; s.top=UINT64_C(0x100000001); assert(mrc_initial_stack_build(&s,&sp)); assert(m.writes==before);
        s.top=m.base+sizeof(m.data); s.word_size=w; s.argv=NULL; assert(mrc_initial_stack_build(&s,&sp)); assert(m.writes==before);
    }
    puts("mrc_initial_stack: ok (32/64, LE/BE)");
}
