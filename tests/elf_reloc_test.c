#include "eom/elf_reloc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint64_t image[128];
static void *slot(void *ctx,uint64_t va){
  (void)ctx;
  return va>=0x1000&&va-0x1000<sizeof(image)?(unsigned char *)image+va-0x1000:NULL;
}
int main(void){
  uint32_t hash[]={2,2,1,5,0,0,2,4,0x100,0x101,0x201};size_t n=0;
  assert(!eom_gnu_hash_count(hash,sizeof(hash),16,&n)&&n==5);
  assert(eom_gnu_hash_count(hash,sizeof(hash)-4,16,&n)==-1);
  assert(eom_gnu_hash_count(hash,sizeof(hash),4,&n)==-1);
  hash[7]=0;hash[6]=0;
  assert(!eom_gnu_hash_count(hash,sizeof(hash),16,&n)&&n==2);
  hash[3]=32;assert(eom_gnu_hash_count(hash,sizeof(hash),16,&n)==-1);
  hash[3]=5;
  hash[2]=3;assert(eom_gnu_hash_count(hash,sizeof(hash),16,&n)==-1);
  uint64_t relr[]={0x1000,1|(1ULL<<1)|(1ULL<<3),0x1200};
  image[0]=10;image[1]=20;image[3]=30;image[64]=40;
  assert(!eom_relr_apply(relr,sizeof(relr),0x2000,0x4000,slot,NULL));
  assert(image[0]==0x400a&&image[1]==0x4014&&image[3]==0x401e&&image[64]==0x4028);
  uint64_t bad[]={0x1000,0x9000};
  assert(eom_relr_apply(bad,sizeof(bad),0x2000,1,slot,NULL)==-1&&image[0]==0x400a);
  assert(eom_relr_apply(relr,sizeof(relr),0x1000,1,slot,NULL)==-1);
  bad[0]=3;assert(eom_relr_apply(bad,8,0x2000,1,slot,NULL)==-1);
  puts("GNU hash and RELR validation passed");
}
