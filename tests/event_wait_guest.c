/* Freestanding Linux ELF64 test: exercise the actual JIT syscall path. */
typedef unsigned long u64;
typedef long s64;
struct ts { s64 sec, nsec; };
struct pfd { int fd; short events, revents; };
#if defined(__aarch64__)
enum { N_EXIT=93, N_WRITE=64, N_CLOSE=57, N_PIPE=59, N_FCNTL=25,
       N_READ=63, N_DUP3=24, N_CLOCK=113, N_RES=114, N_SLEEP=101, N_SFD=74, N_PSELECT=72, N_PPOLL=73, N_EPOLL=20, N_EPWAIT=22 };
static inline s64 call(s64 n,s64 a,s64 b,s64 c,s64 d,s64 e,s64 f) {
  register s64 x8 asm("x8")=n, x0 asm("x0")=a, x1 asm("x1")=b;
  register s64 x2 asm("x2")=c, x3 asm("x3")=d, x4 asm("x4")=e, x5 asm("x5")=f;
  asm volatile("svc #0" : "+r"(x0) : "r"(x8),"r"(x1),"r"(x2),"r"(x3),"r"(x4),"r"(x5) : "memory");
  return x0;
}
asm(".text\n.globl _start\n_start:\n bl guest_main\n mov x8,#93\n svc #0\n brk #0\n");
#elif defined(__x86_64__)
enum { N_EXIT=60, N_WRITE=1, N_CLOSE=3, N_PIPE=293, N_FCNTL=72,
       N_READ=0, N_DUP3=292, N_CLOCK=228, N_RES=229, N_SLEEP=35, N_SFD=289, N_PSELECT=270, N_PPOLL=271, N_EPOLL=291, N_EPWAIT=281 };
static inline s64 call(s64 n,s64 a,s64 b,s64 c,s64 d,s64 e,s64 f) {
  register s64 r10 asm("r10")=d, r8 asm("r8")=e, r9 asm("r9")=f;
  asm volatile("syscall" : "+a"(n) : "D"(a),"S"(b),"d"(c),"r"(r10),"r"(r8),"r"(r9) : "rcx","r11","memory");
  return n;
}
asm(".text\n.globl _start\n_start:\n and $-16,%rsp\n call guest_main\n mov %rax,%rdi\n mov $60,%eax\n syscall\n ud2\n");
#else
#error unsupported guest architecture
#endif
#define P(x) ((s64)(u64)(x))
#define C(n,a,b,c,d,e,f) call(n,a,b,c,d,e,f)
#define CHECK(x,n) do { if (!(x)) return n; } while (0)

int guest_main(void) {
  struct ts zero={0,0}, short_wait={0,2000000}, bad={0,1000000000};
  u64 sig=0;
  struct ts clock={0,0};
  CHECK(C(N_CLOCK,999,P(&clock),0,0,0,0)==-22,34);
  CHECK(C(N_RES,1,0,0,0,0,0)==0,35);
  CHECK(C(N_SLEEP,P(&bad),0,0,0,0,0)==-22,36);
  s64 sfd=C(N_SFD,-1,P(&sig),8,0,0,0);
  CHECK(sfd>=0,11);
  CHECK(C(N_FCNTL,sfd,1,0,0,0,0)==0,12);
  CHECK(C(N_SFD,-1,P(&sig),8,4,0,0)==-22,13);
  CHECK(C(N_PSELECT,0,0,0,0,P(&zero),0)==0,14);
  CHECK(C(N_PSELECT,0,0,0,0,P(&short_wait),0)==0,15);
  CHECK(C(N_PSELECT,0,0,0,0,P(&bad),0)==-22,16);
  CHECK(C(N_PPOLL,0,0,P(&short_wait),0,0,0)==0,17);
  CHECK(C(N_PPOLL,0,0,P(&bad),0,0,0)==-22,18);
  CHECK(C(N_PPOLL,0,0,P(&zero),P(&sig),4,0)==-22,19);
  int pipes[2];
  CHECK(C(N_PIPE,P(pipes),0,0,0,0,0)==0,20);
  CHECK(C(N_WRITE,pipes[1],P("x"),1,0,0,0)==1,21);
  struct pfd writable={pipes[1],0x100,0};
  CHECK(C(N_PPOLL,P(&writable),1,P(&zero),0,0,0)==1 &&
        writable.events==0x100 && writable.revents==0x100,37);
  struct pfd p={pipes[0],1,0};
  CHECK(C(N_PPOLL,P(&p),1,P(&zero),0,0,0)==1 && (p.revents&1),22);
  if (pipes[0]<64) {
    u64 bits=1UL<<pipes[0];
    CHECK(C(N_PSELECT,pipes[0]+1,P(&bits),0,0,P(&zero),0)==1 &&
          bits==(1UL<<pipes[0]),23);
  }
  s64 ep=C(N_EPOLL,0,0,0,0,0,0);
  CHECK(ep>=0,24);
  u64 events[4]={0};
  CHECK(C(N_EPWAIT,ep,P(events),1,2,0,0)==0,25);
  CHECK(C(N_EPWAIT,ep,P(events),1,0,P(&sig),4)==-22,26);
  CHECK(C(N_CLOSE,ep,0,0,0,0,0)==0,27);
  /* Replacing a signalfd with a pipe must discard the old metadata. */
  CHECK(C(N_DUP3,pipes[0],sfd,0,0,0,0)==sfd,32);
  char ch=0;
  CHECK(C(N_READ,sfd,P(&ch),1,0,0,0)==1 && ch=='x',33);
  CHECK(C(N_CLOSE,pipes[0],0,0,0,0,0)==0,28);
  CHECK(C(N_CLOSE,pipes[1],0,0,0,0,0)==0,29);
  CHECK(C(N_CLOSE,sfd,0,0,0,0,0)==0,30);
  static const char ok[]="event-wait-ok\n";
  CHECK(C(N_WRITE,1,P(ok),sizeof(ok)-1,0,0,0)==sizeof(ok)-1,31);
  return 0;
}
