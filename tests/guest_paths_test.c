#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#include "eom/guest_paths.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
int main(void) {
  char temp[] = "/tmp/eom-paths-XXXXXX";
  assert(mkdtemp(temp));
  char *base = realpath(temp, NULL);
  assert(base);
  char root[EOM_PATH_CAP], src[EOM_PATH_CAP], nested[EOM_PATH_CAP];
  char mount[EOM_PATH_CAP], link[EOM_PATH_CAP], out[EOM_PATH_CAP], spec[2 * EOM_PATH_CAP + 2];
  snprintf(root, sizeof(root), "%s/root", base);
  snprintf(src, sizeof(src), "%s/src", base);
  snprintf(nested, sizeof(nested), "%s/nested", base);
  assert(!mkdir(root, 0700) && !mkdir(src, 0700) && !mkdir(nested, 0700));
  snprintf(mount, sizeof(mount), "%s/mnt", root);
  assert(!mkdir(mount, 0700));
  snprintf(link, sizeof(link), "%s/to-mount", root);
  assert(!symlink("/mnt", link));
  snprintf(spec, sizeof(spec), "%s:/mnt", src);
  assert(!eom_bind_add(spec));
  assert(eom_bind_add(spec) == -1 && errno == EEXIST);
  snprintf(spec, sizeof(spec), "%s:/mnt/deep", nested);
  assert(!eom_bind_add(spec));
  assert(eom_bind_count() == 2);
  assert(!eom_path_map(root, NULL, -100, "/mnt", 1, out, sizeof(out)) && !strcmp(out, src));
  assert(!eom_path_map(root, NULL, -100, "/mnt/deep", 1, out, sizeof(out)) && !strcmp(out, nested));
  assert(!eom_path_map(root, NULL, -100, "/mnt/..", 1, out, sizeof(out)) && !strcmp(out, root));
  assert(!eom_path_map(root, NULL, -100, "/to-mount", 1, out, sizeof(out)) && !strcmp(out, src));
  assert(!eom_path_map(root, NULL, -100, "/to-mount", 0, out, sizeof(out)) && !strcmp(out, link));
  assert(!eom_path_map(root, NULL, -100, "/mnt2", 1, out, sizeof(out)) && strcmp(out, src));
  assert(!eom_path_reverse(root, NULL, nested, out, sizeof(out)) && !strcmp(out, "/mnt/deep"));
#ifdef __APPLE__
  assert(!eom_path_reverse(NULL, NULL, base, out, sizeof(out)) && !strcmp(out, temp));
#endif
  char probe[EOM_PATH_CAP];
  snprintf(probe, sizeof(probe), "%s/probe", src);
  FILE *fixture = fopen(probe, "w");
  assert(fixture);
  fputs("bind-data\n", fixture);
  fclose(fixture);
  assert(!eom_path_canonicalize(root, NULL, "/to-mount/probe", out,
                                sizeof(out)) &&
         !strcmp(out, "/mnt/probe"));
  snprintf(spec, sizeof(spec), "%s:/mnt/eom-paths-bind", src);
  assert(!eom_bind_add(spec));
  assert(!eom_path_map(NULL, NULL, -100, "/mnt/eom-paths-bind/probe", 1, out, sizeof(out)));
  assert(!strcmp(out, probe));
  char x11dir[EOM_PATH_CAP], x11socket[EOM_PATH_CAP];
  snprintf(x11dir, sizeof(x11dir), "%s/x11", base);
  assert(!mkdir(x11dir, 0700));
  snprintf(x11socket, sizeof(x11socket), "%s/X11:0", x11dir);
  int xfd = socket(AF_UNIX, SOCK_STREAM, 0);
  assert(xfd >= 0);
  struct sockaddr_un xaddr = {0};
  xaddr.sun_family = AF_UNIX;
  assert(strlen(x11socket) < sizeof(xaddr.sun_path));
  strcpy(xaddr.sun_path, x11socket);
  assert(!bind(xfd, (struct sockaddr *)&xaddr, sizeof(xaddr)));
  assert(!setenv("DISPLAY", x11socket, 1));
  assert(!eom_x11_enable());
  assert(!strcmp(eom_x11_socket(), "/dev/x11/X11:0"));
  size_t x11_bind_count = eom_bind_count();
  assert(!eom_x11_enable() && eom_bind_count() == x11_bind_count);
  /* Masked in the VFS: the guest path resolves to the host socket and no
   * mount is added. */
  assert(!eom_path_map(NULL, NULL, -100, "/dev/x11/X11:0", 1, out, sizeof(out)));
  assert(!strcmp(out, x11socket));
  {
    char listing[EOM_PATH_CAP];
    assert(!eom_mask_dir_list("/dev/x11", listing, sizeof(listing)));
    assert(strstr(listing, "X11:0\n"));
  }
  {
    /* Xauthority lives inside the same /dev/x11 mount. */
    char auth[EOM_PATH_CAP], authpath[EOM_PATH_CAP], buf[32] = {0};
    snprintf(auth, sizeof(auth), "%s/auth", base);
    FILE *af = fopen(auth, "w");
    assert(af);
    fputs("cookie\n", af);
    fclose(af);
    assert(!eom_x11_authority(auth));
    assert(eom_bind_count() == x11_bind_count);
    assert(!eom_path_map(NULL, NULL, -100, "/dev/x11/Xauthority", 1, authpath, sizeof(authpath)));
    assert(!strcmp(authpath, auth));
    int rf = open(authpath, O_RDONLY);
    assert(rf >= 0 && read(rf, buf, sizeof(buf) - 1) == 7 && !strcmp(buf, "cookie\n"));
    close(rf);
    unlink(auth);
  }
  /* Without :N in the socket name, /dev/x11 gets an explicit display suffix
   * in the same staged mount. */
  char plaindir[EOM_PATH_CAP], plainsock[EOM_PATH_CAP];
  snprintf(plaindir, sizeof(plaindir), "%s/plain", base);
  assert(!mkdir(plaindir, 0700));
  snprintf(plainsock, sizeof(plainsock), "%s/X0", plaindir);
  int pfd = socket(AF_UNIX, SOCK_STREAM, 0);
  assert(pfd >= 0);
  struct sockaddr_un paddr = {0};
  paddr.sun_family = AF_UNIX;
  assert(strlen(plainsock) < sizeof(paddr.sun_path));
  strcpy(paddr.sun_path, plainsock);
  assert(!bind(pfd, (struct sockaddr *)&paddr, sizeof(paddr)));
  assert(!setenv("DISPLAY", plainsock, 1));
  size_t plain_bind_count = eom_bind_count();
  assert(!eom_x11_enable() && eom_bind_count() == plain_bind_count);
  assert(!strcmp(eom_x11_socket(), "/dev/x11/X0:0"));
  close(pfd);
  unlink(plainsock);
  rmdir(plaindir);
  /* PulseAudio socket and cookie are masked under /dev/pulseaudio. */
  {
    char pulsedir[EOM_PATH_CAP], pulsesock[EOM_PATH_CAP], cookie[EOM_PATH_CAP];
    snprintf(pulsedir, sizeof(pulsedir), "%s/pulse", base);
    assert(!mkdir(pulsedir, 0700));
    snprintf(pulsesock, sizeof(pulsesock), "%s/native", pulsedir);
    int pfd2 = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(pfd2 >= 0);
    struct sockaddr_un paddr2 = {0};
    paddr2.sun_family = AF_UNIX;
    assert(strlen(pulsesock) < sizeof(paddr2.sun_path));
    strcpy(paddr2.sun_path, pulsesock);
    assert(!bind(pfd2, (struct sockaddr *)&paddr2, sizeof(paddr2)));
    char server[EOM_PATH_CAP + 8];
    snprintf(server, sizeof(server), "unix:%s", pulsesock);
    assert(!setenv("PULSE_SERVER", server, 1));
    assert(!eom_pulseaudio_enable());
    assert(!strcmp(eom_pulseaudio_socket(), "/dev/pulseaudio/native"));
    assert(!eom_path_map(NULL, NULL, -100, "/dev/pulseaudio/native", 1, out, sizeof(out)));
    assert(!strcmp(out, pulsesock));
    snprintf(cookie, sizeof(cookie), "%s/cookie", pulsedir);
    FILE *cf = fopen(cookie, "w");
    assert(cf);
    fputs("ck\n", cf);
    fclose(cf);
    assert(!eom_pulseaudio_forward_file("cookie", cookie));
    assert(!eom_path_map(NULL, NULL, -100, "/dev/pulseaudio/cookie", 1, out, sizeof(out)));
    assert(!strcmp(out, cookie));
    {
      char listing[EOM_PATH_CAP];
      assert(!eom_mask_dir_list("/dev/pulseaudio", listing, sizeof(listing)));
      assert(strstr(listing, "native\n") && strstr(listing, "cookie\n"));
    }
    close(pfd2);
    unlink(pulsesock);
    unlink(cookie);
    rmdir(pulsedir);
  }
  /* Wayland compositor socket is masked under /dev/wayland. Cocoa-Way
   * publishes it in $TMPDIR/cocoa-way, which is the default scan path. */
  {
    char wldir[EOM_PATH_CAP], wlsock[EOM_PATH_CAP], cwdir[EOM_PATH_CAP];
    snprintf(cwdir, sizeof(cwdir), "%s/cocoa-way", base);
    assert(!mkdir(cwdir, 0700));
    snprintf(wlsock, sizeof(wlsock), "%s/wayland-1", cwdir);
    int wfd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(wfd >= 0);
    struct sockaddr_un waddr = {0};
    waddr.sun_family = AF_UNIX;
    assert(strlen(wlsock) < sizeof(waddr.sun_path));
    strcpy(waddr.sun_path, wlsock);
    assert(!bind(wfd, (struct sockaddr *)&waddr, sizeof(waddr)));
    assert(!setenv("TMPDIR", base, 1));
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv("COCOA_WAY_RUNTIME_DIR");
    assert(!eom_wayland_enable());
    assert(!strcmp(eom_wayland_socket(), "/dev/wayland/wayland-1"));
    assert(!eom_path_map(NULL, NULL, -100, "/dev/wayland/wayland-1", 1, out, sizeof(out)));
    assert(!strcmp(out, wlsock));
    {
      char listing[EOM_PATH_CAP];
      assert(!eom_mask_dir_list("/dev/wayland", listing, sizeof(listing)));
      assert(strstr(listing, "wayland-1\n"));
    }
    /* Explicit WAYLAND_DISPLAY wins over the default directory scan. */
    char other[EOM_PATH_CAP];
    snprintf(other, sizeof(other), "%s/wayland-7", cwdir);
    int ofd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(ofd >= 0);
    struct sockaddr_un oaddr = {0};
    oaddr.sun_family = AF_UNIX;
    assert(strlen(other) < sizeof(oaddr.sun_path));
    strcpy(oaddr.sun_path, other);
    assert(!bind(ofd, (struct sockaddr *)&oaddr, sizeof(oaddr)));
    assert(!setenv("WAYLAND_DISPLAY", other, 1));
    assert(!eom_wayland_enable());
    assert(!strcmp(eom_wayland_socket(), "/dev/wayland/wayland-7"));
    close(ofd);
    unlink(other);
    close(wfd);
    unlink(wlsock);
    rmdir(cwdir);
  }
  close(xfd);
  unlink(x11socket);
  rmdir(x11dir);
  int fd = open(src, O_RDONLY);
  assert(fd >= 0);
  assert(!eom_path_map(root, NULL, fd, "..", 1, out, sizeof(out)) && !strcmp(out, root));
  close(fd);
  assert(eom_path_map(root, NULL, -100, "/mnt/child", 1, out, 2) == -1 && errno == ENAMETOOLONG);
  /* --block is an explicit, narrow allow-list; malformed lists do not
   * partially widen the policy. */
  assert(!eom_block_allowed("sda"));
  assert(!eom_block_add("sdb"));
  assert(eom_block_allowed("sdb"));
  assert(eom_block_allowed("sdb1"));
  assert(eom_block_allowed("sdb15"));
  assert(!eom_block_allowed("sdb16"));
  assert(!eom_block_allowed("sdc"));
  assert(eom_block_add("sdc,../../etc") == -1 && errno == EINVAL);
  assert(!eom_block_allowed("sdc"));
  assert(!eom_block_add("none"));
  assert(!eom_block_allowed("sdb"));
  assert(!eom_block_add("/dev/sda,sdc2"));
  assert(eom_block_allowed("sda") && eom_block_allowed("sda1"));
  assert(eom_block_allowed("sdc2") && !eom_block_allowed("sdb"));
  assert(eom_block_add("sda0") == -1 && errno == EINVAL);
  assert(eom_block_add("sda16") == -1 && errno == EINVAL);
  assert(!eom_block_add("none"));
  /* --chroot-hard: parsing de modos e recusa sem root */
  assert(eom_hard_mode() == EOM_HARD_NONE);
  assert(!eom_hard_mode_set("one-shot") && eom_hard_mode() == EOM_HARD_ONESHOT);
  assert(!strcmp(eom_hard_mode_name(), "one-shot"));
  assert(!eom_hard_mode_set("userland") && eom_hard_mode() == EOM_HARD_USERLAND);
  assert(!eom_hard_mode_set("macos") && eom_hard_mode() == EOM_HARD_MACOS);
  assert(eom_hard_mode_set("bogus") == -1 && errno == EINVAL);
  assert(!eom_hard_mode_set("none") && eom_hard_mode() == EOM_HARD_NONE);
  if (geteuid() != 0) {
    assert(eom_hard_prepare(root, EOM_HARD_ONESHOT) == -1 && errno == EPERM);
    assert(!eom_hard_entered());
    errno = 0;
    assert(eom_hard_enter(root) == -1 && errno == EPERM);
    assert(!eom_hard_entered());
  }
  /* chroot aninhado: entrar num bind vira a nova raiz e rebaseia os binds
   * que vivem abaixo dela. O que fica fora deixa de resolver; mascaras de
   * servico (/dev, /tmp) continuam valendo. */
  {
    const char *nroot = eom_chroot_enter(src, "/mnt");
    assert(nroot && !strcmp(nroot, src));
    assert(!eom_path_map(src, NULL, -100, "/deep", 1, out, sizeof(out)) &&
           !strcmp(out, nested));
    assert(!eom_path_map(src, NULL, -100, "/eom-paths-bind/probe", 1, out, sizeof(out)) &&
           !strcmp(out, probe));
    assert(!eom_path_map(src, NULL, -100, "/dev/x11/X11:0", 1, out, sizeof(out)) &&
           !strcmp(out, x11socket));
    /* O bind em /mnt foi consumido pela nova raiz: /mnt volta a ser um
     * diretorio comum dentro dela, sem a sombra do bind antigo. */
    assert(!eom_path_map(src, NULL, -100, "/mnt", 1, out, sizeof(out)));
    {
      char expect[EOM_PATH_CAP];
      snprintf(expect, sizeof(expect), "%s/mnt", src);
      assert(!strcmp(out, expect));
    }
    /* Segundo nivel: a raiz agora e o antigo /mnt/deep. */
    const char *nroot2 = eom_chroot_enter(nested, "/deep");
    assert(nroot2 && !strcmp(nroot2, nested));
    assert(eom_bind_count() == 0);
    errno = 0;
    assert(eom_path_map(nested, NULL, -100, "/eom-paths-bind/probe", 1, out, sizeof(out)) == -1);
    /* chroot("/") e idempotente. */
    const char *same = eom_chroot_enter(nested, "/");
    assert(same && !strcmp(same, nested));
  }
  unlink(probe);
  unlink(link);
  rmdir(mount);
  rmdir(root);
  rmdir(src);
  rmdir(nested);
  rmdir(base);
  free(base);
  puts("guest path and bind regression tests passed");
  return 0;
}
