#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_limits.h"
#include "eom/guest_root_session.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#define MAGIC UINT64_C(0x454f4d4c494d4954)
#define MAX_CHILDREN 256
typedef struct {
  uint64_t magic;
  pid_t root_pid;
  pid_t guest_pids[MAX_CHILDREN + 1];
  unsigned fork_max,thread_max;
  unsigned forks,threads;
  /* Threads vivas por processo: ao morrer um processo sem cleanup das
   * threads, o reaper devolve esses tokens ao total. */
  unsigned proc_threads[MAX_CHILDREN + 1];
} session_t;
static session_t *session;
static int backing_fd=-1;
static pid_t children[MAX_CHILDREN];
static pthread_mutex_t child_lock=PTHREAD_MUTEX_INITIALIZER;
static int fail(int e){errno=e;return -1;}
static int guest_pid_allowed(pid_t pid){
  if(!session)return 0;
  for(size_t i=0;i<MAX_CHILDREN+1;i++)
    if(__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE)==pid)return 1;
  return 0;
}
static void guest_pid_add(pid_t pid){
  for(size_t i=1;i<MAX_CHILDREN+1;i++){
    pid_t v=__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE);
    if(v==pid)return;
    if(v)continue;
    pid_t empty=0;
    if(__atomic_compare_exchange_n(&session->guest_pids[i],&empty,pid,0,
                                   __ATOMIC_RELEASE,__ATOMIC_ACQUIRE))return;
    if(empty==pid)return;
    i--; /* corrida com o proprio processo: reexamine o slot */
  }
}
static void guest_pid_remove(pid_t pid){
  for(size_t i=1;i<MAX_CHILDREN+1;i++){
    pid_t found=pid;
    (void)__atomic_compare_exchange_n(&session->guest_pids[i],&found,0,0,
                                      __ATOMIC_RELEASE,__ATOMIC_RELAXED);
  }
}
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
  if(s->magic!=MAGIC||s->root_pid<=0||s->guest_pids[0]!=s->root_pid||
     s->fork_max>MAX_CHILDREN||s->thread_max>1024||
      s->forks>s->fork_max||s->threads>s->thread_max){
    munmap(p,sizeof(session_t));return fail(EINVAL);
  }
  session=s;backing_fd=fd;return 0;
}
int eom_session_init(void){
  if(session)return 0;
  unsigned forks,threads,cpu,nice_value;
  if(setting("EOM_MAX_FORKS",32,MAX_CHILDREN,&forks)||
     setting("EOM_MAX_THREADS",1024,1024,&threads)||
     setting("EOM_CPU_SECONDS",0,86400,&cpu) /* 0 = sem limite (opt-in) */||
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
    if(!inherit((int)fd)){eom_watch_parent();return 0;}
    /* The inherited fd is unusable (closed or reused by the program we
     * exec'd, or the shared counters are exhausted): run with a fresh
     * local session instead of refusing to start. The process still
     * runs; only --kill grouping for this subtree is lost. */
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
  *s=(session_t){.magic=MAGIC,.root_pid=getpid(),.fork_max=forks,.thread_max=threads};
  s->guest_pids[0]=s->root_pid;
  char buf[32];snprintf(buf,sizeof(buf),"%d",fd);
  if(setenv("EOM_SESSION_FD",buf,1)){
    int e=errno;munmap(p,sizeof(session_t));close(fd);return fail(e);
  }
  backing_fd=fd;session=s;return 0;
}
int eom_session_fd(void){return backing_fd;}
/* Morte em cascata: quando o pai deste processo morre - inclusive por
 * SIGKILL, quando nada pode rodar no pai - este processo tambem termina.
 * Sem isso um pai morto deixa os filhos orfaos rodando (e zumbis) fora da
 * arvore do launchd. Consistente com a saida normal, que ja chama
 * kill_descendants() em hook_exit_group. O watch so e armado quando o pai
 * pertence a esta sessao, para que um shell do usuario nao derrube o
 * convidado. */
static void *parent_watch_thread(void *arg){
  pid_t parent=(pid_t)(intptr_t)arg;
  int kq=kqueue();
  if(kq<0)_exit(0);
  struct kevent ev;
  EV_SET(&ev,(uintptr_t)parent,EVFILT_PROC,EV_ADD|EV_ENABLE|EV_ONESHOT,NOTE_EXIT,0,0);
  if(kevent(kq,&ev,1,NULL,0,NULL)!=0)_exit(0); /* pai ja saiu */
  struct kevent out;
  while(kevent(kq,NULL,0,&out,1,NULL)<0&&errno==EINTR);
  _exit(0);
}
void eom_watch_parent(void){
  if(!session)return;
  pid_t parent=getppid();
  if(parent<=1)return;
  int known=0;
  for(size_t i=0;i<MAX_CHILDREN+1;i++)
    if(__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE)==parent){known=1;break;}
  if(!known)return;
  pthread_attr_t attr;
  if(pthread_attr_init(&attr))return;
  (void)pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED);
  (void)pthread_attr_setstacksize(&attr,64*1024);
  pthread_t th;
  (void)pthread_create(&th,&attr,parent_watch_thread,(void *)(intptr_t)parent);
  pthread_attr_destroy(&attr);
}
/* Slot deste processo na sessao (pid -> indice). Reivindica um slot livre
 * quando o pai ainda nao registrou o pid do filho. */
