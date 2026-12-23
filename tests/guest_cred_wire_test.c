#include "eom/guest_cred_wire.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
int main(void){
  eom_cred c={.uid={501,100,777,42},.gid={20,80,99,21},.ngroups=EOM_GROUP_MAX},out={0};
  for(size_t i=0;i<c.ngroups;i++)c.groups[i]=(uint32_t)i*99;
  char wire[EOM_CRED_WIRE_CAP];assert(!eom_cred_encode(&c,wire,sizeof(wire)));
  assert(!eom_cred_decode(wire,&out));
  assert(out.uid.real==501&&out.uid.effective==100&&out.uid.saved==100&&out.uid.fs==42);
  assert(out.gid.real==20&&out.gid.effective==80&&out.gid.saved==80&&out.gid.fs==21);
  assert(out.ngroups==c.ngroups&&!memcmp(out.groups,c.groups,sizeof(c.groups)));
  assert(eom_cred_encode(&c,wire,10)==-1&&errno==E2BIG);
  for(size_t i=0,n=strlen(wire);i<n;i++){
    char save=wire[i];wire[i]=0;
    assert(eom_cred_decode(wire,&out)==-1&&errno==EINVAL);
    assert(out.uid.real==501&&out.ngroups==EOM_GROUP_MAX);
    wire[i]=save;
  }
  assert(eom_cred_decode("v2:",&out)==-1);
  c.ngroups=0;assert(!eom_cred_encode(&c,wire,sizeof(wire)));
  assert(!eom_cred_decode(wire,&out)&&out.ngroups==0);
  puts("credential exec transport passed");
}
