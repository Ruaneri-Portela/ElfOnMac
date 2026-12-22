/* /proc/<pid>/{maps,smaps,status} of another guest process through the
 * authorized peer channel. The child re-execs this binary, maps a marker
 * file and stays alive; the parent must find the marker in the child's maps
 * and smaps and the child's pid in its status. Unrelated host pids must not
 * leak their mappings or status. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void *sleeper(void *arg) {
  (void)arg;
  sleep(10);
  return NULL;
}

static int child_serve(const char *path) {
  int fd = open(path, O_RDWR);
  if (fd < 0)
    return 2;
  void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (m == MAP_FAILED)
    return 2;
  *(volatile char *)m = 1;
  pthread_t th;
  pthread_create(&th, NULL, sleeper, NULL);
  char c;
  (void)!read(0, &c, 1); /* the parent closes the pipe when it is done */
  return 0;
}

static ssize_t read_all(int fd, char *buf, size_t cap) {
  size_t used = 0;
  for (;;) {
    ssize_t n = read(fd, buf + used, cap - 1 - used);
    if (n <= 0)
      break;
    used += (size_t)n;
    if (used >= cap - 1)
      break;
  }
  buf[used] = 0;
  return (ssize_t)used;
}

/* Retry while the child's peer service and mappings come up. */
static int wait_for(int pid, const char *file, const char *want1,
                    const char *want2, char *buf, size_t cap) {
  char proc[64];
  snprintf(proc, sizeof(proc), "/proc/%d/%s", pid, file);
  for (int i = 0; i < 300; i++) {
    int fd = open(proc, O_RDONLY);
    ssize_t n = fd >= 0 ? read_all(fd, buf, cap) : -1;
    if (fd >= 0)
      close(fd);
    if (n > 0 && (!want1 || strstr(buf, want1)) &&
        (!want2 || strstr(buf, want2)))
      return 1;
    usleep(10000);
  }
  return 0;
}

