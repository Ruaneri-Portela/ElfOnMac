# ElfOnMac

**English** · [Português (BR)](README.pt-BR.md)

Load and run **Linux ELF64 binaries on macOS without a VM and without
recompiling the guest**. The binary runs natively on the host CPU; only the
`syscall`/`svc` sites are rewritten by a small JIT layer that switches
context between the Linux guest ABI and the macOS host ABI, translates the
syscall, and returns to the guest.

| Host (macOS) | Guest (Linux ELF64) | Status |
|---|---|---|
| Apple Silicon (`arm64`) | AArch64 / ARM64 | Active development; BusyBox verified (below) |
| Intel (`x86_64`) | x86-64 | Verified with a real BusyBox and X11/GL guests |

Cross-architecture guests are **not** supported — there is no CPU emulation.

```
 ./ElfOnMac assets/busybox.elf echo hello        ./ElfOnMac busybox-linux-x64 echo hello
        │  (Mach-O arm64)                          │  (Mach-O x86-64)
        ▼                                          ▼
   src/core/main.c dispatcher ── not ELF ──► execv() /bin/... (dyld, native macOS)
        │ ELF
        ▼
   ELF loader ── PT_LOAD, bias, relocations, guest stack/TLS
        │
        ▼
   JIT trampolines ── each svc #0 / syscall → per-site trampoline
        │              saves registers, switches to host stack + host TLS,
        │              calls the Linux→macOS syscall hook, restores, resumes
        ▼
   src/core/linux_syscalls.c / src/core/os.c ── syscall translation, flags, errno, structs
        ├─ src/fs/linuxfs.c  virtual /proc, /sys, /dev
        ├─ threading  clone/futex/mutex/condvar over pthreads
        └─ elf/dynload.c + modules/  .so shims (libX11, libGL) for dynamic guests
```

See also: [Architecture](docs/ARCHITECTURE.md) ·
[Process startup checklist](PROCESS_STARTUP.md) ·
[ELF loading (static & dynamic)](elf/README.md) ·
[Agent/contributor guide](AGENTS.md)

## Build

Requirements: macOS with the Xcode command-line tools (`clang`, `cmake`).

```sh
cmake -S . -B build
cmake --build build -j4
```

Architecture-specific requirements:

- **X11 headers/library (both hosts):** effectively required to compile
  `src/graphics/opengl.c` — install `libx11` (Homebrew: `brew install libx11`;
  MacPorts: `sudo port install xorg-libX11`). Without real X11 headers
  CMake stops with an explicit error instead of silently picking up the
  Tk.framework SDK stub.
- **arm64 host:** nothing extra beyond the above for the loader itself.
  The build also links the macOS OpenGL framework.
- **x86-64 host:** Capstone is required (already at `/opt/local` with
  MacPorts):

  ```sh
  sudo port install capstone
  ```

  Without it CMake stops with `Capstone não encontrado`.

After linking, `scripts/fixlibs.sh` rewrites the install names of the bundled
dylibs to `@loader_path/lib`, so a plain copy of `build/` runs on another
Mac of the same architecture.

### Portable bundle (Intel Macs)

```sh
sh scripts/bundle.sh dist    # builds build/, copies ElfOnMac + all dylibs to dist/lib
./dist/ElfOnMac ./assets/busybox.elf echo OK
```

> `scripts/bundle.sh` currently lists the MacPorts dylib paths used on Intel
> (`/opt/local/lib`, LLVM under `/opt/local/libexec`) and rebuilds into
> `build/`; adjust the paths on Apple Silicon/Homebrew setups.

## Run

`ElfOnMac` is a dispatcher: if `argv[1]` is an ELF binary it is loaded as a
Linux guest; otherwise the invocation is forwarded to the macOS loader
(`execv`), so it can also be used as a transparent launcher.

