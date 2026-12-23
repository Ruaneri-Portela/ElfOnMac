#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "eom/guest_fcntl.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void){
  int p[2];assert(!pipe(p));
  assert(!eom_fcntl(p[0],4,0x800));
  assert(eom_fcntl(p[0],3,0)&0x800);
  char ch;assert(read(p[0],&ch,1)<0&&errno==EAGAIN);
  assert(!eom_fcntl(p[0],4,0));
  assert(!(eom_fcntl(p[0],3,0)&0x800));
  int d=(int)eom_fcntl(p[0],1030,0);assert(d>=0);
  assert(eom_fcntl(d,1,0)&1);close(d);close(p[0]);close(p[1]);
  /* Some hosts do not report O_DIRECTORY/O_NOFOLLOW via F_GETFL.
   * Check the guest ABI bits whenever the host reports them. */
  int dir=open(".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW);assert(dir>=0);
  int native=fcntl(dir,F_GETFL);assert(native>=0);
  long guest=eom_fcntl(dir,3,0);assert(guest>=0);
#if defined(__aarch64__) || defined(__arm64__)
  if(native&O_DIRECTORY)assert(guest&0x4000);
  if(native&O_NOFOLLOW)assert(guest&0x8000);
#else
  if(native&O_DIRECTORY)assert(guest&0x10000);
  if(native&O_NOFOLLOW)assert(guest&0x20000);
#endif
  close(dir);
  char path[]="/tmp/eom-lock-XXXXXX";int fd=mkstemp(path);assert(fd>=0);unlink(path);
  eom_flock lk={.type=1,.whence=0,.start=0,.len=1};
  assert(!eom_fcntl(fd,6,(long)(uintptr_t)&lk));
  pid_t child=fork();assert(child>=0);
  if(!child){
    eom_flock q={.type=0,.whence=0,.start=0,.len=1};
    int ok=!eom_fcntl(fd,5,(long)(uintptr_t)&q)&&q.type==1&&q.pid==getppid();
    _exit(ok?0:1);
  }
  int status;assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
  lk.type=2;assert(!eom_fcntl(fd,6,(long)(uintptr_t)&lk));
  lk.type=1;assert(!eom_fcntl(fd,5,(long)(uintptr_t)&lk)&&lk.type==2);
  assert(eom_fcntl(fd,5,0)==-1&&errno==EFAULT);
  assert(eom_fcntl(fd,999,0)==-1&&errno==EINVAL);
  close(fd);puts("guest fcntl ABI passed");
}
