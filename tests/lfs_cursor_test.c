#include "eom/lfs_cursor.h"
#include <assert.h>
#include <stdio.h>
int main(void){
  assert(eom_lfs_namespace("/proc/self")&&eom_lfs_namespace("/sys"));
  assert(eom_lfs_namespace("/dev/x11")&&eom_lfs_namespace("/dev/x11/Xauthority"));
  assert(eom_lfs_namespace("/dev/pulseaudio")&&eom_lfs_namespace("/dev/pulseaudio/native"));
  assert(eom_lfs_namespace("/dev/bus/usb")&&eom_lfs_namespace("/dev/bus/usb/001/001"));
  assert(!eom_lfs_namespace("/dev/x110")&&!eom_lfs_namespace("/dev/pulse")&&
         !eom_lfs_namespace("/dev/bus/usbish"));
  assert(!eom_lfs_namespace("/process")&&!eom_lfs_namespace("/system")&&!eom_lfs_namespace(NULL));
  size_t p=0;unsigned char out[64];uint64_t next;
  assert(eom_lfs_dirent("a\nb",3,&p,out,8,4)==-1&&errno==EINVAL&&p==0);
  assert(eom_lfs_dirent("a\nb",3,&p,out,64,4)==24&&p==2&&out[18]==4&&!strcmp((char *)out+19,"a"));
  memcpy(&next,out+8,8);assert(next==2);
  assert(eom_lfs_dirent("a\nb",3,&p,out,64,0)==24&&p==3);
  assert(eom_lfs_dirent("a\nb",3,&p,out,64,0)==0);
  assert(eom_lfs_seek(&p,3,INT64_MIN,1)==-1&&p==3);
  assert(eom_lfs_seek(&p,3,INT64_MAX,1)==-1&&errno==EOVERFLOW);
  assert(!eom_lfs_seek(&p,3,100,0)&&p==100);
  assert(eom_lfs_seek(&p,3,0,7)==-1&&p==100);
  puts("virtual filesystem cursor regression passed");
}
