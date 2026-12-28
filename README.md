# ElfOnMac

**English** · [Português (BR)](README.pt-BR.md)

An experimental Linux ELF64 userland launcher for macOS. ElfOnMac loads Linux executables into a native macOS process and translates Linux system calls to Darwin. Apple Silicon can optionally run x86-64 Linux ELF64 guests through FEXCore; a universal launcher can also route them to its x86-64 slice under macOS Rosetta. Neither route requires a Linux virtual machine or guest recompilation.

> **Development status:** partial Linux ABI compatibility. The latest local macOS run passed 151 of 153 CTest cases; the existing EGL/GLX buffer-age check failed on this host and one display-dependent test was skipped. Use trusted binaries only: ElfOnMac is not a sandbox.

| macOS host | Linux guest | Status |
| --- | --- | --- |
| Apple Silicon (arm64) | AArch64 ELF64 | Active development; static and selected dynamic guests historically demonstrated |
| Apple Silicon (arm64) | x86-64 ELF64 | Experimental FEX backend; tested with Alpine BusyBox, not yet with Steam |
| Intel (x86-64) | x86-64 ELF64 | Active development; static guests and selected graphics shims historically demonstrated; threads experimental |

Linux i386 ELF32 guests are not supported yet. Steam is not yet validated: its 32-bit components, runtime/bootstrap and game compatibility still need work. See the [compatibility matrix](docs/COMPATIBILITY.md) for implemented subsets, validation and remaining gaps.

## Quick start

Install Xcode Command Line Tools, CMake 3.16+ and X11 development dependencies. Install Capstone on both architectures. For Homebrew:

```sh
xcode-select --install
brew install cmake libx11 xorgproto
brew install capstone
```

Configure and build a native executable:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

On Apple Silicon, use the bundled AArch64 BusyBox fixture for a bounded smoke test:

```sh
python3 scripts/supervise.py --wall-seconds 10 -- \
  ./build/eom ./assets/busybox.elf echo OK
```

On Intel, build a matching guest using the [Intel guest tests](docs/TESTING.md). Do not use the bundled ARM64 ELF on Intel.

## Run a Linux userland

```sh
python3 scripts/supervise.py --wall-seconds 120 --rss-mib 1536 -- \
  ./build/eom --root ./rootfs \
  --bind "$HOME/elfonmac-share:/mnt/shared" /bin/busybox sh
```

Prepare a matching Linux root filesystem. With `--root`, create the source
and guest parent directories first. Without a root, paths below a bind target
are translated even when host mountpoint ancestors are absent. Binds are
direct, read/write host access via path translation; they are not kernel
mounts or isolation. Use a dedicated scratch directory, not sensitive host data.

## USB, gamepad and serial passthrough

These features are opt-in:

```sh
./build/eom --usb --gamepad --serial --root ./rootfs /bin/busybox sh
```

`--usb` exposes an IOKit-backed usbdevfs view; `--gamepad` exposes supported
HID controls as Linux `/dev/input/eventN` devices and a basic
`/dev/input/jsN` joydev interface with axes scaled to signed 16-bit values,
and also enables USB; `--serial` maps
recognized host `/dev/cu.*` ports to `/dev/ttyUSBn` or `/dev/ttyACMn`, and lists the virtual ports in guest `/dev`. This is
still partial hardware support: device capture may be
denied, URB cancellation is not a guaranteed per-transfer hardware abort,
the legacy `jsN` interface has only a basic fixed capability map, serial
enumeration is a startup snapshot, and no physical-device transfer has been
validated yet. See the [usage guide](docs/USAGE.md)
for details.

## Guest FUSE

The native syscall path has an in-process `/dev/fuse` bridge for a partial
FUSE operation set, including metadata and mutations, xattrs, file/directory
I/O (including append, vectored, and positional I/O), POSIX/flock locks,
allocation, and extent seeking.
A FUSE daemon still runs inside the guest; no macFUSE, FUSE-T, or FSKit host
driver is used. `open(O_CREAT)` uses FUSE_CREATE, applies the guest umask
according to negotiated FUSE capabilities, and supports `O_EXCL`. Symlinks
can be created/read and followed when their targets remain inside the same
FUSE mount; paths escaping that mount are not resolved across filesystems.
Additional unsupported operations and backend limits are listed in the
[parity matrix](docs/ELFUSE_PARITY.md).

On the native backend, reopening `/proc/self/fd/N` with a different access
mode can return `EOPNOTSUPP`. For shared memory that needs separate writable
and read-only descriptors, open both modes on a temporary file before unlinking it.
On Apple Silicon, `MADV_DONTNEED` on private anonymous JIT pages preserves
the mapping's address and Darwin's per-thread write/execute protection.
Those pages can also switch between writable and executable permissions
without losing their contents.

Run `python3 tests/virtual_fs_guest_smoke.py build/eom assets/busybox.elf`
and `python3 tests/bind_no_root_smoke.py build/eom assets/busybox.elf`
to test translated virtual filesystems and bind paths without a guest root.
`python3 tests/lzo_guest_roundtrip.py build/eom assets/busybox.elf`
checks BusyBox LZO compression/decompression.

A missing Linux interpreter or libc can trigger the built-in libc fallback. Use `--libc-stub` to force it or `--no-libc-stub` to disable it. The bridge implements only a documented subset of Linux libc.

`--kill` sends `SIGKILL` to every process registered in the session of the
given `--root` (or of every root session owned by the current user when
`--root` is omitted). It is meant for cleaning up leftover guest processes.

