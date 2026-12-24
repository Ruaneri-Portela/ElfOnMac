typedef unsigned long u64;
typedef long s64;
static inline s64 sc(s64 n,s64 a0,s64 a1,s64 a2,s64 a3,s64 a4,s64 a5){register s64 x8 asm("x8")=n;register s64 x0 asm("x0")=a0;register s64 x1 asm("x1")=a1;register s64 x2 asm("x2")=a2;register s64 x3 asm("x3")=a3;register s64 x4 asm("x4")=a4;register s64 x5 asm("x5")=a5;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3),"r"(x4),"r"(x5):"memory");return x0;}
static void wr(const char *p,u64 n){sc(64,1,(s64)p,n,0,0,0);}
static void ex(s64 c){sc(93,c,0,0,0,0,0);}
void _start(void){s64 p=sc(220,0x11,0,0,0,0,0);if(p==0){wr("CLONE_CHILD_OK\n",15);ex(7);}if(p>0){wr("CLONE_PARENT_OK\n",17);ex(0);}wr("CLONE_FAIL\n",12);ex(1);}