```sh
# ARM64 guest (BusyBox AArch64 from Alpine, shipped at the repo root)
./build/ElfOnMac ./assets/busybox.elf echo hello-from-busybox
./build/ElfOnMac ./assets/busybox.elf uname -a
./build/ElfOnMac ./assets/busybox.elf sh -c 'echo abc | tr a-z A-Z'   # ABC
printf 'echo OI\nexit\n' | ./build/ElfOnMac ./assets/busybox.elf sh   # interactive-ish shell

# x86-64 guest (build it first, see Tests below)
./build/ElfOnMac tests/linux_amd64/busybox-linux-x64 echo hello
./build/ElfOnMac /bin/echo dispatched-to-dyld                  # Mach-O → macOS
```

Informational logs are **off by default**. Useful switches:

| Variable | Effect |
|---|---|
| `ELFONMAC_VERBOSE=1` | loader/JIT progress, unmapped syscalls |
| `ELFONMAC_DEBUG=1` | per-syscall and subsystem debug traces |
| `ELFONMAC_LIB_PATH=<dir>` | where `elf/dynload.c` looks for guest `.so` shims (default `/tmp/elfonmac_lib`) |
| `EOM_NO_PTR_RECOVER=1` | disables the crash-handler pointer-recovery fixups in `src/core/main.c` |
| `EOM_NO_BRIDGE=1` | disables the guest signal bridge (`src/core/linux_syscalls.c`) |

## How it works

### Loader (`src/core/main.c`, `elf/dynload.c`)

- Parses ELF64 headers, maps `PT_LOAD` segments with a load bias (macOS
  cannot map the low fixed addresses of non-PIE `ET_EXEC` guests, so the
  image is relocated and absolute pointers are recovered where possible),
  zeroes BSS, sets `PROT_*` from `p_flags`, and applies `R_*_RELATIVE`,
  `IRELATIVE`, `GLOB_DAT`/`JUMP_SLOT` and `R_*_64` relocations.
- For dynamically linked guests, `elf/dynload.c` loads the `DT_NEEDED`
  libraries from `ELFONMAC_LIB_PATH`, resolves symbols to the shim modules
  in `modules/` (`libX11.so.6`, `libGL.so.1`), and patches their syscall
  sites too. On ARM64, ElfOnMac defaults `LD_BIND_NOW=1` for dynamic guests
  when the host has not set it, avoiding a broken lazy-PLT resolver path.
  Dynamic userlands (`ld.so`/glibc) and an emulated `chroot` are supported.
- Builds the initial guest stack (`argc`/`argv`/`envp`/`auxv`, 16-byte
  aligned) on a dedicated guest stack, as the Linux ABI expects; see
  [PROCESS_STARTUP.md](PROCESS_STARTUP.md).
- Installs a crash handler that dumps all guest registers with
  module+offset annotation and attempts recoveries (unrelocated absolute
  pointers, junk-TP TLS faults) before giving up.

### JIT syscall trampolines

| | x86-64 (`arch/amd64/syscall.c`) | ARM64 (`arch/arm64/syscall.c`, `arch/arm64/hooks.s`) |
|---|---|---|
| Guest instruction | `syscall` (`0F 05`) | `svc #0` |
| Patch | direct `E9 rel32 → trampoline` when the overwritten tail is safe; otherwise `CC 90` (`int3`) + `SIGTRAP` redirect | branch (`B`) to a per-site slot in a JIT region (`MAP_JIT` + `pthread_jit_write_protect`) |
| Trampoline | generated as bytes in C; saves 16 GPRs + RFLAGS + guest RSP, switches to a per-thread host hook stack, calls the C hook, restores everything except RAX, resumes on the guest stack | assembly in `hooks.s`; stages the save frame on the guest stack, then copies it to the calling host thread's own 1 MiB JIT-stack slice (pthread-specific storage via `eom_jit_stack_top()`; a cursor at `top-16` makes nesting safe), swaps `TPIDR_EL0` host↔guest, passes the resume PC (`svc+4`) and frame pointer to `clone` |
| TLS | `arch_prctl(ARCH_SET_FS)` → guest FS; absolute-immediate fixups for non-PIE binaries (Capstone-validated byte scan, single optional objdump pass) | `TPIDR_EL0` per guest thread (`g_thread_guest_tp_good`), with a recovery path in the fault handler when guest code observes host junk in TP |