static unsigned *own_thread_slot(void){
  if(!session){
    fail(EPERM);
    return NULL;
  }
  pid_t me=getpid();
  /* Slot 0 e do processo raiz; nunca o reutilize para um filho (o fd e
   * herdado por exec e inherit() valida guest_pids[0] == root_pid). */
  if(me==__atomic_load_n(&session->guest_pids[0],__ATOMIC_ACQUIRE))
    return &session->proc_threads[0];
  for(;;){
    int raced=0;
    for(size_t i=1;i<MAX_CHILDREN+1;i++){
      pid_t p=__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE);
      if(p==me)return &session->proc_threads[i];
      if(p)continue;
      if(__atomic_compare_exchange_n(&session->guest_pids[i],&p,me,0,
                                     __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        return &session->proc_threads[i];
      raced=1;
      break;
    }
    if(!raced){
      fail(EAGAIN);
      return NULL;
    }
  }
}
int eom_thread_reserve(void){
  if(!session)return fail(EPERM);
  unsigned *slot=own_thread_slot();
  if(!slot)return -1;
  if(token(&session->threads,session->thread_max))return -1;
  __atomic_fetch_add(slot,1,__ATOMIC_RELAXED);
  return 0;
}
void eom_thread_refund(void){
  if(!session)return;
  unsigned *slot=own_thread_slot();
  if(slot){
    /* O thread herdado por um filho do fork pertence ao slot do pai:
     * nao deixe o contador do filho negativo. */
    unsigned n=__atomic_load_n(slot,__ATOMIC_RELAXED);
    while(n){
      if(__atomic_compare_exchange_n(slot,&n,n-1,0,__ATOMIC_RELAXED,
                                     __ATOMIC_RELAXED))break;
    }
    if(!n)return;
  }
  __atomic_fetch_sub(&session->threads,1,__ATOMIC_RELAXED);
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
  if(pid==0){
    /* Pos-fork, apenas estado local: o pai ja registrou este pid no guest e
     * na sessao. Evite locks/alocacao aqui (outra thread pode tê-los). */
    memset(children,0,sizeof(children));
    eom_watch_parent();
  }
  else if(pid>0){
    children[slot]=pid;
    guest_pid_add(pid);
    (void)eom_root_pid_add(pid);
  }
  else __atomic_fetch_sub(&session->forks,1,__ATOMIC_RELAXED);
  pthread_mutex_unlock(&child_lock);
  if (getenv("EOM_DEBUG_EXEC") && pid != 0)
    fprintf(stderr, "[EXECDBG] eom_guest_fork pid=%d ret=%d\n", getpid(), (int)pid);
  errno=saved;return pid;
}
void eom_guest_reaped(pid_t pid){
  if(pid<=0)return;
  /* Threads que morreram junto com o processo nao rodaram o cleanup:
   * devolve os tokens do slot antes de liberar o pid. */
  if(session)
    for(size_t i=0;i<MAX_CHILDREN+1;i++)
      if(__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE)==pid){
        unsigned n=__atomic_exchange_n(&session->proc_threads[i],0,__ATOMIC_ACQ_REL);
        if(n)__atomic_fetch_sub(&session->threads,n,__ATOMIC_RELAXED);
        break;
      }
  guest_pid_remove(pid);
  eom_root_pid_remove(pid);
  pthread_mutex_lock(&child_lock);
  int tracked=0;
  for(size_t i=0;i<MAX_CHILDREN;i++)if(children[i]==pid){children[i]=0;tracked=1;break;}
  pthread_mutex_unlock(&child_lock);
  /* The fork budget limits concurrent children, not the lifetime total.
   * Reaping releases the reservation so package managers can spawn workers
   * throughout a long-running guest session. */
  if(tracked&&session)
    __atomic_fetch_sub(&session->forks,1,__ATOMIC_RELAXED);
}
int eom_guest_pid_visible(pid_t pid){
  if(session&&guest_pid_allowed(pid))return 1;
  if(eom_root_pid_visible(pid))return 1;
  return !session;
}
static int guest_pid_listed(const pid_t *pids,size_t n,pid_t pid){
  for(size_t i=0;i<n;i++)if(pids[i]==pid)return 1;
  return 0;
}
/* kill(-pgid) ou kill(0): sinaliza apenas membros do grupo visiveis nesta
 * raiz (sessao local ou registro compartilhado), nunca o grupo do host
 * inteiro. Numero negativo de PID nunca chega ao kill(2) do Darwin. */
