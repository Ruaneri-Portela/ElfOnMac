#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "guest_limits.h"
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int argc,char **argv){
  if(argc>1 && !strcmp(argv[1],"child")){
    assert(!eom_session_init());
    assert(eom_thread_reserve()==-1&&errno==EAGAIN);
    assert(eom_guest_fork()==-1&&errno==EAGAIN);
    return 0;
  }
  unsetenv("EOM_SESSION_FD");
  assert(!setenv("EOM_MAX_FORKS","1",1));
  assert(!setenv("EOM_MAX_THREADS","2",1));
  assert(!setenv("EOM_CPU_SECONDS","10",1));
  assert(!setenv("EOM_NICE","5",1));
  assert(!eom_session_init());
  assert(eom_session_fd()>=3);
  assert(!eom_thread_reserve());assert(!eom_thread_reserve());
  assert(eom_thread_reserve()==-1&&errno==EAGAIN);
  eom_thread_refund();assert(!eom_thread_reserve());
  assert(eom_guest_kill(0,0)==-1&&errno==EPERM);
  assert(eom_guest_kill(-1,0)==-1&&errno==EPERM);
  assert(eom_guest_kill(getppid(),0)==-1&&errno==EPERM);
  assert(!eom_guest_kill(getpid(),0));
  pid_t child=eom_guest_fork();
  assert(child>=0);
  if(!child){char *av[]={argv[0],"child",NULL};execv(argv[0],av);_exit(111);}
  assert(eom_guest_fork()==-1&&errno==EAGAIN);
  int status;assert(waitpid(child,&status,0)==child);
  assert(WIFEXITED(status)&&WEXITSTATUS(status)==0);
  eom_guest_reaped(child);
  assert(eom_guest_kill(child,0)==-1&&errno==EPERM);
  puts("session fork/thread budget and signal isolation passed");
  return 0;
}