### Syscall translation (`src/core/linux_syscalls.c`, `src/core/os.c`)

Roughly **147 AArch64** and **121 x86-64** Linux syscalls are mapped to
macOS equivalents (`get_syscall_function()` in each `arch/*/syscall.c`),
covering files, memory (`mmap`/`mprotect`/`munmap`/`brk` with Linux flag
translation), processes, signals, sockets (including `sendmmsg` and
AF_INET6 family translation), `ioctl` (incl. termios/job control
neutralisation so the guest shell does not steal the terminal foreground),
and Android-style `__ulock_*`-backed futexes on ARM64. Pointers, `errno`,
`struct stat`/`statfs`/`dirent64`/`utsname`/`sigaction` and socket address
families are translated at the boundary; unmapped syscalls return
`-ENOSYS` and are reported under `ELFONMAC_VERBOSE=1`.
`NETLINK_ROUTE` dumps synthesize host links, addresses, routes, Linux default
policy rules, and an initially empty guest neighbor cache.
Guest `#!/bin/sh` and `#!/bin/ash` scripts are re-entered through the BusyBox
shell applets when launched with `execve`.
`personality` emulates Linux and Linux32 modes for `linux64`/`linux32`, including
the corresponding guest `uname -m` values.
Guest `ioprio_set/get` values are retained for `ionice`; macOS has no matching
Linux I/O-priority scheduler, so this does not change host scheduling.

### Virtual Linux filesystem (`src/fs/linuxfs.c`)

Paths that do not exist on macOS are answered synthetically:
`/proc/cpuinfo`, `meminfo`, `version`, `osrelease`, `uptime`, `uptime`,
`loadavg`, `stat`, `mounts`, `partitions`, empty `/proc/diskstats` (no Linux
block devices are exposed), `/proc/self/{cmdline,environ,
status,stat,maps,exe,fd}`, `/proc/<pid>/…` and
`/proc/<pid>/task/<tid>/…` (so BusyBox `ps`/`top` work),
read-only `/proc/sys/kernel/{hostname,osrelease,ostype,domainname}` values
for BusyBox `sysctl`,
`/sys/devices/system/cpu/online`, `/sys/kernel`, an empty
`/sys/bus/usb/devices` when no guest USB devices are exposed, and device translations
(`/dev/pts/N → /dev/ttys000`, `sdX → diskN`, `loopN → diskN`, `console`).
The synthetic `/sys` hierarchy is also materialized temporarily so ordinary
`chdir`/directory iteration (for example BusyBox `brctl show`) sees it.

### Threads (`src/threads/threading.c`, `src/core/linux_syscalls.c`)

`clone` with `CLONE_VM|CLONE_THREAD` creates a real host pthread that
re-enters the guest with the requested stack, TLS and register state at
`svc+4` (for `clone` wrappers) with `rax/x0 = 0`; each guest thread gets
virtual tids (`gettid`) and `CLONE_CHILD_CLEARTID` semantics on `exit`.
`futex` (WAIT/WAKE/REQUEUE and `_PRIVATE`/`_BITSET` variants) is backed by
a per-waiter condition queue in `src/threads/threading.c` on x86-64 and by real Darwin
`__ulock_wait`/`__ulock_wake` on ARM64; `exit` ends only the thread,
`exit_group` ends the process.

### Graphics shims (`modules/`, `src/graphics/opengl.c`, `src/graphics/glsw.c`)

