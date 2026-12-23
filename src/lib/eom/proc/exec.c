#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "eom/guest_exec.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int fail(int e){errno=e;return -1;}
static int blank(char c){return c==' '||c=='\t';}
static int reserved(const char *s){
  return !strncmp(s,"EOM_",4)||!strncmp(s,"ELFONMAC_",9)||!strncmp(s,"DYLD_",5);
}
int eom_exec_env(const char *const *guest,const char *const *host,
                 char **out,size_t cap){
  if(!out||!cap)return fail(EINVAL);
  /* Uma reentrada ja esta no ambiente do convidado: o host so contribui com
   * os controles internos reservados, nunca com o ambiente do macOS. */
  int guest_mode=0;
  for(size_t i=0;host&&host[i];i++)
    if(!strncmp(host[i],"EOM_GUEST_ENV=",14)){guest_mode=1;break;}
  size_t n=0;
  for(size_t i=0;guest&&guest[i];i++){
    if(i>=EOM_EXEC_MAX_ENV)return fail(E2BIG);
    if(reserved(guest[i]))continue;
    if(n>=cap-1)return fail(E2BIG);
    out[n++]=(char *)guest[i];
  }
  for(size_t i=0;host&&host[i];i++){
    if(i>=EOM_EXEC_MAX_ENV)return fail(E2BIG);
    if(guest_mode&&!reserved(host[i]))continue;
    if(!reserved(host[i])||!strncmp(host[i],"EOM_CRED_STATE=",15))continue;
    if(n>=cap-1)return fail(E2BIG);
    out[n++]=(char *)host[i];
  }
  out[n]=NULL;
  return 0;
}
/* Read only the bounded kernel-style shebang prefix. No host shell,
 * PATH lookup or native executable fallback is involved. */
static int inspect(const char *path,uint16_t machine,eom_exec_mapper map,
                    char *prefix,size_t cap){
  char mapped[EOM_EXEC_PATH];
  const char *host=map(path,mapped,sizeof(mapped));
  if(!host)return -1;
  if(access(host,X_OK))return -1;
  int fd=open(host,O_RDONLY|O_NONBLOCK);
  if(fd<0)return -1;
  struct stat st;
  if(fstat(fd,&st)){int e=errno;close(fd);return fail(e);}
  if(!S_ISREG(st.st_mode)){close(fd);return fail(EACCES);}
  ssize_t n;
  do{n=read(fd,prefix,cap);}while(n<0&&errno==EINTR);
  int saved=errno;close(fd);
  if(n<0)return fail(saved);
  unsigned char *p=(unsigned char *)prefix;
  if(n>=4&&!memcmp(p,"\177ELF",4)){
    if(n<64||p[4]!=2||p[5]!=1||p[6]!=1||
       (p[16]!=2&&p[16]!=3)||p[17]||
       ((uint16_t)p[18]|((uint16_t)p[19]<<8))!=machine)return fail(ENOEXEC);
    return 0;
  }
  if(n<2||p[0]!='#'||p[1]!='!')return fail(ENOEXEC);
  char *nl=memchr(prefix,'\n',(size_t)n);
  if(!nl){
    if((size_t)n==cap)return fail(ENOEXEC);
    nl=prefix+n;
  }
  if(memchr(prefix,0,(size_t)(nl-prefix)))return fail(ENOEXEC);
  *nl=0;
  while(nl>prefix+2&&blank(nl[-1]))*--nl=0;
  return 1;
}
int eom_exec_prepare(eom_exec_plan *plan,const char *path,
                     const char *const *argv,uint16_t machine,eom_exec_mapper map){
  if(!plan||!path||!map)return fail(EFAULT);
  if(!*path)return fail(ENOENT);
  plan->target=path;plan->argc=0;
  if(argv){
    while(plan->argc<EOM_EXEC_MAX_ARGS&&argv[plan->argc]){
      plan->argv[plan->argc]=argv[plan->argc];plan->argc++;
    }
    if(plan->argc==EOM_EXEC_MAX_ARGS&&argv[plan->argc])return fail(E2BIG);
  }
  if(!plan->argc)plan->argv[plan->argc++]="";
  plan->argv[plan->argc]=NULL;
  for(unsigned depth=0;;depth++){
    char prefix[256+1];
    int kind=inspect(plan->target,machine,map,prefix,256);
    if(kind<=0)return kind;
    if(depth==EOM_EXEC_DEPTH)return fail(ELOOP);
    char *p=prefix+2;
    while(blank(*p))p++;
    if(!*p)return fail(ENOEXEC);
    char *arg=p;
    while(*arg&&!blank(*arg))arg++;
    if(*arg){*arg++=0;while(blank(*arg))arg++;}
    /* Linux treats the optional tail as ONE argument, including spaces. */
    size_t plen=strlen(p)+1,alen=*arg?strlen(arg)+1:0;
    char *storage=plan->scripts[depth];
    if(plen+alen>sizeof(plan->scripts[depth]))return fail(ENOEXEC);
    memcpy(storage,p,plen);
    if(alen)memcpy(storage+plen,arg,alen);
    size_t extra=alen?2:1;
    if(plan->argc>EOM_EXEC_MAX_ARGS-extra)return fail(E2BIG);
    memmove(plan->argv+extra+1,plan->argv+1,
            plan->argc*sizeof(plan->argv[0]));
    plan->argv[0]=storage;
    if(alen)plan->argv[1]=storage+plen;
    plan->argv[extra]=plan->target;
    plan->argc+=extra;
    plan->target=storage;
  }
}
