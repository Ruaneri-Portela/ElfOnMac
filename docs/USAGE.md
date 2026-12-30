# Build and usage

**English** · [Português (BR)](USAGE.pt-BR.md) · [Documentation](README.md)

## Requirements and build

The launcher requires macOS with Xcode Command Line Tools, CMake 3.16+, real X11 headers/library and the OpenGL framework. Install `libx11` and `xorgproto` using Homebrew (or the corresponding MacPorts packages); Intel also needs Capstone. Python 3 is needed for supervision and integration tests. XQuartz is needed to display the experimental X11/GL guests. Use Zig and the relevant Linux cross tools for optional guest fixtures.

```sh
cmake --preset arm64 && cmake --build --preset arm64   # build/     (native)
cmake --preset x64   && cmake --build --preset x64     # build-x64/ (x86_64)
```

`CMakePresets.json` standardizes the two local builds (`cmake --preset` needs CMake 3.19+); plain `cmake -S . -B <dir>` still works. Other CMake switches: `-DEOM_ENABLE_HVF=OFF` (disable the experimental HVF runner), `-DEOM_PORTABLE_TESTS_ONLY=ON` (host-only regressions) and `-DEOM_TEST_SANITIZERS=ON` (ASan/UBSan for the portable tests).

To assemble the universal app bundle in `dist/ElfOnDarwin.app`, build both presets and merge them:

```sh
scripts/universal-bundle.sh
```

The script reads `build/` (arm64) and `build-x64/` (x86_64) by default - override with `EOM_ARM64_BUILD_DIR`/`EOM_X86_64_BUILD_DIR` - builds the guest modules when needed, copies them per ISA to `Contents/MacOS/modules/<isa>/{gpu,va,libc}`, merges the launchers and each bundled dylib with `lipo`, rewrites install names to `@loader_path`, and ad-hoc signs the result with the launcher entitlements. A dylib needed by both slices becomes universal; one needed by a single slice (Capstone is arm64-only here) stays thin, which is valid inside a universal app. Missing slices are looked up in `EOM_UNIVERSAL_LIB_DIRS` (default `/opt/X11/lib /opt/local/lib /opt/homebrew/lib /usr/local/lib`).

Each build directory must contain `eom`; `lib/*.dylib` dependencies are taken from the build directories or the fallback dirs. Validate the resulting bundle on both hosts before distribution. The build rejects the incomplete Tk.framework X11 stub.

The build retains the `@loader_path/lib` scheme. `scripts/bundle.sh` is a legacy Intel/MacPorts packaging helper; inspect the resulting dylib dependencies using `otool -L` before distributing.

## Launch interface

```text
eom [--root DIR] [--no-root] [--bind HOST:GUEST]... [--x11[=MODE]] [--pulseaudio] [--wayland] [--gpu] [--vaapi] [--sensors]
         [--usb] [--gamepad] [--serial]
         [--net IFACE[,IFACE...]] [--block DEV[,DEV...]]
         [--backend native|fex|rosetta|hvf]
         [--no-rosetta]
         [--chroot-hard MODE] [--tmp DIR]
         [--libc-stub | --no-libc-stub] [--] ELF [args...]
```