Guest `libX11.so.6`/`libGL.so.1` are provided by `modules/x11shim.c`
(minimal Xlib over the raw X11 protocol) and `modules/glshim.c` (GL/GLX →
host OpenGL module). The host side (`src/graphics/opengl.c`, OpenGL.framework/CGL) is
presented through XQuartz; because XQuartz/Metal cannot create a stable
GLX drawable from a second process, `src/graphics/glsw.c` also contains a software
rasterizer driven directly by the guest's GL calls. See the glxgears
scripts under `tests/linux_amd64/`.

## Verified behaviour

- **ARM64 BusyBox** (`assets/busybox.elf`, Alpine `busybox-static` 1.36.1):
  `echo`, `printf`, `true`/`false`, `pwd`, `uname`, `date`, `cat`, `head`,
  `sort`, `uniq`, `grep`, `sed`, `awk`, `wc`, `ls`, `mkdir`/`rmdir`,
  `touch`, `cp`, `mv`, `rm`, `stat`, `readlink`, `du`, `chmod`, `ln`, `dd`,
  `base64`, `md5sum`, `sha256sum`, `strings`, `sleep`, `sync`, `which`,
  `free`, `whoami`, `id` (virtualised, stateful credentials), `sh`
  built-ins and pipelines. Run applets: `./build/ElfOnMac ./assets/busybox.elf --list`
  (305 applets).
