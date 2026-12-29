# MachOnMac (MOM)

**English** · [Português (BR)](MOM.pt-BR.md) · [Documentation](README.md)

MachOnMac is the Mach-O/Darwin compatibility personality. Its kernel-independent
core is the shared library `libmom.dylib` (incubated under `src/lib/mom/`) and
the `mom` executable is a separate launcher. MOM loads Mach-O images and runs
them on an execution engine provided by MacRuntimeCore. ARM64 hosts can run
x86_64 and i386 guest instructions through the optional FEXCore-Darwin
backend. An x86_64 MOM build can run x86_64 guest instructions natively,
including when that MOM process itself runs under Rosetta on Apple Silicon.
Unicorn is optional on both ARM64 and x86-64 hosts for i386 and experimental PPC32/PPC64 execution. The separate Rosetta/Unicorn route remains available. See [Engines](ENGINES.md) for current selection, build, tests and scope.

## Implementation scope and historical evidence

The new Unicorn PPC paths are static-only and unvalidated on macOS; historical application results below describe i386, not PPC. The [engine matrix](ENGINES.md) takes precedence for CPU/backend status.

| Area | State |
| --- | --- |
| Thin Mach-O parsing | 32-bit and 64-bit, little endian Intel/ARM and big-endian PPC, bounded and overflow checked |
| Universal binaries | `FAT_MAGIC` and `FAT_MAGIC_64`, slice selection by CPU type |
| Load commands | Segments/sections, dylibs, dylinker, `LC_MAIN`, `LC_UNIXTHREAD` (x86-64, i386, ARM64, PPC32/PPC64), `LC_BUILD_VERSION` |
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
| x86-64/i386 execution | ARM64 with FEX: `/usr/bin/true`, `/bin/echo` with a libSystem shim, and i386 `LC_UNIXTHREAD` and `LC_MAIN` guests in a shared 4 GiB window. The i386 framework/libc bridge has partial Cocoa support. |
| dyld, dylibs, libSystem | Multiple guest dylibs, 32-bit i386 rebases, indirect symbol pointers, limited deferred binding, `$UNIX2003` aliases and x86-64 chained fixups (`PTR_64`/`PTR_64_OFFSET`). A freestanding x86-64 shim covers common imports; full libSystem is unavailable. |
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

`--engine auto` is the default; FEX is the ARM64 Intel-guest route, Unicorn is the PPC route and the Intel-host i386 route. On Apple Silicon, `--engine rosetta` prefers an
x86_64 slice and uses `/usr/bin/arch -x86_64` for it. For an i386 slice, MOM
launches `mom-x86_64` from the same directory under Rosetta. Set
`MOM_X86_64_PATH` to use a different path. This helper must be built with
`-DMOM_UNICORN_ROOT=/path/to/x86_64-unicorn` (Unicorn 2 headers and library).
Put `--` before the target to pass the remaining arguments to the guest.

```sh
./build/mom run --engine rosetta --cpu x86_64 /Applications/IntelApp.app
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
./build/mom run --engine fex --cpu i386 -- \
  "$HOME/Library/Application Support/Steam/steamapps/common/Portal" \
  -novid -windowed -nobreakpad -nominidumps -nojoy
```

For Source games with an `hl2_osx` launcher in Steam's default library, MOM
accepts the game directory. It selects `-game portal`, `-game hl2` or `-game tf` unless
`-game` is already present. With Steam running, MOM uses selected Steamworks
calls from the game's Valve-signed native SDK. With both FEX and x86_64 MOM
under Rosetta, Portal created an SDL window and OpenGL context, swapped
buffers, loaded `server.dylib`, reached `Spawn Server: testchmb_a_00` and
`Game started`, and returned a client position via `getpos`. Back-buffer
samples changed after the map loaded. Both engines moved the player with
the `+forward` console command and exited cleanly on `quit`. This does not verify physical input, menu
rendering or visual correctness. Particle DMX definitions load, but some
debug/pupil materials still report unknown shaders, and later Steam API
initialization calls can fail.

The i386 bridge resolves Source font resources under `hl2`, `platform` and
`hl2_complete` and registers them only in the current process via CoreText.
For the matching i386 Source font factory, MOM redirects the mapped copy to
CoreText for metrics and glyph rendering, including GorDIN loaded from the
Half-Life 2 installation. Audio is enabled unless `-nosound` is passed: PCM
buffers play through AudioQueue, and completion callbacks run on the guest
main thread, polled from `mach_absolute_time`. Nonzero samples and rendered
glyphs were verified in Portal and Half-Life 2 under FEX.

With Steam running, run one manual integration check at a time:

```sh
python3 tests/mom_portal_smoke.py --engine fex --audio
python3 tests/mom_portal_smoke.py --engine rosetta --audio --timeout 900
```

The check requests the first map, waits for the opening sequence, compares
`getpos` before and after `+forward`, then requests `quit`. It requires a
clean exit and, with `--audio`, rendered glyphs, nonzero PCM playback and
zero particle-definition errors. `MOM_GL_TRACE_FRAMES=1`
with `MRC_LOG_LEVEL=debug` samples 16 pixels before SDL swaps; the extra
GPU readbacks are for diagnostics only.

### i386 bridge

The bridge reserves a 2256 MiB guest heap, with up to 1280 MiB more on demand
if the lower address range is free. It represents host objects, files
and graphics contexts with 32-bit handles. It supports selected libc, AppKit
and CoreFoundation calls, legacy `$UNIX2003` imports, x87 floating-point
returns and 64-bit results in `edx:eax`. Guest pthreads cooperate on one CPU.
Support for Objective-C messaging, callbacks and variadic functions is partial.
Legacy `__IMPORT` jump tables shipped as `0xf4` filler are synthesized as
direct jumps at load; unresolved stub imports fall back to a deterministic
`noErr` thunk (logged as `lazy fallback`), and lazy binding also consults
the framework table. RIPEMD160 is delegated to the host libcrypto.
Carbon/HIToolbox/AGL support is minimal (SDL-backed windows, translated
events, AGL contexts via SDL-GL). `./build/mom run --engine fex --cpu i386
-- "$HOME/Downloads/Halo.app"` runs all 36 legacy `__mod_init_func`
entries and reaches the license dialog. MOM reads the original `TEXT`
resource from the resource fork or AppleDouble sidecar and sends the
user's choice to the guest. `MOM_SDL_CONSOLE=1` declines the dialog.
Halo 2.0.0 checks for physical CD media; mounting the installer DMG does
not satisfy this check. With the MacSoft Universal 2.0.4 US update,
`./build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Halo 2.0.4.app"`
opens the game. Enter your Mac key in the native field on first launch.
MOM accepts the default graphics settings. The Carbon display list offers
16 modes (640x480 up to 2560x1440 at 60 Hz), so the Video Setup resolution
and refresh-rate entries now list real values and the selection applies:
the guest renders into an offscreen target at the chosen pixel size and
MOM scales it into the window, so even a mode larger than the screen fits
whole; on Retina displays the window is sized in points to the usable
bounds while rendering stays at full pixel resolution. Start fullscreen
with `MOM_FULLSCREEN=1`, toggle it with F11, and cap the framerate with
`MOM_FPS=<n>` (the in-game Framerate limit also maps to the GL swap
interval). The FEX path has been tested
through profile creation, the main menu and movement in the cryo bay of
The Pillar of Autumn (`a10.map`). Use the arrow keys and Return or keypad
Enter to select menu items. Use the mouse to look around, then press E
when prompted to leave the cryo-tube and WASD to move. Some character
models appear too dark. Profiles are stored under `~/Documents/Halo/i386/savegames`.
The Sound Manager bridge mixes 16-bit PCM through SDL and runs completion
callbacks on the guest CPU. QuickTime movies are unavailable.

For manual input regression tests, `MOM_CARBON_KEYS=120:88:5` presses SDL
scancode 88 for five swaps starting at swap 120. `MOM_CARBON_MOUSE=950:10:0:65`
adds a relative delta of (+10, 0) for 65 swaps. Both accept comma-separated
sequences. With `MOM_GL_TRACE_FRAMES=1`, `MOM_GL_CAPTURE_BMP=/tmp/mom.bmp`
replaces the screenshot every 60 frames. Replays use the active profile
and can change game saves.

On ARM64, CMake enables the SDL2 bridge when it finds the headers and library.
With Homebrew's `sdl2-compat`, SDL3 is also required: the build copies
`libSDL3.dylib` next to SDL2 because the compatibility library opens it at
startup. Keep both libraries together when moving the build.
For unattended runs, `MOM_SDL_CONSOLE=1` prints SDL dialogs to stderr and
returns a dialog error instead of waiting for a button.

To build the Rosetta path, point `MOM_UNICORN_ROOT` at an x86_64 Unicorn 2
SDK containing `include/unicorn/unicorn.h` and `lib/libunicorn.a` or the
corresponding dylib. Rosetta translates the x86_64 MOM process. Unicorn
executes the i386 instructions using MOM's guest memory and Darwin services.

