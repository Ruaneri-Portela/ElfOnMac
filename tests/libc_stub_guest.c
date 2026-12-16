/* Dynamic Linux executable; link against a symbol-only fake libc.
 * The native runner receives only the executable, not a Linux runtime. */
#include <stdarg.h>
typedef unsigned long size_t;
extern int puts(const char *);
extern int printf(const char *, ...);
extern int __vsnprintf_chk(char *,size_t,int,size_t,const char *,va_list);
extern void *malloc(unsigned long);
extern void free(void *);
extern void *memcpy(void *, const void *, unsigned long);
extern unsigned long strlen(const char *);
extern int strcmp(const char *, const char *);
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern long write(int, const void *, unsigned long);
extern int close(int);
extern int chdir(const char *);
extern char *getcwd(char *, unsigned long);
extern int *__errno_location(void);
extern char *strndup(const char *,unsigned long);
extern char *strcasestr(const char *,const char *);
extern void *memmem(const void *,unsigned long,const void *,unsigned long);
extern unsigned long strlcpy(char *,const char *,unsigned long);
extern unsigned long strlcat(char *,const char *,unsigned long);
extern char *strtok_r(char *,const char *,char **);
extern void *reallocarray(void *,unsigned long,unsigned long);
extern int isalpha(int),tolower(int),pipe(int *),dup(int),fcntl(int,int,...),gettid(void);
extern void *__memcpy_chk(void *,const void *,unsigned long,unsigned long);
extern int getentropy(void *,unsigned long);
static int initialized;
__attribute__((constructor)) static void init(void) { initialized=42; }
__attribute__((destructor)) static void fini(void) { puts("fini"); }
static int checked_format(char *dst,size_t cap,const char *fmt,...) {
  va_list ap;va_start(ap,fmt);
  int n=__vsnprintf_chk(dst,cap,0,cap,fmt,ap);
  va_end(ap);return n;
}
int main(int argc, char **argv) {
  if (initialized!=42 || argc<1) return 11;
  char *p=malloc(32);
  if(!p)return 12;
  memcpy(p,"stub-ok",8);
  if(strlen(p)!=7 || strcmp(p,"stub-ok"))return 13;
  printf("%s %d\n",p,initialized);
#if defined(__aarch64__)
  {
    char formatted[64];
    int n=checked_format(formatted,sizeof(formatted),"%s:%d:%08x",
                         "fmt",42,0xabc);
    if(n!=15 || strcmp(formatted,"fmt:42:00000abc"))return 18;
  }
#endif
  free(p);
  char small[8], token[]="a::b", *save=0;
  if(strlcpy(small,"abc",sizeof(small))!=3||strlcat(small,"DEF",sizeof(small))!=6)return 21;
  if(strcasestr(small,"Cd")!=small+2||memmem(small,6,"DE",2)!=small+3)return 22;
  if(!isalpha('Z')||tolower('Q')!='q'||isalpha(255))return 23;
  if(strcmp(strtok_r(token,":",&save),"a")||strcmp(strtok_r(0,":",&save),"b"))return 24;
  char *copy=strndup(small,3);if(!copy||strcmp(copy,"abc"))return 25;
  char *grown=reallocarray(copy,16,1);if(!grown)return 26;
  __memcpy_chk(grown,"ok",3,16);if(strcmp(grown,"ok"))return 27;free(grown);
  if(reallocarray(0,~0UL,2)||*__errno_location()!=12)return 28;
  int fds[2];if(pipe(fds))return 29;
  int other=dup(fds[1]);if(other<0||fcntl(other,1)<0||write(other,"x",1)!=1||read(fds[0],small,1)!=1||small[0]!='x')return 30;
  if(close(other)||close(fds[0])||close(fds[1])||gettid()<=0||getentropy(small,sizeof(small)))return 31;
  if(open("/elfonmac-test-missing-file",0)>=0 || *__errno_location()!=2)return 14;
  if(argc>1 && !strcmp(argv[1],"bind")){
    char buf[128], data[32];
    if(chdir("/mnt/shared") || !getcwd(buf,sizeof(buf)) || strcmp(buf,"/mnt/shared"))return 15;
    int fd=open("input",0);
    if(fd<0 || read(fd,data,5)!=5 || close(fd) || data[0]!='h')return 16;
    fd=open("output",0x241,0644); /* Linux O_WRONLY|O_CREAT|O_TRUNC */
    if(fd<0 || write(fd,"host-ok",7)!=7 || close(fd))return 17;
    puts("bind-ok");
  }
  return 0;
}