int main(int argc, char **argv) {
  alarm(60);
  if (argc > 2 && !strcmp(argv[1], "--serve"))
    return child_serve(argv[2]);

  char path[128];
  snprintf(path, sizeof(path), "/tmp/eom-peer-maps-%d", (int)getpid());
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, 4096)) {
    printf("FAIL: marker file\n");
    return 1;
  }
  close(fd);

  int to_child[2];
  if (pipe(to_child)) {
    printf("FAIL: pipe\n");
    return 1;
  }
  pid_t child = fork();
  if (!child) {
    dup2(to_child[0], 0);
    close(to_child[0]);
    close(to_child[1]);
    execl("/proc/self/exe", "abs", "--serve", path, NULL);
    _exit(127);
  }
  close(to_child[0]);

  char want[64], pid_want[32];
  snprintf(want, sizeof(want), "eom-peer-maps-%d", (int)getpid());
  snprintf(pid_want, sizeof(pid_want), "Pid:\t%d", (int)child);
  static char buf[1024 * 1024];
  int failures = 0;

  if (!wait_for(child, "maps", want, NULL, buf, sizeof(buf))) {
    printf("FAIL: child maps did not contain %s\n", want);
    failures++;
  } else {
    printf("PASS: peer maps contain %s\n", want);
  }
  if (!wait_for(child, "smaps", want, "Rss:", buf, sizeof(buf))) {
    printf("FAIL: child smaps did not contain %s/Rss:\n", want);
    failures++;
  } else {
    printf("PASS: peer smaps contain %s and Rss:\n", want);
  }
  if (!wait_for(child, "status", "Name:", pid_want, buf, sizeof(buf))) {
    printf("FAIL: child status lacks %s\n", pid_want);
    failures++;
  } else {
    printf("PASS: peer status is the child's (%s)\n", pid_want);
  }

  char stat_want[32];
  snprintf(stat_want, sizeof(stat_want), "%d (", (int)child);
  if (!wait_for(child, "stat", stat_want, NULL, buf, sizeof(buf))) {
    printf("FAIL: child stat lacks %s\n", stat_want);
    failures++;
  } else {
    printf("PASS: peer stat starts with %s\n", stat_want);
  }
  if (!wait_for(child, "statm", " ", NULL, buf, sizeof(buf))) {
    printf("FAIL: child statm empty\n");
    failures++;
  } else {
    unsigned long f[7] = {0};
    int nf = sscanf(buf, "%lu %lu %lu %lu %lu %lu %lu", &f[0], &f[1], &f[2],
                    &f[3], &f[4], &f[5], &f[6]);
    if (nf != 7) {
      printf("FAIL: child statm has %d fields\n", nf);
      failures++;
    } else {
      printf("PASS: peer statm has 7 fields\n");
    }
  }
  char taskpath[64];
  snprintf(taskpath, sizeof(taskpath), "/proc/%d/task", (int)child);
  int task_count = 0, task_tids[8] = {0};
  for (int i = 0; i < 300 && task_count < 2; i++) {
    int seen = 0;
    DIR *d = opendir(taskpath);
    if (d) {
      struct dirent *de;
      while ((de = readdir(d)) && seen < 8)
        if (de->d_name[0] >= '0' && de->d_name[0] <= '9')
          task_tids[seen++] = atoi(de->d_name);
      closedir(d);
    }
    task_count = seen;
    if (task_count < 2)
      usleep(10000);
  }
  if (task_count < 2) {
    printf("FAIL: child task list has %d entries (want main + thread)\n", task_count);
    failures++;
  } else {
    printf("PASS: peer task list has %d entries\n", task_count);
  }
  /* Per-task stat/status for every listed tid. */
  for (int k = 0; k < task_count && k < 2; k++) {
    char tp[96], want_pid[32], want_stat[32], b[1024] = {0};
    snprintf(want_pid, sizeof(want_pid), "Pid:\t%d", task_tids[k]);
    snprintf(want_stat, sizeof(want_stat), "%d (", task_tids[k]);
    snprintf(tp, sizeof(tp), "/proc/%d/task/%d/status", (int)child, task_tids[k]);
    int f = open(tp, O_RDONLY);
    int oe = errno;
    ssize_t n = f >= 0 ? read_all(f, b, sizeof(b)) : -1;
    int re = errno;
    if (f >= 0)
      close(f);
    if (n <= 0 || !strstr(b, want_pid)) {
      printf("FAIL: peer task %d status lacks %s (got '%.80s' f=%d oe=%d n=%zd re=%d)\n",
             task_tids[k], want_pid, b, f, oe, n, re);
      failures++;
    } else {
      printf("PASS: peer task %d status\n", task_tids[k]);
    }
    memset(b, 0, sizeof(b));
    snprintf(tp, sizeof(tp), "/proc/%d/task/%d/stat", (int)child, task_tids[k]);
    f = open(tp, O_RDONLY);
    n = f >= 0 ? read_all(f, b, sizeof(b)) : -1;
    if (f >= 0)
      close(f);
    if (n <= 0 || strncmp(b, want_stat, strlen(want_stat))) {
      printf("FAIL: peer task %d stat does not start with %s\n", task_tids[k],
             want_stat);
      failures++;
    } else {
      printf("PASS: peer task %d stat\n", task_tids[k]);
    }
  }
  /* fdinfo directory and one descriptor. */
  char fip[64];
  snprintf(fip, sizeof(fip), "/proc/%d/fdinfo", (int)child);
  int saw_in = 0, saw_out = 0;
  DIR *fd_dir = opendir(fip);
  if (fd_dir) {
    struct dirent *de;
    while ((de = readdir(fd_dir))) {
      if (!strcmp(de->d_name, "0"))
        saw_in = 1;
      if (!strcmp(de->d_name, "1"))
        saw_out = 1;
    }
    closedir(fd_dir);
  }
  if (!fd_dir || !saw_in || !saw_out) {
    printf("FAIL: peer fdinfo directory misses 0/1\n");
    failures++;
  } else {
    printf("PASS: peer fdinfo directory\n");
  }
  snprintf(fip, sizeof(fip), "/proc/%d/fdinfo/0", (int)child);
  int ff = open(fip, O_RDONLY);
  char fb[256] = {0};
  ssize_t fn = ff >= 0 ? read_all(ff, fb, sizeof(fb)) : -1;
  if (ff >= 0)
    close(ff);
  if (fn <= 0 || !strstr(fb, "pos:") || !strstr(fb, "flags:")) {
    printf("FAIL: peer fdinfo/0 incomplete\n");
    failures++;
  } else {
    printf("PASS: peer fdinfo/0\n");
  }

  /* An unrelated host process must not expose its maps or status. */
  int mfd = open("/proc/1/maps", O_RDONLY);
  ssize_t n = mfd >= 0 ? read_all(mfd, buf, sizeof(buf)) : -1;
  if (mfd >= 0)
    close(mfd);
  if (n > 0 && strstr(buf, "/usr/")) {
    printf("FAIL: host pid 1 leaked maps\n");
    failures++;
  } else {
    printf("PASS: unrelated pid gives no host maps\n");
  }
  mfd = open("/proc/1/status", O_RDONLY);
  n = mfd >= 0 ? read_all(mfd, buf, sizeof(buf)) : -1;
  if (mfd >= 0)
    close(mfd);
  if (n > 0 && strstr(buf, "launchd")) {
    printf("FAIL: host pid 1 leaked status\n");
    failures++;
  } else {
    printf("PASS: unrelated pid gives no host status\n");
  }

  close(to_child[1]);
  int st = 0;
  waitpid(child, &st, 0);
  unlink(path);
  printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
