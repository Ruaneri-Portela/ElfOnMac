#ifndef EOM_TRANSLATED_ELF_H
#define EOM_TRANSLATED_ELF_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#define EOM_TELF_SEGMENTS 128u
#define EOM_TELF_PAGE UINT64_C(4096)
typedef struct {
    uint64_t vaddr, offset, filesz, memsz, align;
    unsigned flags;
} eom_telf_segment;
typedef struct {
    int machine, wide, big, pie, dynamic;
    unsigned abi;
    uint64_t entry, lo, hi, phdr, phent, phnum, align;
    size_t count;
    char interp[1024];
    eom_telf_segment seg[EOM_TELF_SEGMENTS];
} eom_telf;
static inline uint64_t eom_telf_get(const uint8_t *p,unsigned n,int be){
    uint64_t v=0;for(unsigned i=0;i<n;i++)v=(v<<8)|p[be?i:n-1-i];return v;
}
static inline int eom_telf_span(uint64_t a,uint64_t n,uint64_t size){return a<=size&&n<=size-a;}
/* Parse only the kernel loading contract; relocations and TLS belong to the
 * guest interpreter (or to the static PIE's own startup code). */
static inline int eom_telf_parse(const uint8_t *d,size_t n,eom_telf *out){
    if(!d||!out||n<52||memcmp(d,"\177ELF",4)||(d[4]!=1&&d[4]!=2)||(d[5]!=1&&d[5]!=2)||d[6]!=1)return -1;
    eom_telf e={0};e.wide=d[4]==2;e.big=d[5]==2;
    int w=e.wide,b=e.big;
    if(n<(w?64u:52u)||eom_telf_get(d+(w?52:40),2,b)!=(w?64u:52u))return -1;
    e.machine=(int)eom_telf_get(d+18,2,b);
    if(!((e.machine==3&&!w&&!b)||(e.machine==20&&!w&&b)||(e.machine==21&&w&&b)))return -1;
    uint64_t type=eom_telf_get(d+16,2,b);
    if((type!=2&&type!=3)||eom_telf_get(d+20,4,b)!=1)return -1;
    e.pie=type==3;e.abi=(unsigned)eom_telf_get(d+(w?48:36),4,b)&3u;
    if(w&&e.abi==3)return -1;
    e.entry=eom_telf_get(d+24,w?8:4,b);
    uint64_t ph=eom_telf_get(d+(w?32:28),w?8:4,b);
    e.phent=eom_telf_get(d+(w?54:42),2,b);e.phnum=eom_telf_get(d+(w?56:44),2,b);
    if(e.phent!=(w?56u:32u)||!e.phnum||e.phnum>EOM_TELF_SEGMENTS||!eom_telf_span(ph,e.phent*e.phnum,n))return -1;
    e.lo=UINT64_MAX;e.align=EOM_TELF_PAGE;
    int have_phdr=0,have_entry=0;
    for(uint64_t i=0;i<e.phnum;i++){
        const uint8_t *p=d+ph+i*e.phent;
        uint64_t kind=eom_telf_get(p,4,b),off=eom_telf_get(p+(w?8:4),w?8:4,b);
        uint64_t va=eom_telf_get(p+(w?16:8),w?8:4,b),fs=eom_telf_get(p+(w?32:16),w?8:4,b);
        uint64_t ms=eom_telf_get(p+(w?40:20),w?8:4,b),al=eom_telf_get(p+(w?48:28),w?8:4,b);
        unsigned flags=(unsigned)eom_telf_get(p+(w?4:24),4,b)&7u;
        if(kind==3){
            if(e.interp[0]||fs<2||fs>sizeof(e.interp)||!eom_telf_span(off,fs,n)||d[off]!='/'||d[off+fs-1]||memchr(d+off,0,fs-1))return -1;
            memcpy(e.interp,d+off,fs);continue;
        }
        if(kind==2){e.dynamic=1;continue;}
        if(kind!=1)continue;
        if(fs>ms||!eom_telf_span(off,fs,n)||((va^off)&(EOM_TELF_PAGE-1))||
           (al>1&&((al&(al-1))||((va^off)&(al-1))))||ms>UINT64_MAX-va||
           va+ms>UINT64_MAX-(EOM_TELF_PAGE-1))return -1;
        if(!ms)continue;
        uint64_t lo=va&~(EOM_TELF_PAGE-1),hi=(va+ms+EOM_TELF_PAGE-1)&~(EOM_TELF_PAGE-1);
        if(!w&&hi>UINT64_C(0x100000000))return -1;
        if(lo<e.lo)e.lo=lo;
        if(hi>e.hi)e.hi=hi;
        if(al>e.align)e.align=al;
        for(size_t j=0;j<e.count;j++){
            eom_telf_segment *s=&e.seg[j];
            /* Byte-overlap has ambiguous initialization; shared boundary
             * pages are legal and are handled by the mapper. */
            if(va<s->vaddr+s->memsz&&s->vaddr<va+ms)return -1;
        }
        e.seg[e.count++]=(eom_telf_segment){va,off,fs,ms,al,flags};
        if((flags&4u)&&ph>=off&&ph-off<=fs&&e.phent*e.phnum<=fs-(ph-off)){
            e.phdr=va+(ph-off);have_phdr=1;
        }
    }
    /* ELF PF_R=4, PF_X=1. ELFv1 starts through a readable descriptor. */
    have_entry=0;
    for(size_t i=0;i<e.count;i++){
        const eom_telf_segment *s=&e.seg[i];
        if(e.entry<s->vaddr||e.entry-s->vaddr>=s->memsz)continue;
        uint64_t left=s->memsz-(e.entry-s->vaddr);
        if(w&&e.abi!=2){if((s->flags&4)&&left>=16)have_entry=1;}
        else if(s->flags&1)have_entry=1;
    }
    if(!e.count||!have_entry||e.hi<=e.lo||(!e.pie&&e.lo<EOM_TELF_PAGE)||
       (e.interp[0]&&!have_phdr))return -1;
    *out=e;return 0;
}
#endif
