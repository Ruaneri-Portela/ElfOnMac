#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_process.h"
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
static const int sigmap[32]={
  0,SIGHUP,SIGINT,SIGQUIT,SIGILL,SIGTRAP,SIGABRT,SIGBUS,
  SIGFPE,SIGKILL,SIGUSR1,SIGSEGV,SIGUSR2,SIGPIPE,SIGALRM,SIGTERM,
#ifdef SIGSTKFLT
  SIGSTKFLT,
#else
  -1,
#endif
  SIGCHLD,SIGCONT,SIGSTOP,SIGTSTP,SIGTTIN,SIGTTOU,SIGURG,
  SIGXCPU,SIGXFSZ,SIGVTALRM,SIGPROF,SIGWINCH,SIGIO,
#ifdef SIGPWR
  SIGPWR,
#else
  -1,
#endif
  SIGSYS
};
int eom_signal_to_host(int sig){
  return sig>=0&&sig<32?sigmap[sig]:-1;
}
int eom_signal_from_host(int sig){
  if(!sig)return 0;
  if(sig<0)return -1;
  for(int i=1;i<32;i++)if(sigmap[i]==sig)return i;
  return -1;
}
int eom_wait_options(int opts,int *out){
  /* Linux WNOHANG=1, WUNTRACED=2, WCONTINUED=8. */
  if(!out||opts&~11){errno=EINVAL;return -1;}
  *out=(opts&1?WNOHANG:0)|(opts&2?WUNTRACED:0)|(opts&8?WCONTINUED:0);
  return 0;
}
int eom_wait_status(int st){
  if(WIFEXITED(st))return WEXITSTATUS(st)<<8;
  if(WIFCONTINUED(st))return 0xffff;
  if(WIFSTOPPED(st)){
    int sig=eom_signal_from_host(WSTOPSIG(st));
    return ((sig>0?sig:19)<<8)|0x7f;
  }
  if(WIFSIGNALED(st)){
    int sig=eom_signal_from_host(WTERMSIG(st));
    return (sig>0?sig:15)|(WCOREDUMP(st)?0x80:0);
  }
  return st;
}
