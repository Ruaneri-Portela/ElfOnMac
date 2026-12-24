#include "eom/guest_cred.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
int main(void){
  eom_cred c={0};
  eom_ids_init(&c.uid,501,502);
  eom_ids_init(&c.gid,20,80);
  assert(c.uid.saved==502&&c.uid.fs==502);
  /* An unprivileged process cannot invent arbitrary ids. */
  assert(eom_ids_setres(&c.uid,EOM_ID_KEEP,100,200)==-1&&errno==EPERM);
  assert(c.uid.real==501&&c.uid.effective==502&&c.uid.saved==502);
  uint32_t old=0;
  assert(eom_ids_setfs(&c.uid,300,&old)==-1&&errno==EPERM&&old==502);
  assert(eom_ids_setfs(&c.uid,501,&old)==0&&old==502&&c.uid.fs==501);
  assert(eom_ids_setfs(&c.uid,EOM_ID_KEEP,&old)==0&&old==501&&c.uid.fs==501);
  assert(eom_ids_setre(&c.uid,EOM_ID_KEEP,501)==0);
  assert(c.uid.saved==502&&c.uid.fs==501);
  assert(eom_ids_setre(&c.uid,600,601)==-1&&errno==EPERM);
  assert(eom_ids_set(&c.gid,42)==-1&&errno==EPERM);
  /* An effective root process may switch freely, and the switch is real:
   * once it drops to 22 it must not be able to restore the old gid. */
  eom_ids_init(&c.gid,0,0);
  assert(eom_ids_setres(&c.gid,22,22,22)==0);
  assert(eom_ids_setfs(&c.gid,20,&old)==-1&&errno==EPERM);
  assert(eom_ids_set(&c.gid,20)==-1&&errno==EPERM);
  assert(c.gid.real==22&&c.gid.effective==22&&c.gid.saved==22);
  eom_cred_apply_exec(&c,0,0,1,1,0);
  assert(c.uid.real==501&&c.uid.effective==0&&c.uid.saved==0&&c.uid.fs==0);
  assert(c.gid.real==22&&c.gid.effective==0&&c.gid.saved==0&&c.gid.fs==0);
  eom_cred_apply_exec(&c,501,20,1,1,1);
  assert(c.uid.effective==0&&c.uid.saved==0&&c.gid.effective==0&&c.gid.saved==0);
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
