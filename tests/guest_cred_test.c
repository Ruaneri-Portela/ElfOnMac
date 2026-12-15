#include "guest_cred.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
int main(void){
  eom_cred c={0};
  eom_ids_init(&c.uid,501,502);
  eom_ids_init(&c.gid,20,80);
  assert(c.uid.saved==502&&c.uid.fs==502);
  eom_ids_setres(&c.uid,EOM_ID_KEEP,100,200);
  assert(c.uid.real==501&&c.uid.effective==100&&c.uid.saved==200&&c.uid.fs==100);
  assert(eom_ids_setfs(&c.uid,300)==100&&c.uid.fs==300);
  assert(eom_ids_setfs(&c.uid,EOM_ID_KEEP)==300&&c.uid.fs==300);
  eom_ids_setre(&c.uid,EOM_ID_KEEP,501);
  assert(c.uid.saved==200&&c.uid.fs==501);
  eom_ids_setre(&c.uid,600,601);
  assert(c.uid.saved==601&&c.uid.real==600);
  eom_ids_set(&c.gid,42);
  assert(c.gid.real==42&&c.gid.effective==42&&c.gid.saved==42&&c.gid.fs==42);
  uint32_t groups[]={10,20,30},out[3]={0};
  assert(!eom_groups_set(&c,3,groups));
  assert(eom_groups_get(&c,0,NULL)==3);
  assert(eom_groups_get(&c,2,out)==-1&&errno==EINVAL);
  assert(eom_groups_get(&c,3,NULL)==-1&&errno==EFAULT);
  assert(eom_groups_get(&c,3,out)==3&&out[0]==10&&out[2]==30);
  assert(eom_groups_set(&c,EOM_GROUP_MAX+1,groups)==-1&&errno==EINVAL);
  assert(!eom_groups_set(&c,0,NULL)&&eom_groups_get(&c,0,NULL)==0);
  puts("guest credential state passed");
}