```sh
cmake -S . -B build-mom-x86_64 -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DMOM_UNICORN_ROOT=/path/to/x86_64-unicorn
cmake --build build-mom-x86_64 --target mom_cli
export MOM_X86_64_PATH="$PWD/build-mom-x86_64/mom"
./build/mom run --engine rosetta --cpu i386 -- /Applications/Legacy.app
arch -x86_64 ./build-mom-x86_64/mom run --cpu x86_64 <x86_64-macho>
```

The x86_64 build can still run x86_64 guests without Unicorn. For i386
graphics under Rosetta, also pass `-DMOM_SDL2_LIBRARY=/path/to/x86_64/libSDL2.dylib`
and `-DMOM_SDL2_INCLUDE=/path/to/include/SDL2`. The host library must
contain an x86_64 slice.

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
git clone https://github.com/momo5502/FEX.git /path/to/FEX
git -C /path/to/FEX checkout 47f0d1e7895f64eb30137b4016a0507775448f78
git -C /path/to/FEX apply "$PWD/patches/fex-darwin-jit-rollover.patch"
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

On this FEX revision, a nested write scope closes when the JIT cache grows.
The patch restores write access for the remaining block copy until the outer
scope exits. Without it, Portal faults in FEXCore while loading `server.dylib`.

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
  and support 32-bit rebases and indirect-symbol binding. Some unresolved
  i386 dylib imports are deferred until first use. An i386 libSystem shim
  and the real libSystem are still missing.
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

For per-app results, setup and reproducible checks, see [MOM applications](MOM_APPS.md).

| Project | Relevance and boundary |
| --- | --- |
| [32Silicon](https://github.com/JacksonDam/32Silicon/tree/71eb56bd7112f1667dd49b9bf41bebb669963a55) | Source window, fonts and shader compatibility. The TF2 shader mapping adapts `src/fixes/source_shaders.c` under its [MIT license](licenses/32Silicon.md). |
| [mac32](https://github.com/Shagulka/mac32/tree/759b2c9c15f975f70b0388a74119ecee43547973) | GPL-3.0-or-later. Reference only for app versions, worker scheduling and compatibility comparisons. Its results are not MOM tests. |
| [Unicorn](https://www.unicorn-engine.org/) | Optional i386 and experimental PPC32/PPC64 engine on both host architectures; Rosetta is optional. |
| [elftrans](https://github.com/PureDarwin/PureDarwin/tree/main/src/Tools/elftrans) | Reference for using FEXCore to execute Linux x86-64 guests and keeping Linux syscall translation in the embedder. It does not provide the Darwin application ABI needed by MOM. |
| [elfuse](https://github.com/sysprog21/elfuse) and [alvm](https://github.com/mathetake/alvm) | Linux guest-runtime references: elfuse combines Hypervisor.framework, Rosetta and user-space Linux syscall handling; alvm is a smaller ARM64/HVF experiment. Neither implements macOS app compatibility. |
| [daisy](https://github.com/nullmoth/daisy) | Reference for conversion and repackaging of legacy applications, not interactive CPU emulation or a substitute for MOM's Darwin runtime. |

## Tests

```sh
ctest --test-dir build -R 'mom_' --output-on-failure
```

Set `MOM_X86_64_PATH` in the environment when configuring CMake to register the optional
`mom_exec_i386_app_rosetta` test. It runs the same i386 `.app` as
`mom_exec_i386_app_fex`; the fixture checks argument passing, calls an imported
`write`, and returns through `LC_MAIN`.
`mom_exec_i386_frameworks` uses the FEX engine to exercise imported framework
globals, string copies, AppKit geometry and Objective-C synchronization.
`mom_exec_i386_bridge` runs another FEX i386 fixture covering bridged libc,
heap, environment, errno/time, CF handles and dictionary queries,
x87 double/float math returns, 64-bit division helpers, atomics, scheduling,
sysctl, mkdir and FILE operations, plus rejection of forged, freed and
unaligned handle tokens. It also checks cooperative pthreads and thread-local
values, `snprintf` truncation, a guest `qsort` comparator, `setjmp`/`longjmp`,
invalid CGL contexts, public and private base classes in i386 C++ cross-casts,
and exit destructors. With `MOM_X86_64_PATH` configured, the framework and
bridge fixtures also run under Rosetta with Unicorn.
If all configured engines have SDL2, pass `-DMOM_TEST_SDL2=ON` to CMake
to exercise a key event through `SDL_PushEvent` and `SDL_PollEvent` without
opening a window. The test checks the i386 payload size and rejects guest
events carrying host pointers.
`mom_exec_i386_jit_rollover` executes 300,000 indirect branches to exercise
FEX's code cache growth without requiring a game installation.
`mom_exec_i386_dlclose` checks that the last explicit close of an unpinned
plug-in runs its guest C++ destructors once. MOM keeps the mapping resident;
reopening a finalized image does not recreate its initial state.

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