| Option | Behaviour |
| --- | --- |
| `--root DIR`, `--chroot DIR` | Translate paths relative to a guest root directory |
| `--no-root` | Forward the invoking user's uid/gid/groups to the guest instead of presenting `--root` as uid/gid 0 |
| `--bind HOST:GUEST`, `--bind=HOST:GUEST` | Repeatable directory mapping into an absolute guest path |
| `--bind /absolute/path` | Map the same path in host and guest |
| `--x11[=MODE]` | Verify and forward X11. `MODE` is `xquartz` (default: the host display named by `DISPLAY`), `auto` (prefer the shared `eomxserver` when available) or `embedded` (start or reuse the shared `eomxserver`). Sockets and `XAUTHORITY` are exposed inside `--root`; aborts before the guest starts if the display is unusable. Graphical apps default to the host GPU shims (Apple CGL OpenGL and Vulkan over MoltenVK/KosmicKrisp) when they are available; `EOM_NO_GPU=1` keeps the guest Mesa stack |
| `--pulseaudio` | Verify the PulseAudio server (Unix socket from `PULSE_SERVER`, `PULSE_RUNTIME_PATH` or `XDG_RUNTIME_DIR`) with `PULSE_COOKIE`, mask it at `/dev/pulseaudio/native` with the cookie and client config and forward them; aborts before the guest starts if the server is unreachable |
| `--wayland` | Find a running Wayland compositor (Cocoa-Way by default), mask its socket at `/dev/wayland/<name>` and set an absolute guest `WAYLAND_DISPLAY` (also selects SDL's Wayland driver when `SDL_VIDEODRIVER` is unset); aborts before the guest starts if no socket is found |
| `--gpu` | Bind the guest GPU shims at `/run/eom/gl`, enable host GPU OpenGL/OpenCL and expose Vulkan/MoltenVK and OpenAL when present. Uses `ELFONMAC_LIB_PATH` or `modules/gpu` beside the launcher. Implied by `--x11` unless `EOM_NO_GPU=1`; `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` select a specific Vulkan ICD (MoltenVK or KosmicKrisp) |
| `--vaapi` | Bind the VA-API shims at `/run/eom/vaapi` and configure libva to load the VideoToolbox driver. Uses `modules/va` beside the launcher or `ELFONMAC_VAAPI_LIB_PATH` |
| `--sensors` | Expose host sensors in the guest `/sys`: the battery under `/sys/class/power_supply` and AppleSMC temperatures/fans as `/sys/class/hwmon/hwmon0` (`applesmc`). Off by default; without it neither tree is generated |
| `--usb` | Enumerate host USB devices in `/dev/bus/usb` and `/sys/bus/usb/devices`; expose usbdevfs control/bulk/interrupt/isochronous transfers and URBs through IOKit. Device capture/seize can fail if macOS or another process owns the device |
| `--gamepad` | Expose matched host HID game controllers as Linux `/dev/input/eventN` devices and a `/dev/input/jsN` joydev interface with axes scaled to signed 16-bit values. Also enables `--usb`; full legacy calibration/capability mapping and physical-device validation are incomplete |
| `--serial` | Map recognized host `/dev/cu.*` USB/serial/modem ports to `/dev/ttyUSBn` or `/dev/ttyACMn`, and include those virtual nodes when listing guest `/dev`. Enumeration is a startup snapshot and matches common USB/serial naming patterns |
| `--net IFACE[,IFACE...]` | Expose only these host interfaces (`all`, `none`; repeatable). Default inside `--root`: none; outside: all |
| `--block DEV[,DEV...]` | Expose only these block devices in the guest `/dev` (`all`, `none`; repeatable). Default inside `--root`: none |
| `--backend native\|fex\|unicorn\|rosetta\|hvf` | Select the execution engine. `unicorn` selects the experimental static i386/PPC route; see [Engines](ENGINES.md). `native` is the default and keeps automatic routing; `fex` selects FEXCore for x86-64 ELF64 guests on Apple Silicon (`EOM_FEXCORE_PATH` may point to `libeomfex.dylib`); `rosetta` forces the x86-64 slice of the same universal launcher through macOS Rosetta. `hvf` selects the experimental ARM64 Hypervisor.framework runner and accepts only `--root`/`--chroot` |
| `--no-rosetta` | Disable automatic x86-64 guest routing on Apple Silicon; it conflicts with explicit `--backend=rosetta`. Automatic routing requires the x86-64 slice in the universal launcher and an available Rosetta installation |
| `--chroot-hard MODE` | Isolation mode: `one-shot` (no chroot), `userland` (emulated chroot inside the process) or `macos` (native macOS `chroot(2)`, requires root) |
| `--tmp DIR`, `--tmp_path DIR` | Force the guest `/tmp` directory (created if needed); also applies inside `--root` |
| `--libc-stub` / `--no-libc-stub` | Force / disable the automatic fallback bridge |
| `-h`, `--help` | Print the full option and environment summary |
| `-V`, `--version` | Print the version and target architecture |
| `--` | End loader option parsing |

Value options also accept the `--option=value` form.

FEX is experimental; historical x86-64 BusyBox checks do not establish Steam support. New static i386 FEX and i386/PPC32/PPC64 Unicorn routes are described in [Engines](ENGINES.md), including host SDK setup and limitations. Dynamic ELF32 and Steam Runtime/container behavior remain unsupported. Rosetta
translates the macOS x86-64 ElfOnMac process; it does not run Linux ELF files
directly.

On Apple Silicon, enable the optional adapter during configuration:

```sh
cmake -S . -B build \
  -DMOM_FEXCORE_ROOT=/path/to/FEX-darwin \
  -DMOM_FEXCORE_BUILD=/path/to/FEX-build
cmake --build build --target eom_cli eomfex
./build/eom --backend=fex --root ./assets/eom-alpine-x64 \
  /bin/busybox echo FEX-OK
```

`EOM_FEXCORE_PATH` can override the default `libeomfex.dylib` location. The
Rosetta route requires a universal launcher containing both ARM64 and x86-64
slices; the x86-64 slice and its dylib dependencies are run by macOS Rosetta.

USB and gamepad forwarding are opt-in. The USB backend uses IOKit and may
require exclusive access to a device; hardware transfers have not been
validated by the portable fake-backend regressions. Serial access uses the
host's `/dev/cu.*` endpoint directly and is subject to host permissions.

With XQuartz running, launch an X11 application from an emulated root using
`--x11`. For example, if HardInfo2 and a font package such as `font-dejavu`
are installed in the Alpine root. If that root has the HardInfo2 compatibility
wrapper, launch it through the guest shell:

```sh
./build/eom --root assets/eom-alpine --x11 /bin/sh \
  -c 'hardinfo2 --skip-benchmarks'
```

For Alpine builds that use Glycin with Bubblewrap, the wrapper selects a
compatible GdkPixbuf build for HardInfo2. Running `/usr/bin/hardinfo2`
directly bypasses that wrapper. Namespace creation is rejected with `EPERM`; `--root` and `--bind` do not
provide Linux namespace isolation.

HardInfo2 reads the Mac model and, on battery-equipped hosts, the charge and
AC state from the synthetic `/sys` snapshot. Network and block-device data
remain subject to `--net` and `--block`.

`--exec` is an internal re-entry protocol used by guest `execve`, not the public launch interface. Without root/binds, an initial non-ELF target can be passed to Darwin `execv`; guest exec does not use this native fallback. Guest exec resolves bounded shebang chains (one optional argument per interpreter) and carries argv/envp, root and binds. Initial entry expects ELF, not a general script runner.

## Network

Inside `--root`, no host interface is exposed unless `--net` is given; without a root all interfaces remain visible as before. `--net en4` (or a comma-separated list, or repeated options) exposes only the selected interfaces to `/proc/net/dev`, `/proc/net/route`, `/sys/class/net` and the emulated netlink/ioctl calls, including their MAC addresses and traffic counters. `--net all` exposes everything and `--net none` exposes nothing. Loopback uses the Linux name `lo` (`--net lo`).

The native syscall hooks also deny IP sockets when the allow-list is empty, pin sockets when exactly one interface is selected, and check the route/source interface for connect/send and explicit binds. With multiple selected interfaces, wildcard listeners are denied because Darwin cannot pin one socket to several interfaces through this path. This is process-level mediation, not a kernel network namespace or a security boundary; unmediated host APIs and races are outside its guarantees.

The same list limits IP socket access: with no interface allowed, IPv4/IPv6 `socket()` fails with `EACCES`; with exactly one interface, sockets are pinned to it with `IP_BOUND_IF`/`IPV6_BOUND_IF`; with several, `bind` of a specific address and `connect`/`sendto` are checked against the address or route interface, while wildcard listeners are rejected. `SO_BINDTODEVICE` is translated to the same mechanism and rejected for interfaces outside the list. AF_UNIX sockets are unaffected. This is a guest-visible policy, not a security boundary against the guest process, which still runs with host permissions.

## Block devices

Inside `--root`, `/dev` contains no disk nodes by default. `--block all` exposes every host disk and partition as `sd*`; `--block sdb` (or a comma-separated list, or repeated options) exposes only the named devices, and naming a disk also exposes its partitions. The same filtered list feeds `/proc/partitions`, `/sys/block` and `/sys/class/block`, so `lsblk` and `blkid` only see what was allowed. `/dev/pts` is kept empty: pty slaves are resolved on demand by the pty hooks.

## Native chroot (chroot-hard)

`--chroot-hard MODE` selects how the guest filesystem is presented. `one-shot` runs without any chroot (host paths, no `--root`); `userland` is the emulated chroot inside the process (the normal `--root` path translation); `macos` uses the real macOS `chroot(2)` (requires root and `--root`, and cannot be combined with `--bind`). In `macos` mode the target may be a native Mach-O command instead of an ELF: it is `execv`ed inside the root (default `/bin/sh`).

## Root filesystem and libc

Use a rootfs built for the host ISA. Bind sources must be real directories; guest destination parents must exist. Nested mappings use the longest prefix; symlinks and parent traversal are resolved in the guest namespace. Binds are read/write and use the host user's permissions. For Alpine rootfs files, EOM restores package UID, GID and mode from `/lib/apk/db/installed` when host extraction did not preserve them; this does not provide Linux namespace isolation. Initial launch can retain an existing host ELF path when a mapped target is missing. Do not treat root/bind handling as a filesystem security boundary.

```sh
mkdir -p "$HOME/elfonmac-share" ./rootfs/mnt
python3 scripts/supervise.py --wall-seconds 30 -- \
  ./build/eom --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox ls /mnt/shared

python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/eom --libc-stub ./program.elf
```

The runtime probe considers standard library directories, `LD_LIBRARY_PATH` and RPATH/RUNPATH with `$ORIGIN`; unknown tokens and loader-cache-only paths are not fully modeled. Prefer a matching Linux interpreter/libc for broader support. See [ELF internals](../src/lib/eom/core/elf/README.md).

### Alpine ARM64: Linux kernel sources

Use a case-sensitive volume for the Linux checkout. On default macOS volumes,
files such as `xt_MARK.h` and `xt_mark.h` collide. To reuse a local clone,
run `git clone --no-local assets/alpine/home/nero/linux /Volumes/EOMLinuxSrc/linux`
on a mounted case-sensitive volume. This copies committed files only.

With Alpine `build-base`, `linux-headers`, `bash`, `bc`, `bison`, `flex`,
`openssl-dev`, `elfutils-dev`, `ncurses-dev`, `pkgconf` and `perl` installed,
check the guest compiler before configuring the kernel:

```sh
sh tests/linux_arm64/gcc_fixdep.sh assets/alpine /Volumes/EOMLinuxSrc/linux
timeout -k 2 1800 ./build/eom --root assets/alpine --no-root \
  --bind /Volumes/EOMLinuxSrc/linux:/home/nero/linux /bin/sh
# In the guest, from a terminal:
cd /home/nero/linux
make ARCH=arm64 defconfig
make ARCH=arm64 menuconfig
```

`defconfig` replaces `.config`; use `olddefconfig` to update an existing configuration.

## Chroot isolation

Without `--root` the guest runs as a normal macOS process: it sees the host `/dev`, `/tmp`, mount table, process list and network interfaces. `/proc` and `/sys` are still synthesized for Linux binaries, and `--tmp`/`--net` can override defaults explicitly.

With `--root DIR` the guest is confined to `DIR` plus the declared binds:

- **Paths**: absolute guest paths resolve under `DIR`; binds win by longest prefix; `/Users/<user>` is translated to `/home/<user>` (and `HOME` is rewritten accordingly).
- **/dev**: a synthetic directory under the session tmp root (`EOM_TMP_DIR`, stable across execs) exposes host devices under Linux names: `null`, `zero`, `full`, `random`, `urandom`, `tty`, `console`, `ptmx`, `pts/N` (mapped to `ttysNNN`), `stdin`/`stdout`/`stderr`, and `sd[a-z][N]` aliases for `/dev/disk*`. The rootfs `/dev` contents are not shown.
- **/tmp**: the rootfs `DIR/tmp` by default; `--tmp DIR2` forces `DIR2` instead (also in non-chroot runs).
- **Mounts**: `/proc/mounts`, `/proc/self/mounts` and `/proc/<pid>/mountinfo` list only `/dev/eom /` plus the binds, never the host mount table. Bind sources are reported under `/dev/eom/<name>`, and host paths in `/proc/<pid>/maps` are rewritten to the guest view (`/dev/eom/<name>` when outside the root).
- **/dev/eom**: the launcher node. `/dev/eom PROGRAM` execs PROGRAM inside the same root, binds and credentials; it dispatches only guest ELF programs (or shebang scripts), never a macOS Mach-O binary.
- **Nested chroot**: a guest `chroot(2)` stacks a new namespace. The new root becomes `/`; binds and masks below it are rebased and those outside stop resolving. `/dev` and `/proc` stay session-wide synthetic, `/tmp` follows the new root (unless `--tmp` forces it), and the cwd is kept like on Linux: relative paths still resolve from the old cwd until an absolute symlink restarts at the new root.
- **Processes**: `/proc` lists processes from guest sessions using the same root directory (plus virtual pid 1), including across separate launcher instances; sessions using different roots stay hidden. `/proc/<pid>` for unrelated host processes is not materialized. This is visibility emulation, not a security boundary.
- **Blocks**: `/proc/partitions` and `/sys/block` are derived from the mapped `/dev` (`sd*`), not from host disks.
- **Credentials**: `/proc` status files report uid/gid 0 (root); `id`, `setuid` and friends use the virtual credential layer. With `--no-root` the guest sees the invoking user (uid/gid/groups and passwd/group entries) instead, while the root remains the same.
- **Environment**: the macOS environment is not forwarded into the guest. Only OS-neutral variables (`TERM`, `LANG`/`LC_*`, `TZ`, proxy variables) survive; `HOME`, `USER`, `LOGNAME`, `PATH`, `PWD`, `TMPDIR`, `DISPLAY`, `LD_LIBRARY_PATH` and the forwarded service variables are rebuilt from the guest view, and path lists are filtered to entries that exist inside the root.
- **Network**: governed by `--net` (default: none inside `--root`).

This emulation is a convenience layer, not a security boundary: binds and the host user's permissions still apply.

On an ARM64 host, the BusyBox integration below exercises `/proc` through two independent launcher processes: the same root can read the live guest PID, a different root cannot, and the PID disappears after exit.

```sh
python3 tests/root_process_visibility_integration.py \
  --launcher ./build/eom --guest ./assets/busybox.elf
```

## Environment and diagnostics

Boolean debug switches are commonly checked by presence; unset them to disable. Do not assume that setting a switch to zero disables it.

| Setting | Purpose |
| --- | --- |
| **Guest behaviour** | |
| `ELFONMAC_LIB_PATH` | Linux shim directory (default: `modules/gpu` beside the launcher) |
| `ELFONMAC_LIBC_STUB=1` or `0` | Force or disable fallback |
| `ELFONMAC_GUEST_PAGE_SIZE` | Guest-reported power-of-two page size, 4096-65536; does not change host alignment |
| `EOM_HWCAP` | HWCAP value reported to the guest |
| `EOM_LINUX_PERSONALITY` | Linux personality (8 = armv8l) |
| `EOM_GUEST_IOPRIO` | Virtual ioprio of the guest process |
| `EOM_GUEST_NO_NEW_PRIVS` | Virtual no_new_privs state |
| `EOM_TMP_DIR` | Guest temp directory shared across execs |
| `EOM_NATIVE_HELPERS=1` | Opt into legacy host dump/traceroute helpers outside root/binds |
| `EOM_INPROC_EXEC=1` | Force in-process exec, overriding the re-exec policy for native graphics frameworks |
| `EOM_NO_INPROC_EXEC=1` | Disable in-process exec (it is the default inside chroots) |
| `EOM_BLOCK_SIGCHLD=1` | Strict POSIX SIGCHLD mask semantics |
| `EOM_NO_SIGALTSTACK=1` | Do not expose the guest alternate signal stack |
| `EOM_SYS_EAGER=1` | Materialize `/sys` eagerly at startup (default: on first access) |
| `EOM_DEMAND_STACK=1` | Demand-grown guest stacks |
| `EOM_JIT_WRITE_OPEN=1` | Keep the JIT region writable |
| `ELFONMAC_NOBRK=1` | Disable heap growth via brk |
| `ELFONMAC_FIXADDR` | Force the guest image base |
| `ELFONMAC_NO_IMM=1` | Skip absolute-address fixups |
| `ELFONMAC_IMM_ADDRS` | Extra absolute-address sites |
| `EOM_SCAN_DATA_ALL=1` | Scan all data segments for pointer fixups |
| **X11 presentation** | |
| `EOM_PRESENT` | `auto` (default), `shm` or `xputimage` |
| `EOM_PRESENT_BUFFERS` | MIT-SHM ring size, 1-3 (default 2) |
| `EOM_PRESENT_METRICS=1` | Aggregate presentation counters on stderr |
| `EOM_PRESENT_VERIFY=1` | Opt-in `XGetImage` pixel verification |
| **Limits and supervision** | |
| `EOM_MAX_FORKS` | 32 lifetime tokens; 0-256 |
| `EOM_MAX_THREADS` | 1024 concurrent; 0-1024 |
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
| `EOM_FUTEX_LEGACY=1` | Use the legacy condvar futex queue instead of the kernel ulock path (diagnostic) |
| `EOM_FUTEX_WATCHDOG=N` | Report futex waits stuck for N seconds with the guest caller |
| `EOM_TRACE_SYSCALL=1` | Trace every guest syscall |
| `EOM_TRACE_ALLOC=1` | Trace guest allocations |
| `EOM_SPIN_DUMP=N` | Dump spinning registers after N seconds |
| `EOM_CRASH_FULL=1` | Full register dump on crash |
| `EOM_CRASH_KEEP_SEGV=1` | Keep the loader handler for SEGV/BUS/ILL |
| **Stability overrides (diagnostics)** | |
| `EOM_PTR_RECOVER=1` | Enable crash-handler pointer recovery (off by default) |
| `EOM_NO_PTR_RECOVER=1` | Disable raw image-pointer recovery in the syscall dispatcher |
| `EOM_TRACE_UNHANDLED=1` | Log ARM64 signal bridge faults that still need guest handling, including the module offset, fault address and x18 |
| `EOM_NO_PTR_BOUND_FIXUP=1` | Disable bounded image-pointer fixup |
| `EOM_NO_TP_RECOVER=1` | Disable junk-TP recovery |
| `EOM_NO_BRIDGE=1` | Disable guest signal bridge |
| `EOM_NO_ETEXEC_FIXUP=1` | Disable ET_EXEC relocation fixups |
| `EOM_PC_STREAK_CAP=N` | Cap of repeated faults at one PC |
| `EOM_NO_X18_STUB=1` | Disable the x18 resume stub |
| `EOM_NO_THREADS=1` | Make guest thread creation fail with EAGAIN |
| `EOM_IGNORE_SIGCHLD=1` | Install SIG_IGN for SIGCHLD |
| **JIT / x18** | |
| `EOM_X18_REWRITE=1` | Select the rewrite strategy (same as `--x18=rewrite`) |
| `EOM_X18_SHADOW=0` | Disable x18 shadow trampolines inside the rewrite strategy |
| `EOM_X18_MODE=MODE` | x18 strategy: `auto` (rewrite, custom, legacy), `custom`, `legacy`, `rewrite`, `off`; same as `--x18` (see [ARM64 x18](arm64-x18.md)) |
| `EOM_X18_REWRITE_LIBS=1` | Apply the rewriter to libraries |
| `EOM_X18_REWRITE_DEBUG=1` | Rewriter traces |
| `EOM_X18_NO_CACHE=1` | Disable the rewriter patch-list cache |
| **Advanced layout/debug tools** | |
| `EOM_FIXED_LAYOUT=1` | Deterministic guest address layout |
| `EOM_VMDEBUG=1` | Virtual-memory mapping traces |
| `EOM_RO_GUARD_ADDR` | Make the page containing ADDR read-only to trap the first writer (diagnostic) |
| `EOM_CRASH_LOG` | Append crash diagnostics to this file |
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
| `EOM_GL_HARDWARE=1` | Force the hardware CGL OpenGL path (set by `--gpu`) |
| `ELFONMAC_VULKAN_LIBRARY` | MoltenVK or KosmicKrisp Vulkan library used by the Vulkan shim (ICD manifests in the standard directories and `~/VulkanSDK` are auto-detected when unset) |

Standard variables inherit the host value: `HOME`, `TMPDIR`, `DISPLAY`,
`XAUTHORITY`, `LD_LIBRARY_PATH`, `LD_BIND_NOW`, `POSIXLY_CORRECT`, and the
PulseAudio discovery variables (`PULSE_SERVER`, `PULSE_COOKIE`,
`PULSE_CLIENTCONFIG`, `PULSE_RUNTIME_PATH`, `XDG_RUNTIME_DIR`,
`XDG_CONFIG_HOME`).

`EOM_SESSION_FD`, `EOM_CRED_STATE`, `EOM_TMP_DIR`, `EOM_TMP_FORCED` and `EOM_SUPERVISED` are internal controls, not user configuration. `EOM_TMP_DIR` relocates the session's private tmp root; only `EOM_TMP_FORCED` (set by `--tmp`/`--tmp_path`) makes the guest `/tmp` follow it inside `--root`. The exec adapter reserves `EOM_*`, `ELFONMAC_*` and `DYLD_*` from guest-supplied envp overrides. This is not a security boundary.

## Resource limits and safe testing

| Limit | Default / range |
| --- | --- |
| Dynamic guest VM per process | 1 GiB total / 512 MiB per mapping |
| Main ELF image | 512 MiB max |
| Interpreter/shim image | 256 MiB max |
| Fallback libc heap | 256 MiB total / 128 MiB per allocation |
| ARM64 JIT allocation | 64 MiB cumulative |
| `EOM_MAX_FORKS` | 32 lifetime tokens; 0–256 |
| `EOM_MAX_THREADS` | 1024 concurrent; 0–1024 |
| `EOM_CPU_SECONDS` | 120 CPU seconds per process; 0 retains host limit, max 86400 |
| `EOM_NICE` | 5; 0–19, never raises existing priority |
| `EOM_WALLCLOCK_LIMIT` | Optional per-loader-entry watchdog, 1–86400 seconds |

Fork/thread tokens are cumulative across the session and survive loader re-entry. Dynamic VM and libc allocation budgets are per process, not aggregate machine limits. Destructive mapping hooks check guest-owned ranges; native instructions are not constrained by these checks.

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 \
  --cpu-seconds 90 -- ./build/eom ./program.elf
```

The optional supervisor creates a new process group, samples RSS/CPU and terminates the group on timeout, limit breach, interruption or leader exit. Shared pages may be counted multiple times; brief children may escape CPU sampling. Supervised guest group/session changes are restricted; interactive job control is not complete. It is not a sandbox, a hard memory cap or a guarantee against host failure. Always bound guest tests, and do not run untrusted ELFs or host-resource stress workloads.

### Local process service

`scripts/elfonmac_service.py` can keep multiple launcher invocations under one per-user lifecycle manager. Run `serve` in the foreground (or under `launchd`), then use `start`, `list` and `stop` from another terminal:

```sh
mkdir -p "$HOME/.elfonmac"
python3 scripts/elfonmac_service.py serve --socket "$HOME/.elfonmac/service.sock"
# In another terminal:
python3 scripts/elfonmac_service.py start --socket "$HOME/.elfonmac/service.sock" \
  --name app -- ./build/eom --root ./rootfs /bin/program
python3 scripts/elfonmac_service.py list --socket "$HOME/.elfonmac/service.sock"
python3 scripts/elfonmac_service.py stop --socket "$HOME/.elfonmac/service.sock" SESSION_ID
```

The socket is mode `0600`; the service starts each command in its own process group and cleans descendants when the leader exits or the session is stopped. `shutdown` stops all sessions and exits. This is a same-user lifecycle service, not a privileged daemon or sandbox: native code can escape process-group cleanup, and the service does not provide hard aggregate resource limits.

## Graphics

With XQuartz running, build the guest shims with `cmake --build build --target modules-gpu` (output `modules/gpu`). This is an experimental X11/software-OpenGL path available for both guest ISAs: it supports a small Xlib/fixed-function GL subset and does not make arbitrary desktop environments work.

For a Debian or Alpine x86-64 rootfs containing `glxgears` (for example, install `mesa-utils` on Debian or `mesa-demos` on Alpine), start the XQuartz-backed demo with:

```sh
EOM_GUEST_ROOT="$PWD/rootfs" sh tests/linux_amd64/run_glxgears.sh
```

The script starts/checks XQuartz, sets guest `DISPLAY=:0`, and runs `/usr/bin/glxgears` inside `--root` under the supervisor. Override the executable with `EOM_GUEST_APP=/path/in/rootfs`. The rootfs must match the x86-64 host ISA and include the app's Linux runtime dependencies; use XQuartz and install the guest shims first. See [Testing](TESTING.md) and [Compatibility](COMPATIBILITY.md) for limitations.

### Alpine ARM64: glxgears with Mesa

On Apple Silicon, install `mesa-demos`, `binutils`, and `musl-dev` in the
Alpine rootfs. With XQuartz running, build and preload the guest shim:

```sh
sh scripts/build-mesa-x18-shim.sh
DISPLAY=unix/:0 LD_PRELOAD=/mnt/mesa-x18/mesa_x18_shim.so \
MESA_SHADER_CACHE_DISABLE=true \
timeout -k 1 20 ./build/eom --root assets/eom-alpine --x11 \
  --bind "$PWD/build/mesa-x18:/mnt/mesa-x18" /usr/bin/glxgears
```

The shim reserves Darwin's `x18` in the LLVM functions generated by Mesa's
llvmpipe renderer. Disabling Mesa's shader cache keeps the test from loading
code generated without the shim. Verified with Alpine Mesa 26.3.1 and LLVM 23.1.

### Host GPU OpenGL with `--gpu`

`--gpu` routes fixed-function OpenGL/GLX calls from the guest to a macOS CGL
context on the host GPU. The guest shims are built by CMake into
`modules/{gpu,va,libc}` next to the launcher, where `--gpu` and `--vaapi` find
them automatically:

```sh
cmake --build build --target modules   # or modules-gpu / modules-va / modules-libc
DISPLAY=unix/:0 timeout -k 1 20 ./build/eom --root assets/eom-alpine --x11 --gpu \
  /usr/bin/glxgears
```

`ELFONMAC_LIB_PATH` (GPU) and `ELFONMAC_VAAPI_LIB_PATH` (VA-API) still override
the module directory. The shims run inside the guest, so their ISA must match
the guest: an x64 guest cannot load the AArch64 shims (relocation errors such as
`unsupported relocation type 1026`). Build the x64 modules in the x64 build
tree (configured with `-DCMAKE_OSX_ARCHITECTURES=x86_64`):

```sh
cmake --build build-x64 --target modules
```

The flag checks that CGL can create a 3.2 Core context and that
`modules/gpu/libGL.so.1` (or `$ELFONMAC_LIB_PATH/libGL.so.1`) exists, binds the
directory at `/run/eom/gl`,
adds it to `LD_LIBRARY_PATH`, and sets `EOM_GL_HARDWARE`. Each frame is
rendered by macOS OpenGL into an FBO and presented into the guest's own X11
window with `XPutImage`. A `libvulkan.so.1` shim in the same directory is
exposed together with MoltenVK (`ELFONMAC_VULKAN_LIBRARY`). With the bundled
EGL shim, mpv's `x11egl` context uses CGL desktop OpenGL even when
`--opengl-es=yes` is passed. For OpenGL ES with mpv, omit `--gpu` and use
Mesa in the guest with `LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe`
and `--gpu-context=x11egl --opengl-es=yes`. On arm64, preload the Mesa x18
shim as shown above. Check `GL_VERSION` in mpv's `-v` output to verify the
context. With the bundled shim, GLSL ES shader sources are
rewritten to desktop GLSL 330 when they are submitted: ES 1.00 and 3.00
(`#version 100`, `#version 300 es`) plus legacy `attribute`/`varying`/
`gl_FragColor` code. That lets GLES games such as SuperTuxKart and SuperTux
compile their shaders against the macOS core context. Validated with
`glxgears` on Alpine ARM64: the window renders gears (`xwd` capture:
9975/10000 sampled pixels non-black) through the host CGL context.

GL programs started from a guest shell work as well: with
`EOM_GL_HARDWARE` set, ElfOnMac re-execs the loader for the child instead of
re-entering the forked image (CGL/Objective-C is not fork-safe), and the
forwarded X11/PulseAudio masks are rebuilt from the saved `EOM_*` paths.
`glxinfo` is supported through the shim's GLX 1.3/1.4 entry points.

### VA-API video acceleration

Build the opt-in ELF driver against Alpine's `libva-dev`, `musl-dev` and
`binutils`. The native backend uses hardware VideoToolbox sessions; `/dev/null`
is the display shim's placeholder fd and does not require a DRM device.

```sh
cmake --build build --target modules-va   # output: modules/va
timeout -k 1 10 ./build/eom --root assets/eom-alpine --vaapi \
  /usr/bin/vainfo --display drm --device /dev/null

timeout -k 1 30 ./build/eom --root assets/eom-alpine --vaapi \
  /usr/bin/ffmpeg \
  -init_hw_device vaapi=eom:/dev/null -filter_hw_device eom \
  -i /tmp/input.mp4 -an -vf format=nv12,hwupload \
  -c:v h264_vaapi -profile:v main -rc_mode VBR -b:v 2M -bf 0 \
  -f h264 /tmp/output.h264
```

For FFmpeg decoding, use `-hwaccel vaapi -hwaccel_device /dev/null
-hwaccel_output_format vaapi` before the input and `-vf hwdownload,format=nv12`
to retrieve the frames. With `--x11 --gpu --vaapi`, mpv can use
`--hwdec=vaapi-copy --vaapi-device=/dev/null --vo=gpu --gpu-context=x11egl`
for hardware decode with copy-back.

`VAProfileNone` with `VAEntrypointVideoProc` exposes the video processor:
NV12 copy, crop and nearest-neighbour scaling through FFmpeg's
`scale_vaapi` filter. Only scaling and cropping are implemented; filters,
rotation, mirroring, blending and extra outputs are reported as unsupported.

The current driver supports progressive 8-bit 4:2:0 NV12: H.264, HEVC,
VP9 Profile 0, AV1 Profile 0 and Baseline JPEG decoding, H.264, HEVC and
JPEG encoding, and single-reference decoding per list. AV1 and VP9
encode entry points appear only when the running macOS VideoToolbox
provides such an encoder. DMA-BUF export outside ElfOnMac,
10-bit/4:4:4 profiles and non-4:2:0 JPEG are outside this implementation;
zero-copy interop is available through the ElfOnMac DRM descriptor (EGL
image import) and a libva Wayland display frontend.
ProRes has no VA-API profile. The round-trip test and desktop sweep are
described in [Testing](TESTING.md).

### Graphical apps with `--x11` and `--pulseaudio`

See [X11 and PulseAudio](X11_PULSEAUDIO.md) for the complete setup guide
(starting XQuartz and PulseAudio, verification and troubleshooting), and
[Display servers](DISPLAY_SERVERS.md) for choosing between stock/custom
XQuartz, `eomxserver` and Wayland.

`--x11` checks that the selected X11 display can be opened (the host
`DISPLAY` by default, or the shared `eomxserver` with `embedded`/`auto`),
forwards its socket and `XAUTHORITY` into the root, and fails with a clear
error before starting the guest if it cannot. Both are masked into the guest VFS (no bind
mount, no symlink): `/dev/x11` holds the display socket and `Xauthority` (the
guest's `XAUTHORITY`). `--pulseaudio` checks that the PulseAudio server
answers with `PULSE_COOKIE` and exposes its native socket at
`/dev/pulseaudio/native` inside the root, with the cookie and client config
under `/dev/pulseaudio`; the guest reaches it through the VFS, so no network
interface (not even loopback) has to be opened. Both flags can be combined:

```sh
./build/eom --root assets/eom-alpine --x11 --pulseaudio \
  /usr/bin/mpv --no-config --vo=x11 --ao=pulse /tmp/video.mp4
```

Start PulseAudio on the Mac first (Homebrew) and point `PULSE_SERVER` at its
native Unix socket when it is not in a default location; for example:

```sh
pulseaudio -n --daemonize=yes --exit-idle-time=-1 --disable-shm=yes \
  -L module-coreaudio-detect
export PULSE_SERVER=unix:${XDG_RUNTIME_DIR:-$HOME/.config/pulse}/pulse/native
```

Use `DISPLAY=unix/:0` when an app falls back to MIT-SHM: ordinary Xlib drawing
works, while shared-memory images cannot attach to the guest's emulated SysV
segments.

#### SDL3 with OpenGL or Vulkan

Install SDL3 with X11 and the desired renderer enabled in the guest root,
along with the application's dependencies. On Alpine use the `sdl3` and
`sdl3_ttf` packages; on Debian 13 use `libsdl3-0` and `libsdl3-ttf0`.
Use an ELF and a root that both match the launcher architecture. With XQuartz
running, set `SDL_VIDEODRIVER=x11` and pass `--x11=xquartz --gpu` to ElfOnMac.

For Vulkan, `SDL_VULKAN_LIBRARY=libvulkan.so.1` selects the Linux shim that
`--gpu` exposes. The host MoltenVK dylib must support the launcher's
architecture (including `x86_64` under Rosetta). Install `libMoltenVK.dylib`
beside `libeom.dylib`, or set `ELFONMAC_VULKAN_LIBRARY` to its absolute
host path.

For example, with a Kotonoha Linux build and its assets in `APP_DIR`:

```sh
SDL_VIDEODRIVER=x11 SDL_VULKAN_LIBRARY=libvulkan.so.1 \
  timeout -k 2 45 "$EOM" --root "$ROOT" --x11=xquartz --gpu \
  --bind "$APP_DIR:/app" /app/Kotonoha --no-launcher --renderer vulkan --frames 30
```

Repeat with `--renderer opengl` to check OpenGL. Verify the `Active video
renderer` log entry: Kotonoha can fall back when the requested renderer fails.

If Debian's FFmpeg reports missing versioned OpenCL symbols, preload Debian's
own OpenCL loader while keeping the OpenGL and Vulkan shims:
`LD_PRELOAD=/usr/lib/aarch64-linux-gnu/libOpenCL.so.1` on arm64, or
`LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libOpenCL.so.1` on x86_64.

### Wayland apps with `--wayland`

`--wayland` forwards a running Wayland compositor into the guest. The socket
is masked under `/dev/wayland` and the guest receives an absolute
`WAYLAND_DISPLAY`, so no network interface (not even loopback) is involved.
The socket is looked up from `WAYLAND_DISPLAY` (absolute, or relative to
`XDG_RUNTIME_DIR`), then in `$XDG_RUNTIME_DIR`, `$COCOA_WAY_RUNTIME_DIR`,
`$TMPDIR/cocoa-way` and `/tmp/cocoa-way`. The last two match the runtime
directory published by [Cocoa-Way](https://github.com/J-x-Z/cocoa-way), a
native macOS Wayland compositor with a Metal renderer:

```sh
# Start Cocoa-Way first; it publishes $TMPDIR/cocoa-way/wayland-N.
./build/eom --root assets/eom-alpine --wayland \
  /usr/bin/your-wayland-app
```

`wl_shm` clients work through the forwarded socket: guest memfd buffers
travel over `SCM_RIGHTS` and Cocoa-Way maps them natively. With `--gpu`,
the EGL/GLES shims render through Apple's CGL/Metal stack and present each
frame through `wl_shm`; the Vulkan shim likewise presents MoltenVK
swapchain images through the guest's Wayland surface (the guest owns the
Wayland connection). Without `--gpu`, the guest Mesa stack
(llvmpipe/lavapipe) is used. `--x11` can be combined for toolkits that
fall back to X11. `tests/wayland/` contains small xdg-shell/`wl_shm` and
GLES2 probes (`build.sh` cross-compiles them, `run.sh` runs them through
`--wayland`).
