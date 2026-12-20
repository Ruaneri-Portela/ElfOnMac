/* Terminal job control under the engine: controlling terminal, foreground
 * handoff, background read restriction, SIGTSTP stop and SIGCONT resume. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t got_ttin;
static volatile sig_atomic_t stage;

static void on_ttin(int sig) {
  (void)sig;
  got_ttin = 1;
}

static void on_alarm(int sig) {
  (void)sig;
  char text[64];
  int n = snprintf(text, sizeof(text), "hang at stage %d\n", (int)stage);
  if (n > 0) write(2, text, (size_t)n);
  _exit(99);
}

int main(void) {
  signal(SIGALRM, on_alarm);
  alarm(8);
  int master = posix_openpt(O_RDWR | O_NOCTTY);
  if (master < 0) {
    perror("posix_openpt");
    return 1;
  }
stage = 1;
  if (grantpt(master) || unlockpt(master)) {
    perror("grantpt");
    return 2;
  }
  char *name = ptsname(master);
  int slave = name ? open(name, O_RDWR | O_NOCTTY) : -1;
  if (slave < 0) {
    perror("open pts");
    return 3;
  }
stage = 2;
  if (setsid() < 0) {
    perror("setsid");
    return 4;
  }
  if (ioctl(slave, TIOCSCTTY, 0) < 0) {
    perror("TIOCSCTTY");
    return 5;
  }
stage = 3;
  int sync[2];
  if (pipe(sync)) {
    perror("pipe");
    return 6;
  }
  pid_t child = fork();
  if (child < 0) {
    perror("fork");
    return 6;
  }
  if (child == 0) {
    close(sync[1]);
    setpgid(0, 0);
    alarm(5); /* watchdog herdado */
    char ready;
    if (read(sync[0], &ready, 1) != 1) _exit(6); /* parent handed off tty */
    close(sync[0]);
    char c = 0;
    if (read(slave, &c, 1) != 1 || c != 'A') _exit(7);
    raise(SIGTSTP);
    _exit(0);
  }
  close(sync[0]);
  setpgid(child, child);
  struct sigaction ignore, ttin;
  memset(&ignore, 0, sizeof(ignore));
  ignore.sa_handler = SIG_IGN;
  sigaction(SIGTTOU, &ignore, NULL);
  if (tcsetpgrp(slave, child) < 0) {
    perror("tcsetpgrp foreground");
    return 8;
  }
  if (tcgetpgrp(slave) != child) {
    fprintf(stderr, "foreground group not handed off\n");
    return 9;
  }
stage = 4;
  if (write(sync[1], "x", 1) != 1) {
    perror("sync write");
    return 10;
  }
  close(sync[1]);
stage = 5;
  memset(&ttin, 0, sizeof(ttin));
  ttin.sa_handler = on_ttin;
  sigaction(SIGTTIN, &ttin, NULL);
  char c;
  errno = 0;
  ssize_t n = read(slave, &c, 1); /* background group: restricted */
  int saved = errno;
  if (n == 1) {
    fprintf(stderr, "background read succeeded\n");
    return 11;
  }
  fprintf(stderr, "background read denied: n=%zd errno=%d sigttin=%d\n", n,
          saved, (int)got_ttin);
  if (write(master, "A\n", 2) != 2) {
    perror("master write");
    return 10;
  }
stage = 6;
  int status;
  if (waitpid(child, &status, WUNTRACED) != child || !WIFSTOPPED(status) ||
      WSTOPSIG(status) != SIGTSTP) {
    fprintf(stderr, "child not stopped by SIGTSTP: status=%d\n", status);
    return 12;
  }
stage = 7;
  kill(child, SIGCONT);
  if (waitpid(child, &status, WCONTINUED) == child && WIFCONTINUED(status)) {
    if (waitpid(child, &status, 0) != child) {
      fprintf(stderr, "child not reaped\n");
      return 13;
    }
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "child exit status=%d\n", status);
    return 14;
  }
stage = 8;
  tcsetpgrp(slave, getpgrp());
  fprintf(stderr, "job control: PASS\n");
  return 0;
}