The native backend can use the [VA-API shim](docs/USAGE.md#va-api-video-acceleration)
to encode and decode H.264, HEVC and baseline JPEG, and to decode VP9 and AV1,
through macOS VideoToolbox. It is opt-in and independent of `--gpu`.

With XQuartz and Firefox or Chromium installed in `assets/eom-alpine` on
ARM64, run `sh scripts/alpine-browser.sh firefox` or
`sh scripts/alpine-browser.sh chromium` to open Google. These smoke runs use
temporary profiles, software rendering, `--net all`, reduced browser sandboxing
and a one-hour timeout. Avoid sensitive sessions.

`--x11` forwards the host XQuartz display named by `DISPLAY` by default;
`--x11=auto` prefers the shared `eomxserver` when it is available (started or
reused automatically, and it exits by itself once no `eom` process is
connected) and `--x11=embedded` forces it.
`sh scripts/eom-bundle.sh` assembles `dist/eom.app` with the `eom` launcher,
`eomxserver`, MoltenVK and the guest graphics modules.

With XQuartz and `--x11 --gpu`, or Cocoa-Way and `--wayland --gpu`, mpv can
use the experimental Vulkan bridge with `--vo=gpu --gpu-api=vulkan`
(`--gpu-context=x11vk` or `waylandvk`). The host Vulkan library can be
MoltenVK or KosmicKrisp (ICD); it must match the launcher's architecture,
including x86_64 under Rosetta. Use `ELFONMAC_VULKAN_LIBRARY` to select a
specific dylib.
On x86_64 under Rosetta, `--vf=format=rgb24 --gpu-dumb-mode=yes` reduces
the number of shaders mpv compiles at startup. For software GLES via the
guest's Mesa, `LP_NUM_THREADS=0 GALLIVM_PERF=nopt` makes llvmpipe
single-threaded and avoids an intermittent worker-thread deadlock.

The bundled EGL shim uses macOS desktop OpenGL. For an OpenGL ES context
through the guest's Mesa llvmpipe, set `EOM_NO_GPU=1` with `--x11` (the X11
path otherwise enables the host GPU shims). On arm64,
preload the [Mesa x18 shim](docs/USAGE.md#alpine-arm64-glxgears-with-mesa).

## Project layout

| Path | Responsibility |
| --- | --- |
| `src/lib/mrc/` | MacRuntimeCore: shared platform, diagnostics, guest address space, engine and personality ABIs |
| `src/lib/eom/core/` | ELF loader, relocations, JIT, trampolines and instruction rewriting |
| `src/lib/eom/bind/` | Libc fallback, X11/GL shims and compatibility libraries |
| `src/lib/eom/syscall/` | Architecture-independent syscall translation |
| `src/lib/eom/fs/` | VFS, paths, root/bind and descriptors |
| `src/lib/eom/net/` | Networking and netlink |
| `src/lib/eom/sys/` | Memory, resource limits and Mach/Darwin services |
| `src/lib/eom/proc/` | Processes, credentials, threads and futex |
| `src/lib/eom/engine/` | Native JIT engines (ARM64, x86-64) and the experimental HVF backend |
| `src/lib/mom/` | MachOnMac: Mach-O loader, Darwin personality and execution engines |
| `src/bin/eom/`, `src/bin/mom/` | Launchers for the Linux and Darwin personalities |
| `include/mrc/`, `include/eom/`, `include/mom/` | Public headers of the three libraries |
| `cmake/`, `scripts/` | Launcher build, bundling and supervision |
| `tests/`, `assets/` | Regression tests, guest fixtures and historical sweep outputs |
| `docs/` | Bilingual technical documentation |

The three libraries are shared objects (`libmrc.dylib`, `libeom.dylib`,
`libmom.dylib`) under `build/lib`; `eom` and `mom` are separate launcher
executables.

On Apple Silicon, [MachOnMac](docs/MOM.md) can launch supported i386 macOS
apps with an x86_64 MOM build and Unicorn under Rosetta. Its optional FEX backend runs i386 Mach-O
programs whose Darwin imports the MOM runtime supports.
With FEX, Halo: Combat Evolved for Mac 2.0.4 reaches the first campaign
mission with OpenGL graphics and Sound Manager audio. See the
[MOM guide](docs/MOM.md) for the launch command.

## Documentation

| Guide | English | Português |
| --- | --- | --- |
| Build, options and runtime configuration | [Usage](docs/USAGE.md) | [Uso](docs/USAGE.pt-BR.md) |
| Runtime architecture | [Architecture](docs/ARCHITECTURE.md) | [Arquitetura](docs/ARCHITECTURE.pt-BR.md) |
| ELF entry and ABI | [Process startup](docs/PROCESS_STARTUP.md) | [Inicialização](docs/PROCESS_STARTUP.pt-BR.md) |
| Support and limitations | [Compatibility](docs/COMPATIBILITY.md) | [Compatibilidade](docs/COMPATIBILITY.pt-BR.md) |
| Host and native guest tests | [Testing](docs/TESTING.md) | [Testes](docs/TESTING.pt-BR.md) |
| Display and audio forwarding | [X11 and PulseAudio](docs/X11_PULSEAUDIO.md) | [X11 e PulseAudio](docs/X11_PULSEAUDIO.pt-BR.md) |
| Linker implementation | [ELF loader](src/lib/eom/core/elf/README.md) | [Loader ELF](src/lib/eom/core/elf/README.pt-BR.md) |
| Development and contribution | [Contributing](CONTRIBUTING.md) | [Contribuição](CONTRIBUTING.pt-BR.md) |

[Documentation index](docs/README.md) · [Agent instructions](AGENTS.md)

## License

[MIT](LICENSE).
