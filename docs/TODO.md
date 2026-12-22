# TODO

Open work in this tree. [Compatibility](COMPATIBILITY.md) remains the canonical
support matrix; this page only tracks actionable follow-ups. Keep both language
versions in sync.

## Chroot path masking

- [x] `/proc/mounts` and `mountinfo`: root and binds report `/dev/eom`.
- [x] `/proc/<pid>/maps` and `smaps`: paths are rebased on the guest root;
      anything outside becomes `/dev/eom`.
- [x] `/proc/<pid>/{cwd,root,exe,fd,cmdline,environ}` follow the guest view.
- [x] `/dev/eom` is the launcher executable (hardlink) and can be exec'd.
- [x] The macOS environment is not forwarded into a chroot guest.
- [x] Nested launch through `/dev/eom` inherits root, binds and credentials:
      `/dev/eom /bin/sh` runs the rootfs shell, never the macOS one.
- [ ] Re-check forwarded services with XQuartz running (`--x11`):
      `DISPLAY`, `XAUTHORITY` and `/dev/x11` entries.
- [ ] Validate `--chroot-hard macos` and `sudo --no-root` on a real chroot
      (`SUDO_UID`/`SUDO_GID` forwarding); both need root.
- [ ] Audit the remaining kernel surfaces for host paths (`/proc/net/*`,
      netlink, `SO_PEERCRED`, `SCM_CREDENTIALS`) with services enabled.

## `--no-root`

- [x] Forward uid/gid/groups, passwd/group names, `/proc` status, file
      ownership, siginfo `si_uid`, SysV shm and BPF helpers.
- [x] Survive in-process and real exec; the HVF backend accepts the option.
- [ ] `bb_functional.py` rooted expectations for `whoami`/`groups` predate the
      virtual-credential layer (they already failed before `--no-root`).
- [ ] HVF `getgroups` is still unsupported.

## Firefox

- [x] Environment set by the guest survives exec into child processes.
- [x] Fork child no longer touches shared registry locks before returning.
- [ ] Headless startup still spins after the content process launches
      (`about:blank` never finishes); the fork-server exec-info handshake
      fails intermittently.
- [ ] Guest VA-API test cannot open the render node (`renderDeviceFD`).

## Documentation

- [x] `USAGE`, `TESTING` and `X11_PULSEAUDIO` updated in EN/PT-BR.
- [x] `tests/no_root_identity_smoke.py` covers identity forwarding and host
      path hiding.
- [ ] Keep `bb_functional.py` expectations aligned with the sanitized chroot
      environment (`PATH`, `USER`, `HOME`).
