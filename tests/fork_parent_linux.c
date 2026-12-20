/* Exercises HVF fork through checkpoint/restore, including COW isolation. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
  int marker = 1;
  printf("fork-parent pid=%d marker=%d\n", (int)getpid(), marker);
  fflush(stdout);
  pid_t child = fork();
  if (child < 0) {
    perror("fork");
    return 1;
  }
  if (child == 0) {
    marker = 99;
    printf("fork-child pid=%d ppid=%d marker=%d\n", (int)getpid(),
           (int)getppid(), marker);
    fflush(stdout);
    _exit(7);
  }
  int status = 0;
  pid_t waited = waitpid(child, &status, 0);
  printf("fork-parent waited=%d status=%d marker=%d\n", (int)waited, status,
         marker);
  if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 7)
    return 2;
  if (marker != 1) {
    printf("fork COW violation: marker=%d\n", marker);
    return 3;
  }
  printf("fork checkpoint/restore: PASS\n");
  return 0;
}
