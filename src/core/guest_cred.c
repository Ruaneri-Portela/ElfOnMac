#include "guest_cred.h"
#include <errno.h>
#include <string.h>
/* These are virtual identities, not a host access-control policy. */
void eom_ids_init(eom_ids *id,uint32_t real,uint32_t effective){
  *id=(eom_ids){real,effective,effective,effective};
}
void eom_ids_set(eom_ids *id,uint32_t value){
  if(value!=EOM_ID_KEEP)*id=(eom_ids){value,value,value,value};
}
void eom_ids_setre(eom_ids *id,uint32_t real,uint32_t effective){
  uint32_t old_real=id->real;
  if(real!=EOM_ID_KEEP)id->real=real;
  if(effective!=EOM_ID_KEEP)id->effective=effective;
  if(real!=EOM_ID_KEEP||(effective!=EOM_ID_KEEP&&effective!=old_real))
    id->saved=id->effective;
  id->fs=id->effective;
}
void eom_ids_setres(eom_ids *id,uint32_t real,uint32_t effective,uint32_t saved){
  if(real!=EOM_ID_KEEP)id->real=real;
  if(effective!=EOM_ID_KEEP)id->effective=effective;
  if(saved!=EOM_ID_KEEP)id->saved=saved;
  id->fs=id->effective;
}
uint32_t eom_ids_setfs(eom_ids *id,uint32_t value){
  uint32_t old=id->fs;
  if(value!=EOM_ID_KEEP)id->fs=value;
  return old;
}
int eom_groups_set(eom_cred *c,size_t n,const uint32_t *groups){
  if(n>EOM_GROUP_MAX){errno=EINVAL;return -1;}
  if(n&&!groups){errno=EFAULT;return -1;}
  if(n)memmove(c->groups,groups,n*sizeof(*groups));
  c->ngroups=n;
  return 0;
}
int eom_groups_get(const eom_cred *c,int n,uint32_t *groups){
  if(n<0||(n&&(size_t)n<c->ngroups)){errno=EINVAL;return -1;}
  if(n&&c->ngroups&&!groups){errno=EFAULT;return -1;}
  if(n&&c->ngroups)memcpy(groups,c->groups,c->ngroups*sizeof(*groups));
  return (int)c->ngroups;
}
