#include "eom/i386_tls.h"
#include <assert.h>
#include <stdio.h>
int main(void){
    uint64_t d=0;
    assert(!eom_i386_tls_descriptor(0x12345678,0xfffff,0x51,&d));
    assert(d==UINT64_C(0x12dff3345678ffff));
    assert(!eom_i386_tls_descriptor(0x12345678,0xff,9,&d));
    assert(d==UINT64_C(0x1240f134567800ff));
    assert(!eom_i386_tls_descriptor(0,0,0x28,&d)&&!d);
    assert(eom_i386_tls_descriptor(1,0x100000,1,&d));
    assert(eom_i386_tls_descriptor(1,0,3,&d));
    assert(eom_i386_tls_descriptor(1,0,0x21,&d));
    assert(eom_i386_tls_descriptor(1,0,0x81,&d));
    puts("i386_tls: data descriptor encoding passed");
}
