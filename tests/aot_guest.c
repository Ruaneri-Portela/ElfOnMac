/* Deterministic syscall workload for comparing EOM_AOT_CACHE=0 with =1. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void) {
  char path[] = "/tmp/eom-aot-guest.txt";
  int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
  if (fd < 0)
    return 2;
  (void)!write(fd, "hello aot", 9);
  close(fd);
  struct stat st;
  int have_stat = stat(path, &st) == 0;
  char buf[16] = {0};
  fd = open(path, O_RDONLY);
  if (fd < 0)
    return 2;
  (void)!read(fd, buf, 9);
  close(fd);
  unlink(path);
  void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (m == MAP_FAILED)
    return 2;
  strcpy(m, "mapped");
  int ok = have_stat && !strcmp(buf, "hello aot") && !strcmp(m, "mapped");
  munmap(m, 4096);
  printf("aot guest: %s size=%lld\n", ok ? "ok" : "bad",
         (long long)(have_stat ? st.st_size : -1));
  return ok ? 0 : 1;
}
