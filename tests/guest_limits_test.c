#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_limits.h"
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
    pid_t root=getppid();
    assert(eom_guest_kill(root,0)==0);
    pid_t grandchild=eom_guest_fork();
    assert(grandchild>=0);
    if(!grandchild){
      assert(eom_guest_kill(root,0)==0);
      return 0;
    }
    int status;
    assert(waitpid(grandchild,&status,0)==grandchild);
    assert(WIFEXITED(status)&&WEXITSTATUS(status)==0);
    eom_guest_reaped(grandchild);
    return 0;
  }
  unsetenv("EOM_SESSION_FD");
  assert(!setenv("EOM_MAX_FORKS","2",1));
  assert(!setenv("EOM_MAX_THREADS","2",1));
  assert(!setenv("EOM_CPU_SECONDS","10",1));
  assert(!setenv("EOM_NICE","5",1));
  assert(!eom_session_init());
  assert(eom_session_fd()>=3);
  assert(!eom_thread_reserve());assert(!eom_thread_reserve());
  assert(eom_thread_reserve()==-1&&errno==EAGAIN);
  eom_thread_refund();assert(!eom_thread_reserve());
  /* pid 0: proprio grupo de processos, restrito a membros visiveis nesta
   * raiz; -1 (broadcast) continua recusado. */
  assert(!eom_guest_kill(0,0));
  assert(eom_guest_kill(-1,0)==-1&&errno==EPERM);
  /* Unknown pids report "no such process", as the Linux kernel does for a
   * reaped child, without revealing whether the host pid exists. */
  assert(eom_guest_kill(getppid(),0)==-1&&errno==ESRCH);
  assert(!eom_guest_kill(getpid(),0));
  pid_t child=eom_guest_fork();
  assert(child>=0);
  if(!child){char *av[]={argv[0],"child",NULL};execv(argv[0],av);_exit(111);}
   int status;assert(waitpid(child,&status,0)==child);
   assert(WIFEXITED(status)&&WEXITSTATUS(status)==0);
   eom_guest_reaped(child);
    /* Reaping releases a concurrent-fork slot; the budget is not a lifetime
     * cap, otherwise long-running guests (e.g. apt) eventually cannot fork. */
    child=eom_guest_fork();
    assert(child>=0);
    if(!child)_exit(0);
    assert(waitpid(child,&status,0)==child);
    assert(WIFEXITED(status)&&WEXITSTATUS(status)==0);
    eom_guest_reaped(child);
    child=eom_guest_fork();
    assert(child>=0);
    if(!child)_exit(0);
    assert(waitpid(child,&status,0)==child);
    assert(WIFEXITED(status)&&WEXITSTATUS(status)==0);
    eom_guest_reaped(child);
  assert(eom_guest_kill(child,0)==-1&&errno==ESRCH);
  /* Um processo que morre com threads vivas nao roda o cleanup delas; o
   * reaper devolve esses tokens para a sessao. */
  eom_thread_refund();
  eom_thread_refund();
  pid_t leaked=eom_guest_fork();
  assert(leaked>=0);
  if(!leaked){
    assert(!eom_thread_reserve());
    assert(!eom_thread_reserve());
    _exit(0);
  }
  int leaked_status;
  assert(waitpid(leaked,&leaked_status,0)==leaked);
  assert(WIFEXITED(leaked_status)&&WEXITSTATUS(leaked_status)==0);
  eom_guest_reaped(leaked);
  assert(!eom_thread_reserve());
  eom_thread_refund();
  puts("session fork/thread budget and signal isolation passed");
  return 0;
}
