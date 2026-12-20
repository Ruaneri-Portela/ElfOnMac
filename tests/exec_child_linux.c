/* Second stage of the HVF execve test: validates argv/envp and exit code. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  const char *value = getenv("TESTVAR");
  printf("exec-child argc=%d argv0=%s argv1=%s TESTVAR=%s pid=%d\n", argc,
         argv[0], argc > 1 ? argv[1] : "", value ? value : "(null)",
         (int)getpid());
  if (argc != 3 || strcmp(argv[0], "second") || strcmp(argv[1], "arg1") ||
      strcmp(argv[2], "arg2") || !value || strcmp(value, "hello"))
    return 3;
  return 42;
}