- **x86-64 BusyBox** (`tests/linux_amd64/busybox-linux-x64`, musl, built
  with `zig cc`): the full applet sweep passes —
  `sh tests/linux_amd64/sweep.sh` reports `OK=401 FAIL=0` (each applet
  run with `--help`). Plus real `ping -c 1` (needs `sudo` for the raw
  socket; Darwin delivers only the first echo reply) and `traceroute`
  (via the native macOS helper in `src/net/nethelper.c`, since Darwin refuses the
  guest's low-TTL raw sockets).
- **X11/GL guests** (x86-64): a raw-protocol X11 window
  (`tests/linux_amd64/x11_window.c`), widgets and `glxgears` rendering
  real GL frames under XQuartz on `:0` (frame hashes differ between
  captures, confirming animation).

## Repository layout

```
src/core/       dispatcher, ELF loader, syscall hooks, host syscall layer
src/fs/         virtual Linux filesystem
src/threads/    pthread-based threading support
src/net/        netlink and networking helpers
src/graphics/   host OpenGL and software rasterizer
src/helpers/    host compatibility and byte-dump helpers
*.h             shared interfaces kept at repository root
elf/            dynamic loader and symbol connector
modules/        guest libX11/libGL shims
arch/           x86-64 and AArch64 JIT backends
tests/          host and Linux guest tests
docs/           architecture and process-startup documentation
```

## Tests

```sh
# host-side threading unit test (runs on macOS, exercises src/threads/threading.c)
clang -Iinclude -o /tmp/threading_test tests/threading_test.c src/threads/threading.c -lpthread && /tmp/threading_test
# Or after building with CMake (threading also tested on macOS and Linux):
ctest --test-dir build --output-on-failure
python3 tests/loader_regression.py build/ElfOnMac

# x86-64 guests (needs zig cc for x86_64-linux-musl; see AGENTS.md)
cd tests/linux_amd64 && sh build.sh                 # test_amd64.elf
cd ../.. && ./build/ElfOnMac tests/linux_amd64/test_amd64.elf

sh tests/linux_amd64/build_busybox.sh                # busybox-linux-x64
sh tests/linux_amd64/run_busybox.sh echo hello-from-busybox
sh tests/linux_amd64/sweep.sh                        # 401 applets (--help)

# thread/futex guests
clang -target x86_64-linux-musl -nostdlib -static -O2 -fno-sanitize=all \
  -o /tmp/thread_sync tests/linux_amd64/thread_sync.c
./build/ElfOnMac /tmp/thread_sync                    # THREAD-OK / SYNC-OK
```

Always wrap guest runs in `timeout` while developing — a faulting guest
can spin in the recovery path:

```sh
timeout -k 1 10 ./build/ElfOnMac ./assets/busybox.elf echo OK
```

## Known limitations

- Same-architecture only; no CPU emulation and no 32-bit guests.
- macOS ≥ 26 refuses `MAP_FIXED` at the low absolute addresses of
  non-PIE `ET_EXEC` x86-64 binaries — prefer PIE/`ET_DYN` guests there;
  ARM64 `ET_EXEC` guests are loaded with a bias plus pointer-recovery
  fixups, which is best-effort.
- The x86-64 JIT region is RWX; neither architecture is usable under the
  hardened runtime as-is.
- ARM64: `ps`/`df <mount>` parsing of the virtual `/proc` can fail
  gracefully instead of crashing; non-BusyBox external binaries rely on
  the dynamic-loader/chroot support described above. At the time of
  writing `tests/linux_arm64/hello.elf` faults in the loader recovery
  path — treat it as a known-broken fixture, not a regression signal;
  use `assets/busybox.elf` for smoke tests.
- ARM64 reliability (measured on Apple Silicon, `--help` sweep):
  BusyBox passes ~300/305 applets (two applets legitimately exit 2,
  ~1% intermittent crashes remain). Plain dynamic guests work well
  (e.g. Alpine `python3 -c 'print(1)'` ~19/20 runs). Multithreaded
  guests are still flaky: guest `clone` threads run and sometimes
  complete (threaded Python roughly 3-9/10 runs), but intermittent
  NULL-pointer faults in guest allocator/loader structures remain.
  `zig cc` worker spawning now works (eventfd2, tkill translation and
  execve argv caps were fixed), but compilation still does not
  complete: worker threads intermittently abort inside musl mallocng
  (heap-corruption detection). Debian/Alpine `gcc` `cc1` gets further
  than before (the ET_EXEC+interp loader fixup scan no longer biases
  non-pointer data and now covers `.got`), but still dies during
  builtin initialization on an unbiased/NULL pointer, and
  `apt-get update` does not finish. Building the Linux kernel inside
  the emulator is therefore still blocked on stabilizing
  multithreaded guests and the remaining relocation/heap-corruption
  class in ET_EXEC+interp loading.
- `scripts/bundle.sh` and the `tests/linux_amd64/*.sh` scripts hard-code MacPorts
  paths (`/opt/local`, `zig` location) from the development machine.

## Documentation map

| Document | Contents |
|---|---|
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) / [docs/ARQUITETURA.md](docs/ARQUITETURA.md) | architecture diagram and layering (EN / PT-BR) |
| [PROCESS_STARTUP.md](PROCESS_STARTUP.md) / [PROCESS_STARTUP.pt-BR.md](PROCESS_STARTUP.pt-BR.md) | process-startup checklist |
| [elf/README.md](elf/README.md) / [elf/README.pt-BR.md](elf/README.pt-BR.md) | static & dynamic ELF loading |
| [README-ElfOnMac.md](README-ElfOnMac.md) | legacy ARM64-only notes (merged into this README) |
| [AGENTS.md](AGENTS.md) | guide for AI agents and contributors |

## Rootfs, bind mounts and built-in libc fallback

```sh
./build/ElfOnMac --root ./rootfs \
  --bind "$HOME/Documents:/mnt/documents" \
  --bind /tmp:/mnt/host-tmp \
  /bin/busybox sh
# Run a dynamic ELF without its Linux runtime:
./build/ElfOnMac --libc-stub ./program.elf
```

- `--root DIR` (alias `--chroot DIR`) selects a guest root; `--bind HOST:GUEST`
  (repeatable, also `--bind=HOST:GUEST`) maps a real host directory into
  an absolute guest path. `--bind /absolute/path` maps it at the same path.
  The guest parent directory must exist; nested mounts use the longest
  matching prefix. Bind sources must exist and be directories. Files
  are shared directly, **read/write**, with the macOS user's permissions.
  This is path translation, not a kernel mount or security sandbox.
  Never run untrusted ELF binaries or expose sensitive host folders.
  Binds survive guest execve. Symlinks are interpreted in the guest
  namespace, and `.. ` crosses back to the guest parent at a bind root.
