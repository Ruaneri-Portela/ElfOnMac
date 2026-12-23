#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "eom/guest_exec.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static const char *map(const char *p,char *out,size_t cap){
  (void)out;(void)cap;return p;
}
static void write_file(const char *p,const void *data,size_t n){
  int fd=open(p,O_WRONLY|O_CREAT|O_TRUNC,0700);
  assert(fd>=0&&write(fd,data,n)==(ssize_t)n&&!close(fd));
}
int main(void){
  char tmp[]="/tmp/eom-exec-XXXXXX";assert(mkdtemp(tmp));
  char elf[256],script[256],nested[256],bad[256],line[512];
  snprintf(elf,sizeof(elf),"%s/elf",tmp);
  snprintf(script,sizeof(script),"%s/script",tmp);
  snprintf(nested,sizeof(nested),"%s/nested",tmp);
  snprintf(bad,sizeof(bad),"%s/bad",tmp);
  unsigned char header[64]={0x7f,'E','L','F',2,1,1};
  header[16]=3;header[18]=183;
  write_file(elf,header,sizeof(header));
  int n=snprintf(line,sizeof(line),"#! %s  one two \t\n",elf);
  write_file(script,line,n);
  n=snprintf(line,sizeof(line),"#!%s\n",script);
  write_file(nested,line,n);
  eom_exec_plan plan;
  const char *av[]={"ignored","tail",NULL};
  assert(!eom_exec_prepare(&plan,nested,av,183,map));
  assert(!strcmp(plan.target,elf)&&plan.argc==5);
  assert(!strcmp(plan.argv[0],elf)&&!strcmp(plan.argv[1],"one two"));
  assert(!strcmp(plan.argv[2],script)&&!strcmp(plan.argv[3],nested));
  assert(!strcmp(plan.argv[4],"tail")&&!plan.argv[5]);
  assert(eom_exec_prepare(&plan,elf,av,62,map)==-1&&errno==ENOEXEC);
  write_file(bad,"not ELF",7);
  assert(eom_exec_prepare(&plan,bad,av,183,map)==-1&&errno==ENOEXEC);
  n=snprintf(line,sizeof(line),"#!%s\n",bad);
  write_file(bad,line,n);
  assert(eom_exec_prepare(&plan,bad,av,183,map)==-1&&errno==ELOOP);
  assert(eom_exec_prepare(&plan,"",av,183,map)==-1&&errno==ENOENT);
  const char *g[]={"PATH=/bin","VALUE=guest","EOM_SESSION_FD=0","DYLD_X=bad",NULL};
  const char *h[]={"PATH=/host","VALUE=host","EOM_SESSION_FD=64","ELFONMAC_DEBUG=1",NULL};
  char *env[8];assert(!eom_exec_env(g,h,env,8));
  assert(!strcmp(env[0],g[0])&&!strcmp(env[1],g[1])&&!strcmp(env[2],h[2])&&!strcmp(env[3],h[3])&&!env[4]);
  assert(eom_exec_env(g,h,env,4)==-1&&errno==E2BIG);
  const char *hg[]={"PATH=/host","VALUE=host","EOM_GUEST_ENV=1","EOM_SESSION_FD=64",NULL};
  assert(!eom_exec_env(g,hg,env,8));
  assert(!strcmp(env[0],g[0])&&!strcmp(env[1],g[1])&&
         !strcmp(env[2],hg[2])&&!strcmp(env[3],hg[3])&&!env[4]);
  unlink(elf);unlink(script);unlink(nested);unlink(bad);rmdir(tmp);
  puts("guest exec plan and environment passed");
}
