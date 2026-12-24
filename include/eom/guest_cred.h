#ifndef EOM_GUEST_CRED_H
#define EOM_GUEST_CRED_H
#include <stddef.h>
#include <stdint.h>
#define EOM_GROUP_MAX 256
#define EOM_ID_KEEP UINT32_MAX
typedef struct { uint32_t real,effective,saved,fs; } eom_ids;
typedef struct { eom_ids uid,gid; size_t ngroups; uint32_t groups[EOM_GROUP_MAX]; } eom_cred;
void eom_ids_init(eom_ids *,uint32_t,uint32_t);
int eom_ids_set(eom_ids *,uint32_t);
int eom_ids_setre(eom_ids *,uint32_t,uint32_t);
int eom_ids_setres(eom_ids *,uint32_t,uint32_t,uint32_t);
int eom_ids_setfs(eom_ids *,uint32_t,uint32_t *);
void eom_cred_apply_exec(eom_cred *,uint32_t,uint32_t,int,int,int);
int eom_groups_set(eom_cred *,size_t,const uint32_t *);
int eom_groups_get(const eom_cred *,int,uint32_t *);
#endif
