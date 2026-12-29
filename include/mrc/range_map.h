#ifndef MRC_RANGE_MAP_H
#define MRC_RANGE_MAP_H
#include <stddef.h>
#include <stdint.h>
#define MRC_RANGE_MAX 256u
#define MRC_RANGE_PAGE UINT64_C(4096)
typedef struct { uint64_t lo, hi; unsigned prot, tag; } mrc_range_t;
typedef struct { size_t count; mrc_range_t ranges[MRC_RANGE_MAX]; } mrc_range_map_t;
/* Sorted, nonoverlapping half-open guest page intervals. Adjacent ranges
 * with equal flags/tag are coalesced. No host addresses are stored. */
static inline int mrc_range_append(mrc_range_map_t *m, mrc_range_t r) {
    if (r.lo == r.hi) return 0;
    if (r.lo > r.hi || ((r.lo|r.hi)&(MRC_RANGE_PAGE-1)) || (r.prot&~7u)) return -1;
    if (m->count) {
        mrc_range_t *p=&m->ranges[m->count-1];
        if (p->hi > r.lo) return -1;
        if (p->hi == r.lo && p->prot == r.prot && p->tag == r.tag) { p->hi=r.hi; return 0; }
    }
    if (m->count == MRC_RANGE_MAX) return -1;
    m->ranges[m->count++]=r; return 0;
}
static inline int mrc_range_insert(mrc_range_map_t *m, mrc_range_t r) {
    if (r.lo >= r.hi) return -1;
    mrc_range_map_t n={0}; int done=0;
    for (size_t i=0;i<m->count;i++) {
        if (!done && r.lo<m->ranges[i].lo) { if(mrc_range_append(&n,r))return -1; done=1; }
        if(mrc_range_append(&n,m->ranges[i]))return -1;
    }
    if(!done&&mrc_range_append(&n,r))return -1;
    *m=n; return 0;
}
/* Require every byte to be mapped and permitted, including across ranges. */
static inline int mrc_range_check(const mrc_range_map_t *m,uint64_t a,uint64_t len,unsigned prot) {
    if(!len)return 1;
    if(len>UINT64_MAX-a)return 0;
    uint64_t end=a+len;
    for(size_t i=0;i<m->count&&a<end;i++) {
        const mrc_range_t *r=&m->ranges[i];
        if(r->hi<=a)continue;
        if(r->lo>a||(r->prot&prot)!=prot)return 0;
        a=r->hi;
    }
    return a>=end;
}
/* Prepare a new map, without modifying the original on failure.
 * Protect requires complete coverage; remove tolerates holes. */
static inline int mrc_range_edit(mrc_range_map_t *m,uint64_t lo,uint64_t hi,unsigned prot,int remove) {
    if(lo>=hi||((lo|hi)&(MRC_RANGE_PAGE-1))||(prot&~7u))return -1;
    if(!remove&&!mrc_range_check(m,lo,hi-lo,0))return -1;
    mrc_range_map_t n={0};
    for(size_t i=0;i<m->count;i++) {
        mrc_range_t r=m->ranges[i];
        if(r.hi<=lo||r.lo>=hi){if(mrc_range_append(&n,r))return -1;continue;}
        uint64_t a=r.lo>lo?r.lo:lo,b=r.hi<hi?r.hi:hi;
        if(mrc_range_append(&n,(mrc_range_t){r.lo,a,r.prot,r.tag})||
           (!remove&&mrc_range_append(&n,(mrc_range_t){a,b,prot,r.tag}))||
           mrc_range_append(&n,(mrc_range_t){b,r.hi,r.prot,r.tag}))return -1;
    }
    *m=n;return 0;
}
/* First fit in a bounded, page-aligned address window. 0 is failure. */
static inline uint64_t mrc_range_gap(const mrc_range_map_t *m,uint64_t lo,uint64_t hi,uint64_t len) {
    if(!lo||lo>=hi||!len||((lo|hi|len)&(MRC_RANGE_PAGE-1))||len>hi-lo)return 0;
    for(size_t i=0;i<m->count;i++) {
        const mrc_range_t *r=&m->ranges[i];
        if(r->hi<=lo)continue;
        if(r->lo>=hi)break;
        if(r->lo>lo&&len<=r->lo-lo)return lo;
        if(r->hi>lo)lo=r->hi;
        if(lo>=hi||len>hi-lo)return 0;
    }
    return lo;
}
#endif
