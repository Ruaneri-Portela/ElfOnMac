#include "eom/guest_tls_layout.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
  uint64_t off,next,dep;
  assert(!eom_tls_place(0,1,16,0,32,16,&off,&next));
  assert(off==16&&next==48);
  assert(!eom_tls_place(1,1,0,0,33,16,&off,&next));
  assert((int64_t)off==-48&&next==48);
  assert(!eom_tls_place(1,1,0,3,13,16,&off,&next));
  assert((off&15)==3&&(int64_t)off<=-13);
  assert(!eom_tls_place(1,0,next,0,32,64,&dep,&next));
  assert((int64_t)dep<-(int64_t)EOM_TLS_RESERVE&&!(dep&63));
  assert(!eom_tls_place(0,0,48,5,16,64,&off,&next));
  assert((off&63)==5&&off>=EOM_TLS_RESERVE);
  assert(eom_tls_place(0,1,0,0,EOM_TLS_RESERVE,16,&off,&next)==-1);
  assert(eom_tls_place(1,0,EOM_TLS_SIDE,0,1,1,&off,&next)==-1);
  assert(eom_tls_place(0,1,0,0,32,3,&off,&next)==-1);
  assert(!eom_tls_displacement(8,4,32,&off)&&off==12);
  assert(!eom_tls_displacement(8,(uint64_t)-4,32,&off)&&off==4);
  assert(eom_tls_displacement(8,(uint64_t)-9,32,&off)==-1);
  assert(eom_tls_displacement(8,25,32,&off)==-1);
  puts("TLS Variant I/II placement and relocation arithmetic passed");
}
