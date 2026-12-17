# Build and usage

**English** · [Português (BR)](USAGE.pt-BR.md) · [Documentation](README.md)

## Requirements and build

The launcher requires macOS with Xcode Command Line Tools, CMake 3.16+, real X11 headers/library and the OpenGL framework. Install `libx11` and `xorgproto` using Homebrew (or the corresponding MacPorts packages); Intel also needs Capstone. Python 3 is needed for supervision and integration tests. XQuartz is needed to display the experimental X11/GL guests. Use Zig and the relevant Linux cross tools for optional guest fixtures.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
```

Use `-DCMAKE_OSX_ARCHITECTURES=arm64` or `x86_64` for a single target, and run it on the corresponding Mac. Universal builds are not supported. For non-default dependency prefixes, pass `-DCMAKE_PREFIX_PATH="$(brew --prefix)"`. If detection fails, explicitly set `X11_INCLUDE_DIR`, `X11_LIBRARY`, `X11_PROTO_INCLUDE_DIR` and on Intel `CAPSTONE_INCLUDE_DIR` / `CAPSTONE_LIBRARY`. The build rejects the incomplete Tk.framework X11 stub.

The build retains the `@loader_path/lib` scheme. `scripts/bundle.sh` is a legacy Intel/MacPorts packaging helper; inspect the resulting dylib dependencies using `otool -L` before distributing. It is not a verified generic Homebrew/Apple Silicon bundle builder.

## Launch interface

```text
ElfOnMac [--root DIR] [--bind HOST:GUEST]... [--net IFACE[,IFACE...]]
         [--block DEV[,DEV...]] [--chroot-hard MODE] [--tmp DIR]
         [--libc-stub | --no-libc-stub] [--] ELF [args...]
```

| Option | Behaviour |
| --- | --- |
| `--root DIR`, `--chroot DIR` | Translate paths relative to a guest root directory |
| `--bind HOST:GUEST`, `--bind=HOST:GUEST` | Repeatable directory mapping into an absolute guest path |
| `--bind /absolute/path` | Map the same path in host and guest |
| `--net IFACE[,IFACE...]` | Expose only these host interfaces (`all`, `none`; repeatable). Default inside `--root`: none; outside: all |
| `--block DEV[,DEV...]` | Expose only these block devices in the guest `/dev` (`all`, `none`; repeatable). Default inside `--root`: none |
| `--chroot-hard MODE` | Use a real macOS `chroot(2)` (requires root): `one-shot`, `userland` or `macos` |
| `--tmp DIR`, `--tmp_path DIR` | Force the guest `/tmp` directory (created if needed); also applies inside `--root` |
| `--libc-stub` / `--no-libc-stub` | Force / disable the automatic fallback bridge |
| `-h`, `--help` | Print the full option and environment summary |
| `-V`, `--version` | Print the version and target architecture |
| `--` | End loader option parsing |

Value options also accept the `--option=value` form.

`--exec` is an internal re-entry protocol used by guest `execve`, not the public launch interface. Without root/binds, an initial non-ELF target can be passed to Darwin `execv`; guest exec does not use this native fallback. Guest exec resolves bounded shebang chains (one optional argument per interpreter) and carries argv/envp, root and binds. Initial entry expects ELF, not a general script runner.

## Network

Inside `--root`, no host interface is exposed unless `--net` is given; without a root all interfaces remain visible as before. `--net en4` (or a comma-separated list, or repeated options) exposes only the selected interfaces to `/proc/net/dev`, `/proc/net/route`, `/sys/class/net` and the emulated netlink/ioctl calls, including their MAC addresses and traffic counters. `--net all` exposes everything and `--net none` exposes nothing. Loopback uses the Linux name `lo` (`--net lo`).

The same list limits IP socket access: with no interface allowed, IPv4/IPv6 `socket()` fails with `EACCES`; with exactly one interface, sockets are pinned to it with `IP_BOUND_IF`/`IPV6_BOUND_IF`; with several, `bind` of a specific address and `connect`/`sendto` are checked against the address or route interface. Wildcard listeners with several interfaces are not confined to the set; use a single interface for full confinement. `SO_BINDTODEVICE` is translated to the same mechanism and rejected for interfaces outside the list. AF_UNIX sockets are unaffected. This is a guest-visible policy, not a security boundary against the guest process, which still runs with host permissions.

## Block devices

Inside `--root`, `/dev` contains no disk nodes by default. `--block all` exposes every host disk and partition as `sd*`; `--block sdb` (or a comma-separated list, or repeated options) exposes only the named devices, and naming a disk also exposes its partitions. The same filtered list feeds `/proc/partitions`, `/sys/block` and `/sys/class/block`, so `lsblk` and `blkid` only see what was allowed. `/dev/pts` is kept empty: pty slaves are resolved on demand by the pty hooks.

## Native chroot (chroot-hard)

`--chroot-hard MODE` calls the real macOS `chroot(2)` on `--root` instead of emulating paths (requires root). Modes: `one-shot` runs a single ELF command with the rootfs's own `/dev`, `/proc` and `/tmp`; `userland` additionally sets up the emulated Linux environment (device nodes, `/proc`, `/sys`, private `/tmp`) inside the root before running the ELF; `macos` does not load an ELF at all - it `execv`s a native Mach-O command (default `/bin/sh`) inside the root, which is useful to enter a macOS userland chroot. `--bind` cannot be combined with a hard chroot.

## Root filesystem and libc

Use a rootfs built for the host ISA. Bind sources must be real directories; guest destination parents must exist. Nested mappings use the longest prefix; symlinks and parent traversal are resolved in the guest namespace. Binds are read/write and use the host user's permissions. Initial launch can retain an existing host ELF path when a mapped target is missing. Do not treat root/bind handling as a filesystem security boundary.

```sh
mkdir -p "$HOME/elfonmac-share" ./rootfs/mnt
python3 scripts/supervise.py --wall-seconds 30 -- \
  ./build/ElfOnMac --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox ls /mnt/shared

