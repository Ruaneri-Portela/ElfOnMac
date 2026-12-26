# MachOnMac (MOM)

**English** · [Português (BR)](MOM.pt-BR.md) · [Documentation](README.md)

MachOnMac is the macOS-intel compatibility personality. Its kernel-independent
core is the shared library `libmom.dylib` (incubated under `src/lib/mom/`) and
the `mom` executable is a separate launcher. MOM loads Mach-O images and runs
them on an execution engine provided by MacRuntimeCore. ARM64 hosts can run
x86_64 and i386 guest instructions through the optional FEXCore-Darwin
backend. An x86_64 MOM build can run x86_64 guest instructions natively,
including when that MOM process itself runs under Rosetta on Apple Silicon.
On Apple Silicon, the launcher can also run i386 apps through the separate
mac32 runtime under Rosetta.

## What works today

| Area | State |
| --- | --- |
| Thin Mach-O parsing | 32-bit and 64-bit, little endian, bounded and overflow checked |
| Universal binaries | `FAT_MAGIC` and `FAT_MAGIC_64`, slice selection by CPU type |
| Load commands | Segments/sections, dylibs, dylinker, `LC_MAIN`, `LC_UNIXTHREAD` (x86-64, i386, ARM64), `LC_BUILD_VERSION` |
| Image mapping | Whole-image reservation, segment copy, per-host-page union protection |
| Execution | ARM64 natively; x86_64/i386 through optional FEXCore-Darwin on ARM64; x86_64 natively on x86_64 hosts, including a MOM process running under Rosetta. This does not imply full app support |
| Guest stack | Dedicated 1 MiB stack with a Darwin initial-stack layout, assembly handoff |
| Guest fd table | Host descriptor ownership, lowest-free guest fd, dup/dup2, fd flags, stdio setup |
| BSD syscall dispatch | `read`, `write`, `open`, `close`, `lseek`, `access`, `mkdir`, `unlink`, `chdir`, `rmdir`, `getpid`, `getppid`, `getuid`, `geteuid`, `sysctl` (`HW_MACHINE` and `KERN_USRSTACK64` are virtualized; other MIBs query the host), `exit`; unsupported calls fail with `ENOSYS` |
| Mach ports and messages | Virtual port namespace with counted rights (send/receive/send-once/dead name), bounded message pool, port traps (-16..-32) and non-blocking `mach_msg` send/receive; host Mach ports are never exposed |
| Syscall bridge | ARM64 `svc #0x80` sites are rewritten to `BRK`; the SIGTRAP handler dispatches and restores the BSD carry-flag convention |
| Execution engines | `mrc/engine.h` ABI: the native engine runs same-ISA images; the `fex-darwin` engine loads `libmomfex.dylib` at runtime, which links FEXCore-Darwin |
| FEX backend ABI | `include/mom/fex_backend.h`: versioned plug-in contract with guest memory and syscall host callbacks; real adapter when `MOM_FEXCORE_ROOT` is configured, mock-covered otherwise. On ARM64 it enables FEX's translated AVX/AVX2 path (including split YMM operations without SVE256), covered by the x86-64 fixture |
| Guest TLS | Per-thread FS block with a bump allocator; loaded shims get their TLV descriptors allocated, initialized from `__thread_data`, and their thunk resolved to `__tls_get_addr`. libSystem's own TLV bootstrap is still incomplete |
| dyld environment | `dyld_all_image_infos` (version 18) published for all mapped cache images, with the image table and shared-cache base |
| x86-64/i386 execution | On ARM64 with FEX: x86-64 freestanding/import-free leaves (`/usr/bin/true`), `/bin/echo` with a libSystem shim, and i386 `LC_UNIXTHREAD` and `LC_MAIN` guests with imports in a shared 4 GiB address space. FEX still lacks full i386 dyld/libSystem and Cocoa support. Apple Silicon with mac32: i386 apps supported by that runtime |
| dyld, dylibs, libSystem | Minimal dyld: loads multiple guest dylibs, supports 32-bit i386 rebases and indirect symbol pointers in a shared guest window, aliases legacy `$UNIX2003` imports to an unsuffixed export when present, and walks x86-64 chained fixups (`PTR_64`/`PTR_64_OFFSET`); a freestanding x86-64 libSystem shim covers common imports. Real libSystem, i386 system shims, and lazy binding are not implemented |
| Commpage | x86-64 data-page layout (signature, version 14, CPU/memory/page-size, monotonic time base) implemented and tested; the ABI address `0x7fffffe00000` is reserved by arm64 macOS, so MOM maps a high-address window and rewrites absolute guest references to it (verified with a fixture). Real libSystem bootstrap is not implemented |
| dyld shared cache | Read-only addressing of the x86_64 Rosetta cache (main file plus subcaches, image table, cross-mapping reads). An x86_64 MOM process under Rosetta reuses the OS-mapped cache instead of remapping it. Image extraction and real libSystem loading are not implemented |
| Host page protection | 4 KiB guest protection traced per 16 KiB host page; RWX conflicts map executable and are temporarily writable during binding |

