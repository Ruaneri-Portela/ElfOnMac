#include "mom/i386_syscall.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t stack[32];
static size_t reads;
static mrc_status_t read_stack(void *ctx,uint64_t a,void *b,size_t n){
    (void)ctx;reads++;if(a<0x1000||a-0x1000>sizeof(stack)||n>sizeof(stack)-(a-0x1000))return MRC_ERR_FAULT;
    memcpy(b,stack+a-0x1000,n);return MRC_OK;
}
static void word(unsigned at,uint32_t v){for(unsigned i=0;i<4;i++)stack[at+i]=(uint8_t)(v>>(8*i));}
int main(void){
    uint64_t args[8];uint32_t n=4;word(4,1);word(8,0x12345678);word(12,5);
    assert(!mom_i386_decode_bsd(read_stack,0,0x1000,&n,args));assert(args[0]==1&&args[1]==0x12345678&&args[2]==5&&args[3]==0);
    n=0;word(4,4);word(8,2);word(12,0x8000);word(16,7);
    assert(!mom_i386_decode_bsd(read_stack,0,0x1000,&n,args)&&n==4&&args[0]==2&&args[1]==0x8000&&args[2]==7);
    n=199;word(4,3);word(8,0x11223344);word(12,0xaabbccdd);word(16,2);
    assert(!mom_i386_decode_bsd(read_stack,0,0x1000,&n,args)&&args[1]==UINT64_C(0xaabbccdd11223344)&&args[2]==2);
    n=20;size_t before=reads;assert(!mom_i386_decode_bsd(read_stack,0,UINT32_MAX,&n,args)&&reads==before);
    n=4;assert(mom_i386_decode_bsd(read_stack,0,UINT32_MAX,&n,args)==EFAULT&&reads==before);
    n=4;assert(mom_i386_decode_bsd(read_stack,0,0x1018,&n,args)==EFAULT);
    n=1234;assert(mom_i386_decode_bsd(read_stack,0,0x1000,&n,args)==ENOSYS);
    assert(!mom_i386_raw_bsd(0x02000004)&&!mom_i386_raw_bsd(0x7fff2001));
    puts("mom_i386_syscall: ok");
}
