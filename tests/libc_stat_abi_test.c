#include "src/lib/bind/libc/libc_stat_abi.h"
#include <assert.h>
#include <stdio.h>
int main(void){
  struct linux_stat a={.st_dev=11,.st_ino=123,.st_mode=0100644,.st_nlink=7,
    .st_uid=501,.st_gid=20,.st_rdev=88,.st_size=12345,.st_blksize=4096,
    .st_blocks=24,.atime=-1,.atime_nsec=999,.mtime=7,.ctime=9};
  struct { eom_stat_x86_64 stat; uint64_t canary; } x={.canary=123};
  eom_stat_copy(&x.stat,&a,1);
  assert(x.canary==123&&x.stat.ino==123&&x.stat.nlink==7&&x.stat.mode==0100644);
  assert(x.stat.uid==501&&x.stat.size==12345&&x.stat.blksize==4096&&x.stat.atime==-1);
  assert(x.stat.atime_nsec==999&&x.stat.reserved[0]==0);
  struct { struct linux_stat stat; uint64_t canary; } arm={.canary=42};
  eom_stat_copy(&arm.stat,&a,0);
  assert(arm.canary==42&&!memcmp(&arm.stat,&a,sizeof(a)));
  puts("libc stat ABI layout passed");
}
