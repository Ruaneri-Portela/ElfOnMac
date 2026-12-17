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
| `--chroot-hard MODE` | Isolation mode: `one-shot` (no chroot), `userland` (emulated chroot inside the process) or `macos` (native macOS `chroot(2)`, requires root) |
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

`--chroot-hard MODE` selects how the guest filesystem is presented. `one-shot` runs without any chroot (host paths, no `--root`); `userland` is the emulated chroot inside the process (the normal `--root` path translation); `macos` uses the real macOS `chroot(2)` (requires root and `--root`, and cannot be combined with `--bind`). In `macos` mode the target may be a native Mach-O command instead of an ELF: it is `execv`ed inside the root (default `/bin/sh`).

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

The runtime probe considers standard library directories, `LD_LIBRARY_PATH` and RPATH/RUNPATH with `$ORIGIN`; unknown tokens and loader-cache-only paths are not fully modeled. Prefer a matching Linux interpreter/libc for broader support. See [ELF internals](../src/lib/core/elf/README.md).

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
| **Guest behaviour** | |
| `ELFONMAC_LIB_PATH` | Linux shim directory (default /tmp/elfonmac_lib) |
| `ELFONMAC_LIBC_STUB=1` or `0` | Force or disable fallback |
| `ELFONMAC_GUEST_PAGE_SIZE` | Guest-reported power-of-two page size, 4096-65536; does not change host alignment |
| `EOM_HWCAP` | HWCAP value reported to the guest |
| `EOM_LINUX_PERSONALITY` | Linux personality (8 = armv8l) |
| `EOM_GUEST_IOPRIO` | Virtual ioprio of the guest process |
| `EOM_GUEST_NO_NEW_PRIVS` | Virtual no_new_privs state |
| `EOM_TMP_DIR` | Guest temp directory shared across execs |
| `EOM_NATIVE_HELPERS=1` | Opt into legacy host dump/traceroute helpers outside root/binds |
| `EOM_INPROC_EXEC=1` | Force in-process exec |
| `EOM_NO_INPROC_EXEC=1` | Disable in-process exec (it is the default inside chroots) |
| `EOM_BLOCK_SIGCHLD=1` | Strict POSIX SIGCHLD mask semantics |
| `EOM_NO_SIGALTSTACK=1` | Do not expose the guest alternate signal stack |
| `EOM_SYS_LAZY=1` | Materialize `/sys` lazily |
| `EOM_DEMAND_STACK=1` | Demand-grown guest stacks |
| `EOM_JIT_WRITE_OPEN=1` | Keep the JIT region writable |
| `ELFONMAC_NOBRK=1` | Disable heap growth via brk |
| `ELFONMAC_FIXADDR` | Force the guest image base |
| `ELFONMAC_DIRECT_PATCH=1` | Patch svc sites in place |
| `ELFONMAC_NO_IMM=1` | Skip absolute-address fixups |
| `ELFONMAC_IMM_ADDRS` | Extra absolute-address sites |
| `EOM_SCAN_DATA_ALL=1` | Scan all data segments for pointer fixups |
| **Limits and supervision** | |
| `EOM_MAX_FORKS` | 32 lifetime tokens; 0-256 |
| `EOM_MAX_THREADS` | 64 lifetime tokens; 0-1024 |
| `EOM_CPU_SECONDS` | Per-process CPU ceiling |
| `EOM_WALLCLOCK_LIMIT` | Wall-clock limit in seconds |
| `EOM_NICE` | Niceness applied to guest processes |
| `EOM_PROGRESS_REPORT` | Periodic diagnostic interval in seconds |
| `EOM_SUPERVISED` | Internal: running under the supervisor |
| `EOM_SESSION_FD` | Internal: shared session descriptor |
| **Logs and diagnostics** | |
| `ELFONMAC_VERBOSE=1` | Loader/JIT progress and unmapped calls |
| `ELFONMAC_DEBUG=1` | Syscall and subsystem traces |
| `ELFONMAC_ALLDBG=1` | All debug flags |
| `ELFONMAC_DYNDBG=1` | Dynamic-loader traces |
| `ELFONMAC_FIXDBG=1` | Address fixup traces |
| `ELFONMAC_IMMDBG=1` | Immediate fixup traces |
| `ELFONMAC_RELDBG=1` | Relocation traces |
| `ELFONMAC_NETDBG=1` | Network traces |
| `ELFONMAC_GLTEST=1` | OpenGL test clear |
| `LFS_DEBUG=1` | Virtual filesystem traces |
| `EOM_DEBUG_SYS=1` | Syscall table traces |
| `EOM_DEBUG_EXEC=1` | Trace clone/execve/pipe2/dispatch |
| `EOM_DEBUG_ABORT=1` | Trace the guest abort() path |
| `EOM_DEBUG_MMAP=1` | Trace execution and mappings |
| `EOM_DEBUG_REPAIR=1` | Pointer-repair traces |
| `EOM_DEBUG_SYMS=1` | ELF symbol-table traces |
| `EOM_DEBUG_X18=1` | x18 stub traces |
| `EOM_DEBUG_CC1SLOT=1` | cc1 stack-slot traces |
| `EOM_DEMAND_DEBUG=1` | Demand-paging traces |
| `EOM_JITDBG=1` | JIT slot traces |
| `EOM_FUTEX_DEBUG=1` | Futex waiter/wake traces |
| `EOM_TRACE_SYSCALL=1` | Trace every guest syscall |
| `EOM_TRACE_ALLOC=1` | Trace guest allocations |
| `EOM_SPIN_DUMP=N` | Dump spinning registers after N seconds |
| `EOM_CRASH_FULL=1` | Full register dump on crash |
| `EOM_CRASH_KEEP_SEGV=1` | Keep the loader handler for SEGV/BUS/ILL |
| **Stability overrides (diagnostics)** | |
| `EOM_NO_PTR_RECOVER=1` | Disable crash-handler pointer recovery |
| `EOM_NO_PTR_BOUND_FIXUP=1` | Disable bounded image-pointer fixup |
| `EOM_NO_TP_RECOVER=1` | Disable junk-TP recovery |
| `EOM_NO_BRIDGE=1` | Disable guest signal bridge |
| `EOM_NO_ETEXEC_FIXUP=1` | Disable ET_EXEC relocation fixups |
| `EOM_PC_STREAK_CAP=N` | Cap of repeated faults at one PC |
| `EOM_NO_X18_STUB=1` | Disable the x18 resume stub |
| `EOM_NO_THREADS=1` | Make guest thread creation fail with EAGAIN |
| `EOM_IGNORE_SIGCHLD=1` | Install SIG_IGN for SIGCHLD |
| **JIT / x18** | |
| `EOM_X18_REWRITE=1` | Enable the legacy x18 register rewriter |
| `EOM_X18_SHADOW=0` | Disable x18 shadow trampolines |
| `EOM_X18_REWRITE_LIBS=1` | Apply the rewriter to libraries |
| `EOM_X18_REWRITE_DEBUG=1` | Rewriter traces |
| `EOM_X18_NO_CACHE=1` | Disable the rewriter patch-list cache |
| **Advanced layout/debug tools** | |
| `EOM_FIXED_LAYOUT=1` | Deterministic guest address layout |
| `EOM_GUARD_SEM=1` | Guard the sem_t field page (with SEM_ADDR) |
| `EOM_GUARD_SEM_ADDR` | Absolute address of the guarded field |
| `EOM_GUARD_UCTX=1` | Guard ucontext pages during handlers |
| `EOM_HW_WATCH_ADDR` | Arm a hardware write watchpoint from start |
| `EOM_HW_WATCH_TPOFF` | Arm it at TP+OFF (signed) at thread init |
| `EOM_HW_WATCH=1` | Arm it at the scanned field address |
| `EOM_HW_WATCH_ABS` | Arm a watchpoint at image offset OFF |
| `EOM_HW_WATCH_EXTRA` | Second watchpoint slot (x86-64 only) |
| `EOM_LOCK_REPAIR=1` | Release impossible INT_MIN lock state |
| `EOM_COND_POLL_MS=N` | Condvar waits return a spurious wakeup after N ms |
| `EOM_RESUME_CLOBBER_X16=1` | Resume signals sacrificing x16 |
| `EOM_SKIP_HANDLER=1` | Skip running guest signal handlers |
| `EOM_SKIP_FUTEX_WAKE=1` | Ignore futex wake calls |
| `EOM_ALLOC_CHECK=1` | Allocation canaries |

Standard variables inherit the host value: `HOME`, `TMPDIR`, `DISPLAY`, `LD_LIBRARY_PATH`, `LD_BIND_NOW`, `POSIXLY_CORRECT`.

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

With XQuartz running, build the experimental x86-64 guest shims with `ZIG=/path/to/zig sh src/lib/bind/build.sh`. The default shim output is `/tmp/elfonmac_lib`. See [Testing](TESTING.md) for guest scripts and [Compatibility](COMPATIBILITY.md) for limitations.
