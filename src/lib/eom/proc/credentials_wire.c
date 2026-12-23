#include "eom/guest_cred_wire.h"
#include <errno.h>
#include <string.h>
/* Fixed-width, versioned text; no native padding or host credentials on wire.
 * An exec without a set-ID transition copies effective IDs into saved IDs. */
static int fail(int e){errno=e;return -1;}
static void put(char **p,uint32_t v){
  static const char hex[]="0123456789abcdef";
  for(int shift=28;shift>=0;shift-=4)*(*p)++=hex[(v>>shift)&15];
  *(*p)++=':';
}
static int get(const char **p,uint32_t *v){
  uint32_t x=0;
  for(int i=0;i<8;i++){
    unsigned char c=(unsigned char)**p;
    unsigned n;
    if(c>='0'&&c<='9')n=c-'0';
    else if(c>='a'&&c<='f')n=c-'a'+10;
    else return -1;
    (*p)++;x=(x<<4)|n;
  }
  if(**p!=':')return -1;
  (*p)++;*v=x;return 0;
}
int eom_cred_encode(const eom_cred *c,char *out,size_t cap){
  if(!c||!out||c->ngroups>EOM_GROUP_MAX)return fail(EINVAL);
  if(cap<3+9*(7+c->ngroups)+1)return fail(E2BIG);
  char *p=out;memcpy(p,"v1:",3);p+=3;
  put(&p,c->uid.real);put(&p,c->uid.effective);put(&p,c->uid.fs);
  put(&p,c->gid.real);put(&p,c->gid.effective);put(&p,c->gid.fs);
  put(&p,(uint32_t)c->ngroups);
  for(size_t i=0;i<c->ngroups;i++)put(&p,c->groups[i]);
  *p=0;return 0;
}
int eom_cred_decode(const char *wire,eom_cred *out){
  if(!wire||!out||strncmp(wire,"v1:",3))return fail(EINVAL);
  const char *p=wire+3;eom_cred c={0};uint32_t n;
  if(get(&p,&c.uid.real)||get(&p,&c.uid.effective)||get(&p,&c.uid.fs)||
     get(&p,&c.gid.real)||get(&p,&c.gid.effective)||get(&p,&c.gid.fs)||
     get(&p,&n)||n>EOM_GROUP_MAX)return fail(EINVAL);
  c.uid.saved=c.uid.effective;c.gid.saved=c.gid.effective;c.ngroups=n;
  for(size_t i=0;i<n;i++)if(get(&p,&c.groups[i]))return fail(EINVAL);
  if(*p)return fail(EINVAL);
  *out=c;return 0;
}
