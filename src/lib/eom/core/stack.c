#include "eom/guest_stack.h"
#include <errno.h>
#include <string.h>
#define MAX_VECTOR 8192
#define MAX_AUX 64
static int fail(int e){errno=e;return -1;}
static int push_string(unsigned char **top,unsigned char *floor,const char *s,uint64_t *out){
  if(!s)return fail(EFAULT);
  size_t avail=(size_t)(*top-floor),n=0;
  while(n<avail&&s[n])n++;
  if(n==avail)return fail(E2BIG);
  *top-=n+1;memcpy(*top,s,n+1);*out=(uintptr_t)*top;
  return 0;
}
int eom_stack_build_at(void *mem,size_t size,uint64_t guest_base,int argc,const char *const *argv,
                    const char *const *envp,size_t envc,const uint64_t *aux,
                    size_t pairs,const unsigned char random[16],const char *execfn,
                    uint64_t *sp){
  if(!mem||!sp||!random||!execfn||argc<0||(!argv&&argc)||(!envp&&envc)||(!aux&&pairs))
    return fail(EINVAL);
  if((size_t)argc>MAX_VECTOR||envc>MAX_VECTOR||pairs>MAX_AUX)return fail(E2BIG);
  if((uintptr_t)mem>UINTPTR_MAX-size||guest_base>UINT64_MAX-size)return fail(EINVAL);
  if(((uintptr_t)mem&15)!=(guest_base&15))return fail(EINVAL);
  for(size_t i=0;i<pairs;i++)if(!aux[2*i]||aux[2*i]==25||aux[2*i]==31)return fail(EINVAL);
  size_t words=1+(size_t)argc+1+envc+1+2*(pairs+3);
  size_t bytes=words*sizeof(uint64_t);
  if(size<bytes+16+15)return fail(E2BIG);
  unsigned char *base=mem,*top=base+size,*floor=base+bytes+15;
  /* Write pointers into the reserved lower array, then move the array to
   * its final aligned location after all variable-size strings are copied. */
  uint64_t *v=mem;
  if((uintptr_t)v%sizeof(*v))return fail(EINVAL);
  v[0]=(uint64_t)argc;
  for(int i=0;i<argc;i++)if(push_string(&top,floor,argv[i],&v[1+i]))return -1;
  for(int i=0;i<argc;i++)v[1+i]=guest_base+(v[1+i]-(uintptr_t)base);
  v[1+argc]=0;
  size_t envstart=(size_t)argc+2;
  for(size_t i=0;i<envc;i++)if(push_string(&top,floor,envp[i],&v[envstart+i]))return -1;
  for(size_t i=0;i<envc;i++)v[envstart+i]=guest_base+(v[envstart+i]-(uintptr_t)base);
  v[envstart+envc]=0;
  uint64_t executable;
  if(push_string(&top,floor,execfn,&executable))return -1;
  if((size_t)(top-floor)<16)return fail(E2BIG);
  top-=16;memcpy(top,random,16);
  size_t pos=envstart+envc+1;
  for(size_t i=0;i<2*pairs;i++)v[pos++]=aux[i];
  v[pos++]=25;v[pos++]=guest_base+((uintptr_t)top-(uintptr_t)base);
  v[pos++]=31;v[pos++]=guest_base+(executable-(uintptr_t)base);
  v[pos++]=0;v[pos++]=0;
  uintptr_t start=((uintptr_t)top-bytes)&~(uintptr_t)15;
  if(start<(uintptr_t)base)return fail(E2BIG);
  memmove((void *)start,v,bytes);*sp=guest_base+(start-(uintptr_t)base);
  return 0;
}

int eom_stack_build(void *mem,size_t size,int argc,const char *const *argv,
                    const char *const *envp,size_t envc,const uint64_t *aux,
                    size_t pairs,const unsigned char random[16],const char *execfn,
                    uintptr_t *sp){
  if(!sp)return fail(EINVAL);
  uint64_t out;
  int rc=eom_stack_build_at(mem,size,(uintptr_t)mem,argc,argv,envp,envc,aux,
                            pairs,random,execfn,&out);
  if(!rc)*sp=(uintptr_t)out;
  return rc;
}
