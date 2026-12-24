#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "eom/apk_metadata.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void) {
  char temp[] = "/tmp/eom-apk-meta-XXXXXX";
  assert(mkdtemp(temp));
  char libdir[4096], apkdir[4096], dbdir[4096], usrdir[4096], usrlib[4096];
  char rootdir[4096], dbpath[4096], helper[4096], outside[4096];
  char other[4096];
  snprintf(libdir, sizeof(libdir), "%s/lib", temp);
  snprintf(apkdir, sizeof(apkdir), "%s/apk", libdir);
  snprintf(dbdir, sizeof(dbdir), "%s/db", apkdir);
  snprintf(usrdir, sizeof(usrdir), "%s/usr", temp);
  snprintf(usrlib, sizeof(usrlib), "%s/lib", usrdir);
  snprintf(rootdir, sizeof(rootdir), "%s/chromium", usrlib);
  assert(!mkdir(libdir, 0700));
  assert(!mkdir(apkdir, 0700));
  assert(!mkdir(dbdir, 0700));
  assert(!mkdir(usrdir, 0700));
  assert(!mkdir(usrlib, 0700));
  assert(!mkdir(rootdir, 0700));
  snprintf(dbpath, sizeof(dbpath), "%s/installed", dbdir);
  snprintf(helper, sizeof(helper), "%s/chrome-sandbox", rootdir);
  snprintf(other, sizeof(other), "%s/other-file", rootdir);
  FILE *db = fopen(dbpath, "w");
  assert(db);
  fputs("P:chromium\nF:usr/lib/chromium\nR:chrome-sandbox\na:0:0:4755\nZ:hash\n\n", db);
  fputs("R:other-file\na:1000:100:644\nZ:hash\n\n", db);
  fputs("P:chromium-duplicate\nF:usr/lib/chromium\nR:chrome-sandbox\n"
        "a:0:0:4755\nZ:hash\n\n",
        db);
  assert(!fclose(db));
  FILE *file = fopen(helper, "w");
  assert(file);
  fputs("fixture\n", file);
  assert(!fclose(file));
  assert(!chmod(helper, 0755));
  file = fopen(other, "w");
  assert(file);
  fputs("fixture\n", file);
  assert(!fclose(file));

  struct stat st;
  assert(!stat(helper, &st));
  assert(eom_apk_metadata_apply(temp, helper, &st) == 1);
  assert(st.st_uid == 0 && st.st_gid == 0);
  assert((st.st_mode & 07777) == 04755);
  assert(!stat(other, &st));
  assert(eom_apk_metadata_apply(temp, other, &st) == 1);
  assert(st.st_uid == 1000 && st.st_gid == 100);
  assert((st.st_mode & 07777) == 0644);
  assert(eom_apk_metadata_apply(temp, "/etc/passwd", &st) == 0);
  snprintf(outside, sizeof(outside), "/etc/passwd");
  assert(!stat(outside, &st));
  assert(eom_apk_metadata_apply(temp, outside, &st) == 0);

  unlink(helper);
  unlink(other);
  unlink(dbpath);
  rmdir(rootdir);
  rmdir(dbdir);
  rmdir(apkdir);
  rmdir(usrlib);
  rmdir(usrdir);
  rmdir(libdir);
  rmdir(temp);
  puts("APK guest metadata regression passed");
  return 0;
}
