/* Stub guest: load a TLS-bearing library before or after creating a thread.
 * "before" must succeed and read the initial value; "after" must be rejected
 * because the static TLS layout is frozen at the first thread creation. */
typedef unsigned long size_t;
typedef unsigned long pthread_t;
extern int puts(const char *);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
extern int pthread_join(pthread_t, void **);
extern int strcmp(const char *, const char *);

static void *worker(void *arg) { return arg; }

static int (*tls_fn)(void);
static void *tls_worker(void *arg) {
  (void)arg;
  return (void *)(long)(tls_fn ? tls_fn() : -1);
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "after")) {
    pthread_t t;
    if (pthread_create(&t, 0, worker, 0))
      return 10;
    if (pthread_join(t, 0))
      return 11;
  }
  void *h = dlopen("/mnt/shared/libtls.so", 2 /* RTLD_NOW */);
  if (!h) {
    /* Rejection must leave the process healthy: threads keep running on the
     * frozen layout. */
    pthread_t t2;
    if (pthread_create(&t2, 0, worker, 0) || pthread_join(t2, 0))
      return 5;
    puts("dlopen-rejected");
    return 0;
  }
  int (*fn)(void) = (int (*)(void))dlsym(h, "get_tls");
  if (!fn) {
    puts("dlsym-failed");
    return 2;
  }
  /* A thread created after the module is registered must get its own copy
   * of the initialized TLS block. */
  tls_fn = fn;
  pthread_t t;
  if (pthread_create(&t, 0, tls_worker, 0))
    return 3;
  void *res = 0;
  if (pthread_join(t, &res))
    return 4;
  int main_v = fn(), thread_v = (int)(long)res;
  puts(main_v == 7 && thread_v == 7 ? "tls-ok" : "tls-bad");
  return 0;
}
