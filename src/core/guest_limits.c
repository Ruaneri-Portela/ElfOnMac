#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "guest_limits.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#define MAGIC UINT64_C(0x454f4d4c494d4954)
#define MAX_CHILDREN 256
typedef struct {
  uint64_t magic;
  unsigned fork_max,thread_max;
  unsigned forks,threads;
} session_t;
static session_t *session;
static int backing_fd=-1;
static pid_t children[MAX_CHILDREN];
static pthread_mutex_t child_lock=PTHREAD_MUTEX_INITIALIZER;
static int fail(int e){errno=e;return -1;}
static int setting(const char *key,unsigned def,unsigned max,unsigned *out){
  const char *s=getenv(key);
  if(!s){*out=def;return 0;}
  if(!*s||*s<'0'||*s>'9')return fail(EINVAL);
  char *end;errno=0;unsigned long n=strtoul(s,&end,10);
  if(errno||*end||n>max)return fail(EINVAL);
  *out=(unsigned)n;return 0;
}
static int token(unsigned *used,unsigned max){
  unsigned n=__atomic_load_n(used,__ATOMIC_RELAXED);
  for(;;){
    if(n>=max)return fail(EAGAIN);
    if(__atomic_compare_exchange_n(used,&n,n+1,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return 0;
  }
}
static int inherit(int fd){
  struct stat st;
  if(fd<3||fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=getuid()||
     st.st_size!=sizeof(session_t)||(st.st_mode&077))return fail(EINVAL);
  void *p=mmap(NULL,sizeof(session_t),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
  if(p==MAP_FAILED)return -1;
  session_t *s=p;
  if(s->magic!=MAGIC||s->fork_max>MAX_CHILDREN||s->thread_max>1024||
     s->forks>s->fork_max||s->threads>s->thread_max){
    munmap(p,sizeof(session_t));return fail(EINVAL);
  }
  session=s;backing_fd=fd;return 0;
}
int eom_session_init(void){
  if(session)return 0;
  unsigned forks,threads,cpu,nice_value;
  if(setting("EOM_MAX_FORKS",32,MAX_CHILDREN,&forks)||
     setting("EOM_MAX_THREADS",64,1024,&threads)||
     setting("EOM_CPU_SECONDS",120,86400,&cpu)||
     setting("EOM_NICE",5,19,&nice_value))return -1;
  /* Apply a per-process CPU ceiling, inherited across forks/exec. Never
   * raise a pre-existing tighter host limit. */
  if(cpu){
    struct rlimit rl;
    if(getrlimit(RLIMIT_CPU,&rl))return -1;
    if(rl.rlim_max>(rlim_t)cpu)rl.rlim_max=(rlim_t)cpu;
    if(rl.rlim_cur>rl.rlim_max)rl.rlim_cur=rl.rlim_max;
    if(setrlimit(RLIMIT_CPU,&rl))return -1;
  }
  errno=0;int old=getpriority(PRIO_PROCESS,0);
  if(errno)return -1;
  if(old<(int)nice_value && setpriority(PRIO_PROCESS,0,(int)nice_value))return -1;
  const char *env=getenv("EOM_SESSION_FD");
  if(env){
    unsigned fd;
    if(setting("EOM_SESSION_FD",0,INT_MAX,&fd))return -1;
    return inherit((int)fd);
  }
  char path[]="/tmp/elfonmac-session-XXXXXX";
  int fd=mkstemp(path);
  if(fd<0)return -1;
  unlink(path);
  if(fchmod(fd,0600)||ftruncate(fd,sizeof(session_t))){int e=errno;close(fd);return fail(e);}
  int high=fcntl(fd,F_DUPFD,64);
  if(high>=0){close(fd);fd=high;}
  if(fcntl(fd,F_SETFD,0)){int e=errno;close(fd);return fail(e);}
  void *p=mmap(NULL,sizeof(session_t),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
  if(p==MAP_FAILED){int e=errno;close(fd);return fail(e);}
  session_t *s=p;
  *s=(session_t){.magic=MAGIC,.fork_max=forks,.thread_max=threads};
  char buf[32];snprintf(buf,sizeof(buf),"%d",fd);
  if(setenv("EOM_SESSION_FD",buf,1)){
    int e=errno;munmap(p,sizeof(session_t));close(fd);return fail(e);
  }
  backing_fd=fd;session=s;return 0;
}
int eom_session_fd(void){return backing_fd;}
int eom_thread_reserve(void){
  return session?token(&session->threads,session->thread_max):fail(EPERM);
}
void eom_thread_refund(void){
  if(session)__atomic_fetch_sub(&session->threads,1,__ATOMIC_RELAXED);
}
pid_t eom_guest_fork(void){
  if(!session)return fail(EPERM);
  if(token(&session->forks,session->fork_max))return -1;
  pthread_mutex_lock(&child_lock);
  size_t slot=0;while(slot<MAX_CHILDREN&&children[slot])slot++;
  if(slot==MAX_CHILDREN){
    pthread_mutex_unlock(&child_lock);
    __atomic_fetch_sub(&session->forks,1,__ATOMIC_RELAXED);return fail(EAGAIN);
  }
  pid_t pid=fork();
  int saved=errno;
  if(pid==0)memset(children,0,sizeof(children));
  else if(pid>0)children[slot]=pid;
  else __atomic_fetch_sub(&session->forks,1,__ATOMIC_RELAXED);
  pthread_mutex_unlock(&child_lock);
  errno=saved;return pid;
}
void eom_guest_reaped(pid_t pid){
  if(pid<=0)return;
  pthread_mutex_lock(&child_lock);
  for(size_t i=0;i<MAX_CHILDREN;i++)if(children[i]==pid){children[i]=0;break;}
  pthread_mutex_unlock(&child_lock);
}
int eom_guest_kill(pid_t pid,int sig){
  if(pid<=0)return fail(EPERM); /* no host process-group or broadcast signals */
  if(pid==getpid())return kill(pid,sig);
  pthread_mutex_lock(&child_lock);
  int rc=-1;errno=EPERM;
  for(size_t i=0;i<MAX_CHILDREN;i++)if(children[i]==pid){rc=kill(pid,sig);break;}
  int saved=errno;pthread_mutex_unlock(&child_lock);errno=saved;return rc;
}
