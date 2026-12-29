#include "mrc/range_map.h"
#include <assert.h>
#include <stdio.h>
int main(void){
 mrc_range_map_t m={0};
 assert(!mrc_range_insert(&m,(mrc_range_t){0x1000,0x4000,5,1}));
 assert(!mrc_range_insert(&m,(mrc_range_t){0x4000,0x6000,3,2}));
 assert(mrc_range_check(&m,0x3fff,2,1));assert(!mrc_range_check(&m,0x3fff,2,2));
 assert(mrc_range_insert(&m,(mrc_range_t){0x3000,0x5000,3,2}));assert(m.count==2);
 assert(!mrc_range_edit(&m,0x2000,0x3000,1,0));assert(m.count==4);
 assert(!mrc_range_check(&m,0x2000,1,4));assert(mrc_range_check(&m,0x3000,1,4));
 assert(!mrc_range_edit(&m,0x2000,0x3000,5,0));assert(m.count==2);
 assert(!mrc_range_edit(&m,0x3000,0x5000,0,1));assert(m.count==2);
 assert(!mrc_range_check(&m,0x2000,0x4000,1));assert(mrc_range_gap(&m,0x1000,0x8000,0x2000)==0x3000);
 assert(mrc_range_edit(&m,0x2000,0x5000,3,0));assert(m.count==2);
 assert(!mrc_range_edit(&m,0x1000,0x8000,0,1));assert(!m.count);
 assert(!mrc_range_check(&m,UINT64_MAX,2,1));assert(!mrc_range_gap(&m,0x1000,0x4000,0x4000));
 for(unsigned i=0;i<MRC_RANGE_MAX;i++)assert(!mrc_range_insert(&m,(mrc_range_t){0x1000+0x2000*i,0x2000+0x2000*i,1,1}));
 assert(mrc_range_insert(&m,(mrc_range_t){0x300000,0x301000,1,1}));assert(m.count==MRC_RANGE_MAX);
 puts("range_map: ok");
}
