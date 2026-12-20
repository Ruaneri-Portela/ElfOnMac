/* Static guest probe for pidfd and process-group syscall policy.
 * Mode is numeric and no string tables are indexed, so an ET_EXEC guest
 * only needs the immediate fixups the loader already handles. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

static void put(const char *text) {
  size_t length = 0;
  while (text[length])
    length++;
  if (length)
    write(1, text, length);
}

static void put_number(int value) {
  char digits[16];
  int count = 0;
  unsigned magnitude = value < 0 ? (unsigned)-value : (unsigned)value;
  if (value < 0)
    put("-");
  do {
    digits[count++] = (char)('0' + magnitude % 10);
    magnitude /= 10;
  } while (magnitude);
  while (count)
    write(1, &digits[--count], 1);
}

static int number(const char *text) {
  int value = 0, negative = 0;
  if (!text)
    return -1;
  if (*text == '-') {
    negative = 1;
    text++;
  }
  if (!*text)
    return -1;
  while (*text) {
    if (*text < '0' || *text > '9')
      return -1;
    value = value * 10 + (*text++ - '0');
  }
  return negative ? -value : value;
}

static void report(const char *label, int value, int error) {
  put(label);
  put(" -> ");
  put_number(value);
  put(" errno=");
  put_number(error);
  put("\n");
}

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  int mode = number(argv[1]);
  if (mode == 0 && argc >= 3) {
    int pid = number(argv[2]);
    errno = 0;
    int fd = (int)syscall(SYS_pidfd_open, pid, 0);
    int saved = errno;
    report("pidfd_open", fd, fd < 0 ? saved : 0);
    if (fd < 0)
      return 1;
    int rc = 0;
    if (argc >= 4) {
      int sig = number(argv[3]);
      errno = 0;
      int result = (int)syscall(SYS_pidfd_send_signal, fd, sig, 0, 0);
      saved = errno;
      report("pidfd_send_signal", result, result < 0 ? saved : 0);
      rc = result < 0 ? 1 : 0;
    }
    close(fd);
    return rc;
  }
  if (mode == 1 && argc >= 3) {
    int pgid = number(argv[2]);
    int sig = argc >= 4 ? number(argv[3]) : 0;
    errno = 0;
    int result = kill(-pgid, sig);
    int saved = errno;
    report("kill(-pgid,sig)", result, result < 0 ? saved : 0);
    return result < 0 ? 1 : 0;
  }
  if (mode == 2) {
    report("pid", (int)getpid(), 0);
    report("pgid", (int)getpgrp(), 0);
    report("sid", (int)getsid(0), 0);
    return 0;
  }
  if ((mode == 3 || mode == 4) && argc >= 3) {
    int pid = number(argv[2]);
    errno = 0;
    int result = mode == 3 ? (int)getpgid(pid) : (int)getsid(pid);
    int saved = errno;
    report(mode == 3 ? "getpgid" : "getsid", result, result < 0 ? saved : 0);
    return result < 0 ? 1 : 0;
  }
  if (mode == 5 && argc >= 3) {
    int pid = number(argv[2]);
    int pgid = argc >= 4 ? number(argv[3]) : 0;
    errno = 0;
    int result = setpgid(pid, pgid);
    int saved = errno;
    report("setpgid", result, result < 0 ? saved : 0);
    return result < 0 ? 1 : 0;
  }
  if (mode == 6) {
    errno = 0;
    int result = tcgetpgrp(0);
    int saved = errno;
    report("tcgetpgrp", result, result < 0 ? saved : 0);
    return result < 0 ? 1 : 0;
  }
  if (mode == 7 && argc >= 3) {
    int pgid = number(argv[2]);
    errno = 0;
    int result = tcsetpgrp(0, pgid);
    int saved = errno;
    report("tcsetpgrp", result, result < 0 ? saved : 0);
    return result < 0 ? 1 : 0;
  }
  if (mode == 8) { /* pty como terminal de controle: round-trip do grupo */
    if (setsid() < 0) {
      report("setsid", -1, errno);
      return 1;
    }
    if (ioctl(0, TIOCSCTTY, 0) < 0) {
      report("TIOCSCTTY", -1, errno);
      return 1;
    }
    int foreground = tcgetpgrp(0);
    report("tcgetpgrp", foreground, foreground < 0 ? errno : 0);
    if (foreground < 0)
      return 1;
    if (tcsetpgrp(0, getpgrp()) < 0) {
      report("tcsetpgrp", -1, errno);
      return 1;
    }
    int after = tcgetpgrp(0);
    report("after", after, 0);
    return after == getpgrp() ? 0 : 1;
  }
  return 2;
}
