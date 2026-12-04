typedef unsigned long u64; typedef long s64;
static s64 sys6(s64 n,s64 a0,s64 a1,s64 a2,s64 a3,s64 a4,s64 a5){
  s64 ret=n; register s64 r10 __asm__("r10")=a3; register s64 r8 __asm__("r8")=a4; register s64 r9 __asm__("r9")=a5;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop":"+a"(ret):"D"(a0),"S"(a1),"d"(a2),"r"(r10),"r"(r8),"r"(r9):"rcx","r11","memory"); return ret;
}
static void wr(const char*s,u64 n){sys6(1,1,(s64)s,n,0,0,0);}
static void ex(s64 c){sys6(60,c,0,0,0,0,0);}
static char stack[8192];
__attribute__((force_align_arg_pointer)) void _start(void){
  s64 pid=sys6(56,0,(s64)(stack+8192),0,0,0,0);
  if(pid==0){ wr("CHILD-OK\n",9); ex(2); }
  wr("PARENT-OK\n",10);
  struct { long tv_sec, tv_nsec; } ts = {0, 100000000};
  sys6(35,(s64)&ts,0,0,0,0,0);
  ex(pid<0?3:1);
}