## Usage

```sh
./build/mom inspect /usr/bin/true          # summary of a real Mach-O
./build/mom inspect --cpu i386 <file>      # pick a universal slice
./build/mom run --dry-run <file>           # map the image, print entry/engine
./build/mom run <freestanding-macho>       # execute on a matching host ISA
./build/mom run --cpu i386 /Applications/Example.app
./build/mom run --engine rosetta /Applications/IntelApp.app
```

`--engine fex` is the default. On Apple Silicon, `--engine rosetta` prefers an
x86_64 slice and uses `/usr/bin/arch -x86_64` for it. For an i386 slice, MOM
uses [mac32](https://github.com/Shagulka/mac32) for loading and framework
compatibility. Its x86_64 engine runs under Rosetta. Set `MOM_MAC32` to the
mac32 CLI path if it is outside `/Applications/Mac32.app` and not on `PATH`.
Put `--` before the target to pass the remaining arguments to the guest.

```sh
./build/mom run --engine rosetta --cpu x86_64 /Applications/IntelApp.app
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
./build/mom run --engine rosetta --cpu i386 -- \
  "$HOME/Library/Application Support/Steam/steamapps/common/Portal"
```

For Source games with an `hl2_osx` launcher in Steam's default library, MOM
accepts the game directory. mac32 uses the running Steam client. Portal does
not yet run through FEX: loading `launcher.dylib` still fails on SDL2 imports
such as `_NSApp`, `_objc_msgSend` and `_pthread_create`. The i386 FEX framework
bridge covers selected AppKit and CoreFoundation constants, basic CF string and
type queries, `NSPointInRect`, and Objective-C synchronization for bridged
constants. It represents host objects with guest references; general messaging
and callbacks are still unsupported.

An x86_64 MOM build can also itself run under Rosetta:

```sh
cmake -S . -B build-mom-x86_64 -DCMAKE_OSX_ARCHITECTURES=x86_64
cmake --build build-mom-x86_64 --target mom_cli
arch -x86_64 ./build-mom-x86_64/mom run --cpu x86_64 <x86_64-macho>
```

This is a separate x86_64 MOM process, not FEX inside the ARM64 process. It
does not enable i386 execution.

`inspect` and the loader never need an execution engine. `run` executes
freestanding images, import-free dynamic executables and, when
`MOM_LIBSYSTEM_SHIM` points at a guest libSystem dylib, dynamically linked
Intel binaries such as `/bin/echo` (ARM64 natively, x86-64 through
FEXCore-Darwin). For an `.app` path, MOM reads `Contents/Info.plist` and runs
its `CFBundleExecutable`; this resolves the bundle entry point only and does
not yet provide full dyld or a Cocoa application runtime in FEX. FEX supports
both the Darwin `LC_UNIXTHREAD` stack and cdecl `LC_MAIN` entry for i386.
Imports outside the built-in bridge need a guest shim or a compatible shared
cache.

For FEX guest entries, `MOM_GUEST_ENV` adds environment entries separated by
semicolons; each entry uses the usual `NAME=value` form:

```sh
MOM_GUEST_ENV='LANG=C;FEATURE_FLAG=1' ./build/mom run --engine fex <macho>
```

## Building the FEXCore-Darwin backend

FEX is a separate MIT project and is not vendored here. Its MOM adapter is for
ARM64 hosts. With a FEX-Darwin checkout and its build tree:

```sh
# FEX checkout (momo5502/FEX carries the Darwin support)
git clone --depth 1 https://github.com/momo5502/FEX.git /path/to/FEX
git -C /path/to/FEX submodule update --init --depth 1
cmake -S /path/to/FEX -B /path/to/FEX-build -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF -DBUILD_FEX_LINUX_TESTS=OFF \
  -DBUILD_TESTING=OFF -DENABLE_OFFLINE_TELEMETRY=OFF \
  -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON \
  -DENABLE_FEX_ALLOCATOR=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF
cmake --build /path/to/FEX-build --target FEXCore_shared

# MOM adapter
cmake -S . -B build \
  -DMOM_FEXCORE_ROOT=/path/to/FEX \
  -DMOM_FEXCORE_BUILD=/path/to/FEX-build
cmake --build build --target momfex mom_cli
```

## Design notes

- The loader flattens the image into one reservation covering the guest
  address span. On 16 KiB hosts, 4 KiB guest segments sharing a host page get
  the union of their protections instead of one segment silently winning.
- The address space is identity mapped inside the process and placed at a
  slide chosen to avoid the host image, dyld shared cache and libraries.
- The engine and personality ABIs are separate. The optional FEX adapter
  executes x86_64/i386 guest code on ARM64, while the native engine handles
  same-ISA images; neither path currently supplies the complete macOS GUI ABI.
- dyld currently loads guest dylibs and binds the main image's indirect
  symbol pointers and x86-64 chained fixups (`DYLD_CHAINED_PTR_64` and
  `DYLD_CHAINED_PTR_64_OFFSET`, import formats 1-3,
  uncompressed symbols). i386 images now share the main 4 GiB guest window
  and support 32-bit rebases and indirect-symbol binding. Lazy binding, an
  i386 libSystem shim, and the real libSystem are still missing.
- The commpage data page is built with the real XNU offsets, but the x86-64
  ABI address is inside a region arm64 macOS reserves, so it is only testable
  at an alternate address on this host.
- The Darwin personality is a real dispatcher now: guest fds are virtualized,
  BSD calls are translated with errno/carry semantics, and Mach traps resolve
  through a named table backed by a virtual port namespace. Unsupported
  operations return an error; nothing is blindly forwarded to the host.
- Mach port rights and messages are in-process objects. `mach_msg` is
  non-blocking in this version: a receive with an empty queue returns
  `MACH_RCV_TIMED_OUT` instead of sleeping inside the signal bridge.
- The syscall bridge patches guest instructions and handles the synchronous
  trap on an alternate signal stack. It is a first mechanism, not a hardened
  boundary: the guest still shares the process address space.
- The Darwin personality still needs dyld/libSystem, commpage, pthread and
  signal ABI compatibility, and a multi-threaded port namespace before real
  Intel macOS applications can run.
- FEXCore-Darwin comes from the `momo5502/FEX` fork (MIT) and is built as
  `libFEXCore.dylib`; `libmomfex.dylib` is our adapter exporting the
  `mom_fex_*` ABI. Configure with
  `-DMOM_FEXCORE_ROOT=<FEX source> -DMOM_FEXCORE_BUILD=<FEX build>`.
  The JIT allocator, x18 handling, signal adapter and TSO/atomics live in that
  fork, not in MOM.
- Known FEX-Darwin warning on 16 KiB hosts: `Failed to mprotect last page of
  code buffer`. Execution is unaffected, but the JIT guard page should be
  fixed upstream.

## External references

| Project | Relevance and boundary |
| --- | --- |
| [mac32](https://github.com/Shagulka/mac32) | External i386 loader and framework bridge used by `mom run --engine rosetta` on Apple Silicon. |
| [elftrans](https://github.com/PureDarwin/PureDarwin/tree/main/src/Tools/elftrans) | Reference for using FEXCore to execute Linux x86-64 guests and keeping Linux syscall translation in the embedder. It does not provide the Darwin application ABI needed by MOM. |
| [elfuse](https://github.com/sysprog21/elfuse) and [alvm](https://github.com/mathetake/alvm) | Linux guest-runtime references: elfuse combines Hypervisor.framework, Rosetta and user-space Linux syscall handling; alvm is a smaller ARM64/HVF experiment. Neither implements macOS app compatibility. |
| [daisy](https://github.com/nullmoth/daisy) | Reference for conversion and repackaging of legacy applications, not interactive CPU emulation or a substitute for MOM's Darwin runtime. |

## Tests

```sh
ctest --test-dir build -R 'mom_' --output-on-failure
```

Set `MOM_MAC32` when configuring CMake to register the optional
`mom_exec_i386_app_rosetta` test. It runs the same i386 `.app` as
`mom_exec_i386_app_fex`; the fixture checks argument passing, calls an imported
`write`, and returns through `LC_MAIN`.
`mom_exec_i386_frameworks` uses the FEX engine to exercise imported framework
globals, string copies, AppKit geometry and Objective-C synchronization.

- `mom_macho_regression`: parses the test binary itself, a synthetic universal
  wrapper, a required-slice mismatch and malformed inputs.
- `mom_process_regression`: maps a real Mach-O, checks entry and engine.
- `mom_fd_table_regression`: guest fd ownership, dup/dup2, flags, stdio.
- `mom_darwin_regression`: BSD read/write/error translation, x86-64 class
  normalization, Mach trap table, exit and name lookups.
- `mom_mach_regression`: port rights, bounded message queues, send/receive,
  too-large handling and receive-right moves.
- `mom_engine_regression`: native engine capabilities and the explicit
  unsupported FEX slot.
- `mom_fex_backend_regression`: loads a mock `libFEXCore.dylib`, verifies the
  versioned ABI and drives guest memory plus syscall callbacks through the FEX
  engine; also checks the explicit unsupported path when no backend exists.
- `mom_exec_x86_64`: builds a freestanding x86-64 Mach-O and executes it
  through FEXCore-Darwin (only registered when the FEX adapter is built);
  checks its output (`MOM-X86`).
- `mom_exec_true`: runs the real Intel `/usr/bin/true` through the loader,
  FEX and the Darwin personality; registered when the FEX adapter is built.
- `mom_exec_shim`: binds an imported symbol from the freestanding libSystem
  shim and runs the x86-64 fixture (`SHIM-OK`).
- `mom_exec_echo`: runs the real Intel `/bin/echo hello-from-mom` through the
  loader, minimal dyld, shim and FEX.
- `mom_exec_i386`: builds and runs a freestanding i386 Mach-O through FEX with
  an imported function call across images in the shared 4 GiB guest window;
  this is not a full app test.
- `mom_i386_shared_window_regression`: checks i386 auxiliary-image placement,
  page-aligned collision detection, 32-bit rebasing and imported-symbol
  binding.
- `mom_exec_x86_64_native`: on an x86_64-host build, runs a syscall-focused
  x86-64 fixture natively; on Apple Silicon the MOM process can run under
  Rosetta. This does not cover guest TLS or dynamic frameworks.
- `mom_exec_true_native`: on an x86_64-host build, runs the host's real
  `/usr/bin/true` through MOM.
- `mom_exec_hello`: builds a freestanding ARM64 Mach-O fixture that exercises
  write, open, close, a failing double close and exit through the personality,
  then checks its output (`MOM-OK`).
- `mom_exec_hello_app`: runs the ARM64 fixture from a minimal `.app` bundle,
  verifying `CFBundleExecutable` resolution through the CLI; it is not a GUI
  application test.