static int guest_kill_group(pid_t pgid,int sig){
  if(pgid<=0)return fail(ESRCH);
  int dbg=getenv("ELFONMAC_DEBUG")!=NULL;
  pid_t pids[MAX_CHILDREN+1+EOM_ROOT_SESSION_PIDS];
  size_t n=0;
  if(session)
    for(size_t i=0;i<MAX_CHILDREN+1;i++){
      pid_t pid=__atomic_load_n(&session->guest_pids[i],__ATOMIC_ACQUIRE);
      if(pid>0&&!guest_pid_listed(pids,n,pid))pids[n++]=pid;
    }
  size_t total=n+eom_root_pid_list(pids+n,EOM_ROOT_SESSION_PIDS);
  n=0;
  for(size_t i=0;i<total;i++)
    if(!guest_pid_listed(pids,n,pids[i]))pids[n++]=pids[i];
  int delivered=0,saved=0;
  for(size_t i=0;i<n;i++){
    if(getpgid(pids[i])!=pgid)continue;
    if(kill(pids[i],sig)<0){saved=errno;continue;}
    delivered++;
  }
  if(dbg)fprintf(stderr,"[DBG] guest_kill_group pgid=%d sig=%d candidates=%zu delivered=%d errno=%d\n",
                 pgid,sig,n,delivered,delivered?saved:0);
  if(delivered)return 0;
  return fail(saved?saved:ESRCH);
}
int eom_guest_kill(pid_t pid,int sig){
  int dbg = getenv("ELFONMAC_DEBUG") != NULL;
  if(pid==-1)return fail(EPERM); /* broadcast (exclui init) nao suportado */
  if(pid<=0)return guest_kill_group(pid==0?getpgrp():-pid,sig);
  if(pid==getpid())return kill(pid,sig);
  /* Guest watchdogs (for example BusyBox timeout) may signal another guest
   * process. The shared session registry excludes unrelated host processes. */
  if(guest_pid_allowed(pid)){
    int r=kill(pid,sig);
    if(dbg&&r<0)fprintf(stderr,"[DBG] guest_kill(%d,%d) self=%d via registry errno=%d\n",pid,sig,getpid(),errno);
    return r;
  }
  /* Mesmo chroot: sessoes independentes compartilham um registro de
   * processos, entao um convidado pode sinalizar irmaos iniciados por
   * outra instancia. Raizes diferentes ficam isoladas porque o registro
   * e por raiz (o token de inicio evita reuso de PID). */
  if (eom_root_pid_visible(pid)) {
    int r = kill(pid, sig);
    if (dbg && r < 0)
      fprintf(stderr, "[DBG] guest_kill(%d,%d) self=%d via root session errno=%d\n", pid, sig,
              getpid(), errno);
    return r;
  }
  pthread_mutex_lock(&child_lock);
  int rc=-1;errno=ESRCH;int tracked=0;
  for(size_t i=0;i<MAX_CHILDREN;i++)if(children[i]==pid){tracked=1;rc=kill(pid,sig);break;}
  int saved=errno;pthread_mutex_unlock(&child_lock);errno=saved;
  if (dbg)
    fprintf(stderr, "[DBG] guest_kill(%d,%d) self=%d tracked=%d rc=%d errno=%d\n",
            pid, sig, getpid(), tracked, rc, saved);
  return rc;
}