python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/ElfOnMac --libc-stub ./program.elf
```

The runtime probe considers standard library directories, `LD_LIBRARY_PATH` and RPATH/RUNPATH with `$ORIGIN`; unknown tokens and loader-cache-only paths are not fully modeled. Prefer a matching Linux interpreter/libc for broader support. See [ELF internals](../elf/README.md).

## Chroot isolation

Without `--root` the guest runs as a normal macOS process: it sees the host `/dev`, `/tmp`, mount table, process list and network interfaces. `/proc` and `/sys` are still synthesized for Linux binaries, and `--tmp`/`--net` can override defaults explicitly.

With `--root DIR` the guest is confined to `DIR` plus the declared binds:

- **Paths**: absolute guest paths resolve under `DIR`; binds win by longest prefix; `/Users/<user>` is translated to `/home/<user>` (and `HOME` is rewritten accordingly).
- **/dev**: a synthetic directory (stable per root, under `/tmp/eom.dev.<hash>`) exposes host devices under Linux names: `null`, `zero`, `full`, `random`, `urandom`, `tty`, `console`, `ptmx`, `pts/N` (mapped to `ttysNNN`), `stdin`/`stdout`/`stderr`, and `sd[a-z][N]` aliases for `/dev/disk*`. The rootfs `/dev` contents are not shown.
- **/tmp**: the rootfs `DIR/tmp` by default; `--tmp DIR2` forces `DIR2` instead (also in non-chroot runs).
- **Mounts**: `/proc/mounts`, `/proc/self/mounts` and `/proc/<pid>/mountinfo` list only `/dev/root /` plus the binds, never the host mount table.
- **Processes**: `/proc` lists only the guest session processes (plus the virtual pid 1), and `/proc/<pid>` for host processes is not materialized.
- **Blocks**: `/proc/partitions` and `/sys/block` are derived from the mapped `/dev` (`sd*`), not from host disks.
- **Credentials**: `/proc` status files report uid/gid 0 (root); `id`, `setuid` and friends use the virtual credential layer.
- **Network**: governed by `--net` (default: none inside `--root`).

This emulation is a convenience layer, not a security boundary: binds and the host user's permissions still apply.

## Environment and diagnostics

Boolean debug switches are commonly checked by presence; unset them to disable. Do not assume that setting a switch to zero disables it.

| Setting | Purpose |
| --- | --- |
| `ELFONMAC_VERBOSE=1` | Loader/JIT progress and unmapped calls |
| `ELFONMAC_DEBUG=1` | Syscall and subsystem traces |
| `ELFONMAC_LIB_PATH` | Linux shim directory (default /tmp/elfonmac_lib) |
| `ELFONMAC_LIBC_STUB=1` or `0` | Force or disable fallback |
| `ELFONMAC_GUEST_PAGE_SIZE` | Guest-reported power-of-two page size, 4096–65536; does not change host alignment |
| `EOM_NO_PTR_RECOVER=1`, `EOM_NO_TP_RECOVER=1` | Disable respective fault recovery paths for diagnosis |
| `EOM_NO_BRIDGE=1` | Disable guest signal bridge for diagnosis |
| `EOM_DEBUG_EXEC=1`, `EOM_DEBUG_MMAP=1` | Trace execution and mappings |
| `EOM_PROGRESS_REPORT` | Periodic diagnostic interval in seconds |
| `EOM_NATIVE_HELPERS=1` | Opt into legacy host dump/traceroute helpers outside root/binds |
| `EOM_EXPERIMENTAL_INTEL_THREADS=1` | Opt into unvalidated Intel guest threading |

`EOM_SESSION_FD`, `EOM_CRED_STATE`, `EOM_TMP_DIR` and `EOM_SUPERVISED` are internal controls, not user configuration. The exec adapter reserves `EOM_*`, `ELFONMAC_*` and `DYLD_*` from guest-supplied envp overrides. This is not a security boundary.

## Resource limits and safe testing

| Limit | Default / range |
| --- | --- |
| Dynamic guest VM per process | 1 GiB total / 512 MiB per mapping |
| Main/interpreter/shim image | 256 MiB max; ARM64 main arena may be smaller |
| Fallback libc heap | 256 MiB total / 128 MiB per allocation |
| ARM64 JIT allocation | 64 MiB cumulative |
| `EOM_MAX_FORKS` | 32 lifetime tokens; 0–256 |
| `EOM_MAX_THREADS` | 64 lifetime tokens; 0–1024 |
| `EOM_CPU_SECONDS` | 120 CPU seconds per process; 0 retains host limit, max 86400 |
| `EOM_NICE` | 5; 0–19, never raises existing priority |
| `EOM_WALLCLOCK_LIMIT` | Optional per-loader-entry watchdog, 1–86400 seconds |

Fork/thread tokens are cumulative across the session and survive loader re-entry. Dynamic VM and libc allocation budgets are per process, not aggregate machine limits. Destructive mapping hooks check guest-owned ranges; native instructions are not constrained by these checks.

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 \
  --cpu-seconds 90 -- ./build/ElfOnMac ./program.elf
```

The optional supervisor creates a new process group, samples RSS/CPU and terminates the group on timeout, limit breach, interruption or leader exit. Shared pages may be counted multiple times; brief children may escape CPU sampling. Supervised guest group/session changes are restricted; interactive job control is not complete. It is not a sandbox, a hard memory cap or a guarantee against host failure. Always bound guest tests, and do not run untrusted ELFs or host-resource stress workloads.

## Graphics

With XQuartz running, build the experimental x86-64 guest shims with `ZIG=/path/to/zig sh modules/build.sh`. The default shim output is `/tmp/elfonmac_lib`. See [Testing](TESTING.md) for guest scripts and [Compatibility](COMPATIBILITY.md) for limitations.