- A missing `PT_INTERP` target or missing libc in standard guest library
  directories activates the built-in Linux ABI libc bridge. Native
  AArch64 ld.so remains preferred if available; the probe also considers
  LD_LIBRARY_PATH and RPATH/RUNPATH with $ORIGIN. Other loader tokens and
  cache-only locations are not fully modeled. Force the bridge with `--libc-stub`,
  disable automatic fallback with `--no-libc-stub`. The equivalent
  environment variable is `ELFONMAC_LIBC_STUB=1` or `0`.
- The bridge uses Linux-ABI executable stubs and existing syscall
  trampolines to invoke Darwin libc safely for an explicit subset:
  startup, constructors/destructors, allocation, memory/string routines,
  file I/O, basic integer/string printf, environment and errno. It is not
  a complete glibc/musl replacement. Linux FILE, pthread, TLS, IFUNC,
  COPY/RELR relocations, floating-point variadics, and arbitrary shared
  libraries are not supported. Unsupported strong imports are rejected
  with a diagnostic; install the actual Linux runtime for broader support.

For native integration tests, see `tests/libc_stub_regression.py`.

## Host stability guardrails

ElfOnMac executes native guest instructions in its own macOS process; it
is **not a security sandbox** or a VM. Use only trusted ELFs. The following
defaults reduce accidental host resource exhaustion and loader corruption:

| Resource | Default |
| --- | --- |
| Dynamic guest mappings per process | 1 GiB aggregate, 512 MiB per mapping |
| Main/interpreter/shim ELF image | 256 MiB maximum (ARM64 main arena is smaller) |
| Built-in libc heap per process | 256 MiB aggregate, 128 MiB per allocation |
| ARM64 JIT regions | 64 MiB cumulative per process |
| Forks per session (lifetime, inherited by exec) | 32 |
| Guest threads started per session (lifetime) | 64 |
| CPU time per process | 120 seconds |
| Host scheduling niceness | 5 |

Set `EOM_MAX_FORKS`, `EOM_MAX_THREADS`, `EOM_CPU_SECONDS` or `EOM_NICE`
before starting a new loader session if needed. The first two accept 0
(no new forks/threads) up to 256 and 1024 respectively. CPU seconds may
be 0 to preserve the host's existing limit, up to 86400; niceness is 0–19.
An optional `EOM_WALLCLOCK_LIMIT` applies to each loader entry, not a whole
fork tree. CPU time and memory caps are per-process, not machine-wide.
The counters are cumulative to bound leaked JIT/thread resources, so
even sequential launches consume the session budget.

Guest mmap/munmap/mprotect/madvise operations are checked against tracked
memory ranges, and unknown host pages cannot be overwritten via these
hooks. Host page alignment is required; some Linux 4 KiB layouts on 16 KiB
Darwin may be rejected. Moving/growing mremap is not implemented. Signals
are limited to self and direct children; process-group/broadcast signals
are rejected. These compatibility trade-offs are deliberate. A kernel
panic or total host resource exhaustion cannot be ruled out by these checks.

Portable tests use tiny simulated resource budgets, small mappings and
one child process, never a real fork bomb or a stress workload designed
to hang a host.

### Guest process execution

`execve` resolves Linux ELF targets and bounded `#!` interpreter chains in the guest namespace, preserves root/binds and passes the requested argument/environment vectors. Host loader controls (`EOM_*`, `ELFONMAC_*`, `DYLD_*`) are inherited from the host instead of accepting guest overrides. Unsupported native targets return ENOEXEC. Legacy native dump/traceroute helpers at initial launch are opt-in with `EOM_NATIVE_HELPERS=1` outside a root/bind setup. Standalone BusyBox applet fallback is limited to missing paths.

