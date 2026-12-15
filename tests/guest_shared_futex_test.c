#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "guest_shared_futex.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void){
  uint32_t *word=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANON,-1,0);
  assert(word!=MAP_FAILED);
  assert(eom_shared_futex(word,0,1,NULL,0)==-1&&errno==EAGAIN);
  assert(eom_shared_futex(word,0,0,&(struct timespec){0,1000000},0)==-1&&errno==ETIMEDOUT);
  assert(eom_shared_futex(word,3,1,NULL,0)==-1&&errno==ENOSYS);
  assert(eom_shared_futex(word,10,1,NULL,1)==-1&&errno==ENOSYS);
  int ready[2];assert(!pipe(ready));
  pid_t p=fork();assert(p>=0);
  if(!p){
    close(ready[0]);assert(write(ready[1],"x",1)==1);
    int rc=eom_shared_futex(word,0,0,&(struct timespec){3,0},0);
    _exit(rc?1:0);
  }
  close(ready[1]);char ch;assert(read(ready[0],&ch,1)==1);close(ready[0]);
  int w=0;for(int i=0;i<2000&&!w;i++){
    w=eom_shared_futex(word,1,1,NULL,0);assert(w>=0);
    if(!w)nanosleep(&(struct timespec){0,1000000},NULL);
  }
  assert(w==1);
  int st;assert(waitpid(p,&st,0)==p&&WIFEXITED(st)&&WEXITSTATUS(st)==0);
  munmap(word,4096);puts("shared futex between processes passed");
}
