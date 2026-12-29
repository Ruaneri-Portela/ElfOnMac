# TODO

Open work in this tree. [Compatibility](COMPATIBILITY.md) remains the canonical
support matrix; this page only tracks actionable follow-ups. Keep both language
versions in sync.

## Engine parity

Reference: [Engines](ENGINES.md).

- [ ] Validate Unicorn i386/PPC32/PPC64 and FEX i386/x86-64 on applicable hosts.
- [ ] Integrate static EOM paths with guest VM, VFS, rootfs, structure ABI and dynamic linking.
- [ ] Implement MOM PPC32/PPC64 relocations, dyld and thunks, including endianness, TLS and Mach IPC.
- [ ] Cover real PPC apps, frameworks and graphics with acceptance tests.
- [ ] Expand PPC64 addressing beyond the bounded window; exercise ELFv1/ELFv2 and CPU state.


## Chroot path masking

- [x] `/proc/mounts` and `mountinfo`: root and binds report `/dev/eom`.
- [x] `/proc/<pid>/maps` and `smaps`: paths are rebased on the guest root;
      anything outside becomes `/dev/eom`.
- [x] `/proc/<pid>/{cwd,root,exe,fd,cmdline,environ}` follow the guest view.
- [x] `/dev/eom` is the launcher executable (hardlink) and can be exec'd.
- [x] The macOS environment is not forwarded into a chroot guest.
- [x] Nested launch through `/dev/eom` inherits root, binds and credentials:
      `/dev/eom /bin/sh` runs the rootfs shell, never the macOS one.
- [x] Re-check forwarded services with XQuartz running (`--x11`):
      `DISPLAY`, `XAUTHORITY`, `/dev/x11` entries, and a guest display
      connection pass `tests/x11_forwarding_smoke.py`.
- [ ] Validate `--chroot-hard macos` and `sudo --no-root` on a real chroot
      (`SUDO_UID`/`SUDO_GID` forwarding); both need root. The privileged
      test now checks both paths.
- [x] Audit the remaining kernel surfaces for host paths (`/proc/net/*`,
      netlink, `SO_PEERCRED`, `SCM_CREDENTIALS`) with services enabled.
      `/proc/net` views are synthesized, interface and route data follow the
      network allowlist, and peer credentials use virtual guest uid/gid;
      guest filesystem, network-policy, and XQuartz smoke tests pass.

## `--no-root`

- [x] Forward uid/gid/groups, passwd/group names, `/proc` status, file
      ownership, siginfo `si_uid`, SysV shm and BPF helpers.
- [x] Survive in-process and real exec; the HVF backend accepts the option.
- [x] `bb_functional.py` rooted expectations for `whoami`/`groups`, `PATH`,
      `USER`, and `HOME` match the virtual-credential and sanitized chroot
      environment.
- [x] HVF `getgroups` dispatch is implemented and covered by `hvf_smoke.py`.

## Firefox

- [x] Environment set by the guest survives exec into child processes.
- [x] Fork child no longer touches shared registry locks before returning.
- [ ] Headless startup still fails after the content process launches. The
      Alpine guest reproduces `ForkServer: SubprocessExecInfo receive error`
      and a child SIGSEGV in `libxul`; forcing in-process exec avoids that
      message but does not produce a screenshot.
- [ ] Guest VA-API test cannot open the render node (`renderDeviceFD`).
      This host has no `/dev/dri` render node, so hardware validation remains
      unavailable.

## Documentation

- [x] `USAGE`, `TESTING` and `X11_PULSEAUDIO` updated in EN/PT-BR.
- [x] `tests/no_root_identity_smoke.py` covers identity forwarding, nested
      exec, internal environment filtering, and host-path hiding; it is part
      of CTest.
- [x] `bb_functional.py` expectations match the sanitized chroot environment
      (`PATH`, `USER`, `HOME`).
