#include "eom/guest_cred.h"
#include <errno.h>
#include <string.h>
void eom_ids_init(eom_ids *id,uint32_t real,uint32_t effective){
  *id=(eom_ids){real,effective,effective,effective};
}
/* Virtual identities still follow Linux privilege rules: only a process
 * whose effective id is root may switch freely. Otherwise each requested
 * id must be one of its real, effective or saved ids, exactly as the
 * kernel checks. Daemons depend on this (sshd verifies it cannot regain
 * the old gid after dropping privileges). */
static int permitted(const eom_ids *id,uint32_t value){
  return value==EOM_ID_KEEP||value==id->real||value==id->effective||
         value==id->saved;
}
int eom_ids_set(eom_ids *id,uint32_t value){
  if(value==EOM_ID_KEEP)return 0;
  if(id->effective!=0){
    /* setuid(2) from a non-root process only changes the effective id,
     * and only to the real or saved id. */
    if(value!=id->real&&value!=id->saved){errno=EPERM;return -1;}
    id->effective=value;
    id->fs=value;
    return 0;
  }
  *id=(eom_ids){value,value,value,value};
  return 0;
}
int eom_ids_setre(eom_ids *id,uint32_t real,uint32_t effective){
  if(id->effective!=0&&(!permitted(id,real)||!permitted(id,effective))){
    errno=EPERM;
    return -1;
  }
  uint32_t old_real=id->real;
  if(real!=EOM_ID_KEEP)id->real=real;
  if(effective!=EOM_ID_KEEP)id->effective=effective;
  if(real!=EOM_ID_KEEP||(effective!=EOM_ID_KEEP&&effective!=old_real))
    id->saved=id->effective;
  id->fs=id->effective;
  return 0;
}
int eom_ids_setres(eom_ids *id,uint32_t real,uint32_t effective,uint32_t saved){
  if(id->effective!=0&&(!permitted(id,real)||!permitted(id,effective)||
                        !permitted(id,saved))){
    errno=EPERM;
    return -1;
  }
  if(real!=EOM_ID_KEEP)id->real=real;
  if(effective!=EOM_ID_KEEP)id->effective=effective;
  if(saved!=EOM_ID_KEEP)id->saved=saved;
  id->fs=id->effective;
  return 0;
}
int eom_ids_setfs(eom_ids *id,uint32_t value,uint32_t *old){
  if(old)*old=id->fs;
  if(value==EOM_ID_KEEP)return 0;
  if(id->effective!=0&&value!=id->real&&value!=id->effective&&
     value!=id->saved&&value!=id->fs){
    errno=EPERM;
    return -1;
  }
  id->fs=value;
  return 0;
}
void eom_cred_apply_exec(eom_cred *cred,uint32_t uid,uint32_t gid,
                         int setuid,int setgid,int no_new_privs){
  if(!cred||no_new_privs)return;
  if(setuid){
    cred->uid.effective=uid;
    cred->uid.saved=uid;
    cred->uid.fs=uid;
  }
  if(setgid){
    cred->gid.effective=gid;
    cred->gid.saved=gid;
    cred->gid.fs=gid;
  }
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