Process status and signals are translated between Linux and Darwin, including wait4 flags, exit/stop status and pending signal masks. Unsupported Linux real-time signals are rejected, not aliased to unrelated Darwin signals.

Both guest architectures now use the same in-process futex queue (WAIT/WAKE, bitset and requeue). Fork resets the child's inherited waiters. `set_tid_address` records a 32-bit clear-on-exit address, and `exit_group` terminates the process. Registered MAP_SHARED futex words use a separate kernel backend for basic shared waits/wakes; full bitset/requeue semantics and signal interruption still need work.

Virtual UID/GID state now tracks real, effective, saved and filesystem IDs, plus up to 256 supplementary groups. ARM64, Intel, auxv and libc fallback use consistent queries. The state is copied on fork and transported across loader re-exec in a bounded versioned internal record. Saved IDs are reset to effective IDs; host set-ID transitions are not emulated. No host permissions are elevated or dropped by these virtual operations.

Intel startup now constructs a bounded 16-byte-aligned ELF64 initial stack using the actual guest argv/envp, an 8 MiB stack with a guard page, AT_RANDOM from arc4random_buf and AT_EXECFN. The portable stack test covers 300 arguments, auxv layout, empty vectors and overflow rejection. ARM64 also uses arc4random_buf for AT_RANDOM.

Both architectures now translate supported fcntl commands, Linux record-lock types and file status flags through a common adapter. Unknown command numbers are rejected rather than passed to Darwin; F_SETOWN is restricted to the loader's permitted process targets. The portable test uses a pipe and one child to verify lock ownership.

The guest thread registry now resets in fork children and assigns virtual integer TIDs before a new guest thread can run. Intel thread creation is explicitly experimental (`EOM_EXPERIMENTAL_INTEL_THREADS=1`): by default it returns ENOSYS pending integrated native testing of the new per-invocation spill frames, thread-local FS state, nested signals and thread joins. Guest SIGTRAP handler registration is rejected on Intel to preserve JIT traps. ARM64 guest threading remains enabled.

The Intel emitter now uses invocation-local register frames below the Linux red zone, per-thread hook stacks, preserved RFLAGS and x87/MMX/SSE via FXSAVE64, and a register-neutral indirect return. Supported absolute 64-bit FS loads use per-thread state and ARCH_GET_FS is supported. Unregistered traps are delivered as SIGTRAP rather than dispatched as syscalls. The emitted code passed concurrent execution and register/flags/red-zone regression on Linux x86-64; AVX upper halves, nested guest signals, other FS instructions and Darwin integration still need validation.

Shared futex routing tracks MAP_SHARED in the VM registry. On Darwin, __ulock_wait2 with the shared compare-and-wait operation implements WAIT and full-mask WAIT_BITSET; wake one/all is supported but Darwin wake counts are approximate. Unsupported selective masks, finite multi-wake and shared requeue return ENOSYS. A separate portable test passed on Linux with a forked waiter and native shared futex; the Darwin backend remains to be tested on macOS.

### Supervised execution (optional)

Run `python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 --cpu-seconds 90 -- ./build/ElfOnMac /path/to/app.elf`. The supervisor creates a separate process group, samples aggregate RSS/CPU, and terminates the group on timeout, interruption or leader exit. Supervised guest setsid and group changes that leave the group are rejected. Limits are sampled, shared pages may be counted twice, short-lived CPU usage may be missed, and this is not a sandbox or interactive terminal job-control implementation. The Linux regression verifies exit status, memory/CPU limits and descendant cleanup; Darwin integration remains untested.

The minimal ELF shim loader accepts bounded sectionless GNU-hash symbol tables; both the shim and libc-stub linker support packed RELR relative relocations after validating all writable target slots. IFUNC/TLS relocations are still rejected in these minimal paths, rather than treating a resolver as a callable implementation. This is not full glibc dynamic linker compatibility.
