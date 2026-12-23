/*
 * nethelper.c — executa utilitarios de rede nativos do macOS em um
 * subprocesso e devolve a saida no descritor fornecido. Usado quando o
 * kernel do macOS recusa as operacoes raw do convidado (traceroute).
 */
#include "eom/nethelper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

void elf_nethelper(int fd, const char *const args[]) {
  int fds[2];
  if (pipe(fds) < 0) return;
  pid_t pid = fork();
  if (pid == 0) {
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    close(fds[0]);
    close(fds[1]);
    execv(args[0], (char *const *)args);
    _exit(127);
  }
  close(fds[1]);
  char buf[4096];
  ssize_t n;
  while ((n = read(fds[0], buf, sizeof(buf))) > 0) {
    ssize_t w = 0;
    while (w < n) w += write(fd, buf + w, (size_t)(n - w));
  }
  close(fds[0]);
  int st;
  waitpid(pid, &st, 0);
}
