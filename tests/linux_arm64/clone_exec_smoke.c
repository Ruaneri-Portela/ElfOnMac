static long sc(long n,long a0,long a1,long a2,long a3,long a4,long a5){register long x8 asm("x8")=n;register long x0 asm("x0")=a0;register long x1 asm("x1")=a1;register long x2 asm("x2")=a2;register long x3 asm("x3")=a3;register long x4 asm("x4")=a4;register long x5 asm("x5")=a5;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3),"r"(x4),"r"(x5):"memory");return x0;}
static void wr(const char*p,long n){sc(64,1,(long)p,n,0,0,0);}
static void ex(long c){sc(93,c,0,0,0,0,0);}
void _start(void){long p=sc(220,0x11,0,0,0,0,0); if(p==0){const char*argv[]={"/bin/echo","CLONE_EXEC_OK",0};const char*env[]={0};sc(221,(long)"/bin/echo",(long)argv,(long)env,0,0,0);wr("CHILD_EXEC_FAIL\n",16);ex(8);} if(p>0){wr("CLONE_EXEC_PARENT_OK\n",21);ex(0);}wr("CLONE_EXEC_FAIL\n",16);ex(1);}
