#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_process.h"
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void){
  assert(eom_signal_to_host(10)==SIGUSR1);
  assert(eom_signal_to_host(7)==SIGBUS);
  assert(eom_signal_from_host(SIGCHLD)==17);
  assert(eom_signal_from_host(SIGURG)==23);
  assert(eom_signal_to_host(0)==0&&eom_signal_to_host(64)==-1);
  assert(eom_signal_from_host(-1)==-1);
  int opts;
  assert(!eom_wait_options(11,&opts)&&opts==(WNOHANG|WUNTRACED|WCONTINUED));
  assert(eom_wait_options(4,&opts)==-1&&errno==EINVAL);
  pid_t p=fork();assert(p>=0);
  if(!p)_exit(42);
  int st;assert(waitpid(p,&st,0)==p&&eom_wait_status(st)==(42<<8));
  p=fork();assert(p>=0);
  if(!p){signal(SIGUSR1,SIG_DFL);raise(SIGUSR1);_exit(111);}
  assert(waitpid(p,&st,0)==p&&WIFSIGNALED(st)&&eom_wait_status(st)==10);
  puts("Linux signal and wait ABI passed");
  return 0;
}
