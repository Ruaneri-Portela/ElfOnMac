/* Static guest that replaces itself with /bin/second via execve. */
#include <stdio.h>
#include <unistd.h>

int main(void) {
  printf("exec-parent pid=%d\n", (int)getpid());
  fflush(stdout);
  char *argv[] = {"second", "arg1", "arg2", NULL};
  char *envp[] = {"TESTVAR=hello", "PATH=/bin", NULL};
  execve("/bin/second", argv, envp);
  perror("execve");
  return 1;
}
