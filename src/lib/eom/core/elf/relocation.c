#include "eom/elf_reloc.h"
#include <string.h>
#define MAX_SYMBOLS (1u<<20)
#define MAX_RELR_TARGETS (1u<<22)
static uint32_t u32(const unsigned char *p){uint32_t n;memcpy(&n,p,4);return n;}
static uint64_t u64(const unsigned char *p){uint64_t n;memcpy(&n,p,8);return n;}
int eom_gnu_hash_count(const void *table,size_t bytes,size_t max_symbols,size_t *count){
  if(!table||!count||bytes<16)return -1;
  if(max_symbols>MAX_SYMBOLS)max_symbols=MAX_SYMBOLS;
  const unsigned char *p=table;
  uint32_t buckets=u32(p),first=u32(p+4),bloom=u32(p+8),shift=u32(p+12);
  if(!buckets||!bloom||(bloom&(bloom-1))||shift>=32||first>max_symbols)return -1;
  if(bloom>(bytes-16)/8)return -1;
  size_t off=16+(size_t)bloom*8;
  if(buckets>(bytes-off)/4||buckets>MAX_SYMBOLS)return -1;
  const unsigned char *bucket=p+off;off+=(size_t)buckets*4;
  size_t chains=(bytes-off)/4;
  uint32_t largest=0;
  for(uint32_t i=0;i<buckets;i++){
    uint32_t v=u32(bucket+(size_t)i*4);
    if(v&&(v<first||v>=max_symbols||(size_t)(v-first)>=chains))return -1;
    if(v>largest)largest=v;
  }
  if(!largest){*count=first;return 0;}
  for(size_t k=largest;k<max_symbols&&k-first<chains;k++){
    if(u32(p+off+(k-first)*4)&1){*count=k+1;return 0;}
  }
  return -1;
}
static int walk_relr(const unsigned char *table,size_t bytes,uint64_t va,uint64_t bias,
                     eom_relr_slot slot,void *ctx,int apply){
  uint64_t where=0;int have=0;size_t total=0;
  for(size_t off=0;off<bytes;off+=8){
    uint64_t e=u64(table+off),bits;
    if(!(e&1)){
      /* Base entries need not be monotonic: linkers may concatenate
       * per-section RELR streams, and glibc applies them without an
       * ordering check. Alignment and mapping are still validated. */
      if((e&7)||e>UINT64_MAX-8)return -1;
      where=e;bits=1;have=1;
    }else{
      if(!have||where>UINT64_MAX-63*8)return -1;
      bits=e>>1;
    }
    unsigned width=(e&1)?63:1;
    for(unsigned i=0;i<width;i++)if(bits&(UINT64_C(1)<<i)){
      uint64_t target=where+(uint64_t)i*8;
      /* Metadata may be in a writable segment; never rewrite the table. */
      if(target>UINT64_MAX-8||(target<va+bytes&&va<target+8)||++total>MAX_RELR_TARGETS)return -1;
      void *p=slot(ctx,target);if(!p)return -1;
      if(apply){uint64_t value=u64(p)+bias;memcpy(p,&value,8);}
    }
    where+=(uint64_t)width*8;
  }
  return 0;
}
int eom_relr_apply(const void *table,size_t bytes,uint64_t table_va,uint64_t bias,
                   eom_relr_slot slot,void *ctx){
  if(!bytes)return 0;
  if(!table||!slot||bytes%8||bytes/8>MAX_RELR_TARGETS||bytes>UINT64_MAX-table_va)return -1;
  if(walk_relr(table,bytes,table_va,bias,slot,ctx,0))return -1;
  return walk_relr(table,bytes,table_va,bias,slot,ctx,1);
}
