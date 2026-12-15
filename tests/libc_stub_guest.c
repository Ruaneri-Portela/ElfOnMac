/* Dynamic Linux executable; link against a symbol-only fake libc.
 * The native runner receives only the executable, not a Linux runtime. */
extern int puts(const char *);
extern int printf(const char *, ...);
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
static int initialized;
__attribute__((constructor)) static void init(void) { initialized=42; }
__attribute__((destructor)) static void fini(void) { puts("fini"); }
int main(int argc, char **argv) {
  if (initialized!=42 || argc<1) return 11;
  char *p=malloc(32);
  if(!p)return 12;
  memcpy(p,"stub-ok",8);
  if(strlen(p)!=7 || strcmp(p,"stub-ok"))return 13;
  printf("%s %d\n",p,initialized);
  free(p);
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
